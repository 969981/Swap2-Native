// Shaders of the Vulkan replay: the game's library (android/SHADERS.md), its entries as VkShaderModules, and NVN programs resolved to one shader per stage.
// The library is <pack folder>/shaders/v-<DMSH_VK_CHAIN>/dmsh_vk.lib beside its inputs.tsv (the pack folder is the one the modules came from, dm_module_dir), or the file
// DM_VK_SHLIB names. One whose chain, Vulkan chain or game is not this host's is refused with a [RED] line: the game runs on with no draws. While this version's library is
// not in the pack yet (the app's delta update makes it, android/SHADERS.md#delta-updates), another v-<V>/ of the pack whose header carries this host's DMSH_VK_ABI is played
// instead (the newest): what the replay reads of it is the same; the new library is taken from the next start. Modules are made at a program's first draw (the submit
// thread), not at nvnProgramSetShaders
#if defined(__ANDROID__)
#include "vka.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/dmsh_chain.h"
#include "../nvn/dmsh_chain_vk.h"
#include "game_profile.h"
#include "vka_spvpatch.h"
#include "vka_layerreq.h"
#include "plat/plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <malloc.h>

static vka_shlib g_lib; static int g_lib_state;   // 0 not tried, 1 loaded, -1 none
static int g_lib_empty; static dmsh_vk_header g_lib_empty_h;   // no library in the pack: an empty one played, every shader from the run-time layer (lib_load)
static const char *layer_root(void); static void layer_map(const char *root);
static void layer_drop(void *obj) { vka_shlib_close(obj); free(obj); }
static vka_lylife g_ly = VKA_LYLIFE_INIT(layer_drop);   // the run-time layer's mappings (vka_layerreq.h): the current one, and replaced ones while a lookup still holds them
static const vka_shlib g_ly_tag;                    // the layer's shaders in the shader table: their library there, whichever file they were read from
static _Atomic unsigned g_layer_gen; static time_t g_layer_polled; static struct stat g_layer_stat;
static char g_lib_path[1024];                       // the library loaded (vka_shader_lib_path)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

// How each stage runs the subgroup operations of a library built for sg lanes (DMSH_VK_F_SUBGROUP shaders). A module built for 64 lanes splits ballots and shuffles into
// 32-lane halves, so it is right on 32 or 64 lanes; one built for n lanes, on n. Per stage, in this order: no subgroup operations in the stage on this device = rewritten
// as one-invocation subgroups (single_lane); a size the library is right for that the device may vary and lets a pipeline pin (subgroupSizeControl, the stage in
// requiredSubgroupSizeStages) = pinned to it (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo, vka_pso.c); the device's fixed size right for the library = as built;
// otherwise (a wrong or varying size that cannot be pinned) = one-invocation subgroups too. Mesa Turnip on the Adreno 840 reports 128 lanes (64-128) with fragment and
// compute pinnable: before this, every stage ran the 64-lane modules at up to 128 lanes (black cave walls in DKB); now fragment and compute are pinned to 64 and the
// vertex, tessellation and geometry stages run one-lane subgroups, as on Qualcomm's driver (which has none in those stages). DM_VK_SUBGROUP_PIN (restart): 0 = no pinning,
// 1 = every stage the device lets pin (default), any other value = a VkShaderStageFlags mask of the stages that may pin (0x30: fragment and compute)
static uint32_t g_sg_pin[8]; static uint8_t g_sg_one[8];   // by DMSH_VK_STAGE_*
static const uint32_t g_stage_bit[8] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_SHADER_STAGE_GEOMETRY_BIT,
                                        VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT, VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT};
static void sg_plan(unsigned sg) {
    static const char *const nm[8] = {"vertex", "tess control", "tess evaluation", "geometry", "fragment", "compute", "task", "mesh"};
#define SG_OK(n) (sg == 64 ? ((n) == 32 || (n) == 64) : (n) == sg)
    unsigned pin = 0; int pm = VKA_ENV("DM_VK_SUBGROUP_PIN", 1); uint32_t pin_stages = pm == 1 ? V.subgroup_req_stages : V.subgroup_req_stages & (uint32_t)pm;
    if (V.subgroup_min != V.subgroup_max && pin_stages)
        for (unsigned c = sg; c >= 32 && !pin; c /= 2) if (SG_OK(c) && c >= V.subgroup_min && c <= V.subgroup_max) pin = c;
    // Turnip's geometry stage computes subgroup operations wrong at a pinned 64 (T30, Mesa 26.3: DKB's terrain culling GS 5d537f7630ec3671 left the cave walls black; one-lane
    // subgroups there drew them right, with every other stage pinned). Eden leaves geometry out of Turnip's subgroup stages too. DM_VK_SUBGROUP_GS (restart): 0 = the geometry
    // stage runs one-lane subgroups, 1 = as the device reports; default 0 on VK_DRIVER_ID_MESA_TURNIP, 1 on other drivers
    uint32_t stages = V.subgroup_stages;
    if (!VKA_ENV("DM_VK_SUBGROUP_GS", V.driver_id != VK_DRIVER_ID_MESA_TURNIP)) stages &= ~(uint32_t)VK_SHADER_STAGE_GEOMETRY_BIT;
    // DM_VK_SUBGROUP_STAGES=<VkShaderStageFlags> (restart, diagnostic): only these stages keep the device's subgroups, the others run one-lane subgroups (0x30: fragment and
    // compute only, as Qualcomm's driver on the Adreno 830; 0x10: fragment only). Tells whether a driver computes a stage's subgroup operations differently
    { char sv[32]; if (vka_env_str("DM_VK_SUBGROUP_STAGES", sv, sizeof sv) && *sv) stages &= (uint32_t)strtoul(sv, NULL, 0); }
    char q[256]; size_t qn = 0; q[0] = 0; int one_new = 0;
    for (int i = 0; i < 8; i++) {
        if (i >= DMSH_VK_STAGE_TS && !V.mesh) continue;
        uint32_t b = g_stage_bit[i]; g_sg_pin[i] = 0; g_sg_one[i] = 0;
        if (!(stages & b)) g_sg_one[i] = 1;
        else if (pin && (pin_stages & b)) g_sg_pin[i] = pin;
        else if (!SG_OK(V.subgroup_size) || V.subgroup_min != V.subgroup_max) g_sg_one[i] = 1, one_new = 1;
        qn += (size_t)snprintf(q + qn, sizeof q - qn, "%s%s %s", i ? ", " : "", nm[i], g_sg_one[i] ? "one lane" : g_sg_pin[i] ? (pin == 64 ? "pinned 64" : "pinned 32") : "as built");
        if (qn >= sizeof q) qn = sizeof q - 1;
    }
#undef SG_OK
    VLOG("subgroup shaders (built for %u lanes; the device's %u, %u-%u, pinnable in %#x, pinned in %#x): %s", sg, V.subgroup_size, V.subgroup_min, V.subgroup_max, V.subgroup_req_stages, pin ? pin_stages : 0, q);
    if (one_new) VLOG("subgroup shaders: stages whose subgroup size is wrong for the library or varies unpinned run them as one-invocation subgroups");
}
uint32_t vka_shader_sg_pin(int stage) { return stage >= 0 && stage < 8 ? g_sg_pin[stage] : 0; }

// Compute shaders' subgroup shuffles through workgroup memory (the library's DMSH_VK_MOD_SHUFFLE_LDS modules, vk_android_spv.py shuffle_lds). Turnip has no
// arbitrary-index shuffle instruction: ir3 makes each OpGroupNonUniformShuffle a loop of rotates, one pass per distinct (index - lane) in the subgroup, and the translator's
// LDSM / MOVM gathers take up to 24 (agl's upscaler network in DKB, 14a8aaf3e0a9edbd: 10.7 ms a dispatch on the Adreno 840, 2.0 ms with the module through workgroup
// memory, upstream BananaNative v0.1.3). Qualcomm's driver shuffles natively and runs the base module faster. DM_VK_SHUFFLE_LDS (restart): 1 = those modules, 0 = the
// base ones; default 1 on VK_DRIVER_ID_MESA_TURNIP, 0 on other drivers. Needs DMSH_VK_SHARED_MAX bytes of shared memory (the library keeps the modules within it).
// The plan is made once, when the library loads, and holds for the whole run: a shader's compute module (and the image-retyped modules made from it) never changes
static int g_shuffle_lds = -1;
static void shuffle_plan(void) {
    int want = VKA_ENV("DM_VK_SHUFFLE_LDS", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) != 0;
    int fits = V.props.limits.maxComputeSharedMemorySize >= DMSH_VK_SHARED_MAX;
    g_shuffle_lds = want && fits;
    VLOG("compute subgroup shuffles: %s", g_shuffle_lds ? "through workgroup memory where the library has the module (DM_VK_SHUFFLE_LDS=0: the instruction)"
         : want ? "the instruction (the device's shared memory is under DMSH_VK_SHARED_MAX)" : "the instruction (DM_VK_SHUFFLE_LDS=1: through workgroup memory)");
}
static int cs_over(const dmsh_vk_entry *e);
int vka_shader_cs_variant(vka_shader *s) {
    if (!V.mesh && s->e->stage >= DMSH_VK_STAGE_TS) return DMSH_VK_MOD_MESH_COMPUTE;
    if (cs_over(s->e)) return DMSH_VK_MOD_BASE;   // (the other has workgroup memory and barriers, so its workgroup could not be cut: vka_cssplit.h)
    if (g_shuffle_lds < 0) shuffle_plan();
    // (that module not made: logged by vka_shader_module; the base one)
    return g_shuffle_lds && vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_SHUFFLE_LDS) && vka_shader_module(s, DMSH_VK_MOD_SHUFFLE_LDS) ? DMSH_VK_MOD_SHUFFLE_LDS : DMSH_VK_MOD_BASE;
}
VkShaderModule vka_shader_cs_module(vka_shader *s) { return vka_shader_module(s, vka_shader_cs_variant(s)); }

const char *vka_shader_lib_path(void) { return g_lib_path; }

static int lib_load(void) {
    if (g_lib_state) return g_lib_state > 0;
    g_lib_state = -1;
    char path[1024], err[256]; const char *e = getenv("DM_VK_SHLIB"); const char *dir = dm_module_dir(); dir = dir && *dir ? dir : ".";
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else snprintf(path, sizeof path, "%s/shaders/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, dir, DMSH_VK_CHAIN);
    int have = !access(path, R_OK) && vka_shlib_open(&g_lib, path, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err);
    if (!have && !(e && *e)) {   // this version's library not in the pack (yet): the newest other v-<V>/ that this host reads the same (its ABI)
        char why[256]; snprintf(why, sizeof why, "%s", access(path, R_OK) ? "missing" : err);
        char sd[1024], best[1024] = "", old[1024] = ""; time_t bt = 0, ot = 0; snprintf(sd, sizeof sd, "%s/shaders", dir);
        DIR *d = opendir(sd); struct dirent *de;
        while (d && (de = readdir(d))) {
            if (strncmp(de->d_name, DMSH_VK_DIR_PREFIX, strlen(DMSH_VK_DIR_PREFIX))) continue;
            char p[1024]; struct stat st; vka_shlib t; char e2[256];
            if (snprintf(p, sizeof p, "%s/%s/" DMSH_VK_LIB_FILE, sd, de->d_name) >= (int)sizeof p || stat(p, &st) || !strcmp(p, path)) continue;
            if (vka_shlib_open(&t, p, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, e2, sizeof e2)) {
                vka_shlib_close(&t);
                if (!*best || st.st_mtime > bt) { snprintf(best, sizeof best, "%s", p); bt = st.st_mtime; }
                continue;
            }
            // A library made before the abi field (all zero): its ABI is not known, so it is the last resort, played with a warning rather than nothing drawn
            // (the user's choice: never block Play on it; the app suggests one more shader update, after which updates are deltas of the same ABI)
            int legacy = vka_shlib_open(&t, p, NULL, NULL, DM_GAME_ID, NULL, e2, sizeof e2);
            if (legacy) { static const char z[12]; legacy = !memcmp(t.h->abi, z, sizeof z); vka_shlib_close(&t); if (!legacy) snprintf(e2, sizeof e2, "another ABI than this host's %s", DMSH_VK_ABI); }
            if (!legacy) { VLOG("shader library %s not usable here: %s", p, e2); continue; }
            if (!*old || st.st_mtime > ot) { snprintf(old, sizeof old, "%s", p); ot = st.st_mtime; }
        }
        if (d) closedir(d);
        if (*best && vka_shlib_open(&g_lib, best, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err)) {
            char v[17]; vka_shlib_str(g_lib.h->vk_chain, v);
            VLOG("shader library %s: this host's version %s is %s (the app's shader update makes it); playing version %s with a compatible ABI (host %s)", path, DMSH_VK_CHAIN, why, v, DMSH_VK_ABI);
            snprintf(path, sizeof path, "%s", best); have = 1;
        } else if (!*best && *old && vka_shlib_open(&g_lib, old, NULL, NULL, DM_GAME_ID, NULL, err, sizeof err)) {
            char v[17]; vka_shlib_str(g_lib.h->vk_chain, v);
            VRED("shader library %s: this host's version %s is %s; playing version %s, made before versioned shader updates (no ABI in its header, this host's is %s): "
                 "it may draw wrong. Update the shaders once in the app; later updates are then partial", path, DMSH_VK_CHAIN, why, v, DMSH_VK_ABI);
            snprintf(path, sizeof path, "%s", old); have = 1;
        } else if (layer_root()) {
            // No library at all, but the run-time layer may make every shader the game asks for (docs/reference/shaders.md "Shaders made while the game runs"): an empty library of this
            // host's header, so every key is a miss (noted, requested, its draws skipped until the layer has it). Its translator answers are the ones this host's tools build
            // the layer with (DMSH_VK_SUBGROUP_SIZE, DMSH_VK_SSBO_ALIGN), so the subgroup plan below is the layer's
            char e2[256];
            if (!vka_shlib_empty(&g_lib, &g_lib_empty_h, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, DMSH_VK_SUBGROUP_SIZE, DMSH_VK_SSBO_ALIGN, e2, sizeof e2)) {
                VRED("no shader library at %s and no empty one made (%s): nothing is drawn", path, e2); return 0; }
            VRED("no shader library at %s (the pack's shaders/" DMSH_VK_DIR_PREFIX "%s: %s) and none of another version with this host's ABI %s: playing with an empty one; the shader "
                 "layer (%s) makes each shader the game asks for while it runs, and the draws and dispatches that need one are skipped until it has it", path, DMSH_VK_CHAIN, why, DMSH_VK_ABI, layer_root());
            g_lib_empty = 1; have = 1;
        } else { VRED("no shader library at %s (the pack's shaders/" DMSH_VK_DIR_PREFIX "%s: %s) and none of another version with this host's ABI %s: nothing is drawn", path, DMSH_VK_CHAIN, why, DMSH_VK_ABI); return 0; }
    }
    if (!have) { VRED("shader library %s refused: %s; nothing is drawn", path, access(path, R_OK) ? "missing" : err); return 0; }
    if (!g_lib_empty) snprintf(g_lib_path, sizeof g_lib_path, "%s", path);
    // The translator's answers in the header against this device: modules built for 64-lane subgroups split ballots and shuffles into 32-lane halves, so they are right on
    // 32 or 64 lanes; storage buffers are bound rounded down to ssbo_align, which the device's alignment must divide (android/SHADERS.md "Translator answers")
    unsigned sg = g_lib.h->subgroup_size ? g_lib.h->subgroup_size : 32, sa = g_lib.h->ssbo_align;
    sg_plan(sg); if (g_shuffle_lds < 0) shuffle_plan();   // (once a run: a selftest compute pipeline may have made the plan already)
    if (sa && (sa % V.sb_align)) { VRED("shader library %s refused: built for storage buffers at %u-byte boundaries, the device needs %llu; nothing is drawn", path, sa, (unsigned long long)V.sb_align); vka_shlib_close(&g_lib); return 0; }
    char inputs[17]; vka_shlib_str(g_lib.h->inputs, inputs);
    VLOG("shader library %s: %u shaders, %u modules, %.1f MB (chain %s, Vulkan chain %s, inputs %s; %u-lane subgroups, storage buffers at %u)", g_lib_empty ? "(none: empty, the shader layer only)" : path, g_lib.h->entry_count, g_lib.h->mod_count,
         g_lib.size / 1e6, DMSH_CHAIN, DMSH_VK_CHAIN, inputs, sg, sa ? sa : 1);
    g_lib_state = 1;
    if (g_lib_empty) layer_map(layer_root());   // an earlier run's layer at once, not at the first present's poll (the prewarm threads take their shaders from it: vka_shader_by_key)
    const char *ck = getenv("DM_VK_SHLIB_CHECK");
    if (ck && atoi(ck)) vka_shlib_check_all(&g_lib);
    return 1;
}

// ---------- Static memory: buffers that live as long as the process ----------
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceSize size, used; } stblk;
static stblk g_st;
static int stblk_make(VkDeviceSize size, stblk *out) {
    stblk b = {0}; b.size = size;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = b.size, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    VkMemoryRequirements mr; void *p = NULL; uint32_t t = UINT32_MAX;
    if (!vk.vkCreateBuffer(V.dev, &bi, NULL, &b.buf)) {
        vk.vkGetBufferMemoryRequirements(V.dev, b.buf, &mr);
        t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
        if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &b.mem) || vk.vkBindBufferMemory(V.dev, b.buf, b.mem, 0) || vk.vkMapMemory(V.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p)) p = NULL;
    }
    if (!p) {
        if (b.mem) vk.vkFreeMemory(V.dev, b.mem, NULL);
        if (b.buf) vk.vkDestroyBuffer(V.dev, b.buf, NULL);
        VRED("static block of %llu bytes not allocated", (unsigned long long)b.size); return 0;
    }
    b.ptr = p; *out = b;
    vka_static_block_label(&b, "the replay's static memory");   // (vka_mesh.inc's payload blocks named again by their owner)
    return 1;
}
// A request over 4 MiB gets a block of its own and the shared 4 MiB block goes on being filled (DM_VK_STATIC_SPLIT=0: the old way, where the big block replaced the shared one,
// and the next small request opened a fresh 4 MiB block, abandoning the rest of the old one)
int vka_static(VkDeviceSize n, VkDeviceSize align, vka_span *out) {
    if (!align) align = 16;
    if (n > (4u << 20) && VKA_ENV("DM_VK_STATIC_SPLIT", 1)) {
        stblk b; if (!stblk_make((n + 0xFFFF) & ~(VkDeviceSize)0xFFFF, &b)) return 0;   // (kept for the process's life, as every static block: vka_static_block for one that is freed)
        *out = (vka_span){b.buf, b.ptr, 0}; return 1;
    }
    pthread_mutex_lock(&g_mu);
    VkDeviceSize o = (g_st.used + align - 1) / align * align;
    if (!g_st.buf || o + n > g_st.size) {
        stblk b; if (!stblk_make(n > (4u << 20) ? (n + 0xFFFF) & ~(VkDeviceSize)0xFFFF : 4u << 20, &b)) { pthread_mutex_unlock(&g_mu); return 0; }
        g_st = b; o = 0;   // the old block stays (its buffers are still bound by shaders)
    }
    g_st.used = o + n; *out = (vka_span){g_st.buf, g_st.ptr + o, o};
    pthread_mutex_unlock(&g_mu);
    return 1;
}
// A host-visible block of its own that its owner gives back (vka_mesh.inc's task payload): vka_static_block_free once no recorded command uses it any more (vka_after)
void *vka_static_block(VkDeviceSize n, vka_span *out) {
    stblk *b = malloc(sizeof *b); if (!b) return NULL;
    if (!stblk_make((n + 0xFFFF) & ~(VkDeviceSize)0xFFFF, b)) { free(b); return NULL; }
    b->used = n; *out = (vka_span){b->buf, b->ptr, 0}; return b;
}
void vka_static_block_label(void *h, const char *what) {
    stblk *b = h; if (!b) return;
    vka_am_label((uint64_t)(uintptr_t)b->mem, "%s, %llu KiB (memory)", what, (unsigned long long)(b->size >> 10));
    vka_am_label((uint64_t)(uintptr_t)b->buf, "%s, %llu KiB (buffer)", what, (unsigned long long)(b->size >> 10));
}
void vka_static_block_free(void *h) {
    stblk *b = h; if (!b) return;
    vk.vkUnmapMemory(V.dev, b->mem); vk.vkDestroyBuffer(V.dev, b->buf, NULL); vk.vkFreeMemory(V.dev, b->mem, NULL); free(b);
}

// ---------- Texture pool reads: every library module made reports the pool IDs it reads (vka_spv_pool_fb; vka_tex.c "Texture pool reads") ----------
// Ported from Banana Native v0.3.11 (eden/v0.3.11 vka_shader.c csm_pfb). The hook sits over vkCreateShaderModule (installed after vka_dev.c's FPCR wrapper, so it calls
// through it), and every module of the library and every variant made from it at pipeline time (vertex inputs, outputs, textures retyped, geometry claim, the task / mesh
// fallback's compute and pulling modules) carries the code. Unlike upstream, only modules made by this file's library paths (lib_csm) are rewritten: the replay's own
// modules (present, FSR, NDSR, NaN scan, frame generation, the mesh controller, masked stencil clears) pass unchanged, so a host module with something at set 1 binding 0
// is never given a set 2 its pipeline layout lacks. A pixel module given EarlyFragmentTests (its stores would otherwise move its depth test after shading) gets a twin
// without them for the pipelines whose tests must stay late: alpha to coverage, or the alpha test on when its discard is the module's only one (vka_shader_pfb_pick,
// vka_pso.c). A module the rewrite refuses is used as it is: its pool reads report nothing (counted, logged, and vka_tex_pfb_blind puts the pool slots back to eager)
static PFN_vkCreateShaderModule g_csm_next; static PFN_vkDestroyShaderModule g_dsm_next;
static _Thread_local int t_lib_mod;   // the module being made is the library's (lib_csm)
static _Thread_local uint64_t t_lib_key;   // and its shader's key
typedef struct { VkShaderModule early, late; int kind; } pfb_twin;
static pfb_twin *g_tw; static size_t g_ntw, g_twcap; static pthread_mutex_t g_twmu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_pfb_mods, g_pfb_sites, g_pfb_early, g_pfb_blind;
// Pool arrays fitted to this device's tables (vka_spv_array_len): the library declares the texture, sampler and image pools with the translator's lengths
// (DMSH_VK_POOL_*_COUNT: 2^20, 4096, 65536), and a device with lower update-after-bind limits has shorter tables (vka_tex.c bindless_init). Every library module goes
// through here, the pool-read rewrite's output included, so a pipeline never declares more elements than its layout binding has. Nothing changes on a device whose
// tables have the full lengths (every Adreno 8xx)
static _Atomic uint64_t g_fit_mods;
static VkResult csm_fit(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    static _Atomic int need = -1; static uint32_t nt, ns, ni;
    if (!t_lib_mod || !ci || !ci->pCode || ci->codeSize < 20) return g_csm_next(d, ci, a, m);
    int nd = atomic_load(&need);
    if (nd < 0) { uint32_t t, sp, im; vka_bindless_counts(&t, &sp, &im); nt = t; ns = sp; ni = im;
                  nd = (t && t < DMSH_VK_POOL_TEX_COUNT) | (sp && sp < DMSH_VK_POOL_SAMP_COUNT) << 1 | (im && im < 0x10000u) << 2; atomic_store(&need, nd); }
    if (!nd) return g_csm_next(d, ci, a, m);
    const uint32_t *w = ci->pCode; size_t nw = ci->codeSize / 4; uint32_t *own = NULL;
    static const uint32_t bind[3] = {DMSH_VK_POOL_TEX_BINDING, DMSH_VK_POOL_SAMP_BINDING, 2}; const uint32_t len[3] = {nt, ns, ni};
    for (int k = 0; k < 3; k++) if (nd >> k & 1) { size_t on = 0; uint32_t *o = vka_spv_array_len(w, nw, DMSH_VK_SET_POOL, bind[k], len[k], &on); if (o) { free(own); own = o; w = o; nw = on; } }
    if (!own) return g_csm_next(d, ci, a, m);
    uint64_t n = atomic_fetch_add(&g_fit_mods, 1) + 1;
    if (n == 1 || !(n & (n - 1))) VLOG("pool arrays: %llu modules fitted to this device's tables (%u textures, %u samplers, %u images; the library declares %u, %u, 65536)",
                                       (unsigned long long)n, nt, ns, ni, (unsigned)DMSH_VK_POOL_TEX_COUNT, (unsigned)DMSH_VK_POOL_SAMP_COUNT);
    VkShaderModuleCreateInfo c2 = *ci; c2.pCode = own; c2.codeSize = nw * 4;
    VkResult r = g_csm_next(d, &c2, a, m); free(own); return r;
}
// ---------- Early depth tests for pixel shaders that store to memory ----------
// Vulkan tests the fragments of a pixel shader that writes memory after it has run, unless the module asks for early tests, so every fragment behind a nearer surface is shaded
// in full: on Turnip the shader's early Z is off and LRZ with it. The Switch 2 has the same rule and a flag for it: byte +0x5a of an NVN2 control section (0xd8 bytes), which
// the library build does not read. That it is the early test flag, as +0x718 of an NVN section is (dmsh_build.py early_fragment_tests), is inferred, not read in the SDK's
// code (its sdk module only compares the byte with the other fields): 384 of the 388 Resident Evil Requiem pixel shaders that set it store to memory, with no discard and no depth export; the
// idea and PRAGMATA's 152 of 156 are 3decker's (3decker-NX, GPL-3.0: no code taken). DM_VK_EARLY_STORES (live: modules made from now on;
// default 0 until a live run has shown the picture whole: a replay has no control sections, so bit 1 has not run on a phone), bits:
//   1  a shader whose program's section has the byte set: the game asked for it
//   2  any other pixel shader that stores, where only its stores can tell: no discard, no depth / stencil / sample mask export. Hidden fragments then no longer store, which the
//      game did not ask for, so it is per game (the profile's early_stores on; the launcher passes 3): RE Engine's materials store texture page requests
// A pipeline with alpha to coverage or the alpha test on takes the twin without the mode, as for the pool reads. A module made before its program was set (a prewarm list) keeps
// late tests for bit 1: slower, the same picture
static uint64_t *g_es_key; static size_t g_nes, g_escap; static pthread_mutex_t g_esmu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_es_mods;
enum { NVN2_CTL_EARLY = 0x5a };
static void early_note(const prog_t *p, unsigned i, uint64_t key) {   // stage i of a program, before its modules are made
    const uint8_t *c = nvn_prog_ctl(p, i);
    if (!c || !c[NVN2_CTL_EARLY]) return;
    pthread_mutex_lock(&g_esmu);
    size_t k = 0; while (k < g_nes && g_es_key[k] != key) k++;
    if (k == g_nes) {
        if (g_nes == g_escap) { size_t nc = g_escap ? 2 * g_escap : 64; uint64_t *n = realloc(g_es_key, nc * sizeof *n); if (n) { g_es_key = n; g_escap = nc; } }
        if (g_nes < g_escap) g_es_key[g_nes++] = key;
    }
    pthread_mutex_unlock(&g_esmu);
}
static unsigned early_stores(uint64_t key) {   // the vka_spv_pool_fb flags that let this shader's stores move with its tests, 0 = they do not
    int v = VKA_ENV("DM_VK_EARLY_STORES", 0);
    if (!(v & 2)) {
        if (!(v & 1)) return 0;
        pthread_mutex_lock(&g_esmu); size_t k = 0; while (k < g_nes && g_es_key[k] != key) k++; int on = k < g_nes; pthread_mutex_unlock(&g_esmu);
        if (!on) return 0;
    }
    return VKA_PFB_EARLY | VKA_PFB_EARLY_STORE;
}
static VkResult VKAPI_CALL csm_pfb(VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *m) {
    unsigned fl = t_lib_mod ? vka_tex_pfb_flags() : 0, es = t_lib_mod ? early_stores(t_lib_key) : 0;
    if (es) fl = (fl ? fl : VKA_PFB_NO_FB) | es;
    if (!fl || !ci || !ci->pCode || ci->codeSize < 20) return csm_fit(d, ci, a, m);
    size_t on = 0; int sites = 0, kind = 0; char err[200] = "";
    uint32_t *o = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl, DMSH_VK_SPEC_ALPHA_FUNC, &on, &sites, &kind, err, sizeof err);
    if (!o) {
        if (err[0]) { uint64_t n = atomic_fetch_add(&g_pfb_blind, 1); if (n < 8) VRED("texture pool reads: a module's pool reads report nothing (%s): a texture it alone reads through the pool is not made", err); vka_tex_pfb_blind(); }
        return csm_fit(d, ci, a, m);
    }
    VkShaderModuleCreateInfo c2 = *ci; c2.codeSize = on * 4; c2.pCode = o;
    VkResult r = csm_fit(d, &c2, a, m);
    free(o);
    if (r) return r;
    uint64_t nm = sites ? atomic_fetch_add(&g_pfb_mods, 1) + 1 : 0; atomic_fetch_add(&g_pfb_sites, (uint64_t)sites);
    if (kind & VKA_PFB_STORES) {
        uint64_t n = atomic_fetch_add(&g_es_mods, 1) + 1; kind &= ~VKA_PFB_STORES;
        if (n <= 4 || !(n & (n - 1))) VLOG("pixel shader %016llx stores to memory and is depth tested before it runs (DM_VK_EARLY_STORES=0: after; %llu modules so far)", (unsigned long long)t_lib_key, (unsigned long long)n);
    }
    if (kind) {   // the twin without EarlyFragmentTests
        atomic_fetch_add(&g_pfb_early, 1);
        size_t ln = 0; int ls = 0, lk = 0; uint32_t *l = sites ? vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING,
                                                                    fl & ~(unsigned)VKA_PFB_EARLY, DMSH_VK_SPEC_ALPHA_FUNC, &ln, &ls, &lk, err, sizeof err) : NULL;
        VkShaderModule lm = VK_NULL_HANDLE;
        if (l) { c2.codeSize = ln * 4; c2.pCode = l; if (csm_fit(d, &c2, a, &lm)) lm = VK_NULL_HANDLE; free(l); }
        else if (!sites && csm_fit(d, ci, a, &lm)) lm = VK_NULL_HANDLE;   // (no feedback code in it: the late form is the module as it came)
        pthread_mutex_lock(&g_twmu);
        if (lm && g_ntw == g_twcap) { size_t nc = g_twcap ? 2 * g_twcap : 256; pfb_twin *n = realloc(g_tw, nc * sizeof *n); if (n) { g_tw = n; g_twcap = nc; } }
        int twin = lm && g_ntw < g_twcap;
        if (twin) { g_tw[g_ntw++] = (pfb_twin){*m, lm, kind}; lm = VK_NULL_HANDLE; }
        pthread_mutex_unlock(&g_twmu);
        if (!twin) {   // no twin: the module without the mode serves every pipeline (late tests: correct, slower)
            if (lm) g_dsm_next(d, lm, a);
            g_dsm_next(d, *m, a); *m = VK_NULL_HANDLE;
            if (!sites) return csm_fit(d, ci, a, m);
            uint32_t *w2 = vka_spv_pool_fb(ci->pCode, ci->codeSize / 4, DMSH_VK_SET_POOL, DMSH_VK_POOL_TEX_BINDING, VKA_POOL_FB_SET, VKA_POOL_FB_BINDING, fl & ~(unsigned)VKA_PFB_EARLY, DMSH_VK_SPEC_ALPHA_FUNC, &ln, &ls, &lk, err, sizeof err);
            if (!w2) return csm_fit(d, ci, a, m);
            c2.codeSize = ln * 4; c2.pCode = w2; r = csm_fit(d, &c2, a, m); free(w2);
        }
    }
    if (sites && (nm == 1 || !(nm & (nm - 1))))
        VLOG("texture pool reads: %llu modules report the pool IDs they read (%llu reads given the code, %llu pixel modules with early depth tests and a twin without, %llu refused; DM_VK_POOL_FB=0 off)",
             (unsigned long long)nm, (unsigned long long)atomic_load(&g_pfb_sites), (unsigned long long)atomic_load(&g_pfb_early), (unsigned long long)atomic_load(&g_pfb_blind));
    return r;
}
static void VKAPI_CALL dsm_pfb(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    VkShaderModule late = VK_NULL_HANDLE;
    if (m) { pthread_mutex_lock(&g_twmu);
             for (size_t i = 0; i < g_ntw; i++) if (g_tw[i].early == m) { late = g_tw[i].late; g_tw[i] = g_tw[--g_ntw]; break; }
             pthread_mutex_unlock(&g_twmu); }
    if (late) g_dsm_next(d, late, a);
    g_dsm_next(d, m, a);
}
void vka_shader_pfb_hook(void) {
    if (!vk.vkCreateShaderModule || vk.vkCreateShaderModule == csm_pfb || !vk.vkDestroyShaderModule) return;
    g_csm_next = vk.vkCreateShaderModule; vk.vkCreateShaderModule = csm_pfb;
    g_dsm_next = vk.vkDestroyShaderModule; vk.vkDestroyShaderModule = dsm_pfb;
}
VkShaderModule vka_shader_pfb_pick(VkShaderModule m, int a2c, int alpha_func) {
    if (!m) return m;
    VkShaderModule r = m;
    pthread_mutex_lock(&g_twmu);
    for (size_t i = 0; i < g_ntw; i++) if (g_tw[i].early == m) { if (a2c || (g_tw[i].kind == 2 && alpha_func)) r = g_tw[i].late; break; }
    pthread_mutex_unlock(&g_twmu);
    return r;
}
// Every subgroup shuffle as ShuffleXor by lane ^ index (vka_spv_shuffle_xor, from DroidPlay Core 8115593e): Qualcomm's shader compiler in its V@07xx drivers (the major
// version in driverVersion bits 12-21) crashes on OpGroupNonUniformShuffle while it builds a pipeline (libllvm-qgl.so, fault address 0x48; Adreno 650 at V@0746, Adreno
// 735 at V@0762), and builds the same module with the shuffle as ShuffleXor, which reads the same lane. V@0615 / V@0676 (730 / 740) and V@0800 and up build the shuffle.
// DM_VK_SHUFFLE_XOR (restart): default 1 on Qualcomm's own driver V@0700-0799, 0 elsewhere; 1 forces it on any driver (an A/B), 0 off. After every other rewrite
static int shuffle_xor_on(void) {
    static int v = -1;
    if (v < 0) { uint32_t ver = V.props.driverVersion >> 12 & 0x3ff;
                 v = VKA_ENV("DM_VK_SHUFFLE_XOR", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY && ver >= 700 && ver < 800) != 0;
                 if (v) VLOG("subgroup shuffles: made ShuffleXor by lane ^ index (driver %#x, V@%04u; DM_VK_SHUFFLE_XOR=0: as they are)", V.props.driverVersion, ver); }
    return v;
}
// Applied in lib_csm, so every library module and every variant made from one (retyped, claimed, fitted) takes it. NULL: the module as it is
static uint32_t *shuffle_xor(const VkShaderModuleCreateInfo *ci, size_t *on) {
    if (!shuffle_xor_on() || ci->codeSize < 20) return NULL;
    int ns = 0; char e[256] = ""; uint32_t *o = vka_spv_shuffle_xor(ci->pCode, ci->codeSize / 4, on, &ns, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("a module's shuffles left as they are, which this driver's compiler may crash on: %s", e); } return NULL; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("a module's %d shuffles made ShuffleXor (DM_VK_SHUFFLE_XOR)", ns);
    return o;
}
// A pixel shader's arithmetic into FragDepth keeps its rounding (vka_spv_precise_depth, from Banana Native v0.3.52 #590): a later EQUAL pass may compare that depth with
// one another shader computed, and a driver that fuses or reorders the multiply-adds of one and not the other fails the test. Only the scalar expression feeding a direct
// FragDepth store is decorated NoContraction (the guest's own separate instructions and explicit FMAs), so texture coordinates and colour math stay fast. Applied in
// lib_csm: every library module and variant, and libraries already on the phone, take it. NULL: nothing to decorate (no FragDepth store, or every result already exact)
static uint32_t *precise_depth(const VkShaderModuleCreateInfo *ci, size_t *on) {
    if (ci->codeSize < 20 || !VKA_ENV("DM_VK_PRECISE_DEPTH", 1)) return NULL;
    uint32_t *o = vka_spv_precise_depth(ci->pCode, ci->codeSize / 4, on);
    if (o) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("a pixel shader's arithmetic into FragDepth made NoContraction (%zu words more)", *on - ci->codeSize / 4); }
    return o;
}
// A device without 64-bit integers in shaders (shaderInt64 0: Qualcomm's driver on the Adreno 740 at 512.676, Kirby's Star-Crossed World upstream): a module that declares them only to
// make physical-storage-buffer pointers from two 32-bit words is rewritten without them, as SPIR-V 1.5 (vka_spv_no_int64, from Banana Native v0.3.52 #613), else the driver
// refuses every pipeline of it (-13). Last in lib_csm, after every variant is made from the library's words: what runs after it (the pool-read code, the pool fit) reads
// SPIR-V 1.4 interfaces. The feature is read once here (vka_dev.c enables every core feature the device has). NULL: the module as it is
static int g_int64 = -1;
static uint32_t *no_int64(const VkShaderModuleCreateInfo *ci, size_t *on) {
    if (g_int64 < 0) { VkPhysicalDeviceFeatures f = {0}; vk.vkGetPhysicalDeviceFeatures(V.pd, &f); g_int64 = f.shaderInt64 != 0; }
    if (g_int64 || ci->codeSize < 20 || !vka_spv_declares_int64(ci->pCode, ci->codeSize / 4)) return NULL;
    int changed = 0; char e[160] = ""; uint32_t *o = vka_spv_no_int64(ci->pCode, ci->codeSize / 4, on, &changed, e, sizeof e);
    if (o) { static _Atomic int n; if (!atomic_fetch_add(&n, 1)) VLOG("shaderInt64: none on this device: modules that use 64-bit integers only for buffer addresses are made without them, as SPIR-V 1.5"); }
    else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("a module uses 64-bit integers %s and the device has no shaderInt64: its pipelines are likely refused", e[0] ? e : "beyond buffer addresses"); }
    return o;
}
// A library module (or a variant made from one): the only modules the hook above rewrites
static VkResult lib_csm(uint64_t key, const VkShaderModuleCreateInfo *ci, VkShaderModule *m) {
    size_t sn = 0; uint32_t *sx = shuffle_xor(ci, &sn); VkShaderModuleCreateInfo c2, c3, c4;
    if (sx) { c2 = *ci; c2.codeSize = sn * 4; c2.pCode = sx; ci = &c2; }
    size_t pn = 0; uint32_t *px = precise_depth(ci, &pn);
    if (px) { c3 = *ci; c3.codeSize = pn * 4; c3.pCode = px; ci = &c3; }
    size_t ln = 0; uint32_t *lx = no_int64(ci, &ln);
    if (lx) { c4 = *ci; c4.codeSize = ln * 4; c4.pCode = lx; ci = &c4; }
    t_lib_mod = 1; t_lib_key = key; VkResult r = vk.vkCreateShaderModule(V.dev, ci, NULL, m); t_lib_mod = 0;
    free(sx); free(px); free(lx); return r;
}

// ---------- Shaders by key ----------
// lib: the library the shader was asked of (&g_ly_tag: the run-time layer); ch: a layer shader's entry hash, so an entry rebuilt otherwise is another shader (0 for a library's)
typedef struct { uint64_t key; vka_shader *sh; const vka_shlib *lib; uint64_t ch; } shent;
static shent *g_sh; static size_t g_shcap, g_shn;
static size_t hslot(uint64_t k, size_t cap) { return (size_t)((k * 0x9E3779B97F4A7C15ull) >> 17) & (cap - 1); }
static shent *sh_find(uint64_t key, const vka_shlib *L, uint64_t ch) {
    if (!g_shcap) return NULL;
    for (size_t i = hslot(key, g_shcap);; i = (i + 1) & (g_shcap - 1)) { if (!g_sh[i].sh) return NULL; if (g_sh[i].key == key && g_sh[i].lib == L && g_sh[i].ch == ch) return &g_sh[i]; }
}
static void sh_put(uint64_t key, const vka_shlib *L, uint64_t ch, vka_shader *s) {
    if (2 * (g_shn + 1) > g_shcap) {
        size_t nc = g_shcap ? 2 * g_shcap : 1024; shent *n = calloc(nc, sizeof *n);
        for (size_t i = 0; i < g_shcap; i++) if (g_sh[i].sh) { size_t j = hslot(g_sh[i].key, nc); while (n[j].sh) j = (j + 1) & (nc - 1); n[j] = g_sh[i]; }
        free(g_sh); g_sh = n; g_shcap = nc;
    }
    size_t j = hslot(key, g_shcap); while (g_sh[j].sh) j = (j + 1) & (g_shcap - 1);
    g_sh[j] = (shent){key, s, L, ch}; g_shn++;
}

static const char *stage_name(int s) { static const char *n[] = {"vertex", "tess control", "tess evaluation", "geometry", "fragment", "compute", "task", "mesh"}; return s >= 0 && s < 8 ? n[s] : "?"; }
// What the replay cannot run yet, decided once per shader: refused shaders keep their entry, so the draws that use them are skipped and counted
static const char *refusal(const vka_shlib *L, const dmsh_vk_entry *e) {
    if (e->flags & (DMSH_VK_F_NV_PASSTHROUGH | DMSH_VK_F_NV_VIEWPORT)) return "NV-only geometry passthrough / viewport mask (a library built before the gs_passthrough answer)";
    if (e->flags & DMSH_VK_F_INTERLOCK) return "fragment shader interlock";
    if (e->stage == DMSH_VK_STAGE_GS && !V.geom) return "a geometry shader on a device without geometryShader";
    if ((e->stage == DMSH_VK_STAGE_TCS || e->stage == DMSH_VK_STAGE_TES) && !V.tess) return "a tessellation shader on a device without tessellationShader";
    // Native mesh support or a validated compute/pulling variant of the same program.
    if (e->stage >= DMSH_VK_STAGE_TS && !V.mesh) {
        if (!(e->flags & DMSH_VK_F_MESH_FALLBACK) || !vka_shlib_module(L, e, DMSH_VK_MOD_MESH_COMPUTE))
            return "a task / mesh shader without a compute fallback in this library; update Prepare";
        uint64_t inv = (uint64_t)e->local[0] * e->local[1] * e->local[2];
        if (!inv || inv > V.props.limits.maxComputeWorkGroupInvocations) return "an emulated task / mesh workgroup larger than the compute limit";
        for (unsigned i=0;i<3;i++) if (e->local[i] > V.props.limits.maxComputeWorkGroupSize[i]) return "an emulated task / mesh workgroup dimension exceeds the compute limit";
    }
    if (e->stage == DMSH_VK_STAGE_TS && V.mesh && !V.task) return "a task shader on a device with mesh shaders but without taskShader";
    if (V.mesh && (e->stage == DMSH_VK_STAGE_TS || e->stage == DMSH_VK_STAGE_MS)) {   // the workgroup (the entry's local) within the device's limit
        uint64_t inv = (uint64_t)e->local[0] * e->local[1] * e->local[2];
        if (!inv || inv > (e->stage == DMSH_VK_STAGE_TS ? V.task_inv : V.mesh_inv)) return "a task / mesh workgroup larger than the device's (maxTaskWorkGroupInvocations / maxMeshWorkGroupInvocations)";
    }
    const dmsh_vk_bind *b = vka_shlib_binds(L, e);
    for (unsigned i = 0; i < e->bind_count; i++) if (b[i].kind == DMSH_VK_KIND_UNKNOWN) return "a binding the build could not place";
    return NULL;
}
// A module of a stage sg_plan runs as one lane (no subgroup operations there on this device, or a subgroup size the library is not right for that cannot be pinned) has them
// rewritten as subgroups of one invocation (vka_spv_subgroup_single; Qualcomm's Adreno 840 driver has them in fragment, compute, task and mesh shaders, not in the vertex pipeline's). Logged once per shader key; a module that cannot be rewritten is used as it is, with a red line
static int quad_reads(void) {   // a pixel shader's shuffles within the quad are read through quad operations (quad_shuffle)
    static int on = -1; if (on < 0) on = VKA_ENV("DM_VK_QUAD_SHUFFLE", 1) != 0;
    return on && (V.subgroup_ops & VK_SUBGROUP_FEATURE_QUAD_BIT) && (V.subgroup_stages & VK_SHADER_STAGE_FRAGMENT_BIT);
}
static void single_lane(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage < 0 || stage > 7 || !g_sg_one[stage]) return;   // sg_plan
    // A pixel shader whose subgroup operations only fetch values from other lanes (Maxwell's derivatives) is right at any size of 32 lanes or more: one-lane subgroups would
    // make each of its derivatives 0, and Qualcomm 512.676 refuses the pipeline of such a module (Tears of the Kingdom's decal shader 47c130d66c3c7d98; Banana b01d0f94).
    // quad_shuffle reads them
    if (stage == DMSH_VK_STAGE_FS && quad_reads() && V.subgroup_min >= 32 && vka_spv_only_shuffles(*w, *nb / 4)) return;
    // A task or mesh workgroup uses its subgroup operations across the workgroup (output counts, compaction): one-lane subgroups give it wrong results. The Adreno 840's
    // driver has them in both stages at its fixed 64 (subgroupSupportedStages 0xf0), so this is a device the library was not made for
    if (stage >= DMSH_VK_STAGE_TS) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("%s shader %016llx: its subgroup operations run as one lane (the device's subgroups in this stage do not fit the library): its output is likely wrong", stage == DMSH_VK_STAGE_TS ? "task" : "mesh", (unsigned long long)key); }
    size_t on = 0; int ch = 0; char e[256] = ""; uint32_t *o = vka_spv_subgroup_single(*w, *nb / 4, &on, &ch, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: subgroup operations in a stage without them not rewritten: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("shader %016llx: subgroup operations rewritten as one-invocation subgroups (%s)", (unsigned long long)key,
                                                            stage == DMSH_VK_STAGE_GS && V.driver_id == VK_DRIVER_ID_MESA_TURNIP ? "Turnip's geometry stage (DM_VK_SUBGROUP_GS)" : V.subgroup_stages & g_stage_bit[stage] ? "the device's subgroup size in this stage is not the library's and cannot be pinned" : "the device has none in this stage");
    free(*w); *w = o; *nb = on * 4;
}
// Shuffles of lane (lane & -32) | k as two constant-lane broadcasts (vka_spv_shuffle_halves): Turnip has no arbitrary-index shuffle and ir3 makes each such shuffle a loop of
// up to 32 rotates, the translator's form of Maxwell's SHFL.IDX of lane k on the library's 64-lane subgroups (Ocarina of Time's foliage mesh programs, 32 in a row each:
// their compute fallback 51.8 → 20.0 ms of a Kokiri frame on the Adreno 830). Only in a stage whose subgroups are 64 lanes (fixed, or pinned by sg_plan) and that keeps them
// (not one-lane, single_lane). DM_VK_SHUFFLE_HALVES (restart): default 1 on VK_DRIVER_ID_MESA_TURNIP, 0 on other drivers (Qualcomm's shuffles natively); 0 / 1 to choose
static void shuffle_halves(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage < 0 || stage > 7 || g_sg_one[stage]) return;
    static int on = -1; if (on < 0) on = VKA_ENV("DM_VK_SHUFFLE_HALVES", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) != 0;
    uint32_t sg = g_sg_pin[stage] ? g_sg_pin[stage] : V.subgroup_min == V.subgroup_max ? V.subgroup_size : 0;
    if (!on || sg != 64) return;
    size_t on_w = 0; int ns = 0; char e[256] = ""; uint32_t *o = vka_spv_shuffle_halves(*w, *nb / 4, &on_w, &ns, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx: lane-of-half shuffles not rewritten: %s", (unsigned long long)key, e); } return; }
    static _Atomic int nm, nsites; int m = atomic_fetch_add(&nm, 1) + 1, t = atomic_fetch_add(&nsites, ns) + ns;
    if (m <= 4 || !(m & (m - 1))) VLOG("shader %016llx: %d shuffles of a lane of the invocation's 32-lane half rewritten as broadcasts (DM_VK_SHUFFLE_HALVES; %d modules, %d shuffles so far)",
                                       (unsigned long long)key, ns, m, t);
    free(*w); *w = o; *nb = on_w * 4;
}
// A pixel shader's shuffles within the quad (Maxwell's derivatives) read through quad operations, in which helper invocations take part (vka_spv_quad_shuffle). After
// single_lane, which leaves no shuffle where the stage runs as one lane (but in a pixel shader with nothing else). DM_VK_QUAD_SHUFFLE=0 (restart): as built. Logged for the first few shaders
static void quad_shuffle(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage != DMSH_VK_STAGE_FS || !quad_reads()) return;
    size_t on_w = 0; int ch = 0; char e[256] = ""; uint32_t *o = vka_spv_quad_shuffle(*w, *nb / 4, &on_w, &ch, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: shuffles within the quad not read through quad operations: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: shuffles within the quad read through quad operations (helper invocations take part; DM_VK_QUAD_SHUFFLE=0: as built)", (unsigned long long)key);
    free(*w); *w = o; *nb = on_w * 4;
}
// A geometry shader that may emit nothing for a primitive emits a degenerate one instead (vka_spv_gs_fill: Qualcomm's driver stops the GPU when the binning and rendering
// passes of Adreno's tiled rendering disagree on what such a shader emitted; Banana Native 0749171c, Donkey Kong Bananza's terrain). DM_VK_GS_FILL (restart): default 1
// on Adreno drivers (Qualcomm's, Turnip), 0 elsewhere; 0 / 1 to choose. Applied after the one-lane subgroup rewrite, before the memory write claim. Logged for the first few
static void gs_fill(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage != DMSH_VK_STAGE_GS) return;
    int adreno = V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY || V.driver_id == VK_DRIVER_ID_MESA_TURNIP;
    if (!VKA_ENV("DM_VK_GS_FILL", adreno)) return;
    size_t on = 0; char e[256] = ""; uint32_t *o = vka_spv_gs_fill(*w, *nb / 4, &on, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx: not made to emit a primitive where it emits none: %s", (unsigned long long)key, e); } return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("geometry shader %016llx: emits a degenerate primitive where it would emit none (DM_VK_GS_FILL)", (unsigned long long)key);
    free(*w); *w = o; *nb = on * 4;
}
// DM_VK_SPV_OVERRIDE=<folder> (a diagnostic, android/TESTING.md): <folder>/<key>_<variant>.spv, when it is there, is that module's SPIR-V instead of the library's (a shader
// rewritten to show its inputs, say, in nxreplay). Logged once per module; the interface (locations, bindings) must stay the library's, which the pipeline layout follows
static uint32_t *spv_override(uint64_t key, unsigned variant, size_t *nb) {
    const char *d = getenv("DM_VK_SPV_OVERRIDE");
    if (!d || !*d) return NULL;
    char p[1100]; snprintf(p, sizeof p, "%s/%016llx_%u.spv", d, (unsigned long long)key, variant);
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = n >= 20 && n % 4 == 0 ? malloc((size_t)n) : NULL;
    if (w && fread(w, 1, (size_t)n, f) != (size_t)n) { free(w); w = NULL; }
    fclose(f);
    if (!w || w[0] != 0x07230203u) { VRED("DM_VK_SPV_OVERRIDE: %s is not a SPIR-V module: the library's is used", p); free(w); return NULL; }
    VLOG("DM_VK_SPV_OVERRIDE: shader %016llx variant %u from %s (%ld bytes)", (unsigned long long)key, variant, p, n);
    *nb = (size_t)n; return w;
}
// The byte offset of the primitive count in an emulated mesh shader's group structure: the last member of the element of the runtime array in the block at the
// fallback's output binding (DMSH_VK_MESH_OUT; vk_android_mesh.py appends the count after the outputs), read off the pulling vertex module's OpMemberDecorate
// Offset. -1 when the module does not have that shape (vka_mesh.inc then leaves the batch uncompacted)
static int mesh_count_offset(const uint32_t *w, size_t nw) {
    if (nw < 5) return -1;
    uint32_t var = 0, ptr = 0, block = 0, rta = 0, group = 0, last = UINT32_MAX;
    for (int pass = 0; pass < 4; pass++)
        for (size_t i = 5; i < nw;) {
            uint32_t op = w[i] & 0xffff, n = w[i] >> 16; if (!n || i + n > nw) return -1;
            const uint32_t *x = w + i;
            if (pass == 0 && op == 71 && n >= 4 && x[2] == 33 && x[3] == DMSH_VK_MESH_OUT) var = x[1];                      // OpDecorate Binding
            else if (pass == 1 && op == 59 && n >= 4 && x[2] == var) ptr = x[1];                                            // OpVariable
            else if (pass == 2 && op == 32 && n >= 4 && x[1] == ptr) block = x[3];                                          // OpTypePointer
            else if (pass == 3 && op == 30 && n >= 3 && x[1] == block) rta = x[2];                                          // OpTypeStruct: member 0
            i += n;
        }
    for (size_t i = 5; i < nw && rta;) { uint32_t n = w[i] >> 16; if (!n) return -1; if ((w[i] & 0xffff) == 29 && w[i + 1] == rta) group = w[i + 2]; i += n; }   // OpTypeRuntimeArray
    for (size_t i = 5; i < nw && group;) { uint32_t n = w[i] >> 16; if (!n) return -1; if ((w[i] & 0xffff) == 30 && w[i + 1] == group) last = n - 3; i += n; }   // members - 1
    if (last == UINT32_MAX) return -1;
    for (size_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16; if (!n) return -1;
        if ((w[i] & 0xffff) == 72 && n >= 5 && w[i + 1] == group && w[i + 2] == last && w[i + 3] == 35) return (int)w[i + 4];   // OpMemberDecorate Offset
        i += n;
    }
    return -1;
}
// DM_VK_MESH_EXACT=0 (live: modules made from now on; default 1): the compute form of a task / mesh program keeps the driver's float contraction and reassociation, as
// before. With 1 every float arithmetic result of it is NoContraction (vka_spv_exact_float): a depth prepass and its EQUAL colour pass then compute the same bits, so
// the sky the game draws between them does not show through (Ocarina of Time's white grass tips on Turnip)
static void mesh_exact(uint64_t key, uint32_t **w, size_t *nb) {
    if (!VKA_ENV("DM_VK_MESH_EXACT", 1)) return;
    size_t on = 0; int ns = 0; char e[256] = ""; uint32_t *o = vka_spv_exact_float(*w, *nb / 4, &on, &ns, e, sizeof e);
    if (!o) { if (e[0]) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 4) VRED("mesh compute form %016llx: float results not made exact (%s)", (unsigned long long)key, e); } return; }
    static _Atomic int nm; static _Atomic long long nr_all; long long all = atomic_fetch_add(&nr_all, ns) + ns; int k = atomic_fetch_add(&nm, 1) + 1;
    if (k == 1 || k % 64 == 0) VLOG("mesh compute forms with every float result NoContraction (DM_VK_MESH_EXACT): %d modules, %lld results so far (%016llx: %d)", k, all, (unsigned long long)key, ns);
    free(*w); *w = o; *nb = on * 4;
}
static void mesh_fragment(const dmsh_vk_entry *e, uint32_t **w, size_t *nb) {
    if (!V.mesh && e->stage == DMSH_VK_STAGE_FS && (e->flags & DMSH_VK_F_MESH_PRIM)) {
        size_t nw = *nb / 4, on = 0;
        if (vka_spv_mesh_fragment(*w, &nw)) *nb = nw * 4;
        uint32_t *o = vka_spv_mesh_primitive_id(*w, *nb / 4, DMSH_VK_MESH_PRIMITIVE_ID_LOCATION, &on);   // (the compute fallback's primitive ID)
        if (o) { free(*w); *w = o; *nb = on * 4; }
    }
}
// The library's raw global memory table searches made to start from the page map after the table (vka_gmpage.h; vka_draw.c gmem_map carries it while
// DM_VK_GMEM_PAGE_KB is on). A module with no search is left as it is; one with a search not of the library's form too (said once)
#include "vka_auto.h"   // vka_qcom_old
#include "vka_gmpage.h"
int vka_gmem_page_shift(void); uint32_t vka_gmem_page_base(void);
static void gm_page(uint64_t key, uint32_t **w, size_t *nb) {
    int sh = vka_gmem_page_shift(); if (!sh) return;
    size_t on = 0; int nl = 0; uint32_t *o = vka_gmpage_spv(*w, *nb / 4, vka_gmem_page_base(), sh, &on, &nl);
    if (!o) { if (nl < 0) { static _Atomic int said; if (!atomic_exchange(&said, 1)) VRED("shader %016llx: a raw global memory table search not of the library's form: it searches without the page map", (unsigned long long)key); } return; }
    static _Atomic int nm; static _Atomic long long nla; long long all = atomic_fetch_add(&nla, nl) + nl; int k = atomic_fetch_add(&nm, 1) + 1;
    if (k == 1 || k % 256 == 0) VLOG("raw global memory: %d modules' table searches start from the page map (%lld searches; %016llx: %d)", k, all, (unsigned long long)key, nl);
    free(*w); *w = o; *nb = on * 4;
}
// DM_VK_FSUM=0 (live: modules made from now on; default 1): a compute shader's float atomic adds to a subgroup-uniform word stay one compare-and-swap loop per
// invocation, as before. With 1 the subgroup sums its values and one invocation makes the add (vka_fsum.h); needs the device's subgroup arithmetic in compute
#include "vka_fsum.h"
static void fsum(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    if (stage != DMSH_VK_STAGE_CS || !VKA_ENV("DM_VK_FSUM", 1)) return;
    VkSubgroupFeatureFlags need = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;
    if ((V.subgroup_ops & need) != need || !(V.subgroup_stages & VK_SHADER_STAGE_COMPUTE_BIT)) return;
    size_t on = 0; int nc = 0; uint32_t *o = vka_fsum_spv(*w, *nb / 4, &on, &nc);
    if (!o) return;
    static _Atomic int nm; static _Atomic long long nca; long long all = atomic_fetch_add(&nca, nc) + nc; int k = atomic_fetch_add(&nm, 1) + 1;
    if (k <= 4 || k % 64 == 0) VLOG("float atomic adds summed across the subgroup first (DM_VK_FSUM): %d modules, %lld calls so far (%016llx: %d)", k, all, (unsigned long long)key, nc);
    free(*w); *w = o; *nb = on * 4;
}
// DM_VK_ISUM=<rounds> (live: modules made from now on; 0 off): a compute shader's integer atomic adds to workgroup memory whose old value nothing reads are grouped
// by address across the subgroup, one add per address in each of up to <rounds> rounds, the rest as before (vka_isum.h); needs the device's subgroup arithmetic
// and ballot in compute
#include "vka_isum.h"
#include "vka_foutcomp.h"
static void isum(uint64_t key, int stage, uint32_t **w, size_t *nb) {
    int rounds = stage == DMSH_VK_STAGE_CS ? (int)VKA_ENV("DM_VK_ISUM", 0) : 0;
    if (rounds <= 0) return;
    VkSubgroupFeatureFlags need = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
    if ((V.subgroup_ops & need) != need || !(V.subgroup_stages & VK_SHADER_STAGE_COMPUTE_BIT)) return;
    size_t on = 0; int ns = 0; uint32_t *o = vka_isum_spv(*w, *nb / 4, rounds, &on, &ns);
    if (!o) return;
    static _Atomic int nm; static _Atomic long long nsa; long long all = atomic_fetch_add(&nsa, ns) + ns; int k = atomic_fetch_add(&nm, 1) + 1;
    if (k <= 4 || k % 64 == 0) VLOG("workgroup integer adds grouped by address across the subgroup (DM_VK_ISUM=%d): %d modules, %lld adds so far (%016llx: %d)", rounds, k, all, (unsigned long long)key, ns);
    free(*w); *w = o; *nb = on * 4;
}
// Two repairs of a compute module's own code, before the other rewrites (both from Banana Native, MIT):
// - Workgroup barriers some lanes never reach (1c64793b): a reduction whose lanes return between rounds is fine on the Switch's GPU, which counts retired lanes out of a barrier;
//   Vulkan leaves it undefined and Adreno waits for ever or reads half-written shared memory (Mario Tennis Fever). Every lane reaches every barrier, the retired ones'
//   work skipped (vka_spv_reduction_barriers). DM_VK_REDUCE_BARRIERS=0 (live: modules made from now on): as built
// - Huge compute shaders on Qualcomm's driver before 512.800 (1d98fac4): its compiler never comes back from thousands of if-blocks that assign one value each; those become
//   OpSelect (vka_spv_local_selects). DM_VK_LOCAL_SELECTS=0 / 1 (live): never / for every driver; the size limit stays (256 KiB of SPIR-V)
// And one request: round-robin wave scheduling (vka_spv_cs_fair). The Switch's GPU lets every resident workgroup of a dispatch make progress; Turnip does so only for a
//   shader that asks, and Resident Evil Requiem's persistent queue shaders lost the GPU without it (waves polling a counter kept the 1-2 workgroups that would decrement it
//   from running). DM_VK_CS_FAIR=0 / 1 (live: modules made from now on): never / for every driver; default on Turnip only (others ignore the request)
static void cs_repair(uint64_t key, const dmsh_vk_entry *e, uint32_t **w, size_t *nb) {
    if (e->stage != DMSH_VK_STAGE_CS) return;
    size_t on = 0; uint32_t *o;
    if (*nb >= 256 * 1024 && VKA_ENV("DM_VK_LOCAL_SELECTS", vka_qcom_old(V.driver_id, V.props.driverVersion)) && (o = vka_spv_local_selects(*w, *nb / 4, &on))) {
        VLOG("compute shader %016llx: if-blocks that assign one value made selects (%zu -> %zu words; DM_VK_LOCAL_SELECTS)", (unsigned long long)key, *nb / 4, on);
        free(*w); *w = o; *nb = on * 4;
    }
    if (e->shared && VKA_ENV("DM_VK_REDUCE_BARRIERS", 1) && (o = vka_spv_reduction_barriers(*w, *nb / 4, &on))) {
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("compute shader %016llx: lanes that return between workgroup barriers now reach them all (DM_VK_REDUCE_BARRIERS)", (unsigned long long)key);
        free(*w); *w = o; *nb = on * 4;
    }
    if (VKA_ENV("DM_VK_CS_FAIR", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) && (o = vka_spv_cs_fair(*w, *nb / 4, &on))) {
        static _Atomic int n; if (!atomic_fetch_add(&n, 1)) VLOG("compute shaders ask for round-robin wave scheduling, so every resident workgroup makes progress (DM_VK_CS_FAIR; first %016llx)", (unsigned long long)key);
        free(*w); *w = o; *nb = on * 4;
    }
}
// ---------- Compute workgroups over the device's limit ----------
// vka_cssplit.h: a compute program whose workgroup has more invocations than the device takes (1,024 against a Mali's 512) runs in parts where its invocations neither wait
// for each other nor share workgroup memory; any other is made whole where the driver says a core holds it, else not made and its dispatches are skipped, as a program over
// the shared memory limit (vka_pso.c cs_obtain). DM_VK_CS_GROUP_OVER (restart, diagnostic): 1 = a program that cannot be cut is handed to the driver as it is, 2 = every one
// is, as before 2026-12-27.
// DM_VK_CS_GROUP_MAX=<n> (restart, diagnostic): the limit taken as n where the device's is higher, to run the parts on a phone that does not need them
#include "vka_cssplit.h"
static uint32_t cs_group_max(void) {
    static uint32_t v; uint32_t m = __atomic_load_n(&v, __ATOMIC_RELAXED);
    if (!m) {
        m = V.props.limits.maxComputeWorkGroupInvocations; uint32_t e = (uint32_t)VKA_ENV("DM_VK_CS_GROUP_MAX", 0);
        if (e && e < m) { VLOG("compute workgroups: taken as at most %u invocations, the device's limit is %u (DM_VK_CS_GROUP_MAX)", e, m); m = e; }
        if (!m) m = 128;   // (the least Vulkan allows)
        __atomic_store_n(&v, m, __ATOMIC_RELAXED);
    }
    return m;
}
static uint32_t cs_cut(const dmsh_vk_entry *e, int *axis) {   // vkcs_parts of a compute entry on this device
    if (VKA_ENV("DM_VK_CS_GROUP_OVER", 0) >= 2) { *axis = 0; return 1; }
    uint32_t l[3] = {e->local[0], e->local[1], e->local[2]};
    return vkcs_parts(l, cs_group_max(), V.props.limits.maxComputeWorkGroupSize, axis);
}
static int cs_over(const dmsh_vk_entry *e) { int a; return e->stage == DMSH_VK_STAGE_CS && cs_cut(e, &a) != 1; }
// The library's words of a compute module made one of its workgroup's parts. 1: cut; 0: left (it fits, or *why). Before every other rewrite, so that
// vka_shader_cs_parts, which asks with the same words, gets the same answer as the module made
static int cs_split(const vka_shlib *L, const dmsh_vk_entry *e, uint32_t **w, size_t *nb, const char **why) {
    *why = NULL; int axis; uint32_t n = e->stage == DMSH_VK_STAGE_CS ? cs_cut(e, &axis) : 1;
    if (n == 1) return 0;
    if (!n) { *why = "no cut of its last dimension fits the device"; return 0; }
    const dmsh_vk_bind *b = vka_shlib_binds(L, e);
    for (unsigned i = 0; i < e->bind_count; i++) if (b[i].kind == DMSH_VK_KIND_SHARED_SPILL) { *why = "its shared memory is in the spill buffer"; return 0; }
    size_t on = 0; uint32_t *o = vkcs_split(*w, *nb / 4, n, axis, &on, why);
    if (!o) return 0;
    free(*w); *w = o; *nb = on * 4; return 1;
}
// Whether a compute program's workgroups are interchangeable (vka_spvpatch.c vka_spv_cs_free_groups), from its base module, once (vka_draw.c "Workgroups of a work queue")
int vka_shader_cs_free_groups(vka_shader *s) {
    int had = __atomic_load_n(&s->cs_free, __ATOMIC_ACQUIRE);
    if (had) return had - 1;
    char err[256] = ""; size_t nb = 0;
    const dmsh_vk_module *m = s->e->stage == DMSH_VK_STAGE_CS ? vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE) : NULL;
    uint32_t *w = m ? spv_override(s->key, DMSH_VK_MOD_BASE, &nb) : NULL; if (!w && m) w = vka_shlib_spirv(s->lib, m, &nb, err, sizeof err);
    int r = w ? vka_spv_cs_free_groups(w, nb / 4) : 0;
    free(w);
    __atomic_store_n(&s->cs_free, r + 1, __ATOMIC_RELEASE);
    if (r) { static _Atomic int n; int k = atomic_fetch_add(&n, 1) + 1; if (k <= 16 || !(k & (k - 1)))
        VLOG("compute program %016llx: its workgroups are interchangeable (no grid builtin, a loop around memory atomics: a work queue; %d programs so far)", (unsigned long long)s->key, k); }
    return r;
}
uint32_t vka_shader_cs_parts(vka_shader *s, uint32_t *step, const char **why) {
    *step = 0; *why = NULL;
    if (!cs_over(s->e)) return 1;
    int axis; uint32_t n = cs_cut(s->e, &axis), had = __atomic_load_n(&s->cs_parts, __ATOMIC_ACQUIRE);
    if (n) *step = s->e->local[axis] / n;
    if (had) { *why = s->cs_why; return had - 1; }
    char err[256] = ""; const char *no = NULL; size_t nb = 0; int over = (int)VKA_ENV("DM_VK_CS_GROUP_OVER", 0);
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    uint32_t *w = spv_override(s->key, DMSH_VK_MOD_BASE, &nb); if (!w && m) w = vka_shlib_spirv(s->lib, m, &nb, err, sizeof err);
    uint32_t r = w && cs_split(s->lib, s->e, &w, &nb, &no) ? n : over ? 1 : 0;
    if (!w) no = "its module was not read";
    free(w);
    if (r != 1) *why = s->cs_why = no;   // (a constant string, the same from every thread that gets here first)
    uint32_t none = 0;
    if (!__atomic_compare_exchange_n(&s->cs_parts, &none, r + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return none - 1;   // (another thread's answer, the same)
    unsigned lx = s->e->local[0], ly = s->e->local[1], lz = s->e->local[2];
    static _Atomic int nc, nr;
    if (r > 1) { int k = atomic_fetch_add(&nc, 1) + 1; if (k <= 8 || !(k & (k - 1)))
        VLOG("compute program %016llx: a workgroup of %ux%ux%u is over the device's %u invocations: dispatched in %u parts (%d programs so far)", (unsigned long long)s->key, lx, ly, lz, cs_group_max(), r, k); }
    else if (r) { int k = atomic_fetch_add(&nr, 1) + 1; if (k <= 16 || !(k & (k - 1)))
        VRED("compute program %016llx: a workgroup of %ux%ux%u is over the device's %u invocations and cannot be cut (%s): handed to the driver as it is (DM_VK_CS_GROUP_OVER; %d programs so far)", (unsigned long long)s->key,
             lx, ly, lz, cs_group_max(), no, k); }
    return r;
}
// A library module's SPIR-V as its pipelines get it, before lib_csm (spv_module; vka_shader_img_gfx_module retypes these words). NULL: err says why
static uint32_t *spv_words(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, uint64_t key, size_t *nbo, char *err, size_t errn, int dual) {
    size_t nb = 0; uint32_t *w = spv_override(key, m->variant, &nb);
    if (!w) w = vka_shlib_spirv(L, m, &nb, err, errn);
    if (!w) return NULL;
    if (m->variant == DMSH_VK_MOD_BASE && !dual) { const char *no; cs_split(L, e, &w, &nb, &no); }   // (left where it cannot be cut: vka_shader_cs_parts keeps that one from a pipeline)
    if (dual) {   // the dual-source module derived from the base one (vka_shader_module)
        size_t on = 0; uint32_t *o = vka_spv_dual_source(w, nb / 4, &on, err, errn);
        free(w); if (!o) return NULL;
        w = o; nb = on * 4;
    }
    mesh_fragment(e, &w, &nb);
    cs_repair(key, e, &w, &nb);
    int stage = m->variant == DMSH_VK_MOD_MESH_COMPUTE ? DMSH_VK_STAGE_CS : m->variant == DMSH_VK_MOD_MESH_VERTEX ? DMSH_VK_STAGE_VS : e->stage;
    if (e->flags & DMSH_VK_F_SUBGROUP) { single_lane(key, stage, &w, &nb); shuffle_halves(key, stage, &w, &nb); quad_shuffle(key, stage, &w, &nb); }
    gs_fill(key, stage, &w, &nb);
    if (m->variant == DMSH_VK_MOD_MESH_COMPUTE) mesh_exact(key, &w, &nb);
    gm_page(key, &w, &nb);
    fsum(key, stage, &w, &nb);
    isum(key, stage, &w, &nb);
    *nbo = nb; return w;
}
static VkShaderModule spv_module(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, uint64_t key, const char **why, char *err, size_t errn, int dual) {
    size_t nb = 0; uint32_t *w = spv_words(L, e, m, key, &nb, err, errn, dual);
    if (!w) { *why = err; return VK_NULL_HANDLE; }
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nb, .pCode = w};
    VkShaderModule mod = VK_NULL_HANDLE; VkResult r = lib_csm(key, &ci, &mod);
    free(w);
    if (r) { snprintf(err, errn, "vkCreateShaderModule %d (variant %u of %016llx)", r, m->variant, (unsigned long long)key); *why = err; return VK_NULL_HANDLE; }
    return mod;
}
// ---------- Idle modules given back ----------
// A module is needed only while pipelines are made from it (Vulkan lets it be destroyed once they exist), but the getters below kept every module the run made for the
// process, and drivers keep each module's SPIR-V until it is destroyed (Mesa's vk_shader_module copies pCode). Found 2026-12-08 on PanVK (Mali-G68, Zelda at the title,
// DM_VK_HEAP_TRACE): 239.5 MiB of the process's malloc, in 2191 blocks, made inside vkCreateShaderModule (about 1,640 modules and their pixel twins, vka_shader_pfb_pick),
// nearly all for pipelines made long before (the prewarm). A thread (mod_trim) gives back the modules of shaders no pipeline asked for in DM_VK_MOD_IDLE_S seconds
// (default 30; 0 keeps them all, as before); a pipeline that needs one later makes it again from the library (the same words, so the pipeline cache still hits).
// Whoever takes a module from a getter pins its shaders until its pipeline is made (vka_pso.c): the trim gives back nothing of a pinned shader, and a shader is pinned
// and trimmed under one lock, so a getter after the pin finds the modules there or makes them again. (A first version held one shared lock over every pipeline being
// made and trimmed only when no one held it: with a cold pipeline cache the prewarm's four threads always held it, and nothing was given back in 90 s on the Redmi.)
// The pipeline library parts are keyed by a module's identity, not its handle (vka_pso.c pstate.mid): a handle the driver reuses for another module cannot name an old part
void vka_shader_hold(vka_shader *const *sh, int n) {
    pthread_mutex_lock(&g_mu); for (int i = 0; i < n; i++) if (sh[i]) sh[i]->pins++; pthread_mutex_unlock(&g_mu);
}
void vka_shader_release(vka_shader *const *sh, int n) {
    pthread_mutex_lock(&g_mu); for (int i = 0; i < n; i++) if (sh[i] && sh[i]->pins > 0) sh[i]->pins--; pthread_mutex_unlock(&g_mu);
}
static uint32_t mod_clock(void) { return (uint32_t)(now_ns() / 1000000000ull) + 1; }
static void mod_note(vka_shader *s) { __atomic_store_n(&s->mod_used, mod_clock(), __ATOMIC_RELAXED); }
VkShaderModule vka_shader_module(vka_shader *s, int variant) {
    if (variant < 0 || variant > DMSH_VK_MOD_MAX) return VK_NULL_HANDLE;
    mod_note(s);
    if (s->mods[variant]) return s->mods[variant];
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, variant);
    int dual = 0;   // a dual-source module the library lacks, derived from the base one (vka_shader_dual)
    if (!m && variant == DMSH_VK_MOD_DUAL && !s->dual_bad && s->e->stage == DMSH_VK_STAGE_FS && s->e->fout_mask == 3) { m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE); dual = 1; }
    if (!m) return VK_NULL_HANDLE;
    const char *why = NULL; char err[256];
    VkShaderModule mod = spv_module(s->lib, s->e, m, s->key, &why, err, sizeof err, dual);
    if (!mod && dual) { s->dual_bad = 1; VRED("pixel shader %016llx: no dual-source module derived from its base one: %s; the second blend source reads as zero", (unsigned long long)s->key, why); return VK_NULL_HANDLE; }
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx variant %d: %s", (unsigned long long)s->key, variant, why); return VK_NULL_HANDLE; }
    if (dual) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: dual-source module derived from its base one (output 1 at Location 0, Index 1; the library has none)", (unsigned long long)s->key); }
    pthread_mutex_lock(&g_mu);
    if (s->mods[variant]) { pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); return s->mods[variant]; }
    s->mods[variant] = mod;
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// A vertex shader for joined draws (vka_draw.c "Joined draws"): a shader of its own with s's key, entry and bindings, in no table, whose base module is s's rewritten by
// vka_join.h. Its module is kept (the idle trim walks the table only): one per set of moved buffers a run of draws used, so few. A refusal is kept too, as a bad one
#include "vka_join.h"
vka_shader *vka_shader_join(vka_shader *s, const uint32_t *bind, int nb) {
    if (!s || !s->e || s->e->stage != DMSH_VK_STAGE_VS || s->join_n || nb < 1 || nb > VKA_JOIN_BUFS) return NULL;
    pthread_mutex_lock(&g_mu);
    for (vka_shader *v = s->joins; v; v = v->joins) if (v->join_n == nb && !memcmp(v->join_b, bind, (size_t)nb * 4)) { pthread_mutex_unlock(&g_mu); return v->bad ? NULL : v; }
    pthread_mutex_unlock(&g_mu);
    vka_shader *v = calloc(1, sizeof *v); if (!v) return NULL;
    v->key = s->key; v->e = s->e; v->b = s->b; v->lib = s->lib; v->c1 = s->c1; v->c1_len = s->c1_len; v->join_n = nb; memcpy(v->join_b, bind, (size_t)nb * 4); mod_note(v);
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    const char *why = NULL; char err[256] = ""; size_t nw = 0, on = 0; vka_join_info in; memset(&in, 0, sizeof in);
    uint32_t *w = m ? spv_words(s->lib, s->e, m, s->key, &nw, err, sizeof err, 0) : NULL; if (m && !w) why = err;
    uint32_t *o = w ? vka_join_spv(w, nw / 4, bind, nb, &on, &in, &why) : NULL;
    if (o) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
        VkResult r = lib_csm(s->key, &ci, &v->mods[DMSH_VK_MOD_BASE]); if (r) { v->mods[DMSH_VK_MOD_BASE] = VK_NULL_HANDLE; snprintf(err, sizeof err, "vkCreateShaderModule %d", r); why = err; }
    }
    memcpy(v->join_need, in.need, sizeof v->join_need); v->bad = !v->mods[DMSH_VK_MOD_BASE];
    static _Atomic int n; int k = atomic_fetch_add(&n, 1);
    if (k < 8 || !(k & 63)) VLOG("joined draws: vertex shader %016llx with %d uniform buffer%s read per instance: %s (%d rows up front, %d computed; %d shaders so far)", (unsigned long long)s->key, nb, nb > 1 ? "s" : "",
                                 v->bad ? why ? why : "no module" : "made", in.rows, in.dyn, k + 1);
    free(w); free(o);
    pthread_mutex_lock(&g_mu); v->joins = s->joins; s->joins = v; pthread_mutex_unlock(&g_mu);   // (made by one thread, vk-psopt: no other makes the same one meanwhile)
    return v->bad ? NULL : v;
}
// A geometry shader that writes memory, with those writes made by one run per primitive (vka_spv_gs_claim: the Adreno 840 runs a geometry shader several times for each
// primitive, each run writing memory). out NULL: only counts them. Made from the base module after the one-invocation subgroup rewrite
static int gs_words(vka_shader *s, uint32_t **out, size_t *on, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? vka_shlib_spirv(s->lib, m, &nb, err, errn) : NULL;
    if (!w) return -1;
    if (s->e->flags & DMSH_VK_F_SUBGROUP) single_lane(s->key, s->e->stage, &w, &nb);
    gs_fill(s->key, s->e->stage, &w, &nb);
    int r = vka_spv_gs_claim(w, nb / 4, VKA_GS_CLAIM_BINDING, out, on, err, errn);
    free(w); return r;
}
VkShaderModule vka_shader_gs_module(vka_shader *s) {
    if (s->gs_fx <= 0) return VK_NULL_HANDLE;
    mod_note(s);
    if (s->gs_claim) return s->gs_claim;
    uint32_t *o = NULL; size_t on = 0; char err[256] = ""; VkShaderModule mod = VK_NULL_HANDLE;
    if (gs_words(s, &o, &on, err, sizeof err) > 0 && o) {
        VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
        VkResult r = lib_csm(s->key, &ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; }
    }
    free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("geometry shader %016llx: module with the claim not made: %s", (unsigned long long)s->key, err); return VK_NULL_HANDLE; }
    pthread_mutex_lock(&g_mu);
    if (s->gs_claim) { pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); return s->gs_claim; }
    s->gs_claim = mod;
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// A pixel shader whose only effect is its colour outputs (vka_spvpatch.h vka_spv_fs_inert), read once from its base module's code as the pipelines get it (the override,
// the mesh fragment rewrite and the one-lane subgroup rewrite applied, as spv_module does): 1 always, 2 with the alpha test off, 0 not or unreadable
int vka_shader_fs_inert(vka_shader *s) {
    if (!s || !s->e || s->e->stage != DMSH_VK_STAGE_FS) return 0;
    int k = __atomic_load_n(&s->fs_inert, __ATOMIC_RELAXED);
    if (k) return k - 1;
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    char err[256]; size_t nb = 0; uint32_t *w = m ? spv_override(s->key, m->variant, &nb) : NULL;
    if (!w && m) w = vka_shlib_spirv(s->lib, m, &nb, err, sizeof err);
    int r = 0;
    if (w) {
        mesh_fragment(s->e, &w, &nb);
        if (s->e->flags & DMSH_VK_F_SUBGROUP) single_lane(s->key, s->e->stage, &w, &nb);
        r = vka_spv_fs_inert(w, nb / 4, DMSH_VK_SPEC_ALPHA_FUNC);
        free(w);
    }
    __atomic_store_n(&s->fs_inert, r + 1, __ATOMIC_RELAXED);
    return r;
}
struct vka_vinmod { struct vka_vinmod *next; uint32_t u, s; VkShaderModule mod; };   // a module remade for a pair of masks (vertex inputs, colour outputs) or a variant (early tests)
// ---------- Early depth-bounds tests (from Banana Native 1c64793b, MIT) ----------
// A deferred material resolve draws the whole screen per material and keeps the pixels whose stored depth lies in the material's bounds (nvnCommandBufferSetDepthBounds). A
// pixel shader that discards is tested late by the drivers, so each such draw shades every pixel of the screen. With depth and stencil writes off, one sample, no samples-passed
// count and no other side effect, testing first gives the same picture: the module gets EarlyFragmentTests (vka_spv_early_bounds). vka_draw.c asks (vka_gkey.early_bounds) only
// for a shader this says yes to, so no pipeline is split for nothing
static uint32_t *early_words(vka_shader *s, int variant, size_t *on) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, variant);
    char err[256]; size_t nb = 0; uint32_t *w = m ? spv_override(s->key, m->variant, &nb) : NULL, *o = NULL;
    if (!w && m) w = vka_shlib_spirv(s->lib, m, &nb, err, sizeof err);
    if (w) { mesh_fragment(s->e, &w, &nb); gm_page(s->key, &w, &nb); o = vka_spv_early_bounds(w, nb / 4, on); }
    free(w); return o;
}
int vka_shader_early_ok(vka_shader *s) {
    if (!s || !s->e || s->e->stage != DMSH_VK_STAGE_FS || (s->e->flags & DMSH_VK_F_SUBGROUP)) return 0;
    int k = __atomic_load_n(&s->early_ok, __ATOMIC_RELAXED);
    if (!k) { size_t on = 0; uint32_t *o = early_words(s, DMSH_VK_MOD_BASE, &on); k = o ? 2 : 1; free(o);
              if (k == 2) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: its depth-bounds draws test before shading (DM_VK_EARLY_BOUNDS=0: after)", (unsigned long long)s->key); }
              __atomic_store_n(&s->early_ok, k, __ATOMIC_RELAXED); }
    return k == 2;
}
VkShaderModule vka_shader_early_module(vka_shader *s, int variant) {   // NULL: not made (the caller takes the module as it is)
    mod_note(s);
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *v = s->early; v; v = v->next) if (v->u == (uint32_t)variant) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    size_t on = 0; uint32_t *o = early_words(s, variant, &on); VkShaderModule mod = VK_NULL_HANDLE;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             if (lib_csm(s->key, &ci, &mod)) mod = VK_NULL_HANDLE; }
    free(o);
    if (!mod) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *x = s->early; x; x = x->next) if (x->u == (uint32_t)variant) { VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu); vk.vkDestroyShaderModule(V.dev, mod, NULL); return had; }
    struct vka_vinmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_vinmod){s->early, (uint32_t)variant, 0, mod}; s->early = v; }
    pthread_mutex_unlock(&g_mu);
    if (!v) { vk.vkDestroyShaderModule(V.dev, mod, NULL); return VK_NULL_HANDLE; }
    return mod;
}
// A pixel shader's components written per colour location (vka_foutcomp.h), read once from its base module's code as vka_shader_fs_inert reads it: the write mask
// of each target leaves out the components the shader does not write (vka_draw.c). All four everywhere for a module that cannot be read
uint32_t vka_shader_fout_comp(vka_shader *s) {
    if (!s || !s->e || s->e->stage != DMSH_VK_STAGE_FS) return VKA_FOUT_COMP_ALL;
    uint64_t k = __atomic_load_n(&s->fout_comp, __ATOMIC_RELAXED);
    if (k) return (uint32_t)k;
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    char err[256]; size_t nb = 0; uint32_t *w = m ? spv_override(s->key, m->variant, &nb) : NULL;
    if (!w && m) w = vka_shlib_spirv(s->lib, m, &nb, err, sizeof err);
    uint32_t r = VKA_FOUT_COMP_ALL;
    if (w) { mesh_fragment(s->e, &w, &nb); r = vka_fout_comp(w, nb / 4); free(w); }
    if (r != VKA_FOUT_COMP_ALL) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx writes part of its colour outputs (components by location %08x): the other components of those targets are left as they are", (unsigned long long)s->key, r); }
    __atomic_store_n(&s->fout_comp, (uint64_t)r | 1ull << 32, __ATOMIC_RELAXED);
    return r;
}
// The words of vka_shader_vin_module's and vka_shader_fout_module's modules (NULL: err says why)
static uint32_t *vin_words(vka_shader *s, uint32_t umask, uint32_t smask, size_t *on, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? vka_shlib_spirv(s->lib, m, &nb, err, errn) : NULL;
    if (!m) snprintf(err, errn, "no base module");
    if (w) mesh_fragment(s->e, &w, &nb);
    if (w && (s->e->flags & DMSH_VK_F_SUBGROUP)) single_lane(s->key, s->e->stage >= DMSH_VK_STAGE_TS && !V.mesh ? DMSH_VK_STAGE_CS : s->e->stage, &w, &nb);
    uint32_t *o = w ? vka_spv_vin_retype(w, nb / 4, umask, smask, on, err, errn) : NULL;
    free(w); return o;
}
static uint32_t *fout_words(vka_shader *s, uint32_t umask, uint32_t smask, size_t *on, char *err, size_t errn) {
    const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE);
    size_t nb = 0; uint32_t *w = m ? vka_shlib_spirv(s->lib, m, &nb, err, errn) : NULL;
    if (!m) snprintf(err, errn, "no base module");
    if (w) mesh_fragment(s->e, &w, &nb);
    if (w && (s->e->flags & DMSH_VK_F_SUBGROUP)) { single_lane(s->key, s->e->stage >= DMSH_VK_STAGE_TS && !V.mesh ? DMSH_VK_STAGE_CS : s->e->stage, &w, &nb); quad_shuffle(s->key, s->e->stage, &w, &nb); }
    uint32_t *o = w ? vka_spv_fout_retype(w, nb / 4, umask, smask, on, err, errn) : NULL;
    free(w); return o;
}
// The base vertex module with the inputs of umask / smask retyped (vka_spvpatch.c): made once per pair of masks, kept for the process like the base module
VkShaderModule vka_shader_vin_module(vka_shader *s, uint32_t umask, uint32_t smask) {
    mod_note(s);
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *v = s->vin; v; v = v->next) if (v->u == umask && v->s == smask) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = ""; int own = 0;   // own: made here (the base module of the fallback is the shader's, never destroyed)
    size_t on = 0; uint32_t *o = vin_words(s, umask, smask, &on, err, sizeof err);
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = lib_csm(s->key, &ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } else own = 1; }
    free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("vertex shader %016llx: inputs %#x (uint) / %#x (int) not retyped: %s; the base module reads them as floats", (unsigned long long)s->key, umask, smask, err);
                mod = vka_shader_module(s, DMSH_VK_MOD_BASE); }
    // Two threads (the frame path and a prewarm or optimizer thread) may have made it at once: the first one in the list wins, the other's module is destroyed
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *o = s->vin; o; o = o->next) if (o->u == umask && o->s == smask) {
        VkShaderModule w = o->mod; pthread_mutex_unlock(&g_mu);
        if (own && mod != w) vk.vkDestroyShaderModule(V.dev, mod, NULL);   // (no pipeline was made from it: it never left this function)
        return w; }
    struct vka_vinmod *v = malloc(sizeof *v); *v = (struct vka_vinmod){s->vin, umask, smask, mod}; s->vin = v;
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// The base pixel module with the float outputs of umask / smask retyped for integer attachments (vka_spvpatch.c vka_spv_fout_retype): made once per pair of masks, as the vertex ones
VkShaderModule vka_shader_fout_module(vka_shader *s, uint32_t umask, uint32_t smask) {
    mod_note(s);
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *v = s->fout; v; v = v->next) if (v->u == umask && v->s == smask) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = ""; int own = 0;
    size_t on = 0; uint32_t *o = fout_words(s, umask, smask, &on, err, sizeof err);
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = lib_csm(s->key, &ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } else own = 1; }
    free(o);
    if (!mod) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("pixel shader %016llx: outputs %#x (uint) / %#x (int) not retyped for their integer targets: %s; the base module, whose float outputs those targets do not take", (unsigned long long)s->key, umask, smask, err);
                mod = vka_shader_module(s, DMSH_VK_MOD_BASE); }
    else { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("pixel shader %016llx: float outputs %#x (uint) / %#x (int) retyped for their integer targets (their bits written as they are)", (unsigned long long)s->key, umask, smask); }
    pthread_mutex_lock(&g_mu);
    for (struct vka_vinmod *x = s->fout; x; x = x->next) if (x->u == umask && x->s == smask) {
        VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu);
        if (own && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        return had; }
    struct vka_vinmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_vinmod){s->fout, umask, smask, mod}; s->fout = v; }
    pthread_mutex_unlock(&g_mu);
    return mod;
}
// A pipeline whose target 0 blends with a SRC1 factor needs output 1 as the second source: the library's MOD_DUAL module (a profile's dual_want.tsv row), else the base
// module with that output moved to Location 0, Index 1, the same edit (vka_spv_dual_source), for a pixel shader that writes exactly colours 0 and 1. A table row per shader
// was the only way, and a game without one blended with zero for the second source (FINAL FANTASY VII REBIRTH's fog apply 69a150697bc62cc0: ONE, SRC1_COLOR, the scene
// multiplied by zero). The module is made at the first ask and kept as the variant's (the idle trim gives it back and the next ask derives it again)
int vka_shader_dual(vka_shader *s) {
    if (!s || !V.dual_src) return 0;
    if (vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_DUAL)) return 1;
    if (s->dual_bad || s->e->stage != DMSH_VK_STAGE_FS || s->e->fout_mask != 3) return 0;
    return vka_shader_module(s, DMSH_VK_MOD_DUAL) != VK_NULL_HANDLE;
}
int vka_shader_fout_retyped(vka_shader *s, uint32_t umask, uint32_t smask) {
    vka_shader_hold(&s, 1);   // (both handles of one moment: the trim may not give them back between them)
    VkShaderModule m = vka_shader_fout_module(s, umask, smask);
    int r = m && m != vka_shader_module(s, DMSH_VK_MOD_BASE);
    vka_shader_release(&s, 1);
    return r;
}
// The compute module vka_shader_cs_module picks (its DMSH_VK_MOD_SHUFFLE_LDS module where shuffle_plan takes it, else the base) with the formatted storage images and
// sampled images of rt (set 0 bindings) as integer images for the integer textures bound there (vka_spvpatch.c vka_spv_img_retype): made once per rt, as the vertex ones.
// The cache is keyed by rt alone: the variant is fixed for the run (shuffle_plan reads DM_VK_SHUFFLE_LDS once, a restart switch). A module that cannot be rewritten
// falls back to the unretyped one, whose bindings then stay unbound (vka_draw.c img_retype_of)
// The list also holds the graphics stages' retyped modules (vka_shader_img_gfx_module: what, a, b name the getter whose module was retyped, as vka_pso.c pstate_fill's
// module identity does) and the draw path's answers whether a graphics module takes a retype (what | IMG_CHECK, ok; no module). A compute module is what 0
struct vka_imgmod { struct vka_imgmod *next; vka_imgrt rt; uint32_t what, a, b; int ok; VkShaderModule mod; };
#define IMG_CHECK 0x80000000u
static int imgm_is(const struct vka_imgmod *x, const vka_imgrt *rt, uint32_t what, uint32_t a, uint32_t b) { return x->what == what && x->a == a && x->b == b && !memcmp(&x->rt, rt, sizeof *rt); }
VkShaderModule vka_shader_img_module(vka_shader *s, const vka_imgrt *rt) {
    mod_note(s);
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *v = s->imgm; v; v = v->next) if (imgm_is(v, rt, 0, 0, 0)) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    VkShaderModule mod = VK_NULL_HANDLE; char err[256] = ""; int own = 0;
    vka_spv_imgsel sel[VKA_IMGRT_MAX]; int n = 0;
    for (; n < VKA_IMGRT_MAX && rt->b[n]; n++) sel[n] = (vka_spv_imgsel){0, rt->b[n] >> 16, (uint8_t)(rt->b[n] & 0xff), (uint8_t)(rt->b[n] >> 8 & 0xff)};
    int var = vka_shader_cs_variant(s);
    const dmsh_vk_module *m = n ? vka_shlib_module(s->lib, s->e, var) : NULL;
    // DM_VK_SPV_OVERRIDE (diagnostic): the retyped module is made from the override too. It read the library alone, so a compute shader that samples an integer texture
    // (Resident Evil Requiem's cc1baed32a8ed2e1, an R32UI texture at binding 14) ran the library's code with its override logged as loaded (the base module's, which
    // no pipeline of it used): every cc1 watchdog, canary, entry probe and the round-robin quirk of 2026-12-28 never ran
    size_t nb = 0; uint32_t *w = m ? spv_override(s->key, m->variant, &nb) : NULL;
    if (w) VLOG("DM_VK_SPV_OVERRIDE: shader %016llx variant %u: its image-retyped module made from the override", (unsigned long long)s->key, m->variant);
    else if (m) w = vka_shlib_spirv(s->lib, m, &nb, err, sizeof err);
    if (w && var == DMSH_VK_MOD_BASE) { const char *no; cs_split(s->lib, s->e, &w, &nb, &no); }
    if (w) { mesh_fragment(s->e, &w, &nb); cs_repair(s->key, s->e, &w, &nb); }
    if (w && (s->e->flags & DMSH_VK_F_SUBGROUP)) single_lane(s->key, s->e->stage >= DMSH_VK_STAGE_TS && !V.mesh ? DMSH_VK_STAGE_CS : s->e->stage, &w, &nb);
    size_t on = 0; uint32_t *o = w ? vka_spv_img_retype(w, nb / 4, sel, n, &on, err, sizeof err) : NULL;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = lib_csm(s->key, &ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } else own = 1; }
    free(w); free(o);
    char q[160]; size_t qn = 0; q[0] = 0;
    for (int k = 0; k < n && qn < sizeof q; k++) qn += (size_t)snprintf(q + qn, sizeof q - qn, "%s%u %s (format %u)", k ? ", " : "", rt->b[k] >> 16, (rt->b[k] & 0xff) == 1 ? "uint" : "sint", rt->b[k] >> 8 & 0xff);
    if (!mod) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("shader %016llx: images (storage or sampled) at bindings %s not retyped for their integer textures: %s; they read as unbound", (unsigned long long)s->key, q, err);
                mod = vka_shader_module(s, var); }
    else { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VLOG("shader %016llx: images (storage or sampled) at bindings %s retyped for their integer textures (texels as the hardware returns them)%s", (unsigned long long)s->key, q,
                                                                     var == DMSH_VK_MOD_SHUFFLE_LDS ? " in its shuffle_lds module" : ""); }
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *x = s->imgm; x; x = x->next) if (imgm_is(x, rt, 0, 0, 0)) {
        VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu);
        if (own && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL);
        return had; }
    struct vka_imgmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_imgmod){s->imgm, *rt, 0, 0, 0, 1, mod}; s->imgm = v; }
    pthread_mutex_unlock(&g_mu);
    return mod;
}
static int img_gfx_check(vka_shader *s, const vka_imgrt *rt, uint32_t what, uint32_t a, uint32_t b);
int vka_shader_img_retyped(vka_shader *s, const vka_imgrt *rt) {
    if (s->e->stage != DMSH_VK_STAGE_CS) return img_gfx_check(s, rt, 16 + DMSH_VK_MOD_BASE, 0, 0);
    vka_shader_hold(&s, 1);
    VkShaderModule m = vka_shader_img_module(s, rt);   // (a fallback is the unretyped module of its variant, made before it: no new module made here)
    int r = m && m != s->mods[DMSH_VK_MOD_BASE] && m != s->mods[DMSH_VK_MOD_SHUFFLE_LDS];
    vka_shader_release(&s, 1);
    return r;
}
// ---------- Graphics stages' images bound to integer textures ----------
// The same retype for a draw's stages (vka_draw.c img_retype_of; docs/reference/shaders.md "Formatted storage images bound to integer textures on the Vulkan replay").
// A graphics pipeline takes one of several modules per stage (vka_pso.c pstate_fill: a library variant, the vertex input or colour output retype, the geometry claim,
// the early depth-bounds module), so the retype is applied to the words of the module that pipeline takes, after that getter's own rewrites (img_words), and the result
// is kept per (getter and its arguments, rt) in the shader's imgm list. The draw asks first whether the shader takes rt at all, on its base module's words, then,
// with its pipeline key complete, whether the module that pipeline takes does (img_gfx_check, a dry run kept as a yes or no per module and rt; vka_draw.c
// gfx_retype_key): a no leaves those bindings unbound with their red line, as a compute module the rewrite refuses does, so the descriptors and the module never
// disagree in class. The textures the retyped images name are integer views, the combined sampler their nearest twin (vka_draw.c stage_writes, vka_tex.c sampler_of);
// a filtered sample through a separate sampler is refused (vka_spv_imgsel.nosep)
// what, a, b as pstate_fill's module identity: 16 + v the module of DMSH_VK_MOD_* variant v (vka_shader_module), 1 the vertex inputs retype (a, b its masks), 2 the
// geometry claim, 3 the colour outputs retype (a, b its masks), 5 the early depth-bounds module of variant a. A getter that cannot make its module gives another, and so
// do these words: the base module's for 1, 2 and 3 (vka_shader_vin_module, vka_shader_fout_module, pstate_fill's geometry fallback), variant a's for 5 (pstate_fill
// keeps the module it had). NULL: err says why
static uint32_t *img_words(vka_shader *s, uint32_t what, uint32_t a, uint32_t b, size_t *nb, char *err, size_t errn) {
    *nb = 0; err[0] = 0;
    if (what >= 16 && what - 16 <= DMSH_VK_MOD_MAX) {
        int v = (int)(what - 16), dual = 0;
        const dmsh_vk_module *m = vka_shlib_module(s->lib, s->e, v);
        if (!m && v == DMSH_VK_MOD_DUAL && s->e->stage == DMSH_VK_STAGE_FS && s->e->fout_mask == 3) { m = vka_shlib_module(s->lib, s->e, DMSH_VK_MOD_BASE); dual = 1; }   // (as vka_shader_module derives it)
        if (!m) { snprintf(err, errn, "no module of variant %d", v); return NULL; }
        return spv_words(s->lib, s->e, m, s->key, nb, err, errn, dual);
    }
    size_t on = 0; uint32_t *o = NULL;
    switch (what) {
    case 1: o = vin_words(s, a, b, &on, err, errn); break;
    case 2: if (gs_words(s, &o, &on, err, errn) <= 0) { free(o); o = NULL; } break;
    case 3: o = fout_words(s, a, b, &on, err, errn); break;
    case 5: o = early_words(s, (int)a, &on); if (!o) return img_words(s, 16 + a, 0, 0, nb, err, errn); break;
    default: snprintf(err, errn, "module kind %u", what); return NULL;
    }
    if (!o) return img_words(s, 16 + DMSH_VK_MOD_BASE, 0, 0, nb, err, errn);   // (the getter's fallback: the base module)
    *nb = on * 4; return o;
}
static int img_sel(const vka_imgrt *rt, vka_spv_imgsel *sel) {   // (graphics: nosep, as stage_writes gives a separate sampler no nearest twin)
    int n = 0;
    for (; n < VKA_IMGRT_MAX && rt->b[n]; n++) sel[n] = (vka_spv_imgsel){0, rt->b[n] >> 16, (uint8_t)(rt->b[n] & 0xff), (uint8_t)(rt->b[n] >> 8 & 0xff), 1};
    return n;
}
static void img_desc(const vka_imgrt *rt, char *q, size_t qs) {
    size_t qn = 0; q[0] = 0;
    for (int k = 0; k < VKA_IMGRT_MAX && rt->b[k] && qn < qs; k++) qn += (size_t)snprintf(q + qn, qs - qn, "%s%u %s", k ? ", " : "", rt->b[k] >> 16, (rt->b[k] & 0xff) == 1 ? "uint" : "sint");
}
static int img_gfx_check(vka_shader *s, const vka_imgrt *rt, uint32_t what, uint32_t a, uint32_t b) {
    if (!rt->b[0]) return 0;
    uint32_t cw = what | IMG_CHECK;
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *v = s->imgm; v; v = v->next) if (imgm_is(v, rt, cw, a, b)) { int ok = v->ok; pthread_mutex_unlock(&g_mu); return ok; }
    pthread_mutex_unlock(&g_mu);
    vka_spv_imgsel sel[VKA_IMGRT_MAX]; int n = img_sel(rt, sel); char err[256] = "";
    size_t nb = 0, on = 0; uint32_t *w = img_words(s, what, a, b, &nb, err, sizeof err);
    uint32_t *o = w ? vka_spv_img_retype(w, nb / 4, sel, n, &on, err, sizeof err) : NULL;
    int ok = o != NULL;
    free(w); free(o);
    char q[160]; img_desc(rt, q, sizeof q);
    if (!ok) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16) VRED("%s shader %016llx: images at bindings %s not retyped for their integer textures in module %u (%#x, %#x): %s; they read as unbound", stage_name(s->e->stage), (unsigned long long)s->key, q, what, a, b, err); }
    else if (what == 16 + DMSH_VK_MOD_BASE) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16) VLOG("%s shader %016llx: images at bindings %s retyped for their integer textures (texels as the hardware returns them; DM_VK_GFX_RETYPE=0: unbound)", stage_name(s->e->stage), (unsigned long long)s->key, q); }
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *x = s->imgm; x; x = x->next) if (imgm_is(x, rt, cw, a, b)) { ok = x->ok; pthread_mutex_unlock(&g_mu); return ok; }
    struct vka_imgmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_imgmod){s->imgm, *rt, cw, a, b, ok, VK_NULL_HANDLE}; s->imgm = v; }
    pthread_mutex_unlock(&g_mu);
    return ok;
}
int vka_shader_img_gfx_ok(vka_shader *s, uint32_t what, uint32_t a, uint32_t b, const vka_imgrt *rt) { return s && rt && s->e->stage != DMSH_VK_STAGE_CS && img_gfx_check(s, rt, what, a, b); }
VkShaderModule vka_shader_img_gfx_module(vka_shader *s, uint32_t what, uint32_t a, uint32_t b, const vka_imgrt *rt) {
    if (!rt || !rt->b[0]) return VK_NULL_HANDLE;
    mod_note(s);
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *v = s->imgm; v; v = v->next) if (imgm_is(v, rt, what, a, b)) { VkShaderModule m = v->mod; pthread_mutex_unlock(&g_mu); return m; }
    pthread_mutex_unlock(&g_mu);
    vka_spv_imgsel sel[VKA_IMGRT_MAX]; int n = img_sel(rt, sel); char err[256] = "";
    size_t nb = 0, on = 0; uint32_t *w = img_words(s, what, a, b, &nb, err, sizeof err);
    uint32_t *o = w ? vka_spv_img_retype(w, nb / 4, sel, n, &on, err, sizeof err) : NULL;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (o) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = on * 4, .pCode = o};
             VkResult r = lib_csm(s->key, &ci, &mod); if (r) { snprintf(err, sizeof err, "vkCreateShaderModule %d", r); mod = VK_NULL_HANDLE; } }
    free(w); free(o);
    // Not made: pstate_fill makes no pipeline (a draw binds integer views only where img_gfx_check said this module takes them, so this is a vkCreateShaderModule
    // failure, or a prewarm record whose choice this module now refuses, which no draw asks for); said for the first few
    if (!mod) { char q[160]; img_desc(rt, q, sizeof q); static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8)
        VRED("%s shader %016llx: module %u (%#x, %#x) with images at bindings %s retyped not made: %s; no pipeline made with it",
             stage_name(s->e->stage), (unsigned long long)s->key, what, a, b, q, err); }
    pthread_mutex_lock(&g_mu);
    for (struct vka_imgmod *x = s->imgm; x; x = x->next) if (imgm_is(x, rt, what, a, b)) {
        VkShaderModule had = x->mod; pthread_mutex_unlock(&g_mu);
        if (mod && mod != had) vk.vkDestroyShaderModule(V.dev, mod, NULL);   // (no pipeline was made from it)
        return had; }
    struct vka_imgmod *v = malloc(sizeof *v);
    if (v) { *v = (struct vka_imgmod){s->imgm, *rt, what, a, b, mod != VK_NULL_HANDLE, mod}; s->imgm = v; }
    pthread_mutex_unlock(&g_mu);
    if (!v && mod) { vk.vkDestroyShaderModule(V.dev, mod, NULL); return VK_NULL_HANDLE; }
    return mod;
}
// The trim (see "Idle modules given back"). Emulated task and mesh shaders keep their modules: their fallback modules alias (mods[MESH_COMPUTE] is mods[BASE], and the
// pulling vertex shader's base, which is in no table, is the mesh's MESH_VERTEX). A list entry that fell back to an unretyped module names that module again: each
// handle is destroyed once
static int g_mod_idle;
static void mod_push(VkShaderModule **v, size_t *n, size_t *cap, VkShaderModule m) {
    if (!m) return;
    if (*n == *cap) { size_t nc = *cap ? 2 * *cap : 512; VkShaderModule *x = realloc(*v, nc * sizeof *x); if (!x) return; *v = x; *cap = nc; }   // (no memory: that one stays alive)
    (*v)[(*n)++] = m;
}
static int mod_cmp(const void *a, const void *b) { uintptr_t x = (uintptr_t)*(const VkShaderModule *)a, y = (uintptr_t)*(const VkShaderModule *)b; return x < y ? -1 : x > y; }
static void mod_trim(uint32_t idle) {
    uint64_t t0 = now_ns(); uint32_t now = mod_clock(); VkShaderModule *v = NULL; size_t n = 0, cap = 0; unsigned nsh = 0, live = 0;
    pthread_mutex_lock(&g_mu);
    for (size_t i = 0; i < g_shcap; i++) {
        vka_shader *s = g_sh[i].sh;
        if (!s || s->bad || !s->e || (!V.mesh && s->e->stage >= DMSH_VK_STAGE_TS) || s->mesh_vertex) continue;
        if (s->pins > 0 || now - __atomic_load_n(&s->mod_used, __ATOMIC_RELAXED) < idle) { live++; continue; }
        size_t n0 = n;
        for (int k = 0; k <= DMSH_VK_MOD_MAX; k++) { mod_push(&v, &n, &cap, s->mods[k]); s->mods[k] = VK_NULL_HANDLE; }
        for (struct vka_vinmod *x = s->vin, *nx; x; x = nx) { nx = x->next; mod_push(&v, &n, &cap, x->mod); free(x); }
        for (struct vka_vinmod *x = s->fout, *nx; x; x = nx) { nx = x->next; mod_push(&v, &n, &cap, x->mod); free(x); }
        struct vka_imgmod *keep = NULL;   // (the graphics retype answers hold no module: kept, so the draw path does not read the shader's words again)
        for (struct vka_imgmod *x = s->imgm, *nx; x; x = nx) { nx = x->next; if (x->what & IMG_CHECK) { x->next = keep; keep = x; continue; } mod_push(&v, &n, &cap, x->mod); free(x); }
        for (struct vka_vinmod *x = s->early, *nx; x; x = nx) { nx = x->next; mod_push(&v, &n, &cap, x->mod); free(x); }
        s->vin = s->fout = s->early = NULL; s->imgm = keep;
        mod_push(&v, &n, &cap, s->gs_claim); s->gs_claim = VK_NULL_HANDLE;
        nsh += n > n0;
    }
    pthread_mutex_unlock(&g_mu);
    size_t nd = 0;
    if (n) { qsort(v, n, sizeof *v, mod_cmp);
             for (size_t i = 0; i < n; i++) if (!i || v[i] != v[i - 1]) { vk.vkDestroyShaderModule(V.dev, v[i], NULL); nd++; } }   // (a pixel module's twin with it: dsm_pfb)
    free(v);
    // The pages the driver's copies were in go back to the system now (as vka_pso.c pw_purge does after the prewarm, which on a slow compiler goes on long into the
    // game: a POCO X7 Pro's PanVK log, its malloc at 1.2-1.5 GiB in the forest and no purge). DM_VK_PREWARM_PURGE=0: not asked for here either
    int purged = 0;
    if (nd >= 64 && VKA_ENV("DM_VK_PREWARM_PURGE", 1)) {
#ifdef M_PURGE_ALL
        purged = mallopt(M_PURGE_ALL, 0);
#endif
#ifdef M_PURGE
        if (!purged) purged = mallopt(M_PURGE, 0);
#endif
    }
    static uint64_t tot_sh, tot_mod; static unsigned nlog; tot_sh += nsh; tot_mod += nd;
    if (nd && (nlog++ < 8 || !(nlog & (nlog - 1))))
        VLOG("shader modules: %zu given back from %u shaders idle %u s or more (%llu modules from %llu shaders so far; %u shaders used more recently keep theirs; %.1f ms%s; DM_VK_MOD_IDLE_S=0 keeps them)",
             nd, nsh, idle, (unsigned long long)tot_mod, (unsigned long long)tot_sh, live, (now_ns() - t0) / 1e6, purged ? ", the allocator's freed pages given back" : "");
}
static void *mod_trim_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-modtrim");
    unsigned period = g_mod_idle / 4 < 2 ? 2 : g_mod_idle / 4 > 15 ? 15 : (unsigned)g_mod_idle / 4;
    for (;;) { sleep(period); mod_trim((uint32_t)g_mod_idle); }
    return NULL;
}
static void mod_trim_start(void) {
    g_mod_idle = VKA_ENV("DM_VK_MOD_IDLE_S", 30);
    if (g_mod_idle <= 0) { VLOG("shader modules: kept for the process (DM_VK_MOD_IDLE_S=0)"); return; }
    pthread_t t; if (!pthread_create(&t, NULL, mod_trim_main, NULL)) pthread_detach(t);
}
// A new shader of key from L (not in the table yet)
static vka_shader *make_new(const vka_shlib *L, uint64_t key) {
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, mod_trim_start);
    vka_shader *s = calloc(1, sizeof *s); s->key = key; s->lib = L; mod_note(s);
    const dmsh_vk_entry *e = vka_shlib_find(L, key);
    const char *why = NULL; char err[256] = "";
    if (!e) why = "not in the shader library";
    else {
        s->e = e; s->b = vka_shlib_binds(L, e);
        why = refusal(L, e);
        int emulated = !V.mesh && e->stage >= DMSH_VK_STAGE_TS;
        const dmsh_vk_module *m = why ? NULL : vka_shlib_module(L, e, emulated ? DMSH_VK_MOD_MESH_COMPUTE : DMSH_VK_MOD_BASE);
        if (!why && !m) why = "no base module";
        if (m) s->mods[DMSH_VK_MOD_BASE] = spv_module(L, e, m, key, &why, err, sizeof err, 0);
        if (m && emulated) s->mods[DMSH_VK_MOD_MESH_COMPUTE] = s->mods[DMSH_VK_MOD_BASE];
        if (!why && emulated && e->stage == DMSH_VK_STAGE_MS) {
            VkShaderModule vs = vka_shader_module(s, DMSH_VK_MOD_MESH_VERTEX);
            if (!vs) why = "no pulling vertex module for emulated mesh shader";
            else {
                vka_shader *v = calloc(1, sizeof *v); dmsh_vk_entry *ve = malloc(sizeof *ve);
                if (!v || !ve) { free(v); free(ve); why = "no mesh vertex metadata memory"; }
                else { *ve = *e; ve->stage = DMSH_VK_STAGE_VS; ve->bind_count = 0; ve->vin_mask = 0; ve->vin_types = 0;
                    ve->flags = DMSH_VK_F_MESH_FALLBACK | DMSH_VK_F_GL_DEPTH;
                    v->key = key; v->e = ve; v->lib = L; v->mods[DMSH_VK_MOD_BASE] = vs; s->mesh_vertex = v;
                    const dmsh_vk_module *pm = vka_shlib_module(L, e, DMSH_VK_MOD_MESH_VERTEX); size_t pn = 0; char pe[64];
                    uint32_t *pw = pm ? vka_shlib_spirv(L, pm, &pn, pe, sizeof pe) : NULL;
                    s->mesh_count_off = pw ? mesh_count_offset(pw, pn / 4) : -1; free(pw);
                    if (s->mesh_count_off < 0) { static _Atomic int nc; if (atomic_fetch_add(&nc, 1) < 4) VLOG("mesh shader %016llx: no primitive count offset in its pulling module: its batches are not compacted", (unsigned long long)key); } }
            }
        }
        if (!why && e->stage == DMSH_VK_STAGE_GS && VKA_ENV("DM_VK_GS_CLAIM", 1)) {   // memory writes: made once per primitive (vka_spv_gs_claim)
            char e2[256] = ""; s->gs_fx = gs_words(s, NULL, NULL, e2, sizeof e2);
            if (s->gs_fx < 0) VRED("geometry shader %016llx: memory writes not put under a claim (%s): drawn as it is, its writes repeated by the device's runs of each primitive", (unsigned long long)key, e2);
            else if (s->gs_fx) VLOG("geometry shader %016llx: %d memory writes, made by one run per primitive (a claim word per primitive at set 0 binding %d)", (unsigned long long)key, s->gs_fx, VKA_GS_CLAIM_BINDING);
        }
        if (!why && e->c1_len) {   // the c1 bytes: a uniform buffer of their own, made once
            if (vka_static(e->c1_len, V.ub_align, &s->c1)) { memcpy(s->c1.ptr, vka_shlib_c1(L, e), e->c1_len); s->c1_len = e->c1_len; }
            else why = "no static memory for its c1 bytes";
        }
    }
    if (why) {
        s->bad = 1;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64) VRED("shader %016llx (%s): %s; its draws are skipped", (unsigned long long)key, e ? stage_name(e->stage) : "?", why);
    }
    return s;
}
// s into the table under (key, tag, ch), unless another thread put one there meanwhile: then s is undone and that one returned. own: s's own library (a layer shader's)
static vka_shader *sh_settle(uint64_t key, const vka_shlib *tag, uint64_t ch, vka_shader *s, vka_shlib *own) {
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, tag, ch);
    if (h) { if (s->mods[0]) vk.vkDestroyShaderModule(V.dev, s->mods[0], NULL); free(s->mesh_vertex); free(s); if (own) { vka_shlib_close(own); free(own); } s = h->sh; }
    else sh_put(key, tag, ch, s);
    pthread_mutex_unlock(&g_mu);
    return s->bad ? NULL : s;
}
vka_shader *vka_shader_make(const vka_shlib *L, uint64_t key) {
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, L, 0);
    if (h) { vka_shader *s = h->sh; pthread_mutex_unlock(&g_mu); return s->bad ? NULL : s; }
    pthread_mutex_unlock(&g_mu);
    return sh_settle(key, L, 0, make_new(L, key), NULL);
}
// A shader of the run-time layer LY (held by the caller: vka_ly_get): found by key and entry hash, else made from a copy of its entry, so it never points into LY.
// NULL = LY lacks key, the copy failed (logged), or the shader is refused
static vka_shader *layer_make(const vka_shlib *LY, uint64_t key) {
    const dmsh_vk_entry *e = vka_shlib_find(LY, key);
    if (!e) return NULL;
    uint64_t ch = vka_shlib_entry_hash(LY, e);
    pthread_mutex_lock(&g_mu);
    shent *h = sh_find(key, &g_ly_tag, ch);
    if (h) { vka_shader *s = h->sh; pthread_mutex_unlock(&g_mu); return s->bad ? NULL : s; }
    pthread_mutex_unlock(&g_mu);
    char err[256]; vka_shlib *own = calloc(1, sizeof *own);
    if (!own || !vka_shlib_extract(own, LY, e, err, sizeof err)) {
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("shader %016llx of the shader layer not copied (%s): its draws are skipped", (unsigned long long)key, own ? err : "out of memory");
        free(own); return NULL;
    }
    vka_shader *s = make_new(own, key);
    return sh_settle(key, &g_ly_tag, ch, s, own);
}


int vka_shader_lib_ready(void) { pthread_mutex_lock(&g_mu); int ok = lib_load(); pthread_mutex_unlock(&g_mu); return ok; }
// The game's library, loaded if it is not yet (vka_pso.c vka_pso_warm: the warm has no draw whose shaders would load it); NULL = none usable
const vka_shlib *vka_shader_game_lib(void) {
    return vka_shader_lib_ready() && !g_lib_empty ? &g_lib : NULL;
}
// A shader of the game's library by key, the library loaded if it is not yet (the prewarm threads, vka_pso.c); NULL = no library, not in it, or refused
// key names no shader this run can make: the game's library loaded and has no entry of key. The prewarm threads ask before vka_shader_by_key, so a record of an earlier
// game or shader library version is dropped with a line saying so, instead of vka_shader_make's [RED] "its draws are skipped", which is for a draw (Banana Native #942,
// MIT: Pokemon Pokopia's first start after its 3.0.0 update read four 2.0.1 keys of the list as skipped draws). No library loaded: never absent (nothing to compare with), nor
// with an empty one, whose shaders come from the run-time layer, which may still gain the key
int vka_shader_absent(uint64_t key) {
    return vka_shader_lib_ready() && !g_lib_empty && !vka_shlib_find(&g_lib, key);
}
vka_shader *vka_shader_by_key(uint64_t key) {
    if (!vka_shader_lib_ready()) return NULL;
    if (!g_lib_empty) return vka_shader_make(&g_lib, key);
    vka_lyh *LH = vka_ly_get(&g_ly);   // no library: the layer's shader, as every stage of every program comes from it (vka_prog_shaders); NULL while the layer lacks it
    vka_shader *s = LH ? layer_make(LH->obj, key) : NULL;
    vka_ly_put(&g_ly, LH);
    return s;
}

// Every shader of a library through the device's compiler: each module made, each stage's set-0 layout made, each compute shader's pipeline built (graphics pipelines need
// a pair and state, so vertex and pixel shaders stop at the module and layout). DM_VK_SHLIB_CHECK=1 runs it when the game's library loads; the selftest runs it on DM_VK_SHLIB.
// Returns the number of failures; one log line per failure kind and a summary
int vka_shlib_check_all(const vka_shlib *L) {
    // Standalone checks must use the same subgroup plan as normal library loading.
    sg_plan(L->h->subgroup_size ? L->h->subgroup_size : 32);
    if (g_shuffle_lds < 0) shuffle_plan();
    unsigned n = L->h->entry_count, made = 0, refused = 0, nolayout = 0, cs = 0, csfail = 0; uint64_t t0 = now_ns();
    const char *only=getenv("DM_VK_SHLIB_CHECK_KEY");uint64_t selected=only?strtoull(only,NULL,16):0;
    for (unsigned i = 0; i < n; i++) {
        const dmsh_vk_entry *e = &L->ent[i];
        if(selected && e->key!=selected)continue;
        vka_shader *s = vka_shader_make(L, e->key);
        if (!s) { refused++; continue; }
        made++;
        for (int v = 1; v <= DMSH_VK_MOD_SHUFFLE_LDS; v++) if (vka_shlib_module(L, e, v) && !vka_shader_module(s, v)) nolayout++;   // the variants through the compiler too (counted as failures)
        vka_shader *sh[VKA_NSTAGE] = {0}; int st = vka_nvn_stage(e->stage); if (st < 0) { nolayout++; continue; } sh[st] = s;
        vka_layout lay;
        if (!vka_layout_of(sh, st == 5, &lay)) { nolayout++; continue; }
        if (st == 5 || (!V.mesh && e->stage>=DMSH_VK_STAGE_TS)) { uint64_t t = now_ns(); cs++; const VkPipeline *mo; uint32_t nm; if (!vka_cs_pipeline(s, &lay, &mo, &nm)) csfail++;
                       if (cs <= 3 || cs % 25 == 0) VLOG("shader library check: compute pipeline %u (%016llx) %.0f ms; %u / %u shaders", cs, (unsigned long long)e->key, (now_ns() - t) / 1e6, i + 1, n); }
        if ((i + 1) % 2000 == 0) VLOG("shader library check: %u / %u shaders, %.1f s", i + 1, n, (now_ns() - t0) / 1e9);
    }
    VLOG("shader library check: %u shaders, %u modules made, %u refused, %u without a layout, %u compute pipelines (%u failed), %.1f s",
         n, made, refused, nolayout, cs, csfail, (now_ns() - t0) / 1e9);
    vka_pso_save(1);
    return (int)(nolayout + csfail);
}

// ---------- Programs ----------
// By serial (a new serial at every nvnProgramSetShaders; mtl_prog_release drops it): the program's stage keys resolved to shaders, each at the NVN stage its entry names
typedef struct { uint64_t serial; vka_progsh ps; } prent;
static prent *g_pr; static size_t g_prcap, g_prn;
static prent *pr_find(uint64_t s) {
    if (!g_prcap) return NULL;
    for (size_t i = hslot(s, g_prcap);; i = (i + 1) & (g_prcap - 1)) { if (!g_pr[i].serial) return NULL; if (g_pr[i].serial == s) return &g_pr[i]; }
}
static void pr_put(uint64_t s, const vka_progsh *ps) {
    prent *e = pr_find(s); if (e) { e->ps = *ps; return; }
    if (2 * (g_prn + 1) > g_prcap) {
        size_t nc = g_prcap ? 2 * g_prcap : 1024; prent *n = calloc(nc, sizeof *n);
        for (size_t i = 0; i < g_prcap; i++) if (g_pr[i].serial && g_pr[i].serial != ~0ull) { size_t j = hslot(g_pr[i].serial, nc); while (n[j].serial) j = (j + 1) & (nc - 1); n[j] = g_pr[i]; }
        free(g_pr); g_pr = n; g_prcap = nc; size_t live = 0; for (size_t i = 0; i < nc; i++) live += n[i].serial != 0; g_prn = live;
    }
    size_t j = hslot(s, g_prcap); while (g_pr[j].serial && g_pr[j].serial != ~0ull) j = (j + 1) & (g_prcap - 1);
    if (!g_pr[j].serial) g_prn++;
    g_pr[j] = (prent){s, *ps};
}
void vka_prog_put(uint64_t serial, const vka_progsh *ps) { pthread_mutex_lock(&g_mu); pr_put(serial, ps); pthread_mutex_unlock(&g_mu); }
void mtl_prog_release(prog_t *p) {
    if (!p || !p->serial) return;
    pthread_mutex_lock(&g_mu); prent *e = pr_find(p->serial); if (e) { e->serial = ~0ull; memset(&e->ps, 0, sizeof e->ps); } pthread_mutex_unlock(&g_mu);   // a tombstone
}
void mtl_prog_prefetch(const prog_t *p) { (void)p; }   // modules are made at the program's first draw (vka_prog_shaders)

static int mem_read(uint64_t addr, void *out, size_t n) {
    if (vka_addr(addr, n, NULL, NULL, NULL)) { memcpy(out, (const void *)(uintptr_t)addr, n); return 1; }
    return !plat_mem_read(addr, out, n);
}

// The stage of a program's shader as shader_split.py reads it (nvn2_stage, sph_stage): the NVN2 control section says compute / task / mesh, else the code's SPH type; "?" when
// neither can be read
static const char *miss_stage(const prog_t *p, unsigned i) {
    const uint8_t *c = nvn_prog_ctl(p, i);   // (the guest's section is valid only inside nvnProgramSetShaders: the host's copy of an NVN2 one)
    if (!c) return "?";
    static const char *by[8] = {NULL, NULL, NULL, NULL, NULL, "compute", "task", "mesh"}; uint8_t b = c[0x56];
    if (b < 8 && by[b]) return by[b];
    uint8_t w[4];
    if (!p->sd[i].data || !mem_read(p->sd[i].data, w, 4)) return "?";   // NVN2: the SPH's word 0 starts the code area
    uint32_t sw; memcpy(&sw, w, 4);
    unsigned ty = sw >> 10 & 0xf;
    if (ty == 0 && (sw & 0x1f) == 1) return "vertex";
    static const char *g[6] = {NULL, "vertex", "hull", "domain", "geometry", "pixel"};
    return ty < 6 && g[ty] ? g[ty] : "?";
}
#define PROG_CTL_LEN_HOST 0xd8   // (hle_nvn.c PROG_CTL_LEN)

// ---- The run-time layer (docs/reference/shaders.md "Shaders made while the game runs"; from Banana Native, MIT): a second, small library of the shaders the game asked for and the prepared one lacks, made while
// the game runs by the app's packer (dm/gfx/tools/shader_layer.py) in the folder DM_VK_LAYER_DIR, which the launcher sets. Requests: for a program with a shader the library lacks, each stage's control section
// (nvn_prog_ctl) and code as req/<key>.ctl and .code (.ctl last: it says the pair is whole), and the program's (vertex, pixel) pairs as req/pairs.tsv. The layer is
// lib/v-<DMSH_VK_CHAIN>/dmsh_vk.lib, polled once a second (vka_layer_poll, from the present path). A new layer is a new mapping; the one it replaces is unmapped as soon as
// no lookup holds it (g_ly, vka_layerreq.h), which frees the disk space of the file the packer replaced: a shader made from a layer keeps a copy of its entry (layer_make,
// vka_shlib_extract) and is found again by key and entry hash, so a rebuilt layer whose entry is unchanged gives the same shader, modules and pipelines. DM_VK_LAYER=0:
// neither requests nor layer; the draws of a missing shader stay skipped. The prepared library is never changed, and an entry it has wins over the layer's.
// DM_VK_LAYER_DROP=<n> (a test): the prepared library is taken to lack the keys whose value mod 1000 is below n, so the layer's whole path runs on a game that lacks nothing
static const dmsh_vk_entry *main_find(uint64_t key) {
    static int drop = -1; if (drop < 0) { const char *e = getenv("DM_VK_LAYER_DROP"); drop = e ? atoi(e) : 0; }
    const dmsh_vk_entry *en = vka_shlib_find(&g_lib, key);
    return en && drop > 0 && (int)(key % 1000) < drop ? NULL : en;
}
// DM_VK_LAYER_DIR=<folder> (restart): the layer's folder; the launcher sets it when it can build one. Without it there is no layer, so nothing asks for shaders no one makes, and
// a pack without a library says so as before, unless DM_VK_LAYER=1 is set: then $DM_TEMP/shader_layer (a test by hand)
static const char *layer_root(void) {
    static char root[1024]; static int init;
    if (!init) { init = 1; const char *d = getenv("DM_VK_LAYER_DIR"); vka_layer_root_of(root, sizeof root, d, getenv("DM_TEMP"), VKA_ENV("DM_VK_LAYER", d && *d) != 0); }
    return root[0] ? root : NULL;
}
unsigned vka_layer_gen(void) { return atomic_load(&g_layer_gen); }
// The requests (vka_layerreq.h): each key once a run (g_req) and each (vertex, pixel) pair once (g_pairs), the stages' control sections and code copied here and written
// by the writer thread, so the program's first draw (the submit thread) does no file work. A key or pair is marked when its request is queued and unmarked when the writer
// could not write it (req_unwritten: the disk full, the folder removed by Storage while the game runs); a request the queue refuses (full: 256 requests or 64 MB waiting)
// leaves its keys and pairs unmarked. Either way the programs that lack a shader are resolved again (req_retry: at the next poll once the queue has room after a refusal;
// after a write failure 1 s later, the wait doubling up to 64 s while writes keep failing), so they ask again. g_req holds VKA_KEYSET_CAP keys: past that a key is not
// marked, and a stage whose request file is there already is not copied again (one stat)
static vka_keyset g_req, g_pairs; static pthread_mutex_t g_req_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_req_refused, g_req_failed; static time_t g_req_retry_at; static int g_req_wait = 1; static unsigned long long g_req_written;
static void req_unwritten(void *ctx, int pair, uint64_t a, uint64_t b, int err) {
    (void)ctx;
    pthread_mutex_lock(&g_req_mu); vka_keyset_del(pair ? &g_pairs : &g_req, pair ? vka_lreq_pair_id(a, b) : a); pthread_mutex_unlock(&g_req_mu);
    atomic_store(&g_req_failed, 1);
    static _Atomic unsigned n; unsigned k = atomic_fetch_add(&n, 1);
    if (k < 16) {
        if (pair) VRED("shader layer request pair %016llx %016llx not written: %s (asked again later)", (unsigned long long)a, (unsigned long long)b, strerror(err));
        else VRED("shader layer request %016llx not written: %s (asked again later)", (unsigned long long)a, strerror(err));
    } else if (k == 16) VRED("shader layer requests: more not written, not logged");
}
static vka_lrq g_lrq = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER, .max_n = 256, .max_bytes = 64u << 20, .unwritten = req_unwritten};
// A program that lacks a shader or takes one from the layer (LY: held by the caller, or NULL): each of its stages the layer lacks (not asked for this run yet), and its pairs
static void layer_request(const prog_t *p, const vka_shlib *LY) {
    const char *root = layer_root(); if (!root) return;
    vka_lreq *r = calloc(1, sizeof *r); if (!r) return;
    uint64_t kk[6] = {0}; const char *st[6] = {0};
    pthread_mutex_lock(&g_req_mu);
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        const uint8_t *ctl = nvn_prog_ctl(p, i); uint8_t md[8]; uint32_t nctl = 0, ncode = 0;
        if (!ctl || !prog_key(p, i, md)) continue;
        kk[i] = vka_shlib_key(md); st[i] = miss_stage(p, i);
        if ((LY && vka_shlib_find(LY, kk[i])) || vka_keyset_has(&g_req, kk[i])) continue;
        if (g_req.n >= VKA_KEYSET_CAP) {   // (not marked any more: the request file says it was asked for)
            VRED_ONCE("shader layer: %u shaders asked for this run, more than the key set holds; a request on disk is not copied again (one stat a stage)", g_req.n);
            char f[1200]; snprintf(f, sizeof f, "%s/req/%016llx.ctl", root, (unsigned long long)kk[i]);
            if (!access(f, F_OK)) continue;
        }
        nvn_ctl_lens(ctl, &nctl, &ncode);
        if (!p->sd[i].data || !ncode || ncode >= (1u << 24)) continue;
        void *code = malloc(ncode); if (!code) continue;
        if (mem_read(p->sd[i].data, code, ncode)) vka_lreq_add(r, kk[i], ctl, PROG_CTL_LEN_HOST, code, ncode);
        free(code);
    }
    for (unsigned a = 0; a < 6; a++) for (unsigned b = 0; b < 6; b++)   // (pairs already recorded this run: not again)
        if (kk[a] && kk[b] && st[a] && st[b] && !strcmp(st[a], "vertex") && !strcmp(st[b], "pixel") && !vka_keyset_has(&g_pairs, vka_lreq_pair_id(kk[a], kk[b]))) vka_lreq_pair(r, kk[a], kk[b]);
    uint64_t ks[VKA_LREQ_STAGES], pv[VKA_LREQ_STAGES * VKA_LREQ_STAGES], pp[VKA_LREQ_STAGES * VKA_LREQ_STAGES]; unsigned nk = r->ns, np = r->np;
    for (unsigned i = 0; i < nk; i++) ks[i] = r->st[i].key;
    for (unsigned i = 0; i < np; i++) { pv[i] = r->pr[i].vs; pp[i] = r->pr[i].ps; }
    if ((nk || np) && vka_lrq_push(&g_lrq, root, r)) {   // (r is the writer's now)
        for (unsigned i = 0; i < nk; i++) vka_keyset_add(&g_req, ks[i]);
        for (unsigned i = 0; i < np; i++) vka_keyset_add(&g_pairs, vka_lreq_pair_id(pv[i], pp[i]));
        r = NULL;
    } else if (nk || np) {
        atomic_store(&g_req_refused, 1);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("shader layer: the request queue is full; the program's %u shaders and %u pairs are asked for again once it has room", nk, np);
    }
    pthread_mutex_unlock(&g_req_mu);
    vka_lreq_free(r);
}
// A layer replacement or a failed shader or pair request can affect an already-resolved program. g_mu held.
static void layer_stale(void) {
    for (size_t i = 0; i < g_prcap; i++) {
        prent *e = &g_pr[i];
        if (!e->serial || e->serial == ~0ull) continue;
        if ((e->ps.bad & VKA_BAD_MISSING) || e->ps.uses_layer) e->serial = ~0ull;   // (a tombstone, which g_prn counts until the table grows)
    }
    atomic_fetch_add(&g_layer_gen, 1);
}
// A layer file that changed, mapped as a new layer; the programs whose draws were skipped for a missing shader are resolved again. g_mu held (or lib_load's first call).
// A layer built for other translator answers than the main library's (its subgroup size: sg_plan ran for the main one's), or for storage buffers this device cannot bind, is refused
static void layer_map(const char *root) {
    if (!root || g_lib_state <= 0) return;
    char path[1200]; struct stat sb;
    snprintf(path, sizeof path, "%s/lib/" DMSH_VK_DIR_PREFIX "%s/" DMSH_VK_LIB_FILE, root, DMSH_VK_CHAIN);
    if (stat(path, &sb) || (sb.st_dev == g_layer_stat.st_dev && sb.st_ino == g_layer_stat.st_ino &&
        sb.st_mtim.tv_sec == g_layer_stat.st_mtim.tv_sec && sb.st_mtim.tv_nsec == g_layer_stat.st_mtim.tv_nsec && sb.st_size == g_layer_stat.st_size)) return;
    vka_shlib *n = calloc(1, sizeof *n); char err[256];
    if (n && vka_shlib_open(n, path, DMSH_CHAIN, DMSH_VK_CHAIN, DM_GAME_ID, DMSH_VK_ABI, err, sizeof err)) {
        unsigned lsg = n->h->subgroup_size ? n->h->subgroup_size : 32, msg = g_lib.h->subgroup_size ? g_lib.h->subgroup_size : 32, lsa = n->h->ssbo_align;
        if (lsg != msg || (lsa && (lsa % V.sb_align))) {
            VRED("shader layer %s not used: built for %u-lane subgroups and storage buffers at %u, the shader library for %u-lane subgroups, the device's storage buffers at %llu",
                 path, lsg, lsa ? lsa : 1, msg, (unsigned long long)V.sb_align);
            vka_shlib_close(n); free(n); return;
        }
        unsigned cnt = n->h->entry_count;
        if (!vka_ly_set(&g_ly, n)) { VRED("shader layer %s not used: out of memory", path); vka_shlib_close(n); free(n); return; }
        g_layer_stat = sb;
        layer_stale();
        pthread_mutex_lock(&g_ly.mu); unsigned live = g_ly.live; unsigned long long dropped = g_ly.dropped; pthread_mutex_unlock(&g_ly.mu);
        VLOG("shader layer %s: %u shaders (layer-dependent programs resolve again; %u layer mapping%s, %llu replaced ones unmapped)", path, cnt,
             live, live == 1 ? "" : "s", dropped);
    } else { VRED("shader layer %s not used: %s", path, n ? err : "out of memory"); free(n); }
}
// Requests the queue refused or the writer could not write are asked for again (see g_req). g_mu held
static void req_retry(time_t now) {
    unsigned long long w = vka_lrq_written(&g_lrq);
    if (w != g_req_written) { g_req_written = w; g_req_wait = 1; }   // (writes go through again: no more waiting)
    int want = 0;
    if (atomic_load(&g_req_refused) && vka_lrq_room(&g_lrq)) { atomic_store(&g_req_refused, 0); want = 1; }
    if (atomic_load(&g_req_failed)) {
        if (!g_req_retry_at) g_req_retry_at = now + g_req_wait;
        else if (now >= g_req_retry_at) { atomic_store(&g_req_failed, 0); g_req_retry_at = 0; want = 1; if (g_req_wait < 64) g_req_wait *= 2; }
    }
    if (want) layer_stale();
}
// Once a second (the present path)
void vka_layer_poll(void) {
    const char *root = layer_root(); if (!root) return;
    time_t now = time(NULL); if (now == g_layer_polled) return;
    pthread_mutex_lock(&g_mu);
    g_layer_polled = now;
    layer_map(root);
    if (g_lib_state > 0) req_retry(now);
    pthread_mutex_unlock(&g_mu);
}

// A missing compute shader skips its dispatches, whose results later work may read (a wrong picture until the layer has it, never a wait: vka_dispatch returns at once).
// A line for each of the first 32 keys a run, then one at every 1,000th
static void miss_compute(const prog_t *p, unsigned i, uint64_t key) {
    static vka_keyset seen; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static unsigned nkeys;
    pthread_mutex_lock(&mu); int fresh = vka_keyset_add(&seen, key) == 1; pthread_mutex_unlock(&mu);
    if (!fresh || strcmp(miss_stage(p, i), "compute")) return;
    pthread_mutex_lock(&mu); unsigned k = ++nkeys; pthread_mutex_unlock(&mu);
    if (k > 32) { if (k % 1000 == 0) VRED("compute shaders missing: %u this run (their dispatches skipped; the first 32 logged by key)", k); return; }
    if (layer_root()) VRED("compute shader %016llx missing: its dispatch is skipped until the shader layer has it%s", (unsigned long long)key, k == 32 ? " (the last one logged by key)" : "");
    else VRED("compute shader %016llx missing: its dispatch is skipped (no shader layer: DM_VK_LAYER_DIR not set, or DM_VK_LAYER=0)%s", (unsigned long long)key, k == 32 ? " (the last one logged by key)" : "");
}
int vka_prog_shaders(const prog_t *p, vka_progsh *out) {
    memset(out, 0, sizeof *out);
    if (!p || !p->serial) return 0;
    pthread_mutex_lock(&g_mu); prent *e = pr_find(p->serial); if (e) *out = e->ps; pthread_mutex_unlock(&g_mu);
    if (e) return 1;
    if (!vka_shader_lib_ready()) return 0;
    // A program with a shader the prepared library lacks takes its other stages from the layer too, where the layer has them: the layer built the program's vertex shader padded for
    // the program's pixel shader (the requests carry the pairs), which the prepared library's own vertex shader is not. The layer is held (g_ly) while it is looked up in
    unsigned generation = atomic_load(&g_layer_gen);
    vka_lyh *LH = vka_ly_get(&g_ly); const vka_shlib *LY = LH ? LH->obj : NULL; int ly = 0, missing = 0;
    for (unsigned i = 0; i < p->nstage && i < 6; i++) { uint8_t md[8]; if (prog_key(p, i, md) && !main_find(vka_shlib_key(md))) ly = 1; }
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {   // (a program has at most 6 shaders: hle_nvn.c nvnProgramSetShaders)
        uint8_t md[8];
        if (!prog_key(p, i, md)) continue;
        uint64_t key = vka_shlib_key(md);
        const dmsh_vk_entry *en = ly && LY ? vka_shlib_find(LY, key) : NULL; const vka_shlib *L = LY;
        if (!en) { en = main_find(key); L = &g_lib; }
        if (!en) {
            out->bad |= VKA_BAD_MISSING; missing = 1; miss_compute(p, i, key); static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) VRED("shader %016llx (program stage %u) is not in the shader library", (unsigned long long)key, i);
            // DM_NVN_SHDUMP=directory, as nvn_mtl.m: <key>.ctl (the whole NVN2 control section) and <key>.code (the code area), which shader_split.py nvn_dumps takes into the map
            static const char *shd; static int shd_init; if (!shd_init) { shd = getenv("DM_NVN_SHDUMP"); shd_init = 1; if (shd && *shd) mkdir(shd, 0777); }
            if (shd && *shd && p->sd[i].control) {
                char path[1024]; FILE *f; uint32_t ncode, nctl; nvn_ctl_lens(p->sd[i].control, &nctl, &ncode);
                if (nctl == 0x48) nctl = 0xd8;   // NVN2: the whole section (its stage byte +0x56, thread group +0x58); hle_nvn.c keeps a copy of it with SHDUMP set
                snprintf(path, sizeof path, "%s/%016llx.ctl", shd, (unsigned long long)key);
                if (access(path, F_OK) && (f = fopen(path, "wb"))) {
                    fwrite(p->sd[i].control, 1, nctl, f); fclose(f);
                    snprintf(path, sizeof path, "%s/%016llx.code", shd, (unsigned long long)key);
                    if (p->sd[i].data && ncode && ncode < (1u << 24) && (f = fopen(path, "wb"))) { fwrite((const void *)(uintptr_t)p->sd[i].data, 1, ncode, f); fclose(f); }
                }
            }
            continue;
        }
        if (en->stage == DMSH_VK_STAGE_FS) early_note(p, i, key);
        int st = vka_nvn_stage(en->stage);
        if (st < 0) { out->bad |= VKA_BAD_MISSING; continue; }   // (vka_shlib_open refuses a stage past DMSH_VK_STAGE_MS)
        if (out->sh[st]) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("program serial %llu has two %s shaders (%016llx, %016llx): the second is used", (unsigned long long)p->serial, stage_name(en->stage), (unsigned long long)out->sh[st]->key, (unsigned long long)key); }
        out->sh[st] = L == LY ? layer_make(LY, key) : vka_shader_make(L, key);
        if (!out->sh[st]) out->bad |= 1u << st;
    }
    // Once for the program, when it lacks a shader or takes one from the layer: the stages the layer lacks and its pairs (a vertex shader of the layer is padded for the
    // pixel shaders it is paired with, so a new pairing of shaders asked for before is recorded too)
    out->uses_layer = ly;
    if (missing || ly) layer_request(p, LY);
    vka_ly_put(&g_ly, LH);
    pthread_mutex_lock(&g_mu);
    if (generation == atomic_load(&g_layer_gen)) pr_put(p->serial, out);   // (the layer grew meanwhile: resolved again at the next draw)
    pthread_mutex_unlock(&g_mu);
    return 1;
}
unsigned vka_prog_stage_mask(const prog_t *p) {
    if (!p || !p->nstage) return 0;
    static struct { uint64_t serial; unsigned mask; } memo[256];   // (a program's serial is new at each SetShaders: hle_nvn.c)
    unsigned h = (unsigned)(p->serial ^ p->serial >> 8) & 255u;
    if (p->serial && memo[h].serial == p->serial) return memo[h].mask;
    if (!vka_shader_lib_ready()) return VKA_ST_UNKNOWN;
    pthread_mutex_lock(&g_mu); prent *e = p->serial ? pr_find(p->serial) : NULL; vka_progsh ps; if (e) ps = e->ps; pthread_mutex_unlock(&g_mu);
    unsigned m = 0;
    if (e && !(ps.bad & VKA_BAD_MISSING)) {   // resolved: its shaders, which the run-time layer may have supplied
        for (int st = 0; st < VKA_NSTAGE; st++) if (ps.sh[st] || (ps.bad >> st & 1)) m |= 1u << st;   // (a refused shader still names its stage)
        memo[h].serial = p->serial; memo[h].mask = m; return m;
    }
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        uint8_t md[8];
        if (!prog_key(p, i, md)) { m |= VKA_ST_UNKNOWN; continue; }
        const dmsh_vk_entry *en = main_find(vka_shlib_key(md));
        int st = en ? vka_nvn_stage(en->stage) : -1;
        m |= st >= 0 ? 1u << st : VKA_ST_UNKNOWN;
    }
    if (p->serial && !(m & VKA_ST_UNKNOWN)) { memo[h].serial = p->serial; memo[h].mask = m; }   // (unknown: asked again, the layer may get the shader)
    return m;
}
#endif
