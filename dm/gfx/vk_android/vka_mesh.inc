// Task/mesh fallback integration, included by vka_draw.c. Guest bindings retain their
// NVN stage: only execution moves to compute. Output, payload and offset buffers are
// GPU-only during replay and reused in queue order with barriers, not copied to the CPU.
#include "vka_mesh_control_spv.h"
#include "vka_mesh_compact_spv.h"
#include "vka_mesh_pack.h"
#include "vka_meshpay.h"
#include <errno.h>
#include <sys/stat.h>   // (mkdir: DM_VK_MESH_DUMP)
// The fallback's info block (scratch of the draw): the controller's records and the host's parameters (mesh_emulate); words 0-19 are the report, 20-22 the dispatch of a
// packed module (DM_VK_MESH_PACK: half the workgroups, rounded up, selftest/mesh_control.comp), 23 the task count the record asked for before the payload's clamp
// (DM_VK_MESH_PAYLOAD_LEARN), 24-26 the GPU's own copy of a 3D indirect record ({x, y, z}: the controller copies the record it reads, so the report shows what the GPU
// held, and x the source of mesh_sets' copy into c0 + 0x8e0; 0 otherwise), 27 the host's: 1 the controller's source is such a record (12 bytes; its count x * y * z,
// first 0), 2 a direct 3D draw's {count, first} (count x * y * z), which only gives it the 3D limit. The report's copy is the whole block
enum { MESH_INFO = 128, MESH_RAW_W = 24 };
void *vka_static_block(VkDeviceSize n, vka_span *out);   // vka_shader.c: a host-visible block of its own
void vka_static_block_free(void *h);
static vka_span g_mesh_output, g_mesh_payload, g_mesh_offsets;
static VkDeviceSize g_mesh_output_size, g_mesh_payload_size;
static void *g_mesh_payload_h;          // the payload's own block (vka_static_block); NULL: from vka_static (DM_VK_MESH_PAYLOAD_FIT=0), kept for the process's life
static uint64_t g_mesh_payload_used;    // the last frame a draw needed more than a quarter of the payload block
static vka_layout g_mesh_control_layout;
static VkPipeline g_mesh_control_pipeline;
#define MESH_PAYLOAD_MIN ((VkDeviceSize)1 << 20)

// The fallback's own buffers between its phases. DM_VK_MESH_BARRIERS (live, default 1): only the stages that touch them (the controller and task/mesh compute, the
// indirect dispatch and draw records, the pulling vertex stage, the report copy); 0 = ALL_COMMANDS on both sides, as before. Guest memory is not covered here: what the
// task and mesh compute writes of it gets a full barrier of its own (mesh_compute), and a pass the fallback breaks ends with vka_rp_end's barrier ("Pass-end barriers")
// The compaction's draw records (DM_VK_MESH_COMPACT): a draw count word (and 12 bytes of padding), then up to MESH_CMDS VkDrawIndirectCommand. A buffer of its own:
// the static blocks have no indirect usage. Reused batch after batch in queue order, as the fallback's other buffers, under mesh_barrier
enum { MESH_CMDS = 65536 };
static VkBuffer g_mesh_cmds; static VkDeviceMemory g_mesh_cmds_mem;
static int g_mesh_compact_on;   // the pulling draw being recorded takes its records from g_mesh_cmds (vka_draw.c)
static uint32_t g_mesh_compact_max;
static void mesh_barrier(void) {
    const vka_span cmds = {.buf = g_mesh_cmds};
    const vka_span *s[5]={&g_mesh_output,&g_mesh_payload,&g_mesh_offsets,&g_mesh_info,&cmds};
    VkDeviceSize n[5]={g_mesh_output_size,g_mesh_payload_size,65536u*8,MESH_INFO,16+(VkDeviceSize)MESH_CMDS*16};
    unsigned nb = g_mesh_cmds ? 5 : 4;
    VkBufferMemoryBarrier bb[5];
    for(unsigned i=0;i<nb;i++) bb[i]=(VkBufferMemoryBarrier){VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .buffer=s[i]->buf,.offset=s[i]->off,.size=n[i]};
    VkPipelineStageFlags st = VKA_ENV("DM_VK_MESH_BARRIERS", 1) ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT
                                                               : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    vk.vkCmdPipelineBarrier(g_cb,st,st,0,0,NULL,nb,bb,0,NULL);
    if (vka_gp_active) vka_gp_mark(g_cb, "vka_mesh.inc(compute)", __LINE__);   // DM_VK_GPUPROF: the fallback's compute is a step of its own, not part of the pass after it
}

static int mesh_aux_writes(void) {
    const vka_span *s[4] = {&g_mesh_output, &g_mesh_payload, &g_mesh_offsets, &g_mesh_info};
    VkDeviceSize bytes[4] = {g_mesh_output_size, g_mesh_payload_size, 65536u * 8, MESH_INFO};
    if (g_w.n > 512 - 4) return 0;
    for (unsigned j = 0; j < 4; j++) {
        uint32_t k = g_w.n++;
        g_w.bi[k] = (VkDescriptorBufferInfo){s[j]->buf, s[j]->off, bytes[j]};
        g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = DMSH_VK_MESH_OUT + j,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &g_w.bi[k]};
    }
    return 1;
}

static void mesh_block_free(void *h) { vka_static_block_free(h); }
static void mesh_crumb_done(void *h) { VLOG("task/mesh fallback draw %d: its submission completed on the GPU", (int)(intptr_t)h); }   // (mesh_emulate's trail of the first draws)
// tasks: the most task workgroups this draw can have (its count when direct, 65535 when the GPU reads it). DM_VK_MESH_PAYLOAD_FIT (live, default 1): the payload is a block
// of its own sized for the draw (at least 1 MiB), grown when a draw needs more and given back down to the draw's size once no draw needed more than a quarter of it for
// DM_VK_MESH_PAYLOAD_IDLE frames (live, default 1200; 0 = never); a superseded block is freed after the last submission that may use it. Ocarina of Time's direct task draws
// (64-word payloads, 1 to 13 tasks) then take 1 MiB, not 16; its indirect 1024-word ones took 256 MiB while they were drawn, until DM_VK_MESH_PAYLOAD_LEARN (mesh_pay_plan)
// sized them for the counts their reports show. 0 = the old sizing: 65535 tasks always, from vka_static, every superseded block kept for the process's life (about
// 336 MiB once both widths ran)
static int mesh_buffers(uint32_t payload_words, uint32_t tasks) {
    if (!g_mesh_output.buf) {
        VkDeviceSize n = 64u << 20;
        if (n > V.props.limits.maxStorageBufferRange) n = V.props.limits.maxStorageBufferRange;
        if (!n || !vka_static(n, V.sb_align, &g_mesh_output)) return 0;
        g_mesh_output_size = n;
    }
    int fit = VKA_ENV("DM_VK_MESH_PAYLOAD_FIT", 1);
    if (!fit || tasks > 65535) tasks = 65535;   // (a direct count over 65535 is refused by the controller: it then reads no payload)
    if (!tasks) tasks = 1;
    // The largest possible task grid. It is one shared GPU buffer, not one allocation
    // per draw/frame. Earlier smaller buffers remain valid for commands already recorded.
    VkDeviceSize need = (VkDeviceSize)(payload_words ? payload_words : 1) * tasks * 4;
    if (need > V.props.limits.maxStorageBufferRange) { VRED_ONCE("task payload exceeds fallback storage-buffer range"); return 0; }
    // A block superseded here is still bound by commands recorded in this submission. Every fence is reserved either before its submission is replayed (vka_worker.c) or at its
    // commit on this thread, so vka_fence_last() + 1 is this submission's fence or a later one: freeing there is never early
    if (!fit) {
        if (need > g_mesh_payload_size) {
            vka_span s; if (!vka_static(need, V.sb_align, &s)) return 0;
            if (g_mesh_payload_h) vka_after(vka_fence_last() + 1, mesh_block_free, g_mesh_payload_h);
            g_mesh_payload = s; g_mesh_payload_size = need; g_mesh_payload_h = NULL;
        }
    } else {
        uint64_t f = vka_frame(); int idle = VKA_ENV("DM_VK_MESH_PAYLOAD_IDLE", 1200);
        if (need > g_mesh_payload_size / 4) g_mesh_payload_used = f;
        int shrink = g_mesh_payload_h && idle > 0 && g_mesh_payload_size > MESH_PAYLOAD_MIN && f - g_mesh_payload_used > (uint64_t)idle;
        if (need > g_mesh_payload_size || shrink) {
            VkDeviceSize n = need < MESH_PAYLOAD_MIN ? MESH_PAYLOAD_MIN : need;
            vka_span s; void *h = vka_static_block(n, &s); if (!h) return 0;
            { char w[64]; snprintf(w, sizeof w, "the task/mesh payload block (%u words x %u tasks, frame %llu)", payload_words, tasks, (unsigned long long)f); vka_static_block_label(h, w); }
            if (VKA_ENV("DM_VK_MESH_LOG", 0)) VLOG("task/mesh payload block: %llu KiB -> %llu KiB (%u words x %u tasks)", (unsigned long long)(g_mesh_payload_size >> 10), (unsigned long long)(n >> 10), payload_words, tasks);
            if (g_mesh_payload_h) vka_after(vka_fence_last() + 1, mesh_block_free, g_mesh_payload_h);
            g_mesh_payload = s; g_mesh_payload_size = n; g_mesh_payload_h = h; g_mesh_payload_used = f;
        }
    }
    if (!g_mesh_offsets.buf && !vka_static(65536u * 8, V.sb_align, &g_mesh_offsets)) return 0;
    return 1;
}

static int mesh_control_init(void) {
    if (g_mesh_control_pipeline) return 1;
    VkDescriptorSetLayoutBinding bindings[4];
    for (unsigned i = 0; i < 4; i++) bindings[i] = (VkDescriptorSetLayoutBinding){DMSH_VK_MESH_PAYLOAD + i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    vka_layout *l = &g_mesh_control_layout;
    l->push = V.push_desc && V.max_push >= 4; l->ndesc = 4;
    VkDescriptorSetLayoutCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = l->push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = 4, .pBindings = bindings};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &di, NULL, &l->set0)) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};   // phase, batch base, keep, tasks_max (selftest/mesh_control.comp)
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &l->set0,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    if (vk.vkCreatePipelineLayout(V.dev, &pi, NULL, &l->layout)) return 0;
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_mesh_control_spv, .pCode = vka_mesh_control_spv};
    if (vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = l->layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_mesh_control_pipeline);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) { VRED("task/mesh fallback controller pipeline: %d", r); return 0; }
    VLOG("task/mesh fallback: compute -> bounded output batches -> pulling vertex stage; %llu MiB output buffer", (unsigned long long)(g_mesh_output_size >> 20));
    return 1;
}

// lead: the barrier before the controller; 0 where the command just before it is the fallback's own barrier (DM_VK_MESH_BARRIERS=0: always). A pass ended here with a
// full barrier needs no other. One ended with the attachment-scoped barrier ("Pass-end barriers") does: that barrier's source has no transfer stage, and the report copy
// (mesh_rep_copy) may have read g_mesh_info by transfer before the pass, which the controller now rewrites (a write after a read: mesh_barrier has the transfer stage)
// The fallback's work per frame (vka_mesh_stats, every 300 frames with the replay's statistics): emulated draws by kind (a task shader or not, the count direct or read by the
// GPU), their output batches, and the controller and task/mesh compute dispatches they record
// Emulated draws dropped (mesh_emulate returned 0, so vka_draw.c SKIPs it with a red line only for the first 4): by reason, counted always and reported with the
// statistics, the first 16 logged with the program and the record address. Found on FINAL FANTASY VII REBIRTH (2026-12-28), whose first 3D place lacked bodies and
// rubble while the log showed four such lines and nothing after them
enum { MESH_DROP_SHADER, MESH_DROP_BUFFERS, MESH_DROP_RECORD, MESH_DROP_SCRATCH, MESH_DROP_RECORDING, MESH_DROP_N };
static uint64_t g_mesh_drop[MESH_DROP_N];
static int mesh_drop(int why, uint64_t key, uint64_t ind) {
    static const char *const what[MESH_DROP_N] = {"a shader not resolved (not in the library, or no compute form)", "its buffers or controller could not be made",
                                                  "its indirect record has no GPU view", "no scratch", "its controller or compute could not be recorded"};
    g_mesh_drop[why]++;
    static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 16) VLOG("task/mesh fallback: draw dropped, %s (mesh %016llx, record %#llx)", what[why], (unsigned long long)key, (unsigned long long)ind);
    return 0;
}
static uint64_t g_mesh_n[4], g_mesh_batches, g_mesh_ctl, g_mesh_cs, g_mesh_fused, g_mesh_compacted, g_mesh_packed, g_mesh_cpu, g_mesh_fused_task;
static _Atomic uint64_t g_mesh_lost;   // GPU-counted draws whose total was over the groups their batches held (mesh_report_rec: the rest not drawn)
static uint64_t g_mesh_x3_copies;      // 3D records' x copied into a mesh compute's c0 (mesh_sets)
static uint64_t g_mesh_capped;         // draws whose batches were cut at VKA_MESHGRP_BATCHES_MAX (mesh_batches_capped: the rest not drawn)
void vka_mesh_stats(char *b, size_t n, double frames) {
    static uint64_t n0[4], b0, c0, s0, f0, k0, p0, u0, t0, x0[MESH_DROP_N];
    uint64_t d = g_mesh_n[0] + g_mesh_n[1] + g_mesh_n[2] + g_mesh_n[3] - n0[0] - n0[1] - n0[2] - n0[3];
    if (n) b[0] = 0;
    if (frames > 0 && d)
        snprintf(b, n, "task/mesh fallback per frame: %.1f draws (%.1f direct and %.1f indirect without a task shader, %.1f direct and %.1f indirect with one), %.1f output batches, "
                 "%.1f controller and %.1f task/mesh compute dispatches (%.1f of them two workgroups a subgroup, DM_VK_MESH_PACK); %.1f draws with the controller's phases in one dispatch (DM_VK_MESH_FUSE), %.1f task draws with its last two (DM_VK_MESH_FUSE_TASK), %.1f draws without the controller (DM_VK_MESH_CPU), %.1f batches compacted (DM_VK_MESH_COMPACT)",
                 d / frames, (g_mesh_n[0] - n0[0]) / frames, (g_mesh_n[1] - n0[1]) / frames, (g_mesh_n[2] - n0[2]) / frames, (g_mesh_n[3] - n0[3]) / frames,
                 (g_mesh_batches - b0) / frames, (g_mesh_ctl - c0) / frames, (g_mesh_cs - s0) / frames, (g_mesh_packed - p0) / frames, (g_mesh_fused - f0) / frames, (g_mesh_fused_task - t0) / frames, (g_mesh_cpu - u0) / frames, (g_mesh_compacted - k0) / frames);
    uint64_t dropped = 0; for (int i = 0; i < MESH_DROP_N; i++) dropped += g_mesh_drop[i] - x0[i];
    if (frames > 0 && dropped && n) {
        size_t l = strlen(b);
        snprintf(b + l, n - l, "%stask/mesh draws dropped per frame: %.1f (%.1f shader not resolved, %.1f buffers or controller, %.1f record without a GPU view, %.1f scratch, %.1f recording)",
                 l ? "; " : "", dropped / frames, (g_mesh_drop[0] - x0[0]) / frames, (g_mesh_drop[1] - x0[1]) / frames, (g_mesh_drop[2] - x0[2]) / frames, (g_mesh_drop[3] - x0[3]) / frames, (g_mesh_drop[4] - x0[4]) / frames);
    }
    static uint64_t l0, x30, q0; uint64_t lost = atomic_load(&g_mesh_lost);
    if (frames > 0 && lost > l0 && n) { size_t l = strlen(b); snprintf(b + l, n - l, "%s%.2f task/mesh draws a frame drawn short of their GPU's group total (DM_VK_MESH_LEARN)", l ? "; " : "", (lost - l0) / frames); }
    if (frames > 0 && g_mesh_x3_copies > x30 && n) { size_t l = strlen(b); snprintf(b + l, n - l, "%s%.1f mesh computes a frame given a 3D record's x at c0 + 0x8e0", l ? "; " : "", (g_mesh_x3_copies - x30) / frames); }
    if (frames > 0 && g_mesh_capped > q0 && n) { size_t l = strlen(b); snprintf(b + l, n - l, "%s%.2f task/mesh draws a frame cut at %d output batches", l ? "; " : "", (g_mesh_capped - q0) / frames, (int)VKA_MESHGRP_BATCHES_MAX); }
    l0 = lost; x30 = g_mesh_x3_copies; q0 = g_mesh_capped;
    memcpy(x0, g_mesh_drop, sizeof x0);
    memcpy(n0, g_mesh_n, sizeof n0); b0 = g_mesh_batches; c0 = g_mesh_ctl; s0 = g_mesh_cs; f0 = g_mesh_fused; k0 = g_mesh_compacted; p0 = g_mesh_packed; u0 = g_mesh_cpu; t0 = g_mesh_fused_task;
}
// ---------- Foliage density (DM_VK_FOLIAGE, DM_VK_FOLIAGE_GRASS, DM_VK_FOLIAGE_PLANTS: a player's graphics option) ----------
// The vegetation the game draws with mesh programs, in two groups the profile names (grass_mesh: Ocarina of Time's tall grass, the costliest of the fallback's
// computes in Hyrule Field; plant_mesh: the rest of the vegetation that can go without a game object going with it), which the launcher passes as
// DM_VK_FOLIAGE_GRASS and DM_VK_FOLIAGE_PLANTS (16-digit hex keys, any separator), each list every pass of its programs (the depth prepass, the colour pass, the
// shadow passes). DM_VK_FOLIAGE sets the level:
//   3 (the default) high: as the game draws it;  2 medium: half the grass;  1 low: no grass, half the plants;  0 none: neither.
// Half: the controller keeps the first half of each draw's tasks (or, without a task shader, of its mesh groups; selftest/mesh_control.comp keep). A program's
// passes read the same count and keep the same groups, so a colour pass never shades a group its prepass left out: the sky would show through, as with the white
// tips ("The compute form of a mesh program was not exact", shaders.md). All three switches are live. Not a fix: a trade of picture for frame rate, which the
// player chooses. Native mesh draws (DM_VK_MESH=1) are not cut (open)
static uint32_t g_mesh_keep = 1;   // (the controller's keep for the draw being recorded: 1 = all)
static uint32_t g_mesh_tasks_max;  // (the controller's tasks_max for the draw being recorded: the tasks its payload block holds; 0 = no task shader. mesh_emulate)
static int g_mesh_x3;   // (the draw being recorded is a 3D indirect record without a task shader: its mesh compute's c0 + 0x8e0 gets the controller's copy of x. mesh_sets)
static uint64_t g_mesh_foliage_cut[2];   // draws left out and halved
static int foliage_keys(const char *name, uint64_t *keys, int max) {
    char s[64 * 17 + 1]; int n = 0;
    if (vka_env_str(name, s, sizeof s) && *s)
        for (char *p = s; *p && n < max;) {
            char c = (char)(*p | 32);
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { p++; continue; }
            char *e; uint64_t k = strtoull(p, &e, 16);
            if (e - p == 16) keys[n++] = k;
            p = e;
        }
    return n;
}
// What a draw of mesh program key does at the current level: 0 left out, 1 half of its groups, 2 all
static int foliage_action(uint64_t key) {
    static uint32_t gen; static uint64_t grass[64], plants[64]; static int ng = -1, np, last = -1;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (ng < 0 || g != gen) {   // (read again after a live control line)
        gen = g; ng = foliage_keys("DM_VK_FOLIAGE_GRASS", grass, 64); np = foliage_keys("DM_VK_FOLIAGE_PLANTS", plants, 64);
    }
    if (!ng && !np) return 2;
    int level = VKA_ENV("DM_VK_FOLIAGE", 3); level = level < 0 ? 0 : level > 3 ? 3 : level;
    if (level != last) {
        last = level;
        static const char *what[4] = {"none: no grass, no plants", "low: no grass, half the plants", "medium: half the grass", "high: as the game draws it"};
        VLOG("foliage (DM_VK_FOLIAGE=%d; %d grass and %d plant programs): %s; so far %llu draws left out, %llu halved", level, ng, np, what[level],
             (unsigned long long)g_mesh_foliage_cut[0], (unsigned long long)g_mesh_foliage_cut[1]);
    }
    if (level == 3) return 2;
    for (int i = 0; i < ng; i++) if (grass[i] == key) return level == 2 ? 1 : 0;
    for (int i = 0; i < np; i++) if (plants[i] == key) return level == 1 ? 1 : level == 0 ? 0 : 2;
    return 2;
}
static int mesh_control(uint32_t phase, uint32_t base, const VkDescriptorBufferInfo *source, int lead) {
    int was_on = R.on; vka_rp_end(); g_mesh_ctl++;
    if (!VKA_ENV("DM_VK_MESH_BARRIERS", 1) || (lead && !(was_on && rp_end_was_full()))) mesh_barrier();
    const vka_span *s[3] = {&g_mesh_payload, &g_mesh_offsets, &g_mesh_info};
    VkDescriptorBufferInfo bi[4]; VkWriteDescriptorSet wr[4];
    VkDeviceSize sizes[3] = {g_mesh_payload_size, 65536u * 8, MESH_INFO};
    for (unsigned i = 0; i < 4; i++) {
        bi[i] = i == 3 ? *source : (VkDescriptorBufferInfo){s[i]->buf, s[i]->off, sizes[i]};
        wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = DMSH_VK_MESH_PAYLOAD + i,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[i]};
    }
    const vka_layout *l = &g_mesh_control_layout;
    if (l->push) vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->layout, 0, 4, wr);
    else {
        VkDescriptorSet set = set_alloc(l->set0); if (!set) return 0;
        for (unsigned i = 0; i < 4; i++) wr[i].dstSet = set;
        vk.vkUpdateDescriptorSets(V.dev, 4, wr, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->layout, 0, 1, &set, 0, NULL);
    }
    g_pd[1].n = 0;   // (set 0 replaced by the control pass's own: the draws' last compute push is gone, vka_draw.c push_same)
    uint32_t push[4] = {phase, base, g_mesh_keep, g_mesh_tasks_max};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_mesh_control_pipeline);
    vk.vkCmdPushConstants(g_cb, l->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    vk.vkCmdDispatch(g_cb, 1, 1, 1); mesh_barrier();
    return 1;
}

// ---------- Batch compaction (DM_VK_MESH_COMPACT, live, default 0) ----------
// The pulling draw of a batch ran every corner of every primitive every group could have emitted: groups x max primitives x corners (8,300,502 vertex invocations for
// one of Ocarina of Time's batches), each loading its group's count to find most of them dead. With the compaction a small compute (selftest/mesh_compact.comp) reads
// each group's count and appends a draw of only its primitives' corners, and the batch is drawn with vkCmdDrawIndirectCount. A mesh shader whose count offset is not
// known (vka_shader.c mesh_count_offset), or a device without indirect count, keeps the old draw.
// Off by default: measured slower where it was meant to help. Ocarina of Time by Kokiri Forest's scarecrow on the POCO F7 Ultra (Adreno 830, 891.14, 2026-11-15): 15.2 fps
// against 17.1, GPU 59.5 ms against 52, the passes 35 ms against 27: one indirect draw a live group costs the GPU more than the dead corners it skips, which only load a
// count and branch. The picture was right. Kept for a GPU whose draws are cheaper (Mali, Xclipse: not measured). 1 = compact
static vka_layout g_mesh_compact_layout;
static VkPipeline g_mesh_compact_pipeline;
static int mesh_compact_init(void) {
    static int failed;
    if (g_mesh_compact_pipeline) return 1;
    if (failed || !V.indirect_count || !vk.vkCmdDrawIndirectCount) return 0;
    failed = 1;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 16 + (VkDeviceSize)MESH_CMDS * 16,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &g_mesh_cmds)) return 0;
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, g_mesh_cmds, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    if (mt == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &g_mesh_cmds_mem) || vk.vkBindBufferMemory(V.dev, g_mesh_cmds, g_mesh_cmds_mem, 0)) {
        vk.vkDestroyBuffer(V.dev, g_mesh_cmds, NULL); g_mesh_cmds = VK_NULL_HANDLE; return 0; }
    VkDescriptorSetLayoutBinding bindings[3];
    for (unsigned i = 0; i < 3; i++) bindings[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    vka_layout *l = &g_mesh_compact_layout;
    l->push = V.push_desc && V.max_push >= 3; l->ndesc = 3;
    VkDescriptorSetLayoutCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = l->push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = 3, .pBindings = bindings};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &di, NULL, &l->set0)) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &l->set0, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    if (vk.vkCreatePipelineLayout(V.dev, &pi, NULL, &l->layout)) return 0;
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_mesh_compact_spv, .pCode = vka_mesh_compact_spv};
    if (vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = l->layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_mesh_compact_pipeline);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) { VRED("task/mesh fallback compaction pipeline: %d", r); return 0; }
    failed = 0;
    VLOG("task/mesh fallback: batches compacted to the groups' own primitives (vkCmdDrawIndirectCount, up to %u draws a batch; DM_VK_MESH_COMPACT)", (unsigned)MESH_CMDS);
    return 1;
}
// After the batch's mesh compute and its barrier: the count word zeroed, the groups' draws appended, and a barrier before the pulling draw reads them
static int mesh_compact(const vka_shader *ms, uint32_t capacity, uint32_t prims, uint32_t topology) {
    uint32_t stride = ms->e->vin_mask;
    if (!VKA_ENV("DM_VK_MESH_COMPACT", 0) || ms->mesh_count_off <= 0 || (stride & 3) || ((uint32_t)ms->mesh_count_off & 3) || capacity > MESH_CMDS || !mesh_compact_init()) return 0;
    vk.vkCmdFillBuffer(g_cb, g_mesh_cmds, 0, 16, 0);
    // (the fill after the batch's mesh compute and its mesh_barrier, which ordered the last batch's draw, its indirect read, before it; the barrier below orders the fill
    // before the atomics)
    mesh_barrier();
    VkDescriptorBufferInfo bi[3] = {{g_mesh_output.buf, g_mesh_output.off, g_mesh_output_size}, {g_mesh_info.buf, g_mesh_info.off, MESH_INFO}, {g_mesh_cmds, 0, 16 + (VkDeviceSize)MESH_CMDS * 16}};
    VkWriteDescriptorSet wr[3];
    for (unsigned i = 0; i < 3; i++) wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[i]};
    const vka_layout *l = &g_mesh_compact_layout;
    if (l->push) vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->layout, 0, 3, wr);
    else {
        VkDescriptorSet set = set_alloc(l->set0); if (!set) return 0;
        for (unsigned i = 0; i < 3; i++) wr[i].dstSet = set;
        vk.vkUpdateDescriptorSets(V.dev, 3, wr, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->layout, 0, 1, &set, 0, NULL);
    }
    g_pd[1].n = 0;   // (set 0 replaced: the draws' last compute push is gone, as after mesh_control)
    uint32_t pc[4] = {stride / 4, (uint32_t)ms->mesh_count_off / 4, prims, topology};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_mesh_compact_pipeline);
    vk.vkCmdPushConstants(g_cb, l->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(g_cb, (capacity + 63) / 64, 1, 1); g_mesh_cs++;
    mesh_barrier();
    g_mesh_compacted++; g_mesh_compact_max = capacity;
    return 1;
}

// ---------- Two workgroups a subgroup (DM_VK_MESH_PACK, live, default 0) ----------
// NVN2's task and mesh programs are 32-invocation workgroups (one Ampere warp; Ocarina of Time: all 500 mesh and 18 of its 20 task programs), and their compute forms
// keep that size: on a GPU whose compute subgroups are 64 lanes (Qualcomm's Adreno driver, fixed; Turnip, pinned) each workgroup is one wave with lanes 32-63 off, half
// of every instruction the fallback's heaviest kernels issue spent on nothing. vka_mesh_pack.h rewrites a module into 64-invocation workgroups holding two of the
// program's workgroups, one per 32-lane half (exact for a library built for 64 lanes, whose warp instructions already keep to their half; the header says why), and the
// batch is dispatched from the controller's packed record (info[20..22]: half the workgroups, rounded up). Made from the library's module the first time a program is
// dispatched with the switch on, on a thread of its own (DM_VK_MESH_PACK=1: the library's module runs until then) or on the replay thread (=2, and in the mesh
// selftest: the first dispatch waits for it); a module the rewrite leaves (a guest atomic, another local size), one over the shared memory limit and every module on a
// device without 64-lane compute subgroups keep the library's pipeline. A module with an add to guest memory (Ocarina of Time: 25 of 520) is packed only with
// DM_VK_MESH_PACK_ADDS=1 (restart for a program already made; default 0): its repeated workgroup's add is made 0 and its result taken from its twin by a shuffle,
// which no test has run on 64-lane subgroups yet (the pack check leaves out modules that write guest memory). Not measured on a phone yet (2026-11-20): docs/ANALISE-MESH-ADRENO-2026-11-20.md
uint64_t vka_mesh_packed_count(void);
int vka_mesh_pack_sync;   // the mesh selftest (vka_mesh_selftest.inc): packed pipelines made before their first dispatch
typedef struct { vka_shader *s; VkPipelineLayout layout; _Atomic int state; VkPipeline p; int checks; } mesh_pk;   // state: 1 queued or being made, 2 made, -1 the library's; checks: DM_VK_MESH_PACK_CHECK's
enum { MESH_NPK = 2048 };
static mesh_pk g_mesh_pk[MESH_NPK]; static unsigned g_mesh_npk;
static mesh_pk *g_mesh_pkq[MESH_NPK]; static unsigned g_mesh_pkq_h, g_mesh_pkq_t; static int g_mesh_pk_thread;
static pthread_mutex_t g_mesh_pk_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_mesh_pk_cv = PTHREAD_COND_INITIALIZER;
static int g_mesh_pk_dev = -1; static uint32_t g_mesh_pk_pin; static int g_mesh_pk_full;
static int mesh_pack_device(void) {   // compute subgroups of 64 lanes, one per 64-invocation workgroup
    if (g_mesh_pk_dev >= 0) return g_mesh_pk_dev;
    uint32_t pin = vka_shader_sg_pin(DMSH_VK_STAGE_CS);
    int fixed = V.subgroup_min == 64 && V.subgroup_max == 64;
    int ok = (V.subgroup_stages & VK_SHADER_STAGE_COMPUTE_BIT) && (pin == 64 || (!pin && fixed));
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);   // (vka_dev.c enables every feature the device has)
    g_mesh_pk_pin = pin == 64 ? 64 : 0;
    g_mesh_pk_full = f13.computeFullSubgroups && (pin == 64 || V.subgroup_max == 64);   // (full subgroups need a local size that is a multiple of the largest subgroup)
    g_mesh_pk_dev = ok;
    VLOG("task/mesh fallback, two workgroups a subgroup (DM_VK_MESH_PACK): %s (compute subgroups %u-%u, pinned %u, full subgroups %s)",
         ok ? "on this device" : "not on this device: its compute subgroups are not 64 lanes", V.subgroup_min, V.subgroup_max, pin, g_mesh_pk_full ? "required" : "not required");
    return ok;
}
static VkPipeline mesh_pack_make(vka_shader *s, VkPipelineLayout layout, char *why, size_t whyn) {
    uint64_t t0 = now_ns();
    if ((s->e->flags & DMSH_VK_F_SUBGROUP) && s->lib->h->subgroup_size != 64) { snprintf(why, whyn, "a library built for %u-lane subgroups", s->lib->h->subgroup_size ? s->lib->h->subgroup_size : 32); return VK_NULL_HANDLE; }
    for (unsigned i = 0; i < s->e->bind_count; i++) if (s->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) { snprintf(why, whyn, "shared memory in the spill buffer"); return VK_NULL_HANDLE; }
    const char *ov = getenv("DM_VK_SPV_OVERRIDE");
    if (ov && *ov) {   // (an override module is dispatched as it is: vka_shader.c spv_override)
        char p[1100]; snprintf(p, sizeof p, "%s/%016llx_%u.spv", ov, (unsigned long long)s->key, (unsigned)DMSH_VK_MOD_MESH_COMPUTE);
        FILE *f = fopen(p, "rb"); if (f) { fclose(f); snprintf(why, whyn, "a DM_VK_SPV_OVERRIDE module"); return VK_NULL_HANDLE; }
    }
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_MESH_COMPUTE);
    size_t nb = 0; uint32_t *w = m ? vka_shlib_spirv(s->lib, m, &nb, why, whyn) : NULL;
    if (!w) { if (!m) snprintf(why, whyn, "no compute module"); return VK_NULL_HANDLE; }
    size_t on = 0; vka_mesh_pack_stats st;
    uint32_t *o = vka_mesh_pack(w, nb / 4, DMSH_VK_MESH_OUT + 3, VKA_ENV("DM_VK_MESH_PACK_ADDS", 0), &on, &st, why, whyn);
    free(w);
    if (!o) return VK_NULL_HANDLE;
    if (st.wg_bytes > V.props.limits.maxComputeSharedMemorySize) { free(o); snprintf(why, whyn, "%u bytes of shared memory packed, the device at most %u", st.wg_bytes, V.props.limits.maxComputeSharedMemorySize); return VK_NULL_HANDLE; }
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
    VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod); free(o);
    if (r) { snprintf(why, whyn, "vkCreateShaderModule %d", r); return VK_NULL_HANDLE; }
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rsg = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = 64};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = g_mesh_pk_pin ? &rsg : NULL,
                  .flags = g_mesh_pk_full ? VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT : 0, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    VkPipeline p = VK_NULL_HANDLE;
    r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) { snprintf(why, whyn, "vkCreateComputePipelines %d", r); return VK_NULL_HANDLE; }
    static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 64)
        VLOG("task/mesh fallback: %s %016llx packed two workgroups a subgroup (%u bytes of shared memory, %u chains and %u builtin loads rewritten), made in %.0f ms",
             s->e->stage == DMSH_VK_STAGE_TS ? "task" : "mesh", (unsigned long long)s->key, st.wg_bytes, st.chains, st.loads, (now_ns() - t0) / 1e6);
    return p;
}
static void mesh_pack_one(mesh_pk *k) {
    char why[256] = "";
    VkPipeline p = mesh_pack_make(k->s, k->layout, why, sizeof why);
    if (!p) { static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 32) VLOG("task/mesh fallback: %016llx keeps the library's module (DM_VK_MESH_PACK): %s", (unsigned long long)k->s->key, why); }
    k->p = p; atomic_store_explicit(&k->state, p ? 2 : -1, memory_order_release);
}
static void *mesh_pack_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_mesh_pk_mu);
        while (g_mesh_pkq_h == g_mesh_pkq_t) pthread_cond_wait(&g_mesh_pk_cv, &g_mesh_pk_mu);
        mesh_pk *k = g_mesh_pkq[g_mesh_pkq_h++ % MESH_NPK];
        pthread_mutex_unlock(&g_mesh_pk_mu);
        mesh_pack_one(k);
    }
    return NULL;
}
uint64_t vka_mesh_packed_count(void) { return g_mesh_packed; }   // (the selftest's count; the replay thread's)
// The packed pipeline of s with the layout of its dispatch; VK_NULL_HANDLE: the library's (the switch off, the device, the module, or not made yet)
static VkPipeline mesh_pack_get(vka_shader *s, VkPipelineLayout layout, mesh_pk **ent) {
    *ent = NULL;
    int mode = VKA_ENV("DM_VK_MESH_PACK", 0);
    if (!mode || VKA_ENV("DM_VK_MESH_TRACE_MS", 0) || !mesh_pack_device()) return VK_NULL_HANDLE;
    uint64_t h = ((uint64_t)(uintptr_t)s * 0x9E3779B97F4A7C15ull) ^ (uint64_t)(uintptr_t)layout;
    mesh_pk *k = NULL; int fresh = 0;
    pthread_mutex_lock(&g_mesh_pk_mu);
    for (unsigned i = (unsigned)(h >> 53) & (MESH_NPK - 1), j = 0; j < MESH_NPK; j++, i = (i + 1) & (MESH_NPK - 1)) {
        if (g_mesh_pk[i].s == s && g_mesh_pk[i].layout == layout) { k = &g_mesh_pk[i]; break; }
        if (!g_mesh_pk[i].s) {
            if (2 * (g_mesh_npk + 1) > MESH_NPK) break;   // (full: the library's)
            k = &g_mesh_pk[i]; k->s = s; k->layout = layout; atomic_store(&k->state, 1); g_mesh_npk++; fresh = 1; break;
        }
    }
    int sync = mode == 2 || vka_mesh_pack_sync;
    if (fresh && !sync) {
        if (!g_mesh_pk_thread) { pthread_t t; if (!pthread_create(&t, NULL, mesh_pack_worker, NULL)) { pthread_detach(t); g_mesh_pk_thread = 1; } }
        if (g_mesh_pk_thread) { g_mesh_pkq[g_mesh_pkq_t++ % MESH_NPK] = k; pthread_cond_signal(&g_mesh_pk_cv); }
        else sync = 1;
    }
    pthread_mutex_unlock(&g_mesh_pk_mu);
    if (!k) return VK_NULL_HANDLE;
    if (fresh && sync) mesh_pack_one(k);
    if (atomic_load_explicit(&k->state, memory_order_acquire) != 2) return VK_NULL_HANDLE;
    *ent = k; return k->p;
}

// ---------- The packed modules' check on the device (DM_VK_MESH_PACK_CHECK=<n>, live, default 0; diagnostic, slow) ----------
// Each packed program's first n dispatches (task and mesh) that write no guest memory (draw_writes) also run the library's module on the same inputs: the words the
// dispatch writes (its workgroups' payload or output slots, from the start of the buffer, at most the 64 MiB of the reference buffer) are filled with a sentinel before
// each run, the library's result copied aside, and the packed result compared with it (selftest/mesh_packcheck.comp). Logged per dispatch: "pack check ... differ" in
// red with the first differing word, a count of the dispatches that matched every word. Proof on the device's own subgroups of what the lavapipe test
// (t_android_meshpack_lvp.c) proves only for modules without subgroup operations. A program dispatched twice: GPU time is not representative with it on
#include "vka_mesh_packcheck_spv.h"
enum { MESH_NCHK = 256 };
static vka_layout g_mesh_chk_layout; static VkPipeline g_mesh_chk_pipeline;
static VkBuffer g_mesh_ref; static VkDeviceMemory g_mesh_ref_mem; static VkDeviceSize g_mesh_ref_size;
static vka_span g_mesh_chk_res; static _Atomic uint8_t g_mesh_chk_busy[MESH_NCHK]; static unsigned g_mesh_chk_next;
static _Atomic uint64_t g_mesh_chk_ok, g_mesh_chk_bad, g_mesh_tw_ok[2], g_mesh_tw_bad[2];   // (DM_VK_MESH_TWICE: [0] task, [1] mesh)
static unsigned g_mesh_twice_n;   // DM_VK_MESH_TWICE: the dispatches seen (the replay thread)
static int mesh_check_init(void) {
    static int failed;
    if (g_mesh_chk_pipeline) return 1;
    if (failed) return 0;
    failed = 1;
    g_mesh_ref_size = g_mesh_output_size;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = g_mesh_ref_size, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &g_mesh_ref)) return 0;
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, g_mesh_ref, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    if (mt == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &g_mesh_ref_mem) || vk.vkBindBufferMemory(V.dev, g_mesh_ref, g_mesh_ref_mem, 0)) {
        vk.vkDestroyBuffer(V.dev, g_mesh_ref, NULL); g_mesh_ref = VK_NULL_HANDLE; return 0; }
    if (!vka_static((VkDeviceSize)MESH_NCHK * 16, V.sb_align, &g_mesh_chk_res)) return 0;
    VkDescriptorSetLayoutBinding bindings[4];
    for (unsigned i = 0; i < 4; i++) bindings[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    vka_layout *l = &g_mesh_chk_layout;
    l->push = V.push_desc && V.max_push >= 4; l->ndesc = 4;
    VkDescriptorSetLayoutCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = l->push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = 4, .pBindings = bindings};
    if (vk.vkCreateDescriptorSetLayout(V.dev, &di, NULL, &l->set0)) return 0;
    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &l->set0, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    if (vk.vkCreatePipelineLayout(V.dev, &pi, NULL, &l->layout)) return 0;
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_mesh_packcheck_spv, .pCode = vka_mesh_packcheck_spv};
    if (vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = l->layout,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    VkResult r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_mesh_chk_pipeline);
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) { VRED("task/mesh pack check pipeline: %d", r); return 0; }
    failed = 0;
    VRED_ONCE("task/mesh fallback: dispatches checked by a second run (DM_VK_MESH_PACK_CHECK: against the library's module; DM_VK_MESH_TWICE: against itself): GPU times are not representative");
    return 1;
}
static int mesh_check_take(void) {
    for (unsigned k = 0; k < MESH_NCHK; k++) {
        unsigned i = (g_mesh_chk_next + k) % MESH_NCHK;
        if (!atomic_exchange(&g_mesh_chk_busy[i], 1)) {
            g_mesh_chk_next = i + 1;
            uint32_t *r = (uint32_t *)(g_mesh_chk_res.ptr + (size_t)i * 16); r[0] = 0; r[1] = UINT32_MAX; r[2] = r[3] = 0;   // (host writes, visible at the submission)
            return (int)i;
        }
    }
    return -1;
}
typedef struct { int slot, stage; uint64_t key; int twice; } mesh_chk;
static void mesh_check_report(void *arg) {   // the completion thread
    mesh_chk *c = arg; uint32_t r[4]; memcpy(r, g_mesh_chk_res.ptr + (size_t)c->slot * 16, 16);
    atomic_store_explicit(&g_mesh_chk_busy[c->slot], 0, memory_order_release);
    if (c->twice) {   // DM_VK_MESH_TWICE: the module against its own first run. The words are the dispatch's workgroups' slots (r[1] / stride: the workgroup)
        // A task program's payload may legitimately differ (a workgroup that compacts its visible groups with atomics writes them in another order each run); a mesh
        // program's output reads the same payload both times, so a difference there is the module's own. Counted and logged per stage
        int m = c->stage == 7; const char *sn = m ? "mesh" : "task";
        uint64_t nb = atomic_load(&g_mesh_tw_bad[m]), ok = atomic_load(&g_mesh_tw_ok[m]);
        if (r[0]) {
            nb = atomic_fetch_add(&g_mesh_tw_bad[m], 1) + 1;
            if (nb <= 100) VRED("task/mesh twice: %s %016llx, %u workgroups, %u words: %u differ between two runs on the same inputs, the first at word %u (%llu of %llu checked %s dispatches differed)",
                               sn, (unsigned long long)c->key, r[3], r[2], r[0], r[1], (unsigned long long)nb, (unsigned long long)(nb + ok), sn);
        } else ok = atomic_fetch_add(&g_mesh_tw_ok[m], 1) + 1;
        if (!((nb + ok) & 1023)) VLOG("task/mesh twice: %s dispatches checked %llu, the same words twice %llu, differed %llu", sn, (unsigned long long)(nb + ok), (unsigned long long)ok, (unsigned long long)nb);
        free(c); return;
    }
    if (r[0]) {
        uint64_t nb = atomic_fetch_add(&g_mesh_chk_bad, 1) + 1;
        if (nb <= 64) VRED("task/mesh pack check: %s %016llx, %u workgroups, %u words: %u differ from the library's module, the first at word %u", c->stage == 6 ? "task" : "mesh",
                           (unsigned long long)c->key, r[3], r[2], r[0], r[1]);
    } else {
        uint64_t ok = atomic_fetch_add(&g_mesh_chk_ok, 1) + 1;
        if (!(ok & (ok - 1))) VLOG("task/mesh pack check: %llu dispatches matched the library's module word for word (%s %016llx: %u workgroups, %u words), %llu differed",
                                   (unsigned long long)ok, c->stage == 6 ? "task" : "mesh", (unsigned long long)c->key, r[3], r[2], (unsigned long long)atomic_load(&g_mesh_chk_bad));
    }
    free(c);
}
static void mesh_check_pass(uint32_t mode, const vka_span *target, VkDeviceSize size, uint32_t words, int slot) {
    VkDescriptorBufferInfo bi[4] = {{target->buf, target->off, size}, {g_mesh_ref, 0, g_mesh_ref_size}, {g_mesh_info.buf, g_mesh_info.off, MESH_INFO}, {g_mesh_chk_res.buf, g_mesh_chk_res.off, (VkDeviceSize)MESH_NCHK * 16}};
    VkWriteDescriptorSet wr[4];
    for (unsigned i = 0; i < 4; i++) wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[i]};
    const vka_layout *l = &g_mesh_chk_layout;
    if (l->push) vk.vkCmdPushDescriptorSetKHR(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->layout, 0, 4, wr);
    else {
        VkDescriptorSet set = set_alloc(l->set0); if (!set) return;
        for (unsigned i = 0; i < 4; i++) wr[i].dstSet = set;
        vk.vkUpdateDescriptorSets(V.dev, 4, wr, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, l->layout, 0, 1, &set, 0, NULL);
    }
    g_pd[1].n = 0;   // (set 0 replaced: the draws' last compute push is gone, as after mesh_control)
    uint64_t lim = (size < g_mesh_ref_size ? size : g_mesh_ref_size) / 4;
    uint32_t pc[4] = {mode, words, (uint32_t)slot, lim > UINT32_MAX ? UINT32_MAX : (uint32_t)lim};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_mesh_chk_pipeline);
    vk.vkCmdPushConstants(g_cb, l->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(g_cb, 256, 1, 1);
    vka_barrier(g_cb);
}

static void mesh_report(void *arg) {
    const uint32_t *p = arg;
    // (flags bit 4, a task count clamped to its payload, is not a refusal: mesh_report_rec reports it)
    if (p[17] & (VKA_MESHPAY_REFUSED | VKA_MESHPAY_GROUPS)) VRED("task/mesh fallback refused unsupported count (flags %#x, %u tasks, %u requested mesh workgroups)", p[17], p[10], p[18]);
    if (VKA_ENV("DM_VK_MESH_LOG", 0)) VLOG("task/mesh completed: %u tasks (%u asked), %u generated mesh groups, flags %#x, diagnostic loop counter %u", p[10], p[23], p[18], p[17], p[3]);
    if (VKA_ENV("DM_VK_MESH_TRACE_GLOBAL", 0) && p[8]) VLOG("task/mesh diagnostic raw misses %u, first guest address %#llx", p[8], (unsigned long long)p[6] | (unsigned long long)p[7]<<32);

}
static void mesh_probe_print(const uint32_t *i, uint64_t key) {
    if (i[12]) VLOG("mesh raw diagnostic %016llx: %u unresolved reads, first guest address %#llx", (unsigned long long)key, i[12], (unsigned long long)i[10] | (unsigned long long)i[18]<<32);
}
typedef struct { const uint32_t *info; uint64_t key; } mesh_probe;
static void mesh_probe_report(void *arg) { mesh_probe *p = arg; mesh_probe_print(p->info, p->key); free(p); }

// ---------- The draw's own record for its report ----------
// g_mesh_info is scratch of the submission being recorded, and vka_fence_last() + 1 can name a later submission than this one (the worker reserves fences before replay):
// a report read there could see the span already reused, a spurious or a missed "refused" line. DM_VK_MESH_REPORT_COPY (live, default 1): the GPU copies the info block
// (MESH_INFO bytes: the report and word 23, the task count asked for) into a ring slot of the fallback's own, which stays the draw's until its report has read it (a late
// report reads the right bytes). 0 = the old read of the scratch span
enum { MESH_NREP = 1024 };
static vka_span g_mesh_rep;
static _Atomic uint8_t g_mesh_rep_busy[MESH_NREP];
static unsigned g_mesh_rep_next;
static int mesh_rep_take(void) {
    if (!g_mesh_rep.buf && !vka_static((VkDeviceSize)MESH_NREP * MESH_INFO, V.sb_align, &g_mesh_rep)) { VRED_ONCE("task/mesh fallback: no report ring; the draws are not reported (and keep the full batch range)"); return -1; }
    for (unsigned k = 0; k < MESH_NREP; k++) {
        unsigned i = (g_mesh_rep_next + k) % MESH_NREP;
        if (!atomic_exchange(&g_mesh_rep_busy[i], 1)) { g_mesh_rep_next = i + 1; return (int)i; }
    }
    VRED_ONCE("task/mesh fallback: more than %u reports in flight; the next ones are not read (and their draws keep the full batch range)", MESH_NREP);
    return -1;
}
static void mesh_rep_give(int slot) { if (slot >= 0) atomic_store_explicit(&g_mesh_rep_busy[slot], 0, memory_order_release); }
static void mesh_rep_copy(int slot) {   // outside a pass, after the controller's barrier
    VkBufferCopy cp = {g_mesh_info.off, g_mesh_rep.off + (VkDeviceSize)slot * MESH_INFO, MESH_INFO};
    vk.vkCmdCopyBuffer(g_cb, g_mesh_info.buf, g_mesh_rep.buf, 1, &cp);
    VkBufferMemoryBarrier hb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = g_mesh_rep.buf, .offset = cp.dstOffset, .size = MESH_INFO};
    vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
}

// ---------- How many output batches a draw records ----------
// A draw whose mesh-group total only the GPU knows (a task shader's, or an indirect count) recorded batches over all 65535 groups: with Ocarina of Time's capacities (5,475 to
// 22,075 groups) 3 to 12 pass breaks a draw, where its logged totals are at most 1,124 groups. DM_VK_MESH_LEARN (live, default 1; needs the report copy): a task/mesh shader
// pair first drawn over the full range then records batches for 4 times the largest total its reports showed (at least one batch). A total over that is still drawn up to
// the batches recorded, logged in red once, and the pair goes back to the full range for good. 0 = the full range always
typedef struct { uint64_t key; uint32_t max; uint8_t set, full, capped; } mesh_seen;
enum { MESH_NSEEN = 4096 };
static mesh_seen g_mesh_seen[MESH_NSEEN];
static unsigned g_mesh_nseen;
static pthread_mutex_t g_mesh_seen_mu = PTHREAD_MUTEX_INITIALIZER;
static mesh_seen *mesh_seen_at(uint64_t key, int add) {   // under g_mesh_seen_mu; NULL: not there (or the table is full)
    if (!key) key = 1;
    for (unsigned i = (unsigned)((key * 0x9E3779B97F4A7C15ull) >> 52) & (MESH_NSEEN - 1), k = 0; k < MESH_NSEEN; k++, i = (i + 1) & (MESH_NSEEN - 1)) {
        if (g_mesh_seen[i].key == key) return &g_mesh_seen[i];
        if (!g_mesh_seen[i].key) {
            if (!add || 2 * (g_mesh_nseen + 1) > MESH_NSEEN) return NULL;
            g_mesh_nseen++; g_mesh_seen[i] = (mesh_seen){key}; return &g_mesh_seen[i];
        }
    }
    return NULL;
}
static uint32_t mesh_plan(uint64_t key) {   // the groups a GPU-counted draw is recorded for (vka_meshpay.h vka_meshgrp_plan: a total over 65535 is followed too)
    uint32_t cover = VKA_MESHPAY_ALL;
    pthread_mutex_lock(&g_mesh_seen_mu);
    mesh_seen *e = mesh_seen_at(key, 1);
    if (e) cover = vka_meshgrp_plan(e->set, e->full, e->max);
    pthread_mutex_unlock(&g_mesh_seen_mu);
    return cover;
}
// A draw whose planned groups need more than VKA_MESHGRP_BATCHES_MAX batches (vka_meshgrp_batches cut them: a 3D draw of up to VKA_MESHGRP_MAX groups at a small
// capacity, 4,194,304 at 1,552 a batch would be 2,703 pass breaks): drawn up to the cap, counted (the replay statistics), and logged in red once a pair (the first 16
// pairs when the table is full), as a draw drawn short of its GPU's total is
static void mesh_batches_capped(uint64_t pair, uint64_t tkey, uint64_t mkey, uint32_t want, uint32_t capacity, uint32_t cover) {
    g_mesh_capped++;
    pthread_mutex_lock(&g_mesh_seen_mu);
    mesh_seen *e = mesh_seen_at(pair, 1); int first = e ? !e->capped : -1;
    if (e) e->capped = 1;
    pthread_mutex_unlock(&g_mesh_seen_mu);
    static _Atomic int nl;
    if (first > 0 || (first < 0 && atomic_fetch_add(&nl, 1) < 16))
        VRED("task/mesh fallback: %u mesh groups at %u a batch (task %016llx mesh %016llx) are over %d batches: drawn up to %u groups, the rest not drawn (VKA_MESHGRP_BATCHES_MAX)",
             want, capacity, (unsigned long long)tkey, (unsigned long long)mkey, (int)VKA_MESHGRP_BATCHES_MAX, cover);
}
// ---------- The task payload of an indirect task draw (DM_VK_MESH_PAYLOAD_LEARN, live, default 1) ----------
// A task draw whose count the GPU reads was sized for 65535 tasks (mesh_buffers): with Ocarina of Time's 1,024-word task payloads that is 256 MiB of host-visible memory
// while its indirect task draws are drawn (draw 17, task 99280b7b8aae78df), whatever the count. Found while comparing with Asterwake 1.0.13's shared mesh arena. Now the
// largest count each task shader's indirect draws asked for (the controller's info[23], read from the report) is learned as mesh_plan learns group totals, and its later
// indirect draws are sized for 4 times that (vka_meshpay.h; at least the 1 MiB block). The first draw of a shader, every draw without a report slot, and every draw of a
// shader once one of its draws asked for more than its block held stay at 65535. The payload is one GPU buffer the task compute writes at workgroup x words, so a count
// over the block would write past the binding: the controller clamps every task draw's dispatch to the tasks the bound block holds (tasks_max, a push constant; a no-op
// at 65535 or for a direct count, whose block fits it) and sets flags bit 4; the tasks past it are not drawn, logged in red once per shader, and that shader is sized for
// 65535 for good. The block given back: mesh_buffers' DM_VK_MESH_PAYLOAD_IDLE frames after the last draw that needed over a quarter of it. 0 = 65535 for every indirect
// task draw, as before
static uint64_t mesh_pay_key(uint64_t task) { return task * 0xC2B2AE3D27D4EB4Full ^ 0x7061796c6f6164ull; }   // (its own entries in g_mesh_seen, apart from the pairs')
static uint32_t mesh_pay_plan(uint64_t key) {   // the tasks an indirect draw of the task shader is sized for
    pthread_mutex_lock(&g_mesh_seen_mu);
    mesh_seen *e = mesh_seen_at(key, 1);
    uint32_t n = e ? vka_meshpay_plan(e->set, e->full, e->max) : VKA_MESHPAY_ALL;
    pthread_mutex_unlock(&g_mesh_seen_mu);
    return n;
}
typedef struct { int slot, trace, learn, pay, three; uint32_t cover, tasks_max; uint64_t key, tkey, mkey, pkey, ind; } mesh_rec;
static void mesh_report_rec(void *arg) {   // the completion thread, once the draw's submission is done
    mesh_rec *r = arg; uint32_t p[MESH_INFO / 4];
    memcpy(p, g_mesh_rep.ptr + (size_t)r->slot * MESH_INFO, MESH_INFO); mesh_rep_give(r->slot);
    mesh_report(p);
    // A refused count of a 3D indirect record: what the GPU held where the controller read it (words 24-26) and what the CPU sees there now, with the program
    // (x * y * z over VKA_MESHGRP_MAX, the most the controller draws without a task shader; over 65535 tasks with one)
    if ((p[17] & VKA_MESHPAY_REFUSED) && r->three) {
        static _Atomic int nl; uint32_t now[3] = {0, 0, 0}; int seen = !plat_mem_read(r->ind, now, sizeof now);   // (plat_mem_read, not cpu_read: this is the completion thread, and cpu_read's overlay is the replay thread's)
        if (atomic_fetch_add(&nl, 1) < 16) VLOG("task/mesh fallback: refused 3D record at %#llx (mesh %016llx): the GPU held %u x %u x %u; the CPU sees %s%u x %u x %u after the submission",
            (unsigned long long)r->ind, (unsigned long long)r->mkey, p[MESH_RAW_W], p[MESH_RAW_W + 1], p[MESH_RAW_W + 2], seen ? "" : "(unreadable) ", now[0], now[1], now[2]);
    }
    // A 3D record with more than one workgroup in its third dimension: drawn as x * y * z workgroups in one dimension with x at c0 + 0x8e0 (mesh_sets), which gives a
    // program that derives its ID from the linear index and x its x and the rest; a word for the second dimension's count is not known (open)
    if (r->three && !(p[17] & VKA_MESHPAY_REFUSED) && p[MESH_RAW_W + 2] > 1) {
        static _Atomic int nz; if (atomic_fetch_add(&nz, 1) < 4)
            VRED("task/mesh fallback: 3D record at %#llx (mesh %016llx) of %u x %u x %u workgroups: drawn as %u in one dimension with %u at c0 + 0x8e0; no word gives a program the second dimension's count (open)",
                 (unsigned long long)r->ind, (unsigned long long)r->mkey, p[MESH_RAW_W], p[MESH_RAW_W + 1], p[MESH_RAW_W + 2], p[18], p[MESH_RAW_W]);
    }
    // The first draws over 65535 mesh groups (a draw without a task shader: up to VKA_MESHGRP_MAX, in batches of the output block's capacity)
    if (!(p[17] & VKA_MESHPAY_REFUSED) && p[18] > VKA_MESHPAY_ALL) {
        static _Atomic int nb; if (atomic_fetch_add(&nb, 1) < 4)
            VLOG("task/mesh fallback: %u mesh groups in one draw (mesh %016llx%s, %u x %u x %u), over 65535: drawn in the batches recorded for %u groups",
                 p[18], (unsigned long long)r->mkey, r->three ? ", a 3D record" : "", p[MESH_RAW_W], p[MESH_RAW_W + 1], p[MESH_RAW_W + 2], r->cover);
    }
    if (r->trace) mesh_probe_print(p, r->mkey);
    if (r->pay) {
        int v = 0; uint32_t max = 0;
        pthread_mutex_lock(&g_mesh_seen_mu);
        mesh_seen *e = mesh_seen_at(r->pkey, 0);
        if (e) { v = vka_meshpay_learn(&e->max, &e->set, &e->full, p[17], p[23]); max = e->max; }
        pthread_mutex_unlock(&g_mesh_seen_mu);
        if (v == VKA_MESHPAY_OVER)
            VRED("task/mesh fallback: %u tasks over the %u its payload was sized for (task %016llx): the rest were not drawn; sized for 65535 from now on", p[23], r->tasks_max, (unsigned long long)r->tkey);
        else if (v == VKA_MESHPAY_FIRST) {
            static _Atomic int nl;
            if (atomic_fetch_add(&nl, 1) < 64) VLOG("task/mesh payload: task %016llx asked for %u tasks in an indirect draw; its indirect draws sized for %u from now on, not 65535 (DM_VK_MESH_PAYLOAD_LEARN)",
                                                     (unsigned long long)r->tkey, max, vka_meshpay_plan(1, 0, max));
        }
    }
    // (a clamped task count leaves the mesh-group total short: not learned from)
    // (vka_meshpay.h vka_meshgrp_learn; r->cover: the groups the recorded batches held)
    if (r->learn && !(p[17] & VKA_MESHPAY_CLAMPED)) {
        int v = 0; uint32_t total = p[18], next = 0;
        pthread_mutex_lock(&g_mesh_seen_mu);
        mesh_seen *e = mesh_seen_at(r->key, 0);
        if (e) { v = vka_meshgrp_learn(&e->max, &e->set, &e->full, r->cover, total, (p[17] & VKA_MESHPAY_GROUPS) != 0); next = vka_meshgrp_plan(e->set, e->full, e->max); }
        pthread_mutex_unlock(&g_mesh_seen_mu);
        if (v & VKA_MESHGRP_LOST) g_mesh_lost++;
        static _Atomic int nl;
        if (v && (v & VKA_MESHGRP_FULL ? 1 : atomic_fetch_add(&nl, 1) < 16))
            VRED("task/mesh fallback: %u mesh groups, over the %u its batches were recorded for (task %016llx mesh %016llx): that draw lost the rest; the pair's batches are recorded for %u groups from now on",
                 total, r->cover, (unsigned long long)r->tkey, (unsigned long long)r->mkey, next);
    }
    free(r);
}

// The mesh compute's sets. A 3D indirect record's draw without a task shader (g_mesh_x3): its c0 is a span of its own (vka_draw.c drv_seg leaves the memo for a c0
// asked for), whose VKA_C0_MESH_GROUPS_X word, 0xffffffff from the CPU (vka_draw.c: the count is the GPU's), gets the record's x by a GPU copy before the dispatch reads
// it, as an indirect dispatch's counts are copied into its c0 (vka_dispatch). The copy's source is the controller's own copy of the record (info word MESH_RAW_W, which
// begin() writes once, from the words it read), not the guest's record, which may have been rewritten since. The controller's dispatch ended with mesh_barrier (compute
// to transfer on the info block), and the copy is followed by a transfer-to-compute barrier. The program takes its linear workgroup index modulo that word, so a record
// of x by y by 1 gives it x and y (0xffffffff left the index as it is: right only while y and z are 1). A program that reads no c0 gets no copy. A task draw's mesh
// compute gets none (its workgroups are the task shader's groups, not the record's; unverified, open)
static int mesh_sets(vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, int stage) {
    c0_at c0 = {0};
    int x3 = stage == 7 && g_mesh_x3;
    if (!bind_sets(d, sh, lay, VK_PIPELINE_BIND_POINT_COMPUTE, x3 ? &c0 : NULL)) return 0;
    if (x3 && c0.buf) {
        VkBufferCopy cp = {g_mesh_info.off + MESH_RAW_W * 4, c0.off + VKA_C0_MESH_GROUPS_X, 4};
        vk.vkCmdCopyBuffer(g_cb, g_mesh_info.buf, c0.buf, 1, &cp);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT};
        vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        g_mesh_x3_copies++;
    }
    return 1;
}

static int mesh_compute(vka_dstate *d, vka_shader *s, int stage) {
    vka_shader *sh[VKA_NSTAGE] = {0}; sh[stage] = s;
    vka_layout lay;
    // Keep stage 6/7 for c0/c2 and uniform/storage tables; the layout exposes them to compute.
    if (!vka_layout_of(sh, 0, &lay)) return 0;
    walk_all(d, sh);
    if (make_images(d, sh, 1)) { vka_rp_end(); make_images(d, sh, 0); }
    VkPipeline p = vka_cs_pipeline(s, &lay, NULL, NULL); if (!p) return 0;
    if (!mesh_sets(d, sh, &lay, stage)) return 0;
    // DM_VK_MESH_PACK: two of the program's workgroups a 64-lane subgroup, from the controller's packed record (mesh_pack_get)
    mesh_pk *pke; VkPipeline pk = mesh_pack_get(s, lay.layout, &pke);
    // DM_VK_MESH_PACK_CHECK: the library's module first, on the same inputs, its result kept aside (mesh_check_pass)
    int chk = -1; const vka_span *target = stage == 7 ? &g_mesh_output : &g_mesh_payload;
    VkDeviceSize tsize = stage == 7 ? g_mesh_output_size : g_mesh_payload_size;
    uint32_t twords = ((const uint32_t *)g_mesh_info.ptr)[stage == 7 ? 12 : 11];   // (the host's parameters: the output stride, the payload words; the controller leaves them)
    int nchk = pk ? VKA_ENV("DM_VK_MESH_PACK_CHECK", 0) : 0;
    // DM_VK_MESH_TWICE=<k>: every k-th dispatch of a module that is not packed runs twice on the same inputs, the first result kept aside and compared with the second
    // (mesh_check_pass, as the pack check). A difference means the module's result is not a function of its inputs on this device: a race between its invocations
    // (shared memory or a subgroup assumption the device's scheduling breaks) or a read of memory a dispatch of its own changes. The first run starts from one sentinel
    // in the words it writes, the second from another, so a module that reads an output word before writing it (what the buffer held: in normal running the previous
    // draws' outputs) differs too; a word left unwritten by both runs is not counted
    int ntw = pk ? 0 : VKA_ENV("DM_VK_MESH_TWICE", 0), twice = 0;
    if (ntw > 0 && !(g_mesh_twice_n++ % (unsigned)ntw) && twords && !draw_writes(sh, d) && mesh_check_init() && (chk = mesh_check_take()) >= 0) twice = 1;
    if (twice || (nchk > 0 && pke->checks < nchk && twords && !draw_writes(sh, d) && mesh_check_init() && (chk = mesh_check_take()) >= 0)) {
        if (!twice) pke->checks++;
        vka_barrier(g_cb);
        mesh_check_pass(2, target, tsize, twords, chk);
        g_pd[1].n = 0; if (!mesh_sets(d, sh, &lay, stage)) return 0;
        vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
        vk.vkCmdDispatchIndirect(g_cb, g_mesh_info.buf, g_mesh_info.off);
        vka_barrier(g_cb);
        mesh_check_pass(0, target, tsize, twords, chk);
        mesh_check_pass(twice ? 3 : 2, target, tsize, twords, chk);   // (the twice check starts its second run from another sentinel: what a module reads before it writes shows)
        g_pd[1].n = 0; if (!mesh_sets(d, sh, &lay, stage)) return 0;
    }
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, pk ? pk : p);
    ind_note_host(2, (const uint8_t *)g_mesh_info.ptr + (pk ? 4u * VKA_MESH_PACK_INFO_DISPATCH : 0), s->key);
    vk.vkCmdDispatchIndirect(g_cb, g_mesh_info.buf, g_mesh_info.off + (pk ? 4u * VKA_MESH_PACK_INFO_DISPATCH : 0)); g_mesh_cs++; if (pk) g_mesh_packed++;
    if (chk >= 0) {
        vka_barrier(g_cb);
        mesh_check_pass(1, target, tsize, twords, chk);
        VkBufferMemoryBarrier hb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = g_mesh_chk_res.buf, .offset = g_mesh_chk_res.off + (VkDeviceSize)chk * 16, .size = 16};
        vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
        mesh_chk *c = malloc(sizeof *c);
        if (c) { *c = (mesh_chk){chk, stage, s->key, twice}; vka_after(vka_fence_last() + 1, mesh_check_report, c); }
        else atomic_store(&g_mesh_chk_busy[chk], 0);
    }
    if (vka_gp_active) vka_gp_compute(s->key, 0, 0, 0, 1);   // DM_VK_GPUPROF: the step the barrier below ends names the task or mesh program it ran
    // The task and mesh shaders run here as compute with the game's own bindings, so they may store to its storage buffers and images and to raw global memory. mesh_barrier
    // covers only the fallback's four buffers: those guest writes were made visible only by the full barrier a later pass ended with, and not at all to the pulling
    // fragment stage of the same draw. A batch that may write guest memory (draw_writes, over the walk above: any storage image counts, the translator's write flag on
    // images is not followed through arrays) gets a full barrier in place of mesh_barrier, which it covers (every buffer, every stage): the batch's barrier is widened,
    // not doubled. It makes those writes visible to everything after, and keeps the invariant the attachment-scoped pass end relies on ("Pass-end barriers").
    // DM_VK_MESH_GUEST_BAR=0 (live, default 1; bisection only: with DM_VK_RP_SCOPE on it leaves those writes unpublished) records mesh_barrier alone, as before
    if (draw_writes(sh, d) && VKA_ENV("DM_VK_MESH_GUEST_BAR", 1)) { g_mesh_guest_bar++; vka_barrier(g_cb); }
    else mesh_barrier();
    return 1;
}

// ---------- A direct draw without a task shader, without the controller (DM_VK_MESH_CPU, live, default 0) ----------
// Such a draw has exactly count mesh groups, which the CPU knows when it records: what the controller's phase 3 computes on one GPU thread (the count's check, the
// groups, each batch's dispatch and draw records) is written here into the batch's info block (host-visible scratch, made visible by the submission), one block a
// batch. Per draw that is one dispatch and one barrier fewer (the controller's, and its wait); a batch still ends the pass (the compute) and has the fallback's barrier
// before its compute (the last batch's pulling draw read the output buffer) and after it. No report is read back (the counts are the CPU's: a count over
// VKA_MESHGRP_MAX or a first past 32 bits is refused here, in red, as the controller refuses it). Indirect draws and task draws keep the controller (their counts are the GPU's).
// After erickmendes22's fork (its taskless direct dispatch, the idea only). 0 = the controller always
static int mesh_cpu(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, vka_shader *ms, vka_shader *fs,
                    uint32_t capacity, uint32_t prims, uint32_t topology, uint32_t pw, uint32_t stride) {
    if (dw->count < 0 || dw->first < 0) return 0;
    uint32_t count = (uint32_t)dw->count, first = (uint32_t)dw->first;
    g_mesh_n[0]++; g_mesh_cpu++;
    if (count > vka_meshpay_limit(0, dw->pad != 0) || (count && first > 0xffffffffu - (count - 1))) {
        static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 16) VRED("task/mesh fallback refused unsupported count (%u mesh groups%s, first %u; DM_VK_MESH_CPU)", count, dw->pad ? " of a 3D draw" : "", first);
        return 1;
    }
    uint32_t cover; vka_meshgrp_batches(count, capacity, &cover);
    if (cover < count) mesh_batches_capped(ms->key, 0, ms->key, count, capacity, cover);
    int ok = 0; g_mesh_aux = 1;
    for (uint32_t base = 0; base < count && base < cover; base += capacity) {
        uint32_t n = count - base < capacity ? count - base : capacity;
        if (!vka_scratch(MESH_INFO, V.sb_align, &g_mesh_info)) goto out;
        uint32_t *ip = (uint32_t *)g_mesh_info.ptr; memset(ip, 0, MESH_INFO);
        ip[0] = n; ip[1] = ip[2] = 1; ip[4] = count; ip[5] = base; ip[6] = n * prims * topology; ip[7] = 1;   // (the controller's begin, groups and batch)
        ip[10] = count; ip[11] = pw; ip[12] = stride / 4; ip[13] = prims; ip[14] = topology; ip[15] = capacity; ip[16] = 0; ip[18] = count; ip[19] = first;
        ip[VKA_MESH_PACK_INFO_DISPATCH] = (n + 1) / 2; ip[VKA_MESH_PACK_INFO_DISPATCH + 1] = ip[VKA_MESH_PACK_INFO_DISPATCH + 2] = 1;
        int was_on = R.on; vka_rp_end();
        if (!VKA_ENV("DM_VK_MESH_BARRIERS", 1) || !(was_on && rp_end_was_full())) mesh_barrier();   // (as mesh_control's lead barrier)
        g_mesh_batches++;
        if (!mesh_compute(d, ms, 7)) goto out;
        g_mesh_compact_on = mesh_compact(ms, capacity, prims, topology);
        g_mesh_pull = ms->mesh_vertex; g_mesh_fragment = fs;
        p_draw draw = {topology == 1 ? NVN_DRAW_PRIMITIVE_POINTS : NVN_DRAW_PRIMITIVE_TRIANGLES, 0, (int)(capacity * prims * topology), 1, 0, 0};
        vka_draw(d, rt, has_rt, sc, has_sc, &draw, NULL);
        g_mesh_pull = g_mesh_fragment = NULL; g_mesh_compact_on = 0;
    }
    ok = 1;
out:
    g_mesh_aux = 0; g_mesh_pull = g_mesh_fragment = NULL; g_mesh_compact_on = 0; return ok;
}

// ---------- One draw's fallback buffers for a comparison between drivers (DM_VK_MESH_DUMP, live, diagnostic) ----------
// DM_VK_MESH_DUMP=<n>[,<n>...]: the frame's n-th emulated draws (counted as DM_VK_MESH_DIAG_LIMIT counts them, from 1) copy what the fallback computed into files of
// DM_VK_MESH_DUMP_DIR (default DM_TEMP/meshdump): the task payload after the task compute (its first 4 MiB), and for each batch the controller's info block and the
// mesh compute's output (capacity x stride bytes; info word 0 is the batch's workgroups, word 12 the stride in words). Each is a GPU copy right after the compute that
// wrote it, into a host-visible block of its own, written to <dir>/f<frame>_d<n>_<what>.bin when the submission is done; <dir>/index.txt gets a line per file with the
// draw's shaders. Two drivers replaying one capture (nxreplay) then compare word by word what each computed. Slow, files of up to 64 MiB a batch: a few draws only
typedef struct { void *h; vka_span s; VkDeviceSize n; char path[600], line[300]; } mesh_dump;
static void mesh_dump_write(void *arg) {   // the completion thread
    mesh_dump *m = arg; FILE *f = fopen(m->path, "wb");
    if (f) { fwrite(m->s.ptr, 1, (size_t)m->n, f); fclose(f); }
    else VRED("task/mesh dump: %s not written (%s)", m->path, strerror(errno));
    char ix[620]; snprintf(ix, sizeof ix, "%.*s/index.txt", (int)(strrchr(m->path, '/') - m->path), m->path);
    FILE *g = fopen(ix, "a"); if (g) { fprintf(g, "%s %s %llu bytes\n", strrchr(m->path, '/') + 1, m->line, (unsigned long long)m->n); fclose(g); }
    vka_static_block_free(m->h); free(m);
}
static int mesh_dump_want(unsigned ordinal) {
    char v[256]; if (!vka_env_str("DM_VK_MESH_DUMP", v, sizeof v) || !*v) return 0;
    for (char *p = v; *p; ) { char *e; unsigned long n = strtoul(p, &e, 10); if (e == p) break; if (n == ordinal) return 1; p = *e ? e + 1 : e; }
    return 0;
}
static void mesh_dump_take(const vka_span *src, VkDeviceSize n, const char *what, unsigned ordinal, const char *line) {
    if (!src->buf || !n) return;
    char dir[512];
    if (!vka_env_str("DM_VK_MESH_DUMP_DIR", dir, sizeof dir) || !*dir) {
        char t[400]; if (!vka_env_str("DM_TEMP", t, sizeof t) || !*t) { VRED_ONCE("task/mesh dump: no DM_VK_MESH_DUMP_DIR and no DM_TEMP: nothing dumped"); return; }
        snprintf(dir, sizeof dir, "%s/meshdump", t);
    }
    mkdir(dir, 0777);
    mesh_dump *m = calloc(1, sizeof *m); if (!m) return;
    m->h = vka_static_block(n, &m->s); if (!m->h) { free(m); return; }
    m->n = n;
    snprintf(m->path, sizeof m->path, "%s/f%llu_d%u_%s.bin", dir, (unsigned long long)vka_frame(), ordinal, what);
    snprintf(m->line, sizeof m->line, "%s", line);
    vka_rp_end(); vka_barrier(g_cb);   // (the compute that wrote it is done and its writes visible to the copy)
    VkBufferCopy cp = {src->off, m->s.off, n}; vk.vkCmdCopyBuffer(g_cb, src->buf, m->s.buf, 1, &cp);
    VkBufferMemoryBarrier hb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = m->s.buf, .offset = m->s.off, .size = n};
    vk.vkCmdPipelineBarrier(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
    vka_barrier(g_cb);   // (the fallback's next writes to the buffer come after the copy read it)
    vka_after(vka_fence_last() + 1, mesh_dump_write, m);
}
// The guest buffers a stage of the fallback read (its uniform and storage buffers as bound, g_wk's table of that stage's last walk: at most 4 MiB each, 64 KiB when the
// size is not known), <prefix>in_<binding>.bin, the index line naming each one's guest address and size, and the stage's c0 as the host fills it, <prefix>c0.bin
// (task stage: prefix "t"): inputs that differ between drivers were written differently earlier
static void mesh_dump_inputs(vka_dstate *d, int stage, unsigned ordinal, const char *dline) {
    const char *pre = stage == 6 ? "t" : ""; char what[32];
    size_t c0n = vka_drv_size(0); void *c0h; vka_span c0s;
    if (c0n && (c0h = vka_static_block(c0n, &c0s))) {
        vka_drv_fill(&d->b, stage, 0, g_wk.pool[stage], c0s.ptr);
        char dir[512], p[640];
        if (vka_env_str("DM_VK_MESH_DUMP_DIR", dir, sizeof dir) && *dir) {
            snprintf(p, sizeof p, "%s/f%llu_d%u_%sc0.bin", dir, (unsigned long long)vka_frame(), ordinal, pre);
            FILE *f = fopen(p, "wb"); if (f) { fwrite(c0s.ptr, 1, c0n, f); fclose(f); }
        }
        vka_static_block_free(c0h);
    }
    for (int i = 0; i < g_wk.n[stage]; i++) {
        const vka_res *r = &g_wk.r[stage][i]; if (r->what != VKA_R_BUF || !r->addr) continue;
        uint64_t want = r->size ? r->size : 65536; if (want > (4u << 20)) want = 4u << 20;
        VkBuffer b; VkDeviceSize o; uint64_t n = vka_addr_run(r->addr, want, &b, &o); if (!n) continue;
        vka_span sp = {b, NULL, o}; char il[360];
        snprintf(what, sizeof what, "%sin_%u", pre, r->binding);
        snprintf(il, sizeof il, "%s; binding %u %s at %#llx size %#llx", dline, r->binding, r->desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ? "storage" : "uniform",
                 (unsigned long long)r->addr, (unsigned long long)r->size);
        mesh_dump_take(&sp, n, what, ordinal, il);
    }
}

static int mesh_emulate(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw) {
    vka_shader *ts = NULL, *ms = NULL, *fs = NULL; unsigned bad = 0;
    const prog_t *mp = d->bst[7];
    vka_shader *m2 = NULL; unsigned b2 = 0;
    if (d->bst[1] && d->bst[1] != mp && resolve(d->bst[1], 7, &m2, &b2) && (m2 || (b2 & (1u << 7)))) mp = d->bst[1];
    if (!resolve(mp, 6, &ts, &bad) || !resolve(mp, 7, &ms, &bad) || !resolve(d->bst[1], 1, &fs, &bad) || bad || !ms || !ms->mesh_vertex) return mesh_drop(MESH_DROP_SHADER, ms ? ms->key : 0, dw->ind);
    { vka_shader *const tmf[3] = {ts, ms, fs}; if (draw_off(tmf, 3)) return 1; }   // DM_VK_DRAW_OFF (vka_draw.c): left out before its controller, compute and pass break
    int grass = foliage_action(ms->key);   // (DM_VK_FOLIAGE: 0 this draw is left out, 1 the controller keeps half its groups, 2 all)
    if (!grass) { g_mesh_foliage_cut[0]++; return 1; }
    // The draw's place among the frame's emulated draws, from 1 (DM_VK_MESH_DIAG_LIMIT, DM_VK_MESH_DUMP)
    static uint64_t ord_frame = UINT64_MAX; static unsigned ord_n;
    if (ord_frame != vka_frame()) { ord_frame = vka_frame(); ord_n = 0; }
    unsigned ordinal = ++ord_n;
    // Replay bisection only: omitted geometry is explicitly not a visual fix.
    int diag_limit = VKA_ENV("DM_VK_MESH_DIAG_LIMIT", 0);
    if (diag_limit > 0) {
        if (ordinal > (unsigned)diag_limit) return 1;
        VLOG("task/mesh diagnostic ordinal %u of limit %d", ordinal, diag_limit);
    }
    int dump = mesh_dump_want(ordinal); char dline[300] = "";
    // DM_VK_MESH_BATCH_FIT (live, default 1): a direct draw without a task shader has exactly count mesh groups, so its batches end there, and a direct count of 0 draws
    // nothing at all (no controller, no pass break). 0 = batches over all 65535 groups, as before
    int fit = VKA_ENV("DM_VK_MESH_BATCH_FIT", 1);
    if (fit && !dw->ind && dw->count == 0) return 1;
    // DM_VK_MESH_DIAG_STAGE=3 (diagnostic, incomplete picture): the emulated draw is dropped before it ends the pass, so against =1 (the controller only, the pass
    // still broken) it measures what the fallback's pass breaks cost on their own
    if (VKA_ENV("DM_VK_MESH_DIAG_STAGE", 0) == 3) { VRED_ONCE("task/mesh diagnostic stage 3: emulated draws dropped, not a visual acceptance test"); return 1; }
    uint32_t stride = ms->e->vin_mask, prims = ms->e->reserved >> 16 & 511;
    uint32_t topology = ms->e->reserved >> 25 & 1 ? 1 : 3;
    uint32_t pw = ms->e->reserved & 65535, tpw = ts ? ts->e->reserved & 65535 : 0;
    if (tpw > pw) pw = tpw;
    uint32_t tasks = dw->ind || dw->count < 0 ? 65535 : (uint32_t)dw->count;
    // DM_VK_MESH_PAYLOAD_LEARN: an indirect task draw sized for its task shader's learned count (mesh_pay_plan; it needs the report's copy to learn and to see a clamp)
    int pay = ts && dw->ind && VKA_ENV("DM_VK_MESH_PAYLOAD_LEARN", 1) && VKA_ENV("DM_VK_MESH_REPORT_COPY", 1);
    uint64_t pkey = ts ? mesh_pay_key(ts->key) : 0;
    if (pay) tasks = mesh_pay_plan(pkey);
    if (!stride || !prims || !mesh_buffers(pw, tasks) || !mesh_control_init() || !vka_scratch(MESH_INFO, V.sb_align, &g_mesh_info)) return mesh_drop(MESH_DROP_BUFFERS, ms->key, dw->ind);
    uint32_t capacity = (uint32_t)(g_mesh_output_size / stride);
    if (capacity > V.props.limits.maxComputeWorkGroupCount[0]) capacity = V.props.limits.maxComputeWorkGroupCount[0];
    if (!capacity) return mesh_drop(MESH_DROP_BUFFERS, ms->key, dw->ind);
    if (VKA_ENV("DM_VK_MESH_LOG", 0)) VLOG("task/mesh record: task %016llx mesh %016llx, count %d first %d indirect %#llx, payload %u words, stride %u, batch capacity %u",
        (unsigned long long)(ts ? ts->key : 0), (unsigned long long)ms->key, dw->count, dw->first, (unsigned long long)dw->ind, pw, stride, capacity);
    // The first emulated draws leave a trail in the log, always (four draws, and the submissions around them through DM_VK_SYNCLOG's lines): a phone where the game is
    // killed from outside in the first frame that draws through the fallback (a Redmagic 11 Air, Adreno 830 on 891.14, 2026-11-14: signal 9 right after the fallback's
    // first line, every pipeline made, 5 GiB available) shows by its last line whether the draw was recorded, handed to the GPU, or finished there
    { static _Atomic int crumbs; int cr = atomic_fetch_add(&crumbs, 1);
      if (cr < 4) {
          extern _Atomic int vka_synclog_n;
          if (!cr && atomic_load(&vka_synclog_n) <= 0) atomic_store(&vka_synclog_n, 8);
          VLOG("task/mesh fallback draw %d recorded: task %016llx mesh %016llx, count %d%s, payload %u words, stride %u, batch capacity %u, payload block %llu KiB; its submission's fence is %llu or later",
               cr + 1, (unsigned long long)(ts ? ts->key : 0), (unsigned long long)ms->key, dw->count, dw->ind ? " (indirect)" : "", pw, stride, capacity,
               (unsigned long long)(g_mesh_payload_size >> 10), (unsigned long long)(vka_fence_last() + 1));
          vka_after(vka_fence_last() + 1, mesh_crumb_done, (void *)(intptr_t)(cr + 1));
      } }
    if (dump) snprintf(dline, sizeof dline, "task %016llx mesh %016llx count %d first %d indirect %#llx payload %u words stride %u capacity %u",
                       (unsigned long long)(ts ? ts->key : 0), (unsigned long long)ms->key, dw->count, dw->first, (unsigned long long)dw->ind, pw, stride, capacity);
    uint32_t *ip = (uint32_t *)g_mesh_info.ptr; memset(ip, 0, MESH_INFO);
    ip[11] = pw; ip[12] = stride / 4; ip[13] = prims; ip[14] = topology; ip[15] = capacity; ip[16] = ts != NULL;
    int trace_mesh = VKA_ENV("DM_VK_MESH_TRACE_MS", 0);
    if (trace_mesh) ip[12] = 0;   // unused by production modules/controller; diagnostic counter only
    if (fit && !ts && !dw->ind && !trace_mesh && !VKA_ENV("DM_VK_MESH_TRACE_GLOBAL", 0) && !VKA_ENV("DM_VK_MESH_DIAG_STAGE", 0) && VKA_ENV("DM_VK_MESH_CPU", 0) && grass == 2)
        return mesh_cpu(d, rt, has_rt, sc, has_sc, dw, ms, fs, capacity, prims, topology, pw, stride);
    VkDescriptorBufferInfo source;
    // A 3D record ({x, y, z}: nvnCommandBufferDrawMeshTasks3DIndirect, p_draw.pad): the controller reads all three words (info[27]) and draws x * y * z workgroups in one
    // dimension with a first of 0, and the mesh compute's c0 + 0x8e0 gets the record's x (mesh_sets, from the controller's copy in info word MESH_RAW_W; a draw
    // without a task shader only), which the program divides its linear index by.
    // Before 2026-12-28 only x was copied beside a first of 0: y and z were taken as 1
    // A direct 3D draw (its count x * y * z, written by the CPU with x at c0 + 0x8e0: vka_draw.c) is a {count, first} record for the controller, info[27] 2, which only
    // gives it the 3D limit; a 1D record keeps 65535 (selftest/mesh_control.comp begin, vka_meshpay.h vka_meshpay_begin3)
    const int three = dw->ind && dw->pad != 0;
    ip[27] = three ? VKA_MESHPAY_3D_REC : dw->pad ? VKA_MESHPAY_3D_DIRECT : VKA_MESHPAY_1D;
    if (dw->ind) {
        VkBuffer buffer; VkDeviceSize offset;
        VkDeviceSize rec = three ? 12 : 8;
        if (!vka_gpu_view(dw->ind, rec, &buffer, &offset) || (offset & 3)) return mesh_drop(MESH_DROP_RECORD, ms->key, dw->ind);
        // Storage-buffer offsets must also respect the device alignment. Preserve the
        // guest record with a GPU copy into aligned scratch rather than reading it early.
        // DM_VK_MESH_IND_DIRECT (live, default 1): a record at an offset the storage-buffer alignment allows is bound where it is, so the controller reads it at the same
        // point of the command stream the copy did, without the copy and its second full barrier (37 indirect draws a frame in Ocarina of Time's Kokiri Forest, each with
        // a pass end, two full barriers and a copy: the plan of 2026-11-15, "pass ends by site"). The full barrier before stays: whatever wrote the record (a dispatch, a
        // draw's store) is done before the controller reads it. 0 = always the copy, as before
        static _Atomic uint64_t n_direct, n_copied; int direct = (offset % V.sb_align) == 0 && VKA_ENV("DM_VK_MESH_IND_DIRECT", 1);
        uint64_t nd = direct ? atomic_fetch_add(&n_direct, 1) + 1 : atomic_load(&n_direct), nc = direct ? atomic_load(&n_copied) : atomic_fetch_add(&n_copied, 1) + 1;
        if (nd + nc == 64 || nd + nc == 65536) VLOG("task/mesh fallback indirect records: %llu bound where they are (aligned), %llu copied (DM_VK_MESH_IND_DIRECT)", (unsigned long long)nd, (unsigned long long)nc);
        vka_rp_end(); vka_barrier(g_cb);
        if (three) {   // (the CPU's view, a diagnostic for the first four: an earlier GPU write, often stale; the GPU's own copy is in the report, words 24-26)
            uint32_t xyz[3]; static _Atomic int nl3;
            if (cpu_read(dw->ind, xyz, sizeof xyz) && atomic_fetch_add(&nl3, 1) < 4)
                VLOG("task/mesh fallback: indirect 3D record at %#llx as the CPU sees it now (an earlier GPU write): %u x %u x %u workgroups", (unsigned long long)dw->ind, xyz[0], xyz[1], xyz[2]);
        }
        if (direct) source = (VkDescriptorBufferInfo){buffer, offset, rec};
        else {
            vka_span src; if (!vka_scratch(rec, V.sb_align, &src)) return mesh_drop(MESH_DROP_SCRATCH, ms->key, dw->ind);
            VkBufferCopy cp = {offset, src.off, rec}; vk.vkCmdCopyBuffer(g_cb, buffer, src.buf, 1, &cp);
            vka_barrier(g_cb);
            source = (VkDescriptorBufferInfo){src.buf, src.off, rec};
        }
    } else {
        if (dw->count < 0 || dw->first < 0) return mesh_drop(MESH_DROP_RECORD, ms->key, 0);
        vka_span src; if (!vka_scratch(8, V.sb_align, &src)) return mesh_drop(MESH_DROP_SCRATCH, ms->key, 0);
        uint32_t p[2] = {(uint32_t)dw->count, (uint32_t)dw->first}; memcpy(src.ptr, p, sizeof p);
        source = (VkDescriptorBufferInfo){src.buf, src.off, 8};
    }
    // The groups the batches cover: exact for a direct draw without a task shader, learned for the others (vka_meshgrp_plan: a total over 65535 is followed too)
    int copy = VKA_ENV("DM_VK_MESH_REPORT_COPY", 1), late = trace_mesh || VKA_ENV("DM_VK_MESH_TRACE_GLOBAL", 0);
    int slot = copy ? mesh_rep_take() : -1, learn = 0, copied = 0, reported = 0;
    // A learned payload without a report slot (the ring full): no clamp would be seen, so 65535 again. The block is bound only by the controller below: growing it here
    // is in time. Then the tasks the bound block holds, which the controller clamps every task draw's dispatch to (a no-op for a block sized for 65535 or the direct count)
    if (pay && slot < 0) { pay = 0; if (tasks < VKA_MESHPAY_ALL && !mesh_buffers(pw, VKA_MESHPAY_ALL)) return mesh_drop(MESH_DROP_BUFFERS, ms->key, dw->ind); }
    g_mesh_tasks_max = ts ? vka_meshpay_capacity(g_mesh_payload_size, pw) : 0;
    if (ts && !g_mesh_tasks_max) { mesh_rep_give(slot); return 0; }   // (cannot happen: the block holds the tasks it was sized for, at least one)
    uint64_t pair = ms->key ^ (ts ? ts->key * 0x9E3779B97F4A7C15ull : 0) ^ (dw->ind ? 0x5bd1e995ull : 0);
    // (cover becomes the groups the batches hold, which a report's total is compared with: vka_meshgrp_batches, at most VKA_MESHGRP_BATCHES_MAX batches. A direct draw
    // over the controller's limit, 65535 for a 1D one and VKA_MESHGRP_MAX for a 3D one, is refused there: no batch)
    uint32_t cover = VKA_MESHPAY_ALL;
    if (fit && !ts && !dw->ind) cover = (uint32_t)dw->count > vka_meshpay_limit(0, dw->pad != 0) ? 0 : (uint32_t)dw->count;
    else if (slot >= 0 && VKA_ENV("DM_VK_MESH_LEARN", 1)) { learn = 1; cover = mesh_plan(pair); }
    uint32_t want = cover;
    vka_meshgrp_batches(cover, capacity, &cover);
    if (cover < want) mesh_batches_capped(pair, ts ? ts->key : 0, ms->key, want, capacity, cover);
    int ok = 0; g_mesh_aux = 1;
    g_mesh_x3 = three && !ts;   // (cleared at out)
    int diag_stage = VKA_ENV("DM_VK_MESH_DIAG_STAGE", 0);
    VkBufferMemoryBarrier host = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .buffer=g_mesh_info.buf,.offset=g_mesh_info.off,.size=MESH_INFO};
    // DM_VK_MESH_FUSE (live, default 1): a draw without a task shader runs the controller's three phases for its first batch (the count, the groups, the batch's dispatch and
    // draw records) in one dispatch, phase 3 (selftest/mesh_control.comp), with one barrier after it instead of three: no task compute runs between them, so nothing else
    // reads or writes the fallback's buffers in between. Ocarina of Time's Kokiri Forest: 135 emulated draws a frame by the scarecrow, 538 fallback dispatches, 17.9 of the
    // frame's 53 ms of GPU time, most of it the GPU emptying around one-thread dispatches (the plan of 2026-11-15). 0 = the three phases one by one, as before
    int fuse = !ts && VKA_ENV("DM_VK_MESH_FUSE", 1);
    // DM_VK_MESH_FUSE_TASK (live, default 0): a draw with a task shader runs the controller's phases 1 and 2 for its first batch (the groups, the batch's records) in one
    // dispatch after the task compute, phase 4, with one barrier after it instead of two (nothing runs between them). 0 = one by one, as before
    int fuse_task = ts && VKA_ENV("DM_VK_MESH_FUSE_TASK", 0);
    g_mesh_n[(ts ? 2 : 0) + (dw->ind ? 1 : 0)]++;
    if (grass == 1) { g_mesh_keep = 2; g_mesh_foliage_cut[1]++; }   // (back to 1 at out)
    if (fuse) {
        if (!mesh_control(3, 0, &source, 1)) goto out;
        g_mesh_fused++;
        if (diag_stage == -1) { ok = 1; goto out; }
    } else {
        if (!mesh_control(0, 0, &source, 1)) goto out;
        if (diag_stage == -1) { ok = 1; goto out; }
        if (ts && !mesh_compute(d, ts, 6)) goto out;
        if (ts && dump) { mesh_dump_take(&g_mesh_payload, g_mesh_payload_size < (4u << 20) ? g_mesh_payload_size : (4u << 20), "payload", ordinal, dline); mesh_dump_inputs(d, 6, ordinal, dline); }
        if (!mesh_control(fuse_task ? 4 : 1, 0, &source, 0)) goto out;
        if (fuse_task) g_mesh_fused_task++;
    }
    reported = 1;
    // Only DM_VK_MESH_REPORT_COPY=0 (explicitly the old behaviour) reads the scratch span late. With the copy on and no slot (the ring full, or its buffer not made),
    // the draw has no report: the scratch block can be reused or freed (sblk_trim) before vka_fence_last() + 1 completes, the field crash in mesh_report
    if (!copy) {
        vk.vkCmdPipelineBarrier(g_cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,NULL,1,&host,0,NULL);
        vka_after(vka_fence_last() + 1, mesh_report, g_mesh_info.ptr);
        if (trace_mesh) {
            mesh_probe *probe = malloc(sizeof *probe);
            if (probe) { *probe = (mesh_probe){(const uint32_t *)g_mesh_info.ptr, ms->key}; vka_after(vka_fence_last() + 1, mesh_probe_report, probe); }
        }
    } else if (slot >= 0 && !late) { mesh_rep_copy(slot); copied = 1; }   // (the controller's totals are final here; the diagnostic counters only after the batches)
    // Diagnostic only, deliberately incomplete image: separate payload, compute and
    // pulling-stage failures in an exact-frame replay. Never a rendering fallback.
    if (diag_stage == 1 || diag_stage == 2) VRED_ONCE("task/mesh diagnostic stage %d: incomplete geometry, not a visual acceptance test", diag_stage);
    if (diag_stage == 1) { ok = 1; goto out; }
    for (uint32_t base = 0; base < cover; base += capacity) {
        // (the fused controller wrote the first batch's records: the report's copy only read them, so the batch needs no controller and no barrier before its compute)
        g_mesh_batches++;
        if ((!((fuse || fuse_task) && !base) && !mesh_control(2, base, &source, base || copied)) || !mesh_compute(d, ms, 7)) goto out;
        if (dump) {   // DM_VK_MESH_DUMP: this batch's info block and output, as the pulling draw below reads them
            char what[32];
            snprintf(what, sizeof what, "info_b%u", base / capacity); mesh_dump_take(&g_mesh_info, MESH_INFO, what, ordinal, dline);
            snprintf(what, sizeof what, "out_b%u", base / capacity); mesh_dump_take(&g_mesh_output, (VkDeviceSize)capacity * stride, what, ordinal, dline);
            // and, with the first batch, the controller's group table (binding DMSH_VK_MESH_OUT + 2) and the mesh program's inputs (mesh_dump_inputs; the task program's
            // are dumped after its compute)
            if (!base) {
                snprintf(what, sizeof what, "groups"); mesh_dump_take(&g_mesh_offsets, 65536u * 8, what, ordinal, dline);
                mesh_dump_inputs(d, 7, ordinal, dline);
            }
        }
        if (diag_stage == 2) continue;
        g_mesh_compact_on = mesh_compact(ms, capacity, prims, topology);
        g_mesh_pull = ms->mesh_vertex; g_mesh_fragment = fs;
        p_draw draw = {topology == 1 ? NVN_DRAW_PRIMITIVE_POINTS : NVN_DRAW_PRIMITIVE_TRIANGLES, 0, (int)(capacity * prims * topology), 1, 0, 0};
        vka_draw(d, rt, has_rt, sc, has_sc, &draw, NULL);
        g_mesh_pull = g_mesh_fragment = NULL; g_mesh_compact_on = 0;
    }
    ok = 1;
out:
    if (trace_mesh) { vka_rp_end(); vk.vkCmdPipelineBarrier(g_cb,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,NULL,1,&host,0,NULL); }
    if (slot >= 0) {
        if (reported && !copied) { vka_rp_end(); mesh_barrier(); mesh_rep_copy(slot); copied = 1; }
        mesh_rec *r = copied ? malloc(sizeof *r) : NULL;
        if (r) { *r = (mesh_rec){.slot = slot, .trace = trace_mesh, .learn = learn, .pay = pay, .three = dw->ind && dw->pad, .cover = cover, .tasks_max = g_mesh_tasks_max, .key = pair,
                                 .tkey = ts ? ts->key : 0, .mkey = ms->key, .pkey = pkey, .ind = dw->ind}; vka_after(vka_fence_last() + 1, mesh_report_rec, r); }
        else mesh_rep_give(slot);   // (a copy recorded without its report: the slot is only rewritten by a later copy, after this one in queue order)
    }
    g_mesh_aux = 0; g_mesh_pull = g_mesh_fragment = NULL; g_mesh_compact_on = 0; g_mesh_keep = 1; g_mesh_tasks_max = 0; g_mesh_x3 = 0;
    return ok ? 1 : mesh_drop(MESH_DROP_RECORDING, ms->key, dw->ind);
}
