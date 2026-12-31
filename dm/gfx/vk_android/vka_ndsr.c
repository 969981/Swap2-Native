// agl's NDSR upscaler network replaced by FSR 1 EASU on the Vulkan replay (DM_VK_NDSR=fsr; docs/reference/rendering.md "agl's NDSR upscaler network replaced by FSR 1
// EASU on the Vulkan replay"). agl's light upscaler (agl_ndsr_vr_light.pck; Zelda: Ocarina of Time's fa3033d05c0a41d6) is a purely spatial network: one sampled input,
// one storage output, its weights in a storage buffer, and its sizes in the push bank (no history, motion or depth). Its HMMA blocks have no tensor cores to run on
// here: about 7.2 ms of a 33 ms frame on the Adreno 830. This is a deliberate workaround for that platform limit, opt-in and with a quality loss: the dispatch keeps
// its slot, descriptors and group count, and its pipeline is our own compute (fsr/ndsr_easu.comp), FSR 1 EASU from the network's input to its output. The three
// cheap anti-aliasing passes before it (edge classification, blend weights, the blend that packs the input) stay as they are. An output format without storage
// support (Zelda's B10G11R11_UFLOAT on Adreno, where a float storage view of it is refused and its stores go nowhere) takes the packed variant: each texel's 32-bit
// word stored through an R32_UINT view, the binding entered in the dispatch's vka_imgrt so stage_writes asks for that view (vka_ndsr_pipeline).
// Switches (live): DM_VK_NDSR = net (default: the network) | fsr (EASU) | bilinear; DM_VK_NDSR_INPUT = linear (default) | sqrt (the input holds sqrt(colour), the
// output the colour: agl's light upscaler, whose blend a335c1db6270c355 packs sqrt as RGB9E5); DM_VK_NDSR_MAP = full (default: the whole input onto the whole
// output) | push (agl's push bank mapping, experimental); DM_VK_NDSR_LOG=1: the push bank once per input and output size; DM_VK_EASU_FULL=1: AMD's full EASU
// instead of the lighter one (fsr/fsr_easu_light.h; docs/reference/rendering.md).
// DM_VK_NDSR=npu (a prototype, off by default): the Hexagon NPU gives a correction at the input's size and the GPU upscales with EASU and adds it (vka_npu.c).
// DM_VK_NDSR=gsr2 (off by default, experimental): a temporal upscaler in the slot, Snapdragon GSR2 3-pass on camera motion from depth ("The temporal path" below), FSR 1
// EASU where it cannot run; DM_VK_NDSR_CAM_LOG=<frames> (diagnostic, any mode): the scene camera block and the depth it would use, at that many dispatches.
// DM_VK_NDSR_DUMP=<n> (diagnostic, with the network running): every n-th dispatch's input and the network's output as a training pair for the NPU path's network
// ("Training pairs" below)
#include "vka_ndsr.h"
#include "vka_ndsr_spv.h"
#include <stdlib.h>
#include <string.h>

// ---------- Plain C (the PC test builds this part with VKA_NDSR_PURE) ----------
#define DESC_COMBINED 1   // VkDescriptorType: VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
#define DESC_STORAGE_IMAGE 3
#define DESC_UNIFORM_BUFFER 6
int vka_ndsr_match(const dmsh_vk_entry *e, const dmsh_vk_bind *b, uint16_t *tex_b, uint16_t *img_b, uint16_t *bank_b) {
    if (!e || !b || e->stage != DMSH_VK_STAGE_CS || !(e->flags & DMSH_VK_F_HMMA)) return 0;
    int nt = 0, ni = 0, ns = 0, nb = 0;
    const uint8_t plain = DMSH_VK_DIM_ARRAY | DMSH_VK_DIM_MS | DMSH_VK_DIM_DEPTH | DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT;
    for (unsigned i = 0; i < e->bind_count; i++) {
        const dmsh_vk_bind *x = &b[i];
        switch (x->kind) {
        case DMSH_VK_KIND_TEX:
            if (x->desc != DESC_COMBINED || !x->skind || (x->dim & DMSH_VK_DIM_MASK) != 1 || (x->dim & plain) || x->count > 1) return 0;
            nt++; *tex_b = x->binding; break;
        case DMSH_VK_KIND_IMG:
            if (x->desc != DESC_STORAGE_IMAGE || !(x->flags & DMSH_VK_BF_RW) || (x->flags & DMSH_VK_BF_ATOMIC) || (x->dim & DMSH_VK_DIM_MASK) != 1 || (x->dim & plain) || x->count > 1) return 0;
            ni++; *img_b = x->binding; break;
        case DMSH_VK_KIND_SBUF:
            if (x->flags & DMSH_VK_BF_RW) return 0;
            ns++; break;
        case DMSH_VK_KIND_DRVCB:
            if (x->reg == DMSH_PUSH_BANK) { if (x->desc != DESC_UNIFORM_BUFFER) return 0; nb++; *bank_b = x->binding; }
            break;
        case DMSH_VK_KIND_SUPPORT: break;
        default: return 0;   // anything else (a shared memory spill buffer, global memory, pools, more textures): not this interface
        }
    }
    return nt == 1 && ni == 1 && ns == 1 && nb == 1;
}
int vka_ndsr_pack_of(int vkformat) { return vkformat == 122 ? VKA_NDSR_PACK_B10G11R11 : vkformat == 37 ? VKA_NDSR_PACK_RGBA8 : VKA_NDSR_PACK_NONE; }   // (VkFormat numbers)
uint32_t *vka_ndsr_words(int packed, uint16_t tex_b, uint16_t img_b, uint16_t bank_b, size_t *n) {
    const uint32_t *src = packed ? vka_ndsr_easu_packed : vka_ndsr_easu;
    size_t bytes = packed ? sizeof vka_ndsr_easu_packed : sizeof vka_ndsr_easu, nw = bytes / 4;
    uint32_t *w = malloc(bytes); if (!w) return NULL;
    memcpy(w, src, bytes);
    int seen = 0;
    for (size_t i = 5; i < nw;) {   // (after the header) OpDecorate <id> Binding <n>: opcode 71, decoration 33
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || i + len > nw) { free(w); return NULL; }
        if (op == 71 && len == 4 && w[i + 2] == 33) {
            uint32_t v = w[i + 3];
            if (v == 100) { w[i + 3] = tex_b; seen |= 1; } else if (v == 101) { w[i + 3] = img_b; seen |= 2; } else if (v == 102) { w[i + 3] = bank_b; seen |= 4; }
        }
        i += len;
    }
    if (seen != 7) { free(w); return NULL; }
    *n = nw; return w;
}

#ifndef VKA_NDSR_PURE
// ---------- The replay ----------
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/stat.h>
#include "vka_ndsr_tsr_spv.h"   // the temporal path's motion pass and the no-op network dispatch
#include "vka_npu.h"
#include "vka_s2nfg.h"

static struct { int mode, enc, map, log, full, camlog, dump, dmax, jit, camscan; } g_sw;   // mode: 0 net, 1 fsr, 2 bilinear, 3 nearest, 4 gsr2 (the temporal path), 5 npu (vka_npu.c)
static _Atomic int g_jit_on;
static _Atomic int g_scan_left; static _Atomic uint64_t g_scan_size;   // DM_VK_NDSR_CAM_SCAN: the frames still to scan, the network input's size (w << 32 | h) the scene passes have   // DM_VK_NDSR_JITTER's phase count while DM_VK_NDSR=gsr2, else 0 ("The scene's jitter")
static uint32_t g_sw_gen;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_tsr_want;   // the switches ask for the camera or the depth (gsr2, npu or the camera log): vka_ndsr_note_rt records only then
uint64_t vka_frame(void);
static void switches(void) {   // read again after a live change (vka_env_gen), under g_mu
    uint32_t g = atomic_load(&vka_env_gen);
    if (g == g_sw_gen) return;
    g_sw_gen = g;
    char v[64];
    g_sw.mode = !vka_env_str("DM_VK_NDSR", v, sizeof v) || !strcmp(v, "net") || !strcmp(v, "0") ? 0 : !strcmp(v, "bilinear") ? 2 : !strcmp(v, "nearest") ? 3 : !strcmp(v, "fsr") || !strcmp(v, "1") ? 1 :
                !strcmp(v, "gsr2") ? 4 : !strcmp(v, "npu") || !strcmp(v, "s2nsr") ? 5 : -1;
    if (g_sw.mode < 0) { VRED("DM_VK_NDSR=%s: not net, fsr, bilinear, nearest, gsr2, npu or s2nsr; the network runs", v); g_sw.mode = 0; }
    g_sw.enc = vka_env_str("DM_VK_NDSR_INPUT", v, sizeof v) && !strcmp(v, "sqrt") ? VKA_NDSR_ENC_SQRT : VKA_NDSR_ENC_LINEAR;
    g_sw.map = vka_env_str("DM_VK_NDSR_MAP", v, sizeof v) && !strcmp(v, "push") ? VKA_NDSR_MAP_PUSH : VKA_NDSR_MAP_FULL;
    g_sw.log = vka_env_str("DM_VK_NDSR_LOG", v, sizeof v) && atoi(v) > 0;
    g_sw.full = vka_env_str("DM_VK_EASU_FULL", v, sizeof v) && atoi(v) > 0;
    g_sw.camlog = vka_env_str("DM_VK_NDSR_CAM_LOG", v, sizeof v) ? atoi(v) : 0;
    if (g_sw.camlog < 0) g_sw.camlog = 0;
    g_sw.dump = vka_env_str("DM_VK_NDSR_DUMP", v, sizeof v) ? atoi(v) : 0;
    if (g_sw.dump < 0) g_sw.dump = 0;
    g_sw.dmax = vka_env_str("DM_VK_NDSR_DUMP_MAX", v, sizeof v) ? atoi(v) : 200;
    atomic_store(&g_tsr_want, g_sw.mode == 4 || g_sw.mode == 5 || g_sw.camlog > 0 || vka_s2nfg_on());   // (S2NFG: the depth for its records, vka_s2nfg_capture)
    g_sw.jit = vka_env_str("DM_VK_NDSR_JITTER", v, sizeof v) ? atoi(v) : 0;
    if (g_sw.jit < 0) g_sw.jit = 0; if (g_sw.jit > 1024) g_sw.jit = 1024;
    atomic_store(&g_jit_on, g_sw.mode == 4 ? g_sw.jit : 0);
    g_sw.camscan = vka_env_str("DM_VK_NDSR_CAM_SCAN", v, sizeof v) ? atoi(v) : 0;
    atomic_store(&g_scan_left, g_sw.camscan > 0 ? g_sw.camscan : 0);
}

// Pipelines made, by shader, layout and modes; the sizes logged, by shader and modes; the shaders refused (logged once each). pack: VKA_NDSR_PACK_* (NONE: the float store)
enum { NPIPE = 64, NLOG = 64, NREF = 32 };
static struct { uint64_t key; VkPipelineLayout layout; int enc, map, kernel, pack; VkPipeline p; } g_pipe[NPIPE];
static int g_npipe;
static struct { uint64_t key; uint32_t iw, ih, ow, oh; int enc, map, kernel, pack, push; } g_log[NLOG];
static int g_nlog;
static uint64_t g_ref[NREF]; static int g_nref;
static void refused(uint64_t key, const char *why) {   // under g_mu
    for (int i = 0; i < g_nref; i++) if (g_ref[i] == key) return;
    if (g_nref < NREF) g_ref[g_nref++] = key;
    VRED("NDSR network %016llx not replaced (DM_VK_NDSR): %s; the network runs", (unsigned long long)key, why);
}

static VkPipeline make(vka_shader *cs, const vka_layout *lay, uint16_t tb, uint16_t ib, uint16_t bb, int enc, int map, int kernel, int pack) {   // under g_mu
    for (int i = 0; i < g_npipe; i++)
        if (g_pipe[i].key == cs->key && g_pipe[i].layout == lay->layout && g_pipe[i].enc == enc && g_pipe[i].map == map && g_pipe[i].kernel == kernel && g_pipe[i].pack == pack) return g_pipe[i].p;
    if (g_npipe == NPIPE) { refused(cs->key, "more than 64 pipelines"); return VK_NULL_HANDLE; }
    size_t nw = 0; uint32_t *w = NULL;
    if (kernel == VKA_NDSR_KERNEL_NOOP) { nw = sizeof vka_ndsr_noop / 4; if ((w = malloc(sizeof vka_ndsr_noop))) memcpy(w, vka_ndsr_noop, sizeof vka_ndsr_noop); }   // (no bindings to place)
    else w = vka_ndsr_words(pack != VKA_NDSR_PACK_NONE, tb, ib, bb, &nw);
    VkPipeline p = VK_NULL_HANDLE; VkShaderModule m = VK_NULL_HANDLE; VkResult r = VK_ERROR_UNKNOWN;
    if (w) {
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = w};
        r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        free(w);
    }
    if (!r) {
        int32_t sv[4] = {enc, map, kernel, pack ? pack : VKA_NDSR_PACK_B10G11R11};   // (the float module has no constant 3: an entry for an absent ID is allowed)
        VkSpecializationMapEntry se[4] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}, {3, 12, 4}};
        VkSpecializationInfo si = {4, se, sizeof sv, sv};
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = lay->layout,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main", .pSpecializationInfo = &si}};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);   // (a small module: no pipeline cache)
        vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (r) p = VK_NULL_HANDLE;
    }
    if (!p) VRED("NDSR network %016llx: its FSR 1 pipeline was not made (%s %d); the network runs", (unsigned long long)cs->key, w ? "vkCreate*" : "no placeholder bindings in the module", r);
    g_pipe[g_npipe++] = (typeof(g_pipe[0])){cs->key, lay->layout, enc, map, kernel, pack, p};   // (a failure is kept too: not tried again)
    return p;
}

// ---------- The temporal path (DM_VK_NDSR=gsr2) and the camera diagnostic (DM_VK_NDSR_CAM_LOG) ----------
// Step B of docs/ANALISE-SGSR2-FSR31-FRAMEGEN-2026-11-16.md. agl's NDSR network is spatial and the game hands it no motion, so the temporal path makes the motion of
// the camera from the scene's depth: this frame's point from its depth, taken through prev_VP * inverse(VP) (vka_tsr_cam.h, in double) to the previous frame's
// (fsr/ndsr_tsr.comp), and runs Snapdragon GSR2 3-pass (vka_dlss.c vka_dlss_gsr2_views) from the network's input to its output; the network's own dispatch then runs
// a no-op in its slot. The game has no jitter: GSR2 stabilizes and smooths what moves with the camera (DM_VK_NDSR_JITTER adds one: "The scene's jitter" below); Link
// and the NPCs move by themselves, which the depth clip and velocity rejection of GSR2's tune catch (ghosting is what to look at). The camera lives in a game's scene constant block, so it is read only on the builds
// whose layout is known (k_tsr_cam, by the main module's build ID); without one, or without a camera, depth or output it can use, the dispatch runs FSR 1 EASU as
// DM_VK_NDSR=fsr does. The history starts again on a new size, another depth image, a frame not right after the last, or a camera cut (vka_tsr_cut).
// Inputs found: the camera block among the uniform buffers bound at the dispatch (the layout's stage and slot first, then any graphics stage's buffer of the block's
// size); the depth: the last D32F depth target of the input's size the replay set this frame (vka_ndsr_note_rt, from vka_exec.c OP_SET_RT), else the live D32F
// image of that size used this frame (a scan, cached by serial)
#include "vka_dlss.h"
#include "vka_tsr_cam.h"
#include "../../host/plat/plat.h"

// The scene camera blocks known, by main build. Rows of four floats (vka_tsr_cam.h). The Ocarina of Time row is the profile's `build v131072` main; its layout is the
// semantics NX2navi (recompiled vertex shaders) and Lichii #606 ("vertex cbuf 3") describe, not yet checked on this build: DM_VK_NDSR_CAM_LOG=<frames> logs the
// block's rows, the jitter terms and the depth chosen, to check it on a phone (still camera, then turning) before the temporal path is trusted
typedef struct { const char *main; uint32_t size; int vrow, prow, stage, slot; const char *what; } tsr_layout;
static const tsr_layout k_tsr_cam[] = {
    {"e0f3ccfaf50065ae4ea01eb5aeb13b1a", 0x3500, 0, 7, 0, 3, "Zelda: Ocarina of Time v131072: the scene context block (view rows 0-2, projection rows 7-10; NX2navi / Lichii semantics, unverified here)"},
    {"e25c90c1c136638885659fd55bf8a03b", 0x980, 0, 7, 0, 0, "Donkey Kong Bananza v458752: agl's scene block (view rows 0-2, projection rows 7-10, as Ocarina of Time's in a 0x980-byte block; found with DM_VK_NDSR_CAM_SCAN, 2026-12-05)"},
};
static const tsr_layout *tsr_layout_now(void) {   // under g_mu
    static int done; static const tsr_layout *l;
    if (done) return l;
    done = 1;
    const char *b = dm_main_build();
    for (size_t i = 0; i < sizeof k_tsr_cam / sizeof *k_tsr_cam; i++) if (b && !strncmp(b, k_tsr_cam[i].main, 32)) l = &k_tsr_cam[i];
    if (l) VLOG("NDSR temporal: main build %s: %s", b, l->what);
    else VLOG("NDSR temporal: no scene camera layout for main build %s: DM_VK_NDSR=gsr2 runs FSR 1 EASU, DM_VK_NDSR_CAM_LOG has nothing to read", b && *b ? b : "(none)");
    return l;
}
static int guest_read(uint64_t addr, void *out, size_t n) {   // as vka_draw.c cpu_read: the bytes the CPU sees now, with the kept inline updates over them
    if (vka_addr(addr, n, NULL, NULL, NULL)) memcpy(out, (const void *)(uintptr_t)addr, n);
    else if (plat_mem_read(addr, out, n)) return 0;
    vka_ub_cpu_overlay(addr, out, n);
    return 1;
}
// The camera block bound at the dispatch: the layout's stage and slot when it holds a buffer of the block's size, else the first graphics stage's (0-4, 6, 7). Reads the
// floats up to the projection's last row into blk; *where = stage << 8 | slot, *nc = how many bindings of that size there were. 0 = none
enum { TSR_NF = 64 };
static int tsr_block(const vka_dstate *d, const tsr_layout *l, float blk[TSR_NF], int *where, int *nc, uint64_t *addr) {
    static const int st[] = {0, 1, 2, 3, 4, 6, 7};
    int n = 0, w = -1;
    if (d->b.ubo[l->stage][l->slot].size == l->size && d->b.ubo[l->stage][l->slot].addr) w = l->stage << 8 | l->slot;
    for (size_t i = 0; i < sizeof st / sizeof *st; i++) for (int s = 0; s < 16; s++)
        if (d->b.ubo[st[i]][s].size == l->size && d->b.ubo[st[i]][s].addr) { n++; if (w < 0) w = st[i] << 8 | s; }
    *nc = n; *where = w;
    if (w < 0) return 0;
    *addr = d->b.ubo[w >> 8][w & 0xff].addr;
    size_t need = (size_t)(l->prow + 4) * 16; if (need > TSR_NF * 4) return 0;
    return guest_read(*addr, blk, need);
}

// The depth targets the replay set (vka_ndsr_note_rt): the last one of each size this frame
enum { TSR_NRT = 4 };
static struct { tex_t depth; uint32_t w, h; uint64_t frame; } g_rt[TSR_NRT];
static int g_rt_n;
static int nvn_d32f(int f) { return f == 0x34 || f == 0x36; }   // NVN D32F, D32F_S8
void vka_ndsr_note_rt(const p_set_rt *rt) {
    if (!atomic_load_explicit(&g_tsr_want, memory_order_relaxed) || !rt || !rt->depth || !nvn_d32f(rt->depth->d.format)) return;
    uint32_t w = rt->depth->d.width, h = rt->depth->d.height; uint64_t f = vka_frame();
    pthread_mutex_lock(&g_mu);
    int i = 0; while (i < g_rt_n && !(g_rt[i].w == w && g_rt[i].h == h)) i++;
    if (i == g_rt_n) { if (g_rt_n < TSR_NRT) g_rt_n++; else { i = 0; for (int k = 1; k < TSR_NRT; k++) if (g_rt[k].frame < g_rt[i].frame) i = k; } }
    g_rt[i].depth = *rt->depth; g_rt[i].w = w; g_rt[i].h = h; g_rt[i].frame = f;
    pthread_mutex_unlock(&g_mu);
}

static struct {
    int have; vka_m4 vp, view; uint64_t frame, dserial, oserial; uint32_t iw, ih;   // the last frame's camera (and its depth and output images), for the reprojection
    vka_dlss_wimg col, mot, dep;   // the linear colour, the motion, the reversed depth (render size)
    VkPipeline pipe; int pstate;   // fsr/ndsr_tsr.comp in the stand-in's layout
    uint64_t scan_serial, scan_frame, n;
    uint32_t logs, log_gen;
} T;

// ---------- The scene's jitter (DM_VK_NDSR_JITTER=<phases>, with DM_VK_NDSR=gsr2; off by default, experimental) ----------
// The game renders no sub-pixel jitter, so the temporal path only steadies what the camera moves: every frame samples the scene at the same points, and the output
// holds no detail the input lacks. With jitter, the passes that draw the scene (those whose depth attachment is a D32F level of the network input's size: the depth
// pre-pass, the opaque passes that test it EQUAL, decals and transparents over it) draw, where they test depth (vka_draw.c), with their viewport moved by a Halton(2, 3)
// offset of -0.5 .. 0.5 pixels, the frame's phase out of <phases>, and GSR2 takes that offset (its jitter: the point that belongs at p was drawn at p + j) and
// accumulates the samples into the output, as NX2navi's DLSS path does for this game (its jitter on the scene-depth draws only, the EQUAL pre-pass included). Passes
// without the scene depth (shadow maps, full-screen post-processing at the input's size, the HUD after the upscaler) are not moved. Not one depth image: Ocarina of
// Time's pre-pass writes one 976x549 D32F image, and its colour passes test EQUAL against another of that size (a copy of it), so a pass is the scene's by its depth's
// format and size (found 2026-12-05 on the POCO with DM_VK_NDSR_JITTER_LOG: the pre-pass alone moved, every EQUAL test failed and the picture was the fog's white).
// The offset of a frame is published after the temporal path ran (tsr_run, for the next frame's scene) with the input's size and frame; a pass takes it only while
// its depth has that size and the path ran in the last frame, so a frame without the temporal path (a fall back to EASU, another mode, a menu with no NDSR) draws
// unjittered
static struct { _Atomic uint64_t size, frame; _Atomic uint32_t jx, jy; uint32_t phase; uint64_t passes; } J;   // size: w << 32 | h, 0 = none
static float halton(uint32_t i, uint32_t b) { float f = 1, r = 0; while (i) { f /= (float)b; r += f * (float)(i % b); i /= b; } return r; }
int vka_ndsr_jitter(uint32_t w, uint32_t h, float j[2]) {
    if (!atomic_load_explicit(&g_jit_on, memory_order_relaxed) || atomic_load_explicit(&J.size, memory_order_relaxed) != ((uint64_t)w << 32 | h)) return 0;
    if (vka_frame() > atomic_load_explicit(&J.frame, memory_order_relaxed) + 1) return 0;
    uint32_t x = atomic_load_explicit(&J.jx, memory_order_relaxed), y = atomic_load_explicit(&J.jy, memory_order_relaxed);
    memcpy(&j[0], &x, 4); memcpy(&j[1], &y, 4); J.passes++;
    return 1;
}
static void jit_publish(uint64_t size, uint64_t frame) {   // under g_mu, after the temporal path ran: the next frame's offset (size w << 32 | h; 0: none)
    int n = atomic_load(&g_jit_on);
    if (!n || !size) { atomic_store(&J.size, 0); return; }
    J.phase = (J.phase + 1) % (uint32_t)n;
    float k = VKA_ENVF("DM_VK_NDSR_JITTER_SCALE", 1);   // (diagnostic, live: the offsets' size, 1 = -0.5 .. 0.5 pixels)
    float x = (halton(J.phase + 1, 2) - 0.5f) * k, y = (halton(J.phase + 1, 3) - 0.5f) * k; uint32_t xb, yb; memcpy(&xb, &x, 4); memcpy(&yb, &y, 4);
    atomic_store(&J.jx, xb); atomic_store(&J.jy, yb); atomic_store(&J.frame, frame); atomic_store(&J.size, size);
}
// RCAS's strength (0..1) while the scene is jittered: DM_VK_NDSR_JITTER_SHARP (0..100, live, default 60; below 0: DM_VK_DLSS_SHARP's). The accumulated output is softer
// than one frame's (GSR2 blends the jittered samples): measured 2026-12-05 on the POCO (Zelda, Hyrule Field; the mean absolute Laplacian of the game frame's luma, 3
// frames a setting, two rounds), agl's network gave 53-63 on the far wall and 81 on the near grass, jitter at RCAS 15 (DM_VK_DLSS_SHARP's default) 36-37 and 40-42,
// 50: 50-52 and 58-65, 70: 63-71 and 76-85; 70 drew the wall sharper than the network and without its stair steps, the near grass grainier (it sways in the wind,
// which the camera's motion does not follow), so 60
static float jit_sharp(void) { float v = VKA_ENVF("DM_VK_NDSR_JITTER_SHARP", 60); return v < 0 ? -1 : (v > 100 ? 100 : v) / 100; }
// The offset this frame's scene was drawn with: the published one when it was for this size and the last frame, else none
static int jit_now(uint64_t size, uint64_t frame, float j[2]) {
    j[0] = j[1] = 0;
    if (!atomic_load(&g_jit_on) || atomic_load(&J.size) != size || frame > atomic_load(&J.frame) + 1) return 0;
    uint32_t x = atomic_load(&J.jx), y = atomic_load(&J.jy); memcpy(&j[0], &x, 4); memcpy(&j[1], &y, 4);
    return 1;
}
// The scene depth of w x h for this frame: the hook's (a tex_t, made into its image with vka_tex_get), else the scan's (a held reference; *held set, dropped by the
// caller). The scan takes the D32F images of that size used this frame (last_frame), the one used last (last_fence) when there are several. *how names the source
static vka_img *tsr_depth(uint32_t w, uint32_t h, VkCommandBuffer cb, vka_img **held, const char **how, int *ncand) {
    uint64_t f = vka_frame(); *held = NULL; *ncand = 0;
    for (int i = 0; i < g_rt_n; i++) if (g_rt[i].w == w && g_rt[i].h == h && g_rt[i].frame == f) {
        vka_img *z = vka_tex_get(&g_rt[i].depth, cb);
        if (z && (z->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)) { *how = "the last depth target of the input's size (OP_SET_RT)"; *ncand = 1; return z; }
    }
    *how = "the live D32F image of the input's size used this frame (scan)";
    if (T.scan_serial && f - T.scan_frame < 120) {   // the cached one while it is still used every frame
        vka_img *z = vka_tex_acquire(T.scan_serial);
        if (z && z->w == w && z->h == h && atomic_load(&z->last_frame) + 1 >= f) { *held = z; *ncand = 1; return z; }
        if (z) vka_tex_drop(z);
    }
    enum { MAXL = 8192 }; static vka_img **buf; if (!buf && !(buf = malloc(MAXL * sizeof *buf))) return NULL;
    int n = vka_tex_live_refs(buf, MAXL), c = 0; vka_img *best = NULL;
    for (int i = 0; i < n; i++) {
        vka_img *z = buf[i];
        if ((z->f.vk == VK_FORMAT_D32_SFLOAT || z->f.vk == VK_FORMAT_D32_SFLOAT_S8_UINT) && z->w == w && z->h == h && z->samples == 1 && z->base == 0 &&
            (z->usage & VK_IMAGE_USAGE_SAMPLED_BIT) && atomic_load(&z->last_frame) + 1 >= f) {
            c++; if (!best || atomic_load(&z->last_fence) > atomic_load(&best->last_fence)) best = z; }
    }
    for (int i = 0; i < n; i++) if (buf[i] != best) vka_tex_drop(buf[i]);
    *ncand = c; T.scan_serial = best ? best->serial : 0; T.scan_frame = f;
    *held = best; return best;
}
static void tsr_logrows(const char *what, const float *blk, int row, int nrows) {
    for (int r = 0; r < nrows; r++) { const float *v = blk + (row + r) * 4; VLOG("NDSR camera:   %s row %d: %.6g %.6g %.6g %.6g", what, row + r, v[0], v[1], v[2], v[3]); }
}
// DM_VK_NDSR_CAM_LOG=<frames>: the camera block, the jitter terms and the depth at this many NDSR dispatches (counted again after a live change of the switch)
static void tsr_cam_log(const vka_dstate *d, const tsr_layout *l, uint32_t iw, uint32_t ih, VkCommandBuffer cb) {
    if (T.log_gen != g_sw_gen) { T.log_gen = g_sw_gen; T.logs = 0; }
    if (T.logs >= (uint32_t)g_sw.camlog) return;
    T.logs++;
    float blk[TSR_NF]; int where = -1, nc = 0; uint64_t addr = 0;
    if (!tsr_block(d, l, blk, &where, &nc, &addr)) {
        char b[512]; size_t o = 0;
        for (int s = 0; s < 16 && o < sizeof b - 32; s++) if (d->b.ubo[0][s].size) o += (size_t)snprintf(b + o, sizeof b - o, " %d:%#llx", s, (unsigned long long)d->b.ubo[0][s].size);
        VLOG("NDSR camera (frame %llu): no %#x-byte uniform block bound at the dispatch (vertex slots and sizes:%s)", (unsigned long long)vka_frame(), l->size, o ? b : " none");
    } else {
        vka_m4 v, p; vka_tsr_view_proj(blk, l->vrow, l->prow, &v, &p); double c[3]; vka_tsr_cam_pos(&v, c);
        int zo = vka_depth_zero();
        VLOG("NDSR camera (frame %llu): block at %#llx, stage %d slot %d (%d bound of %#x bytes); camera at %.3f %.3f %.3f; jitter terms P[0][2] %.6g P[1][2] %.6g; depth %s, %s; usable %d",
             (unsigned long long)vka_frame(), (unsigned long long)addr, where >> 8, where & 0xff, nc, l->size, c[0], c[1], c[2], p.m[0][2], p.m[1][2],
             zo ? "near = 0" : "near = -w", vka_tsr_reversed(&p, zo) ? "reversed" : "not reversed", vka_tsr_cam_ok(blk, l->vrow, l->prow));
        tsr_logrows("view", blk, l->vrow, 3); tsr_logrows("projection", blk, l->prow, 4);
    }
    vka_img *held = NULL; const char *how = ""; int ncand = 0;
    vka_img *z = tsr_depth(iw, ih, cb, &held, &how, &ncand);
    if (z) VLOG("NDSR camera:   depth: serial %llu VkFormat %d %ux%u, %s, %d candidate(s)", (unsigned long long)z->serial, z->f.vk, z->w, z->h, how, ncand);
    else VLOG("NDSR camera:   depth: no D32F of %ux%u this frame (hook entries %d)", iw, ih, g_rt_n);
    if (held) vka_tex_drop(held);
}
// DM_VK_NDSR_CAM_SCAN=<frames> (diagnostic, any mode): finds a game's scene camera block for k_tsr_cam. At the NDSR dispatch and at the first depth-testing draw of
// each pass whose depth is a D32F image of the network input's size (vka_draw.c), every uniform buffer bound to a graphics stage (up to its first 16 KiB) is searched,
// at each 16-byte row, for a view (three rows whose 3x3 part is orthonormal, not the identity) and a perspective projection (rows x 0 0 0 / 0 y 0 0 / . . a b /
// 0 0 -1 0, or their transpose); each block with either is logged once a scan: stage, slot, size, the rows found, the camera's position (a view's) and the main build
static void cam_scan_rows(const float *f, int nr, char *out, size_t on) {
    size_t o = 0; out[0] = 0;
    for (int r = 0; r + 3 <= nr && o < on - 96; r++) {   // views: rows r..r+2 (x_view = row . (x, y, z, 1)), or the transpose (rows r..r+3 with the translation in row r+3)
        const float *a = f + r * 4, *b = a + 4, *c = b + 4; int ok = 1;
        for (int i = 0; i < 12 && ok; i++) ok = isfinite(a[i]);
        if (!ok) continue;
        double na = a[0]*a[0]+a[1]*a[1]+a[2]*a[2], nb = b[0]*b[0]+b[1]*b[1]+b[2]*b[2], nc = c[0]*c[0]+c[1]*c[1]+c[2]*c[2];
        double ab = a[0]*b[0]+a[1]*b[1]+a[2]*b[2], ac = a[0]*c[0]+a[1]*c[1]+a[2]*c[2], bc = b[0]*c[0]+b[1]*c[1]+b[2]*c[2];
        if (fabs(na - 1) > 0.02 || fabs(nb - 1) > 0.02 || fabs(nc - 1) > 0.02 || fabs(ab) > 0.02 || fabs(ac) > 0.02 || fabs(bc) > 0.02) continue;
        if (fabsf(a[0] - 1) < 1e-4f && fabsf(b[1] - 1) < 1e-4f && fabsf(c[2] - 1) < 1e-4f) continue;   // (the identity: a model or a screen matrix)
        int tr = r + 4 <= nr && a[3] == 0 && b[3] == 0 && c[3] == 0 && fabsf(f[(r + 3) * 4 + 3] - 1) < 1e-4f;
        double cx, cy, cz;
        if (tr) { const float *t = f + (r + 3) * 4;   // (column-major: the columns are rows here; x_view = sum_k x_k * row_k + t)
            cx = -(a[0]*t[0]+a[1]*t[1]+a[2]*t[2]); cy = -(b[0]*t[0]+b[1]*t[1]+b[2]*t[2]); cz = -(c[0]*t[0]+c[1]*t[1]+c[2]*t[2]); }
        else { cx = -(a[0]*a[3]+b[0]*b[3]+c[0]*c[3]); cy = -(a[1]*a[3]+b[1]*b[3]+c[1]*c[3]); cz = -(a[2]*a[3]+b[2]*b[3]+c[2]*c[3]); }
        o += (size_t)snprintf(out + o, on - o, " view%s@%d (camera %.2f %.2f %.2f)", tr ? "T" : "", r, cx, cy, cz);
        r += 2;
    }
    for (int r = 0; r + 4 <= nr && o < on - 96; r++) {   // projections
        const float *m = f + r * 4; int ok = 1;
        for (int i = 0; i < 16 && ok; i++) ok = isfinite(m[i]);
        if (!ok || !(fabsf(m[0]) > 0.05f) || !(fabsf(m[5]) > 0.05f) || m[1] != 0 || m[4] != 0) continue;
        int pr = m[12] == 0 && m[13] == 0 && fabsf(fabsf(m[14]) - 1) < 1e-4f && m[15] == 0 && m[3] == 0 && m[7] == 0 && m[11] != 0;   // rows: w = -z_view
        int pt = m[3] == 0 && m[7] == 0 && fabsf(fabsf(m[11]) - 1) < 1e-4f && m[15] == 0 && m[12] == 0 && m[13] == 0 && m[14] != 0;   // transposed
        if (!pr && !pt) continue;
        o += (size_t)snprintf(out + o, on - o, " proj%s@%d (%.4g %.4g %.4g %.4g, jitter %.3g %.3g)", pt ? "T" : "", r, m[0], m[5], m[10], pt ? m[14] : m[11],
                              pt ? m[8] : m[2], pt ? m[9] : m[6]);
        r += 3;
    }
}
static void cam_scan(const vka_dstate *d, const char *at) {   // under g_mu
    static const int st[] = {0, 1, 2, 3, 4, 6, 7};
    static float *buf; if (!buf && !(buf = malloc(16384))) return;
    int found = 0;
    for (size_t i = 0; i < sizeof st / sizeof *st; i++) for (int sl = 0; sl < 16; sl++) {
        uint64_t a = d->b.ubo[st[i]][sl].addr, z = d->b.ubo[st[i]][sl].size;
        if (!a || z < 48) continue;
        size_t n = z > 16384 ? 16384 : (size_t)z;
        if (!guest_read(a, buf, n)) continue;
        char rows[1024]; cam_scan_rows(buf, (int)(n / 16), rows, sizeof rows);
        if (!rows[0]) continue;
        found++;
        VLOG("NDSR camera scan (frame %llu, %s): stage %d slot %d, %#llx bytes at %#llx:%s", (unsigned long long)vka_frame(), at, st[i], sl, (unsigned long long)z, (unsigned long long)a, rows);
    }
    if (!found) VLOG("NDSR camera scan (frame %llu, %s): no view or projection in the bound uniform buffers", (unsigned long long)vka_frame(), at);
}
int vka_ndsr_scan_pass(uint32_t w, uint32_t h) {
    return atomic_load_explicit(&g_scan_left, memory_order_relaxed) > 0 && atomic_load_explicit(&g_scan_size, memory_order_relaxed) == ((uint64_t)w << 32 | h);
}
void vka_ndsr_scan_draw(const vka_dstate *d) {
    static uint64_t frame; static int n;
    uint64_t f = vka_frame(); if (f != frame) { frame = f; n = 0; }
    if (++n > 6) return;   // (the first draws of six scene passes a frame)
    pthread_mutex_lock(&g_mu); char at[48]; snprintf(at, sizeof at, "scene pass %d's first draw", n); cam_scan(d, at); pthread_mutex_unlock(&g_mu);
}

static int tsr_fail(const char *why) {   // under g_mu: logged at each change of reason
    static const char *last;
    if (why != last) { last = why; VRED("NDSR temporal: %s: FSR 1 EASU this frame", why); }
    T.have = 0;
    atomic_store(&J.size, 0);   // (the next frame's scene unjittered)
    return 0;
}
// The temporal path for this dispatch: 1 = the output written (the caller binds the no-op pipeline), 0 = not (EASU runs)
static int tsr_run(const vka_dstate *d, const vka_res *t, vka_img *oi, VkCommandBuffer cb) {
    const tsr_layout *l = tsr_layout_now();
    if (!l) return 0;
    vka_img *in = vka_tex_id_img(t->tid, cb);
    if (!in || in->base || in->samples > 1 || !(in->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return tsr_fail("the network's input has no sampled image of its own levels");
    uint32_t iw = in->w, ih = in->h, olv = 0;
    if (!vka_img_lv(oi, &olv)) return tsr_fail("the output's level is not in its image");
    int ow = (int)(oi->w >> olv ? oi->w >> olv : 1), oh = (int)(oi->h >> olv ? oi->h >> olv : 1);
    uint64_t f = vka_frame();
    // A second dispatch in one frame: the game drew two scene frames between two presents (Donkey Kong Bananza: the same input size and output image, 2026-12-05),
    // a step of the history like any other; one into another output (another view) runs EASU, the first one's history kept
    if (T.have && T.frame == f && oi->serial != T.oserial) {
        static int nl; if (nl < 12) { nl++; VLOG("NDSR temporal: frame %llu: a second NDSR dispatch into another output, %ux%u -> %dx%d (output serial %llu, the first's %llu): EASU for it",
                                                  (unsigned long long)f, iw, ih, ow, oh, (unsigned long long)oi->serial, (unsigned long long)T.oserial); }
        return 0;
    }
    float blk[TSR_NF]; int where = -1, nc = 0; uint64_t addr = 0;
    if (!tsr_block(d, l, blk, &where, &nc, &addr)) return tsr_fail("no camera block bound at the dispatch");
    if (!vka_tsr_cam_ok(blk, l->vrow, l->prow)) return tsr_fail("the camera block holds no invertible view-projection");
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, oi->f.vk, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) return tsr_fail("the output's format is no blit destination");
    VkPipelineLayout dl = vka_dlss_layout();
    if (!dl) return tsr_fail("the DLSS stand-in's pipelines are not ready");
    if (!T.pstate) {
        T.pstate = -1;
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_ndsr_tsr, .pCode = vka_ndsr_tsr}; VkShaderModule m = VK_NULL_HANDLE;
        VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = dl};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &T.pipe);
        if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (!r) T.pstate = 1; else VRED("NDSR temporal: the motion pass's pipeline: %d", r);
    }
    if (T.pstate < 0) return tsr_fail("no motion pass pipeline");
    vka_img *held = NULL; const char *how = ""; int ncand = 0;
    vka_img *z = tsr_depth(iw, ih, cb, &held, &how, &ncand);
    if (!z) return tsr_fail("no D32F depth of the input's size this frame");
    // The input through its texture's own view, as the network samples it: agl's E5B9G9R9 input is a texture over the storage of the R11G11B10F scene target (vka_tex.c
    // same_shape, Learned view formats), so its image has the target's format, and a view in the image's format read the packed RGB9E5 words as B10G11R11 (colour noise
    // over the whole picture: found 2026-11-20 on the POCO with DM_VK_NDSR=gsr2). The image's own view only when the texture gives none
    VkImageView cv = vka_tex_id_view(t->tid, cb, 1, 0, NULL);
    if (!cv) cv = vka_view(in, in->f.view ? in->f.view : in->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    VkImageView dv = (z->usage & VK_IMAGE_USAGE_SAMPLED_BIT) && !z->base ? vka_view(z, z->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1, NULL) : VK_NULL_HANDLE;
    if (held) {   // (the scan's image: its use in this submission keeps it, as vka_tex.c img_touch does for an image the replay gets)
        atomic_store(&held->last_frame, f); atomic_store(&held->last_fence, vka_fence_last() + 1);
    }
    uint64_t dserial = z->serial;
    if (held) vka_tex_drop(held);
    if (!cv || !dv) return tsr_fail("no sampled view of the input or the depth");
    if (!vka_dlss_wimg_get(cb, &T.col, iw, ih) || !vka_dlss_wimg_get(cb, &T.mot, iw, ih) || !vka_dlss_wimg_get(cb, &T.dep, iw, ih)) return tsr_fail("work images");
    vka_m4 view, proj, vp; vka_tsr_view_proj(blk, l->vrow, l->prow, &view, &proj); vka_m4_mul(&proj, &view, &vp);
    double tmax = VKA_ENVF("DM_VK_NDSR_TSR_CUT_T", 500), amax = VKA_ENVF("DM_VK_NDSR_TSR_CUT_A", 0.6);
    // A new input size (the game's dynamic resolution) keeps the history: GSR2 reads the previous frame's buffers at their own size (vka_dlss.c gsr2_core), and the motion
    // is made from this frame's depth alone; its depth is another image then, which only at the same size means another scene. DM_VK_NDSR_TSR_SIZE_RESET=1 (diagnostic,
    // live): a new size starts the history again, as before
    int resized = T.have && (T.iw != iw || T.ih != ih);
    const char *why = !T.have ? "first frame" : resized && VKA_ENV("DM_VK_NDSR_TSR_SIZE_RESET", 0) ? "new size" : !resized && T.dserial != dserial ? "another depth image" :
                      f > T.frame + (uint64_t)VKA_ENV("DM_VK_NDSR_TSR_GAP", 4) ? "frames skipped" :
                      vka_tsr_cut(&view, &T.view, tmax, amax) ? "camera cut" : VKA_ENV("DM_VK_NDSR_TSR_RESET", 0) ? "DM_VK_NDSR_TSR_RESET" : NULL;
    int zo = vka_depth_zero(), rv = VKA_ENV("DM_VK_NDSR_TSR_REV", -1);
    float R[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (!why && !vka_tsr_reproj(&vp, &T.vp, zo, R)) why = "the view-projection is singular";
    if (why) for (int i = 0; i < 16; i++) R[i] = i % 5 == 0;   // (no motion on a reset: GSR2 starts its history again anyway)
    vka_tsr_pc pc; memset(&pc, 0, sizeof pc);
    memcpy(pc.r, R, sizeof R); pc.size[0] = (int32_t)iw; pc.size[1] = (int32_t)ih; pc.yup = VKA_ENV("DM_VK_NDSR_TSR_YUP", 1) != 0; pc.zero_one = zo;
    pc.rev = rv < 0 ? vka_tsr_reversed(&proj, zo) : rv != 0; pc.sqrt_in = g_sw.enc == VKA_NDSR_ENC_SQRT;
    vka_barrier(cb);
    { VkImageView v[4] = {dv, cv, dv, dv}; pc.pass = 0; vka_dlss_pass(cb, T.pipe, v, 0, T.col.view, VK_NULL_HANDLE, &pc, iw, ih);
                                           pc.pass = 1; vka_dlss_pass(cb, T.pipe, v, 0, T.mot.view, T.dep.view, &pc, iw, ih); }
    vka_tex_own(oi, cb);
    uint64_t jsz = (uint64_t)iw << 32 | ih;
    float jit[2]; int jitd = jit_now(jsz, f, jit);   // the offset this frame's scene was drawn with ("The scene's jitter")
    if (!VKA_ENV("DM_VK_NDSR_JITTER_TELL", 1)) jit[0] = jit[1] = 0;   // (diagnostic, live: GSR2 not told the offset)
    if (!vka_dlss_gsr2_views(cb, 1, T.col.view, T.dep.view, T.mot.view, (int)iw, (int)ih, why != NULL, oi, olv, 0, 0, 0, ow, oh, jit[0], jit[1],
                             jitd ? jit_sharp() : -1)) return tsr_fail("GSR2 did not run");
    vka_img_written(oi);
    jit_publish(jsz, f);
    T.vp = vp; T.view = view; T.have = 1; T.frame = f; T.dserial = dserial; T.oserial = oi->serial; T.iw = iw; T.ih = ih; T.n++;
    if (why || resized || T.n == 1 || !(T.n & (T.n - 1)) || T.n % 1800 == 0) {
        static int nl; if (nl < 64 || T.n % 1800 == 0) { nl++;
            VLOG("NDSR temporal (GSR2 3-pass, camera motion from depth): %ux%u -> %dx%d, depth serial %llu (%s), %s depth, y %s, sqrt input %d, jitter %s %.3f %.3f "
                 "(%d phases; %llu passes jittered)%s%s%s (%llu frames)", iw, ih, ow, oh, (unsigned long long)dserial, how, pc.rev ? "reversed" : "standard", pc.yup ? "up" : "down",
                 pc.sqrt_in, jitd ? "on" : "off", jit[0], jit[1], atomic_load(&g_jit_on), (unsigned long long)J.passes, why ? ", history reset: " : "", why ? why : "",
                 resized && !why ? ", a new size (the history kept)" : "", (unsigned long long)T.n); }
    }
    return 1;
}

// ---------- Training pairs (DM_VK_NDSR_DUMP) ----------
// For the NPU path's network (vka_npu.c), trained on the PC to give what agl's network gives: every n-th dispatch (with the network running, DM_VK_NDSR=net) copies the
// network's input into a host-visible buffer before the dispatch, and the output right after it (vka_ndsr_after, from vka_dispatch: the game clears the output before the
// next frame's network, so a copy at the next dispatch found zeros). Once that submission is done, a thread writes the pair to DM_VK_NDSR_DUMP_DIR (default DM_TEMP/ndsrdump) as pair-<n>.bin: "NDSD", version 1, then as uint32 the
// input's width, height and VkFormat, the output's width, height and VkFormat, the input's encoding (VKA_NDSR_ENC_*), as uint64 the frame, then the input's texels
// and the output's (level olv), rows packed. At most DM_VK_NDSR_DUMP_MAX pairs (200) per process
typedef struct { VkBuffer buf; VkDeviceMemory mem; void *map; size_t in_bytes, out_bytes; uint32_t hdr[7]; uint64_t frame; int n; char dir[400]; } dump_job;
static struct { dump_job *cur; int out_tid; _Atomic int now; uint32_t olv, ow, oh; unsigned calls; int n; } g_dump;   // now: the dispatch being recorded has its input copied
static int dump_bpp(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 ||
           f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ? 4 : f == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 0;
}
static void dump_free(dump_job *j) {
    if (j->map) vk.vkUnmapMemory(V.dev, j->mem);
    if (j->buf) vk.vkDestroyBuffer(V.dev, j->buf, NULL);
    if (j->mem) vk.vkFreeMemory(V.dev, j->mem, NULL);
    free(j);
}
static void *dump_write(void *a) {
    dump_job *j = a; char p[440]; snprintf(p, sizeof p, "%s/pair-%05d.bin", j->dir, j->n);
    FILE *f = fopen(p, "wb"); int ok = 0;
    if (f) {
        uint32_t ver = 1; ok = fwrite("NDSD", 1, 4, f) == 4 && fwrite(&ver, 4, 1, f) == 1 && fwrite(j->hdr, 4, 7, f) == 7 && fwrite(&j->frame, 8, 1, f) == 1 &&
                              fwrite(j->map, 1, j->in_bytes + j->out_bytes, f) == j->in_bytes + j->out_bytes;
        if (fclose(f)) ok = 0;
    }
    if (!ok) VRED_ONCE("NDSR dump: cannot write %s (errno %d)", p, errno);
    else if (j->n == 0 || (j->n + 1) % 50 == 0) VLOG("NDSR dump: pair %d (%ux%u -> %ux%u, frame %llu) in %s", j->n + 1, j->hdr[0], j->hdr[1], j->hdr[3], j->hdr[4], (unsigned long long)j->frame, j->dir);
    dump_free(j); return NULL;
}
static void dump_done(uint64_t a) {   // the completion thread: both copies are in the buffer
    pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, dump_write, (void *)(uintptr_t)a)) dump_free((dump_job *)(uintptr_t)a);
}
static void dump_copy(VkCommandBuffer cb, vka_img *im, uint32_t lv, uint32_t w, uint32_t h, VkBuffer buf, VkDeviceSize off) {
    vka_barrier(cb);
    VkBufferImageCopy r = {off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, 1}, {0, 0, 0}, {w, h, 1}};
    vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &r);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
static void dump_step(const vka_res *t, const vka_res *o, VkCommandBuffer cb) {   // under g_mu, at an NDSR dispatch before it runs
    if (g_dump.cur) { dump_free(g_dump.cur); g_dump.cur = NULL; g_dump.now = 0; VRED_ONCE("NDSR dump: a capture's dispatch was not recorded: that pair dropped"); }
    g_dump.calls++;
    if (!g_sw.dump || g_sw.mode || g_dump.n >= g_sw.dmax || g_dump.calls % (unsigned)g_sw.dump) return;
    vka_img *in = vka_tex_id_img(t->tid, cb), *oi = vka_tex_id_img(o->tid, cb); uint32_t olv = 0;
    if (!in || !oi || !vka_img_lv(oi, &olv) || in->samples != 1 || oi->samples != 1) return;
    int ib = dump_bpp(in->f.vk), ob = dump_bpp(oi->f.vk);
    if (!ib || !ob) { VRED_ONCE("NDSR dump: input VkFormat %d or output VkFormat %d is not one the dump copies", (int)in->f.vk, (int)oi->f.vk); return; }
    uint32_t ow = oi->w >> olv ? oi->w >> olv : 1, oh = oi->h >> olv ? oi->h >> olv : 1;
    dump_job *j = calloc(1, sizeof *j); if (!j) return;
    if (!vka_env_str("DM_VK_NDSR_DUMP_DIR", j->dir, sizeof j->dir)) { const char *tmp = getenv("DM_TEMP"); snprintf(j->dir, sizeof j->dir, "%s/ndsrdump", tmp && *tmp ? tmp : "."); }
    mkdir(j->dir, 0775);
    j->in_bytes = (size_t)in->w * in->h * (size_t)ib; j->out_bytes = (size_t)ow * oh * (size_t)ob;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = j->in_bytes + j->out_bytes, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &j->buf)) { dump_free(j); return; }
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, j->buf, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    if (mt == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &j->mem) || vk.vkBindBufferMemory(V.dev, j->buf, j->mem, 0) || vk.vkMapMemory(V.dev, j->mem, 0, VK_WHOLE_SIZE, 0, &j->map)) {
        j->map = NULL; dump_free(j); VRED_ONCE("NDSR dump: no host-visible buffer"); return; }
    uint32_t h[7] = {in->w, in->h, (uint32_t)in->f.vk, ow, oh, (uint32_t)oi->f.vk, (uint32_t)g_sw.enc}; memcpy(j->hdr, h, sizeof h);
    j->frame = vka_frame(); j->n = g_dump.n++;
    dump_copy(cb, in, 0, in->w, in->h, j->buf, 0);
    g_dump.cur = j; g_dump.now = 1; g_dump.out_tid = o->tid; g_dump.olv = olv; g_dump.ow = ow; g_dump.oh = oh;
}
void vka_ndsr_after(VkCommandBuffer cb) {   // vka_dispatch, after any dispatch is recorded: the capture's output (DM_VK_NDSR_DUMP)
    if (!atomic_load_explicit(&g_dump.now, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_mu);
    dump_job *j = g_dump.cur; g_dump.cur = NULL; g_dump.now = 0;
    if (j) {
        vka_img *po = vka_tex_id_img(g_dump.out_tid, cb); uint32_t lv = g_dump.olv;
        if (po && (po->w >> lv ? po->w >> lv : 1) == g_dump.ow && (po->h >> lv ? po->h >> lv : 1) == g_dump.oh) {
            dump_copy(cb, po, lv, g_dump.ow, g_dump.oh, j->buf, j->in_bytes);
            vka_rp_post_done(dump_done, (uint64_t)(uintptr_t)j);
        } else { VRED_ONCE("NDSR dump: the output's image is gone after the dispatch: that pair dropped"); dump_free(j); }
    }
    pthread_mutex_unlock(&g_mu);
}

// This frame's camera for the NPU path's reprojection of an earlier frame's residual: the temporal path's scene camera block (tsr_block, the main build's layout) and
// depth (tsr_depth) at the input's size. 0 = none (no layout for this build, no block bound, no depth: the residual is used where it was made)
static int npu_cam(const vka_dstate *d, uint32_t iw, uint32_t ih, VkCommandBuffer cb, vka_npu_cam *c) {   // under g_mu
    memset(c, 0, sizeof *c);
    const tsr_layout *l = tsr_layout_now();
    float blk[TSR_NF]; int where = -1, nc = 0; uint64_t addr = 0;
    if (!l || !tsr_block(d, l, blk, &where, &nc, &addr) || !vka_tsr_cam_ok(blk, l->vrow, l->prow)) return 0;
    vka_img *held = NULL; const char *how = ""; int ncand = 0;
    vka_img *z = tsr_depth(iw, ih, cb, &held, &how, &ncand);
    if (!z) return 0;
    VkImageView dv = (z->usage & VK_IMAGE_USAGE_SAMPLED_BIT) && !z->base ? vka_view(z, z->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1, NULL) : VK_NULL_HANDLE;
    if (held) {   // (the scan's image: its use in this submission keeps it, as in tsr_run)
        atomic_store(&held->last_frame, vka_frame()); atomic_store(&held->last_fence, vka_fence_last() + 1); vka_tex_drop(held);
    }
    if (!dv) return 0;
    vka_m4 view, proj; vka_tsr_view_proj(blk, l->vrow, l->prow, &view, &proj); vka_m4_mul(&proj, &view, &c->vp);
    c->depth = dv; c->zero_one = vka_depth_zero(); c->yup = VKA_ENV("DM_VK_NDSR_TSR_YUP", 1) != 0; c->have = 1;
    return 1;
}
// The NPU path for this dispatch (vka_npu.c): 1 = the output written (the caller binds the no-op pipeline), 0 = not (EASU runs; the reason logged at each change)
static int npu_run(const vka_dstate *d, const vka_res *t, vka_img *oi, VkCommandBuffer cb) {   // under g_mu
    static char last[192]; char why[192] = "";
    vka_img *in = vka_tex_id_img(t->tid, cb); uint32_t olv = 0;
    VkImageView cv = in ? vka_tex_id_view(t->tid, cb, 1, 0, NULL) : VK_NULL_HANDLE;
    if (!cv && in && !in->base && in->samples == 1 && (in->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) cv = vka_view(in, in->f.view ? in->f.view : in->f.vk, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    if (!in || !cv) snprintf(why, sizeof why, "the network's input has no sampled view");
    else if (!vka_img_lv(oi, &olv)) snprintf(why, sizeof why, "the output's level is not in its image");
    else {
        int ow = (int)(oi->w >> olv ? oi->w >> olv : 1), oh = (int)(oi->h >> olv ? oi->h >> olv : 1);
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, oi->f.vk, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) snprintf(why, sizeof why, "the output's format is no blit destination");
        else {
            vka_npu_cam cam; npu_cam(d, in->w, in->h, cb, &cam);
            if (vka_npu_run(cb, cv, in->w, in->h, g_sw.enc, oi, olv, ow, oh, &cam, NULL, why, sizeof why)) { last[0] = 0; return 1; }
        }
    }
    if (strcmp(why, last)) { snprintf(last, sizeof last, "%s", why); VLOG("NDSR on the NPU: %s: FSR 1 EASU this frame", why); }
    return 0;
}

static const vka_res *res_at(const vka_res *r, int n, uint16_t binding) { for (int i = 0; i < n; i++) if (r[i].binding == binding) return &r[i]; return NULL; }

static void log_sizes(const vka_dstate *d, uint64_t key, const vka_res *t, const vka_res *o, const vka_img *b, int enc, int map, int kernel, int pack, VkCommandBuffer cb) {   // under g_mu
    vka_img *a = vka_tex_id_img(t->tid, cb);
    uint32_t iw = a ? a->w : 0, ih = a ? a->h : 0, ow = b ? b->w : 0, oh = b ? b->h : 0;
    int i = 0; while (i < g_nlog && !(g_log[i].key == key && g_log[i].iw == iw && g_log[i].ih == ih && g_log[i].ow == ow && g_log[i].oh == oh && g_log[i].enc == enc && g_log[i].map == map && g_log[i].kernel == kernel && g_log[i].pack == pack)) i++;
    if (i == g_nlog) {
        if (g_nlog == NLOG) return;
        g_log[g_nlog++] = (typeof(g_log[0])){key, iw, ih, ow, oh, enc, map, kernel, pack, 0};
        VLOG("NDSR network %016llx replaced by %s (input %s, %s mapping, %ux%u -> %ux%u; texture IDs %d -> %d; output VkFormat %d %s)", (unsigned long long)key, kernel == VKA_NDSR_KERNEL_NEAREST ? "nearest" : kernel == VKA_NDSR_KERNEL_BILINEAR ? "bilinear" : kernel == VKA_NDSR_KERNEL_EASU_FULL ? "FSR 1 EASU (AMD's full)" : "FSR 1 EASU (the lighter)",
             enc ? "sqrt" : "linear", map ? "push bank" : "full-image", iw, ih, ow, oh, t->tid, o->tid, b ? (int)b->f.vk : 0,
             pack ? "without storage support: packed words through an R32_UINT view" : "stored as floats");
    }
    if (g_sw.log && !g_log[i].push) {   // agl's c24 as the dispatch sees it (vka_bstate.push[1][0], the bytes vka_drv_fill copies for DMSH_PUSH_BANK)
        g_log[i].push = 1;
        const uint8_t *p = d->b.push[1][0];
        for (int row = 0; row < 8; row++) {
            uint32_t u[4]; float f[4]; memcpy(u, p + 16 * row, 16); memcpy(f, p + 16 * row, 16);
            VLOG("NDSR %016llx c24[%d] = %08x %08x %08x %08x (%g %g %g %g) (%d %d %d %d)", (unsigned long long)key, row, u[0], u[1], u[2], u[3], f[0], f[1], f[2], f[3],
                 (int)u[0], (int)u[1], (int)u[2], (int)u[3]);
        }
    }
}

int vka_ndsr_replaced(vka_shader *cs) {
    if (!cs || !cs->e || !(cs->e->flags & DMSH_VK_F_HMMA)) return 0;
    pthread_mutex_lock(&g_mu);
    switches();
    int mode = g_sw.mode;
    pthread_mutex_unlock(&g_mu);
    uint16_t tb, ib, bb;
    return mode && vka_ndsr_match(cs->e, cs->b, &tb, &ib, &bb);
}

VkPipeline vka_ndsr_pipeline(const vka_dstate *d, vka_shader *cs, const vka_layout *lay, const vka_res *r, int n, vka_imgrt *rt, VkCommandBuffer cb) {
    if (!cs || !cs->e || !(cs->e->flags & DMSH_VK_F_HMMA)) return VK_NULL_HANDLE;   // (every other dispatch: one test)
    pthread_mutex_lock(&g_mu);
    switches();
    VkPipeline p = VK_NULL_HANDLE; uint16_t tb = 0, ib = 0, bb = 0;
    int nfg = vka_s2nfg_on();   // S2NFG (vka_s2nfg.c): this frame's depth and camera recorded at the dispatch, whatever the mode
    if (!g_sw.mode && !g_sw.camlog && !g_sw.dump && !g_dump.cur && !nfg) goto out;
    if (!vka_ndsr_match(cs->e, cs->b, &tb, &ib, &bb)) {   // (another HMMA program: NDVE's movie networks; logged once each, so a network of another interface shows)
        int i = 0; while (i < g_nref && g_ref[i] != cs->key) i++;
        if (i == g_nref && g_nref < NREF) { g_ref[g_nref++] = cs->key; VLOG("NDSR: HMMA compute %016llx is not of agl's network interface: it runs as it is", (unsigned long long)cs->key); }
        goto out;
    }
    const vka_res *t = n > 0 ? res_at(r, n, tb) : NULL, *o = n > 0 ? res_at(r, n, ib) : NULL;
    if (g_sw.camlog && t && t->what == VKA_R_TEX && t->tid > 0) {   // DM_VK_NDSR_CAM_LOG: in any mode, before anything is replaced
        const tsr_layout *l = tsr_layout_now(); vka_img *a = l ? vka_tex_id_img(t->tid, cb) : NULL;
        if (a) tsr_cam_log(d, l, a->w, a->h, cb);
    }
    if (atomic_load(&g_scan_left) > 0 && t && t->what == VKA_R_TEX && t->tid > 0) {   // DM_VK_NDSR_CAM_SCAN: the input's size for the scene passes, the dispatch's bindings
        vka_img *a = vka_tex_id_img(t->tid, cb);
        if (a) { atomic_store(&g_scan_size, (uint64_t)a->w << 32 | a->h);
            static uint64_t last; uint64_t f = vka_frame();
            if (f != last) { last = f; const char *b = dm_main_build(); VLOG("NDSR camera scan: frame %llu, network input %ux%u, main build %s", (unsigned long long)f, a->w, a->h, b && *b ? b : "(none)");
                cam_scan(d, "the NDSR dispatch"); atomic_fetch_sub(&g_scan_left, 1); } }
    }
    if ((g_sw.dump || g_dump.cur) && t && o && t->what == VKA_R_TEX && o->what == VKA_R_IMG && t->tid > 0 && o->tid > 0) dump_step(t, o, cb);
    if (nfg && t && t->what == VKA_R_TEX && t->tid > 0) {
        if (!atomic_load(&g_tsr_want)) atomic_store(&g_tsr_want, 1);   // (DM_S2NFG turned on live: the depth targets noted from the next frame)
        vka_img *a = vka_tex_id_img(t->tid, cb); vka_npu_cam cam;
        if (a && npu_cam(d, a->w, a->h, cb, &cam)) vka_s2nfg_capture(cb, &cam, a->w, a->h);
    }
    if (!g_sw.mode) goto out;
    if (rt && rt->b[0]) { refused(cs->key, "its images are retyped for integer textures"); goto out; }
    if (!t || !o || t->what != VKA_R_TEX || o->what != VKA_R_IMG || t->tid <= 0 || o->tid <= 0) { refused(cs->key, "its input or output has no texture bound"); goto out; }
    // The output's format: a float store needs its storage support. Without it (B10G11R11_UFLOAT on Adreno: vka_tex.c view_of refuses the float storage view, the
    // binding is unbound and the stores go nowhere, the network's as well) the packed variant, through the R32_UINT view id_view gives an unsigned binding of a float
    // texture of 4-byte texels; a format of neither kind: refused (it would be unbound too)
    vka_img *oi = vka_tex_id_img(o->tid, cb);
    if (!oi) { refused(cs->key, "its output texture has no image"); goto out; }
    VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, oi->f.vk, &fp);
    int storage = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0, pack = storage ? VKA_NDSR_PACK_NONE : vka_ndsr_pack_of(oi->f.vk);
    if (!storage && !pack) {
        char why[96]; snprintf(why, sizeof why, "its output's VkFormat %d has no storage support and no packed store here", (int)oi->f.vk);
        refused(cs->key, why); goto out;
    }
    if (pack && !rt) { refused(cs->key, "its output needs the packed store and the dispatch passed no vka_imgrt"); goto out; }
    if (g_sw.mode == 4 && tsr_run(d, t, oi, cb)) {   // the temporal path wrote the output: the network's dispatch runs a no-op
        p = make(cs, lay, tb, ib, bb, 0, 0, VKA_NDSR_KERNEL_NOOP, pack);
        if (p && pack) { memset(rt, 0, sizeof *rt); rt->b[0] = (uint32_t)ib << 16 | 33u << 8 | 1u; }   // (the binding as the packed EASU path has it)
        if (p) goto out;
        VRED_ONCE("NDSR temporal: no no-op pipeline for the network's layout: FSR 1 EASU over the temporal result");
    }
    if (g_sw.mode == 5 && npu_run(d, t, oi, cb)) {   // the NPU path wrote the output: the network's dispatch runs a no-op
        p = make(cs, lay, tb, ib, bb, 0, 0, VKA_NDSR_KERNEL_NOOP, pack);
        if (p && pack) { memset(rt, 0, sizeof *rt); rt->b[0] = (uint32_t)ib << 16 | 33u << 8 | 1u; }
        if (p) goto out;
        VRED_ONCE("NDSR on the NPU: no no-op pipeline for the network's layout: FSR 1 EASU over the NPU's result");
    }
    int kernel = g_sw.mode == 3 ? VKA_NDSR_KERNEL_NEAREST : g_sw.mode == 2 ? VKA_NDSR_KERNEL_BILINEAR : g_sw.full ? VKA_NDSR_KERNEL_EASU_FULL : VKA_NDSR_KERNEL_EASU;
    p = make(cs, lay, tb, ib, bb, g_sw.enc, g_sw.map, kernel, pack);
    if (p && pack) { memset(rt, 0, sizeof *rt); rt->b[0] = (uint32_t)ib << 16 | 33u << 8 | 1u; }   // (the output an unsigned R32ui image: vka_draw.c rt_dim, then id_view)
    if (p) log_sizes(d, cs->key, t, o, oi, g_sw.enc, g_sw.map, kernel, pack, cb);
out:
    pthread_mutex_unlock(&g_mu);
    return p;
}
#endif
