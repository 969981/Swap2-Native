// NVN textures as Vulkan images, and the texture / sampler pools as update-after-bind descriptor arrays.
// An image lives in its own device memory, not over the pool: Vulkan's optimal tiling is not the Tegra block-linear layout. A texture the CPU filled (packaged data, WriteTexels,
// a CPU write the dirty tracker saw: mtl_tex_cpu_written) is deswizzled from its pool storage (nvn_tex.c layout, tex/nvn_deswizzle.c) into scratch memory and copied in;
// every other texture starts cleared to zero and is GPU content from then on (render targets, copy destinations), as nvn_mtl.m's private textures are.
// Images are found by the texture's serial (the game copies texture objects by value). A texture over the same storage and shape as a live one shares its image, so a clear through
// one object and a present through another meet. Every image stays in VK_IMAGE_LAYOUT_GENERAL after its first use: no layout tracking until the draw path needs it
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_rb.h"
#include "vka_texown.h"
#include "vka_poolahead.h"
#include "vka_slotswap.h"
#include "vka_wbfollow.h"
#include "vka_texfollow.h"   // the follow rule: CPU-written textures for every game, kept off GPU-written storage (dm/host/tests/t_android_texfollow.c; Peanuts Native 513d1579, MIT)
#include "vka_relist.h"      // when an image is made again with a view's format in its list (img_relist; dm/host/tests/t_android_relist.c)
#include "vka_cubeview.h"    // a cube view's layers, NVN cubes as Vulkan faces (view_of; dm/host/tests/t_android_cubeview.c; Peanuts Native 52ccf40b, MIT)
#include "../nvn/nvn_mtl.h"
#include "../tex/nvn_deswizzle.h"
#include "../nvn/dmsh_abi_vk.h"
#include "../nvn/nvn_dirty.h"
#include "../../host/plat/plat.h"   // plat_mem_read (gw_shadow_read)
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include "vka_zshare.h"
#include "vka_texlimit.h"
#include "vka_lowram.h"
#include <sys/resource.h>
#include "vka_spvpatch.h"   // (VKA_PFB_* flags: "Texture pool reads")
#include "vka_selftest_spv.h"   // SPV_PFB_VERT, SPV_PFB_FRAG (the texture pool reads' start-up check, vka_tex_pfb_selftest)
#include "vka_bcdec.h"
#include "vka_t2tpath.h"   // (vka_t2t_scratch_align)
#include "vka_imgdrain.h"  // which image memory blocks a drain pass empties (img_drain_blocks; dm/host/tests/t_android_imgdrain.c)
#include "vka_softtex.h"   // soft textures: which ones, how many levels go, the storages made whole (dm/host/tests/t_android_softtex.c)
#include "vka_lvown.h"   // images filled level by level (dm/host/tests/t_android_lvown.c)
#include "vka_texregion.h" // WriteTexels region copies, band re-uploads, edge blocks (dm/host/tests/t_android_texregion.c; Banana Native 818f6317 and follow-ups, MIT)
#include "vka_mipcopy.h"   // tiled 2D color mip-chain GOB packing & ownership rules (dm/host/tests/t_android_mipcopy.c)
#include "vka_gobpack_spv.h"

// ---------- Formats ----------
typedef struct { VkFormat vk; uint8_t kind, srgb; } fmt_ent;
static fmt_ent fmt_ent_of(int f) {
#define C(v) (fmt_ent){VK_FORMAT_##v, 0, 0}
#define U(v) (fmt_ent){VK_FORMAT_##v, 1, 0}
#define S(v) (fmt_ent){VK_FORMAT_##v, 2, 0}
#define SRGB(v) (fmt_ent){VK_FORMAT_##v, 0, 1}
    if (f >= 0x79 && f <= 0x86) return (fmt_ent){(VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * (f - 0x79)), 0, 0};   // the 14 ASTC block sizes are in the same order in both enums
    if (f >= 0x87 && f <= 0x94) return (fmt_ent){(VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * (f - 0x87)), 0, 1};
    switch (f) {
    case 0x01: case 0x51: case 0x52: return f == 0x01 ? C(R8_UNORM) : f == 0x51 ? U(R8_UINT) : S(R8_SINT);
    case 0x02: return C(R8_SNORM); case 0x03: return U(R8_UINT); case 0x04: return S(R8_SINT);
    case 0x05: return C(R16_SFLOAT); case 0x06: return C(R16_UNORM); case 0x07: return C(R16_SNORM); case 0x08: case 0x53: return U(R16_UINT); case 0x09: case 0x54: return S(R16_SINT);
    case 0x0A: return C(R32_SFLOAT); case 0x0B: case 0x55: return U(R32_UINT); case 0x0C: case 0x56: return S(R32_SINT);
    case 0x0D: return C(R8G8_UNORM); case 0x0E: return C(R8G8_SNORM); case 0x0F: case 0x57: return U(R8G8_UINT); case 0x10: case 0x58: return S(R8G8_SINT);
    case 0x11: return C(R16G16_SFLOAT); case 0x12: return C(R16G16_UNORM); case 0x13: return C(R16G16_SNORM); case 0x14: case 0x59: return U(R16G16_UINT); case 0x15: case 0x5A: return S(R16G16_SINT);
    case 0x16: return C(R32G32_SFLOAT); case 0x17: case 0x5B: return U(R32G32_UINT); case 0x18: case 0x5C: return S(R32G32_SINT);
    case 0x22: return C(R32G32B32_SFLOAT); case 0x23: case 0x61: return U(R32G32B32_UINT); case 0x24: case 0x62: return S(R32G32B32_SINT);
    case 0x25: case 0x6D: return C(R8G8B8A8_UNORM); case 0x26: case 0x6E: return C(R8G8B8A8_SNORM); case 0x27: case 0x6F: case 0x63: return U(R8G8B8A8_UINT); case 0x28: case 0x70: case 0x64: return S(R8G8B8A8_SINT);
    case 0x29: case 0x71: return C(R16G16B16A16_SFLOAT); case 0x2A: case 0x72: return C(R16G16B16A16_UNORM); case 0x2B: case 0x73: return C(R16G16B16A16_SNORM);
    case 0x2C: case 0x74: case 0x65: return U(R16G16B16A16_UINT); case 0x2D: case 0x75: case 0x66: return S(R16G16B16A16_SINT);
    case 0x2E: case 0x76: return C(R32G32B32A32_SFLOAT); case 0x2F: case 0x77: case 0x67: return U(R32G32B32A32_UINT); case 0x30: case 0x78: case 0x68: return S(R32G32B32A32_SINT);
    case 0x31: return (fmt_ent){VK_FORMAT_S8_UINT, 4, 0};
    case 0x32: return (fmt_ent){VK_FORMAT_D16_UNORM, 3, 0};
    case 0x33: return (fmt_ent){VK_FORMAT_X8_D24_UNORM_PACK32, 3, 0};
    case 0x34: return (fmt_ent){VK_FORMAT_D32_SFLOAT, 3, 0};
    case 0x35: return (fmt_ent){VK_FORMAT_D24_UNORM_S8_UINT, 5, 0};
    case 0x36: return (fmt_ent){VK_FORMAT_D32_SFLOAT_S8_UINT, 5, 0};
    case 0x37: case 0x38: return SRGB(R8G8B8A8_UNORM);
    case 0x39: return C(A4B4G4R4_UNORM_PACK16);   // Maxwell's packed formats start with R in the low bits
    case 0x3A: case 0x3B: return C(A1B5G5R5_UNORM_PACK16);
    case 0x3C: return C(B5G6R5_UNORM_PACK16); case 0x95: return C(R5G6B5_UNORM_PACK16);
    case 0x3D: return C(A2B10G10R10_UNORM_PACK32); case 0x3E: case 0x6B: return U(A2B10G10R10_UINT_PACK32); case 0x69: return C(A2B10G10R10_SNORM_PACK32); case 0x6A: case 0x6C: return S(A2B10G10R10_SINT_PACK32);
    case 0x3F: return C(B10G11R11_UFLOAT_PACK32); case 0x40: return C(E5B9G9R9_UFLOAT_PACK32);
    case 0x41: return C(BC1_RGB_UNORM_BLOCK); case 0x42: return C(BC1_RGBA_UNORM_BLOCK); case 0x43: return C(BC2_UNORM_BLOCK); case 0x44: return C(BC3_UNORM_BLOCK);
    case 0x45: return SRGB(BC1_RGB_UNORM_BLOCK); case 0x46: return SRGB(BC1_RGBA_UNORM_BLOCK); case 0x47: return SRGB(BC2_UNORM_BLOCK); case 0x48: return SRGB(BC3_UNORM_BLOCK);
    case 0x49: return C(BC4_UNORM_BLOCK); case 0x4A: return C(BC4_SNORM_BLOCK); case 0x4B: return C(BC5_UNORM_BLOCK); case 0x4C: return C(BC5_SNORM_BLOCK);
    case 0x4D: return C(BC7_UNORM_BLOCK); case 0x4E: return SRGB(BC7_UNORM_BLOCK); case 0x4F: return C(BC6H_SFLOAT_BLOCK); case 0x50: return C(BC6H_UFLOAT_BLOCK);
    case 0x99: case 0x9A: return C(B8G8R8A8_UNORM); case 0x9B: case 0x9C: return SRGB(B8G8R8A8_UNORM);
    }
#undef C
#undef U
#undef S
#undef SRGB
    return (fmt_ent){VK_FORMAT_UNDEFINED, 0, 0};
}
static VkFormat srgb_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB; case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_BC1_RGB_UNORM_BLOCK: return VK_FORMAT_BC1_RGB_SRGB_BLOCK; case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case VK_FORMAT_BC2_UNORM_BLOCK: return VK_FORMAT_BC2_SRGB_BLOCK; case VK_FORMAT_BC3_UNORM_BLOCK: return VK_FORMAT_BC3_SRGB_BLOCK; case VK_FORMAT_BC7_UNORM_BLOCK: return VK_FORMAT_BC7_SRGB_BLOCK;
    default: return f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK ? (VkFormat)(f + 1) : f;
    }
}
static VkFormatFeatureFlags feats(VkFormat f) {
    static struct { VkFormat f; VkFormatFeatureFlags ff; } cache[128]; static int n; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n; i++) if (cache[i].f == f) { VkFormatFeatureFlags ff = cache[i].ff; pthread_mutex_unlock(&mu); return ff; }
    VkFormatProperties p; vk.vkGetPhysicalDeviceFormatProperties(V.pd, f, &p);
    if (n < 128) cache[n++].f = f, cache[n - 1].ff = p.optimalTilingFeatures;
    pthread_mutex_unlock(&mu);
    return p.optimalTilingFeatures;
}
static int fmt_of_slow(int nf, vka_fmt *o);
// By NVN format, answered once (the draws ask for every target and texture view: ~3% of the replay thread in format lookups and the feature cache's lock)
int vka_fmt_of(int nf, vka_fmt *o) {
    static _Atomic uint8_t st[512]; static vka_fmt memo[512];   // st: 0 unknown, 1 has a format (memo), 2 none
    if (nf >= 0 && nf < 512) {
        int k = atomic_load_explicit(&st[nf], memory_order_acquire);
        if (k == 1) { *o = memo[nf]; return 1; }
        if (k == 2) return 0;
        vka_fmt f; int ok = fmt_of_slow(nf, &f);
        if (ok) { memo[nf] = f; *o = f; }
        atomic_store_explicit(&st[nf], ok ? 1 : 2, memory_order_release);
        return ok;
    }
    return fmt_of_slow(nf, o);
}
static int fmt_of_slow(int nf, vka_fmt *o) {
    fmt_ent e = fmt_ent_of(nf); int bw, bh, bpb = nvn_fmt_bpb(nf, &bw, &bh);
    if (e.vk == VK_FORMAT_D24_UNORM_S8_UINT && !(feats(e.vk) & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) e.vk = VK_FORMAT_D32_SFLOAT_S8_UINT;
    if (e.vk == VK_FORMAT_X8_D24_UNORM_PACK32 && !(feats(e.vk) & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) e.vk = VK_FORMAT_D32_SFLOAT;
    int rb = 0;   // (vka_rb.h)
    if (e.vk == VK_FORMAT_A1B5G5R5_UNORM_PACK16 && !(feats(e.vk) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) && (feats(VK_FORMAT_A1R5G5B5_UNORM_PACK16) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        static _Atomic int told; if (!atomic_exchange(&told, 1)) VLOG("RGB5A1 textures: this driver has no A1B5G5R5 format: A1R5G5B5 with red and blue exchanged in the views");
        e.vk = VK_FORMAT_A1R5G5B5_UNORM_PACK16; rb = 1;
    }
    { VkFormat to; uint8_t t2; static int force = -1; if (force < 0) { const char *v = getenv("DM_VK_BC_DECODE"); force = v && atoi(v) > 0; }
      static int tx = -1; if (tx < 0) { const char *v = getenv("DM_VK_BC_TRANSCODE"); tx = v && *v ? atoi(v) : 1; }
      if (vka_bc_kind(e.vk, &to, &t2) && (force || tx >= 2 || !(feats(e.vk) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))) goto decoded; }   // (BC without BC textures: decided below)
    if (e.vk == VK_FORMAT_UNDEFINED || !bpb || !(feats(e.vk) & (VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))) {
        static uint64_t logged[4]; unsigned b = (unsigned)nf & 255;
        if (!(__atomic_fetch_or(&logged[b >> 6], 1ull << (b & 63), __ATOMIC_RELAXED) >> (b & 63) & 1)) VRED("NVN format %#x has no Vulkan format on this device (VkFormat %d)", nf, e.vk);
        return 0;
    }
decoded:;
    // A BC format on a GPU without BC textures (Mali, Xclipse): where the GPU has ASTC 4x4 / EAC (ETC2), BC1 / BC3 are transcoded to ASTC 4x4 and BC4 / BC5 to EAC R11 / RG11
    // (2-4x less image memory than decoding to RGBA8 / R8 / RG8; DM_VK_BC_TRANSCODE=0 decodes all BC to uncompressed texels, =2 forces transcode even on GPUs with native BC).
    // Other BC formats (BC2, BC6H, BC7) or formats whose target lacks support fall back to uncompressed CPU decode (vka_bcdec.h, bc_copy below); the blocks' own layout stays in bpb / bw / bh.
    // DM_VK_BC_DECODE=1 (restart, a diagnostic) decodes to uncompressed on a GPU that has BC.
    uint8_t dec = 0, tb = 0, dec_blk = 0;
    { VkFormat to = e.vk; uint8_t t2 = 0; int k = vka_bc_kind(e.vk, &to, &t2);
      static int force = -1; if (force < 0) { const char *v = getenv("DM_VK_BC_DECODE"); force = v && atoi(v) > 0; }
      static int tx = -1; if (tx < 0) { const char *v = getenv("DM_VK_BC_TRANSCODE"); tx = v && *v ? atoi(v) : 1; }
      int no_bc = !(feats(e.vk) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
      if (k && (force || tx >= 2 || no_bc)) {
          VkFormat tto = VK_FORMAT_UNDEFINED; uint8_t dblk = 0;
          int tk = (!force && tx > 0 && (no_bc || tx >= 2)) ? vka_bc_transcode_kind(e.vk, &tto, &dblk) : 0;
          const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
          if (tk && (feats(tto) & need) == need && (!e.srgb || (feats(srgb_twin(tto)) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))) {
              static _Atomic int told_tx; if (!atomic_exchange(&told_tx, 1))
                  VLOG("BC textures: %s: transcoded on the CPU to ASTC 4x4 / EAC where supported (first: NVN format %#x into VkFormat %d; DM_VK_BC_TRANSCODE=0: uncompressed decode)",
                       tx >= 2 ? "DM_VK_BC_TRANSCODE=2" : "this GPU has none", nf, tto);
              if (tk >= VKA_BC4U_EAC) bc_eac_warmup_start_dir(getenv("DM_TEMP"));
              dec = (uint8_t)tk; tb = 0; dec_blk = dblk; e.vk = tto;
          } else {
              static _Atomic int told; if (!atomic_exchange(&told, 1))
                  VLOG("BC textures: %s: decoded on the CPU into uncompressed images (first: NVN format %#x into VkFormat %d; 4 to 8 times the blocks' memory)",
                       force ? "DM_VK_BC_DECODE=1" : "this GPU has none", nf, to);
              dec = (uint8_t)k; tb = t2; dec_blk = 0; e.vk = to;
          }
      } }
    if (e.vk == VK_FORMAT_UNDEFINED || !bpb || !(feats(e.vk) & (VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))) return 0;
    *o = (vka_fmt){e.vk, e.srgb ? srgb_twin(e.vk) : e.vk, e.kind, e.srgb, (uint8_t)bpb, (uint8_t)bw, (uint8_t)bh, dec, tb, dec_blk, (uint8_t)rb};
    return 1;
}
static VkImageAspectFlags aspect_of(int kind) { return kind == 3 ? VK_IMAGE_ASPECT_DEPTH_BIT : kind == 4 ? VK_IMAGE_ASPECT_STENCIL_BIT : kind == 5 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }
static int compressed(const vka_fmt *f) { return f->bw > 1 || f->bh > 1; }

uint64_t vka_n_bar;   // full barriers recorded (vka_exec.c replay statistics)
void vka_barrier_at(VkCommandBuffer cb, const char *file, int line) {
    vka_n_bar++;
    // This barrier also orders the dispatches before it, so a barrier one of them left pending is settled by it (vka_draw.c "Dispatch order"). Only a full memory barrier
    // does that: vka_img_barrier (one image) and the HOST-stage barrier at the submission's end are not global memory dependencies, so they leave it pending
    { extern uint64_t vka_disp_cleared; VkCommandBuffer p = cb; if (cb && atomic_compare_exchange_strong(&vka_disp_pend, &p, VK_NULL_HANDLE)) vka_disp_cleared++; }
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    if (vka_gp_active) vka_gp_mark(cb, file, line);
}
// The end of a draw pass none of whose draws wrote memory (vka_draw.c vka_rp_end, DM_VK_RP_SCOPE; after Erick's Ocarina fork, ac09632 / 986c7fa, for every game). The source
// stages are the pass's last ones, colour output and both fragment tests: a source stage mask takes in every stage logically earlier in both primitive pipelines (indirect
// reads, vertex input, the vertex, tessellation, geometry, task and mesh shaders, the fragment shader), so everything the pass read is done before anything after the
// barrier writes over it. The source accesses are everything such a pass can write: its attachments' writes, the loadOp CLEAR, vkCmdClearAttachments and the storeOp STORE.
// The destination is the full barrier's (every later stage, every read and write), so the host, the present, frame generation and later passes see what they saw before.
// It relies on the invariant above vka_rp_end: whatever else was recorded before the pass ended with a barrier of its own covering its stage, reads included
uint64_t vka_n_attachment_bar;   // (vka_exec.c replay statistics)
void vka_attachment_write_barrier_at(VkCommandBuffer cb, const char *file, int line) {
    vka_n_attachment_bar++;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    if (vka_gp_active) vka_gp_mark(cb, file, line);
}
// After the replay's inline uniform copies (vka_exec.c "Inline uniform updates"; after Erick's Ocarina fork, 521269e / d1dca49, for every game). When the copies are recorded,
// everything before them has ended with a full barrier or, for a draw pass without memory writes, the attachment-scoped one (vka_rp_end; its source stages take in every
// stage that read the ranges the copies write), or the one every other replay op ends with (clears, copies, texture copies, dispatches,
// the mesh batch, an image's own memory), or this barrier after the copies before; the parts and submissions before end with theirs, and a barrier's scope runs across
// command buffers in submission order. The copies read fresh scratch memory (the host's writes are visible at the submit) and write guest RAM, so their own writes are all
// that is left to publish: to ALL_COMMANDS with MEMORY_READ | MEMORY_WRITE (uniform, vertex, index and indirect reads, storage, later transfers, and the submission end's
// HOST barrier through this one). Not a full barrier, so it does not settle a dispatch's pending one (none is: exec settled it before the update)
uint64_t vka_n_transfer_bar;   // (vka_exec.c replay statistics)
void vka_transfer_write_barrier_at(VkCommandBuffer cb, const char *file, int line) {
    if (!VKA_ENV("DM_VK_UB_SCOPED", 1)) { vka_barrier_at(cb, file, line); return; }
    vka_n_transfer_bar++;
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    if (vka_gp_active) vka_gp_mark(cb, file, line);
}
void vka_img_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
        .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// ---------- Images by serial ----------
typedef struct view_ent { struct view_ent *next; VkImageView v; VkFormat f; VkImageViewType t; VkImageAspectFlags asp; uint32_t l0, nl, a0, na; VkComponentMapping swz; } view_ent;
#define VKA_SMAP_IM vka_img
#include "vka_smap.h"
static vksm g_smap;   // (under g_tmu) texture serial -> image; the entry's im NULL = a texture that has no image (format refused)
static vka_img **g_live; static int g_nlive, g_livecap;
static vksm g_cpuw;   // (under g_tmu) serials the CPU wrote before their image existed (a set: vksm with no images)
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_img_bytes;
static uint64_t g_soft_made, g_soft_whole_n, g_soft_kept;   // (under g_tmu) soft images made, made whole again, textures left whole for their storage ("Soft textures")
static _Atomic uint64_t g_retired_bytes;
uint64_t vka_tex_retired_bytes(void) { return atomic_load(&g_retired_bytes); }
static _Atomic int g_dead_pools;
uint64_t vka_frame(void);
static inline void img_touch(vka_img *im) {
    if (!im) return;
    atomic_store_explicit(&im->last_frame, vka_frame(), memory_order_relaxed);
    atomic_store_explicit(&im->last_fence, vka_fence_last() + 1, memory_order_relaxed);
}
static int g_zwant;   // (under g_tmu) img_create_ may make a zero-shared image: vka_tex_get's new image whose content is ST_ZERO ("Zero-shared images" below)
static int g_move_quiet;   // (under g_tmu) img_create_ for a drain pass's move: memory refused is counted there, not logged red (img_drain_blocks)

// The images' memory for the stats line: all of it, and the part whose content the GPU wrote (render targets, copy and storage destinations); the rest was filled from the
// texture's storage in guest memory, which stays in its memory pool, so those bytes are held twice
uint64_t vka_tex_mem_nolock(int *n) { if (n) *n = g_nlive; return g_img_bytes + vka_imem_zbytes_nolock() + atomic_load(&g_retired_bytes); }
uint64_t vka_tex_mem(int *n, uint64_t *gpu_written) {
    pthread_mutex_lock(&g_tmu); uint64_t all = g_img_bytes + vka_imem_zbytes() + atomic_load(&g_retired_bytes), gw = 0;
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->gpu_owned) gw += g_live[i]->bytes;
    if (n) *n = g_nlive; if (gpu_written) *gpu_written = gw;
    pthread_mutex_unlock(&g_tmu); return all;
}
// The images' bytes by where their content came from, and the part whose memory requirements would let it live on its texture's storage in the pool (the memory type the
// pools use, a size within the storage, the storage's offset aligned as the image needs): what binding images onto pool memory could give back. Only measured: an image over
// its storage would overwrite the guest's block-linear bytes with the driver's layout, so a texture the CPU rewrites in part (streamed mip levels) would re-upload garbage;
// only content no CPU write follows is a candidate (docs/reference/rendering.md "Images filled from pool storage hold texture bytes twice on the Vulkan replay")
void vka_tex_alias_stats(char *b, size_t n) {
    uint64_t by[3][2] = {{0}}, gw = 0, soft_left = 0, nwhole = 0; int cnt[3] = {0}, soft = 0;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nlive; i++) { const vka_img *im = g_live[i];
        if (im->soft && im->base) { soft++; soft_left += nvn_tex_level_offset(&im->d, im->base) * (im->L.layers ? im->L.layers : 1); }   // (soft_left_bytes, "Soft textures")
        if (im->gpu_owned) { gw += im->bytes; continue; }
        int m = im->mode < 3 ? im->mode : 0; by[m][0] += im->bytes; cnt[m]++; if (im->pool_fit) by[m][1] += im->bytes; }
    nwhole = g_soft_whole_n;
    pthread_mutex_unlock(&g_tmu);
    int l = snprintf(b, n, "images not GPU-written: cleared %.0f MB (%d, %.0f MB would fit their storage), filled once %.0f MB (%d, %.0f MB fit), tracked %.0f MB (%d, %.0f MB fit); GPU-written %.0f MB",
             by[0][0] / 1e6, cnt[0], by[0][1] / 1e6, by[1][0] / 1e6, cnt[1], by[1][1] / 1e6, by[2][0] / 1e6, cnt[2], by[2][1] / 1e6, gw / 1e6);
    if ((soft || nwhole) && l > 0 && (size_t)l < n)
        snprintf(b + l, n - (size_t)l, "; soft textures %d (%.0f MB of storage left out), %llu made whole", soft, soft_left / 1e6, (unsigned long long)nwhole);
}
// The serial map and the cpuw set (vka_smap.h, from upstream Banana Native v0.3.13): thin wrappers so the callers (and t_android_texlife.c's map_put) keep their names
static smap_ent *map_get(uint64_t s) { return vksm_get(&g_smap, s); }
static _Atomic uint32_t g_tgen, *g_tver, *g_sver;   // the recording thread's view memo: see unref_locked
// The generation of image view destruction: img_destroy bumps it before it destroys any view, so a pool slot memo entry (view handle, g_vgen) taken after the slot's view was
// read still names that live view while g_vgen has not moved ("Pool slot writes" at vka_tex_prepare). img_destroy runs from vka_after callbacks, on any thread.
// g_vgen_h: the same per bucket of view handles, bumped for each view img_destroy destroys (after g_vgen, before vkDestroyImageView). The memo keys on a view's bucket,
// so a streaming game's retired images (most frames) leave the memo of every other view warm; one global counter alone would let any destroy cool all of it
enum { VGEN_HB = 4096 };
static _Atomic uint32_t g_vgen, g_vgen_h[VGEN_HB];
static inline _Atomic uint32_t *vgen_h(VkImageView v) { return &g_vgen_h[(size_t)(((uint64_t)(uintptr_t)v * 0x9E3779B97F4A7C15ull) >> 52) & (VGEN_HB - 1)]; }
static void map_put(uint64_t s, vka_img *im) { vksm_put(&g_smap, s, im); }   // (no memory for a new key: the texture has no entry, so its next lookup makes its image again; the old image goes when its refs do)
static void map_del(uint64_t s) { if (vksm_del(&g_smap, s)) atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); }   // a tombstone (never a valid serial)
static void map_del_im(vka_img *im) { if (im && vksm_del_im(&g_smap, im)) atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); }
static int cpuw_take(uint64_t s, int add) {   // add: insert; else: remove and say whether it was there
    if (add) { vksm_put(&g_cpuw, s, NULL); return 0; }
    return vksm_del(&g_cpuw, s);
}
// Texture follow (vka_texfollow.h; Peanuts Native 513d1579 / 3476a783 / e9988bbb, MIT): DM_VK_TEX_FOLLOW, the GPU-written ranges, the GPU-write epoch and the rule's
// counters. g_tfcpuw: serials g_cpuw holds through the rule's flush mark alone (mtl_tex_flushed): their image follows with the rule's checks (vka_img.tf). All under g_tmu
// except the mode. DM_VK_TEX_FOLLOW (live): 1 (default) follow for every game, a profile that sets tex_flush_upload / tex_dirty_upload keeps that key's old path; 2 follow
// with the keys ignored (the A/B arm); 0 the old path, the profile keys alone
static vksm g_tfcpuw; static vka_gwr g_tfgw; static uint64_t g_tf_epoch, g_tf_n[VKA_TF_N];
static _Thread_local int g_tf_first, g_tf_empty, g_tf_rule;   // storage_mode's answer for the texture it decided: tracked by the rule's first-use path / its storage all zero
                                                              // then / tracked by the rule alone (vka_tf_takes: vka_img.tf)
int nvn_tex_follow(void) { return vka_tf_mode(VKA_ENV("DM_VK_TEX_FOLLOW", 1)); }   // (hle_nvn.c reads it too: its weak default says 0 on the other hosts)
// Mode 0's own paths (a key's or WriteTexels' CPU-write mark, a CPU write over a live image) take a texture back from the rule: from then on it is mode 0's, and the rule
// no longer declines its re-uploads. Caller holds g_tmu
static void tf_mark_mode0(uint64_t serial) { vksm_del(&g_tfcpuw, serial); }   // a mark in g_cpuw of mode 0's own: no longer the rule's alone
static void tf_img_mode0(vka_img *im) { im->tf = 0; }                         // followed through mode 0's path from now on

static void img_destroy(void *arg) {
    // First, before the zero-shared image's views and its own: every vkDestroyImageView of a pool view comes after a g_vgen bump (the pool slot memo then writes again,
    // since a destroyed view's handle may be recycled for a new one). This must stay the only place that destroys views the texture pool names
    atomic_fetch_add_explicit(&g_vgen, 1, memory_order_release);
    vka_img *im = arg;
    if (im->zold) { img_destroy(im->zold); im->zold = NULL; }   // (the zero-shared image it left: no holder is left either)
    for (view_ent *v = im->views, *n; v; v = n) { n = v->next; atomic_fetch_add_explicit(vgen_h(v->v), 1, memory_order_release); vk.vkDestroyImageView(V.dev, v->v, NULL); free(v); }
    if (im->rs) { vks_free(im->rs); vks_va_give(im->va); }   // (its binds dropped or run first)
    if (im->img) vk.vkDestroyImage(V.dev, im->img, NULL);
    vka_imem_free(&im->m);   // after the image: its run or allocation (vka_after: the GPU is done with it)
    atomic_fetch_sub(&g_retired_bytes, im->retired_bytes);
    free(im->snap); free(im->lvo); free(im);
}
static inline void im_unhold_locked(vka_img *im) {
    if (!im) return;
    if (im->holds > 0) im->holds--;
    if (!im->holds && im->zold) {
        vka_after(vka_fence_last() + 1, img_destroy, im->zold);
        im->zold = NULL;
    }
}
#define VIEWS(im) (*(view_ent **)&(im)->views)

// The recording thread's memo of texture ID -> view (vka_tex_id_view_rec) and sampler ID -> sampler (vka_samp_id_rec): an entry holds while the ID was not registered
// again (g_tver / g_sver, per ID) and no texture mapping was dropped or image let go since (g_tgen). It saves the table lock and the lookups 3-4 times a texture binding
static vka_img *g_big[64]; static int g_nbig;   // large images (DM_VK_BIGIMG_MB), for the storage overlap check (big_note)
// Parked images (DM_VK_IMG_PARK=<frames>, live, default 2 (below); from Banana Native #700, MIT): a GPU-written image whose last texture object was finalized waits that
// many frames, unmapped but live, before it goes, and a texture object made over the same storage and shape in that time takes it again (vka_tex_get) instead of a new
// image. Ocarina of Time finalizes and makes again its half- and quarter-resolution targets' texture objects many times a second. Upstream parks every image; here only
// a GPU-written one: a CPU-written one is uploaded again from its storage, which may hold other content by then. Only the Finalize path parks (g_park_ok)
enum { PARK_N = 256 };
static struct { vka_img *im; uint64_t frame; } g_park[PARK_N];
static int g_npark, g_park_ok; static uint64_t g_park_n, g_park_revived, g_park_expired;   // (under g_tmu)
static uint64_t g_sup_n, g_sup_ev;   // DM_VK_IMG_SUPERSEDE: GPU-written images marked superseded, and evicted so (under g_tmu)
// Unset, a GPU-written image is parked for 2 frames, at most 32 of them: the guest pool keeps its bytes after Finalize, and a new texture object over the same storage
// then still samples what the GPU drew (Banana Native ae227f1f, from peanuts-native 835bf7a318a6, MIT). DM_VK_IMG_PARK=0: none, as before
static int park_frames(void) { int n = VKA_ENV("DM_VK_IMG_PARK", -1); return n >= 0 ? n : 2; }
static int park_cap(void) { return VKA_ENV("DM_VK_IMG_PARK", -1) < 0 ? 32 : PARK_N; }
static int park_add(vka_img *im) { if (g_npark >= park_cap()) return 0; g_park[g_npark].im = im; g_park[g_npark].frame = vka_frame(); g_npark++; g_park_n++; return 1; }
static int park_del(vka_img *im) { for (int i = 0; i < g_npark; i++) if (g_park[i].im == im) { g_park[i] = g_park[--g_npark]; return 1; } return 0; }
static unsigned slots_let_go(vka_img *im);   // ("Pool slots of an image that goes", at the pool slot memo)
static void unref_locked_at(vka_img *im, uint64_t fence) {
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release);
    if (--im->refs) return;
    if (g_park_ok && im->gpu_owned && im->mem && !im->holds && park_frames() && park_add(im)) { map_del_im(im); return; }   // (parked: refs 0, still live)
    park_del(im);   // (a parked image let go for good: a holder's drop, its pool dropped, or expired)
    if (im->tf_in) { vka_gwr_drop(&g_tfgw, im); im->tf_in = 0; }   // (texture follow: no longer GPU content over its storage)
    map_del_im(im);
    slots_let_go(im);   // (after map_del_im: the slots' next write no longer finds this image)
    for (int i = 0; i < g_nlive; i++) if (g_live[i] == im) { g_live[i] = g_live[--g_nlive]; break; }
    for (int i = 0; i < g_nbig; i++) if (g_big[i] == im) { g_big[i] = g_big[--g_nbig]; break; }
    g_img_bytes -= im->bytes;
    im->retired_bytes = im->bytes;
    atomic_fetch_add(&g_retired_bytes, im->retired_bytes);
    vka_after(fence, img_destroy, im);
}
static void unref_locked(vka_img *im) { unref_locked_at(im, vka_fence_last() + 1); }
static int img_pool_dead(vka_img *im);
static void park_expire(uint64_t frame) {   // (caller holds g_tmu) parked images past DM_VK_IMG_PARK frames (all of them once it is 0) or of a finalized pool go
    int pf = park_frames();
    for (int i = 0; i < g_npark; ) {
        vka_img *im = g_park[i].im;
        if (!pf || frame - g_park[i].frame >= (uint64_t)pf || img_pool_dead(im)) { g_park[i] = g_park[--g_npark]; g_park_expired++; im->refs = 1; unref_locked(im); }
        else i++;
    }
}

// Textures of one memory and shape share an image (one storage, many texture objects: a clear through one and a present through another meet), and so do ones of another
// uncompressed colour format of the same texel size whose formats (storage and view) the image's format list takes: they see the image through views in their own format.
// A texture whose format the list lacks gets its own image of its format, and the pair is learned (Learned view formats, below), so the images made from then on, and in
// the next runs from their first use, take it and are shared. Shared without the format, its views fell back to the image's format (vka_view): DKB's R11G11B10 HDR target
// over an RGBA8 texture's memory was drawn and sampled as RGBA8 UNORM, and a colour attachment view in another format than the pipeline's rendering format breaks a valid
// usage rule. The split loses a bit-for-bit reinterpretation between the two formats through the memory in that run, which the format list never allowed anyway; it stays
// for the run without DM_TEMP's file, once the table is full, or under DM_VK_VIEW_LEARN=0. Not compressed textures of another format: a view takes only a format of the image's own compatibility class (BC1 and BC4 blocks have one size, as BC3, BC5, BC7 and ASTC 4x4 blocks have, but no view
// reinterprets one as the other), and view learning takes uncompressed pairs only, so a BC4 texture over a BC1 image's memory was sampled through the BC1 view: garbage.
// Such a texture gets its own image, filled from its own storage; what it loses is GPU content passing between the two through the memory, which compressed textures
// (never render targets) do not have
static int img_lists(const vka_img *a, VkFormat v) {   // the image's format list takes views in v (img_create)
    if (v == a->f.vk || v == a->alt || a->any_fmt) return 1;
    for (int k = 0; k < a->nx; k++) if (a->xfmt[k] == v) return 1;
    return 0;
}
static int vl_learn(VkFormat a, VkFormat b, uint32_t w, uint32_t h);
static pthread_mutex_t g_vlmu;
static int same_place(const vka_img *a, const tex_t *t) {   // one memory and shape, whatever the format
    return a->mem == t->mem && a->d.target == t->d.target && a->d.width == t->d.width && a->d.height == t->d.height && a->d.depth == t->d.depth && a->d.levels == t->d.levels && a->d.samples == t->d.samples;
}
static int same_texels(const vka_img *a, const vka_fmt *f) { return a->f.kind == 0 && f->kind == 0 && a->f.bpb == f->bpb && !compressed(&a->f) && !compressed(f); }   // (formats that can share an image)
static int same_shape(const vka_img *a, const tex_t *t, const vka_fmt *f, int learn) {   // learn = 0: a question (tex_shares, vka_cap_shared's diagnostic), nothing learned or logged
    if (!same_place(a, t)) return 0;
    if (a->f.vk == f->vk) return 1;
    if (!same_texels(a, f)) return 0;
    int lv = img_lists(a, f->vk), lw = img_lists(a, f->view);
    if (lv && lw) return 1;
    if (!learn) return 0;
    pthread_mutex_lock(&g_vlmu);   // (under g_tmu: the order vka_view takes them in)
    int learned = (!lv && vl_learn(a->f.vk, f->vk, a->w, a->h)) | (!lw && f->view != f->vk && vl_learn(a->f.vk, f->view, a->w, a->h));
    pthread_mutex_unlock(&g_vlmu);
    static struct { VkFormat a, b; } seen[16]; static int ns; int k = 0;   // (under g_tmu)
    while (k < ns && !(seen[k].a == a->f.vk && seen[k].b == f->vk)) k++;
    if (k == ns && ns < 16) { seen[ns].a = a->f.vk; seen[ns++].b = f->vk;
        VLOG("textures of VkFormat %d and %d over the same memory (%ux%u): separate images, the first's format list cannot take the second%s", a->f.vk, f->vk, a->w, a->h,
             learned ? " (learned: images of the first format and this size made from now on, and in the next runs, take it and are shared)" : ""); }
    return 0;
}

// ---------- Learned view formats ----------
// Textures of one memory and shape share one image (same_shape) when the image's format list takes their formats: content passes between them through it, whatever the
// operation (draws, copies, clears, presents, write-back). Images keep Adreno's compression with a short format list (own format, sRGB twin) instead of a bare
// MUTABLE_FORMAT, and an image cannot take a new format once made, so the formats are learned: a texture of another format over the memory (same_shape), or a view asked
// in a format outside the list (vka_view: a texture view's own format), records the pair (image format, other format, size), and every image made from then on with that
// format and size takes the other format in its list (MUTABLE_FORMAT; that image loses UBWC). The pairs are kept in $DM_TEMP/vk_view_formats.txt, so the next run makes
// the image right from its first use. An image made before the pair was learned is made again with it where the format is asked ("Images made again with a view's format",
// img_relist). Where it cannot be (an open pass the asker did not end, an image another thread holds, a full table: 64 pairs, or 4 formats learned for that image format and
// size, VL_PER_IMAGE; DM_VK_VIEW_REMAKE=0) the texture gets its own image (same_shape), and a view falls back to the image's own format ([RED]).
// A pair is taken (learned, or read from the file) only when both formats are uncompressed colour formats (float / unorm, uint or sint: kinds 0-2) of one texel size: a
// format list may hold only formats size-compatible with the image's (Vulkan's compatibility classes of uncompressed colour formats are by texel size, so RGBA8 and R32_UINT
// are one class), and a bad pair in the file (an older build's, a hand edit) would break that rule on every image of its format in every run. Integer views are the usual
// reinterpretation of a compute pass: Zelda: Ocarina of Time's agl upscaler (agl_ndsr_vr*.pck) stores its RGBA8 and R11G11B10F output through R32_UINT storage views; with
// only kind 0 taken those pairs were never learned, its output stayed unbound and gameplay showed a black picture. The file is
// written whole (a temporary file renamed over it), so a run that ends while writing leaves the old one. DM_VK_VIEW_LEARN=0: nothing learned or read (views in the image's
// own format, as before)
typedef struct { VkFormat a, b; uint32_t w, h; } vlearn;
enum { NVL = 64 };
static vlearn g_vl[NVL]; static int g_nvl, g_vl_loaded; static char g_vl_path[1024]; static pthread_mutex_t g_vlmu = PTHREAD_MUTEX_INITIALIZER;
enum { VL_PER_IMAGE = 4 };   // learned formats one image takes at most (vka_img.xfmt)   // under g_vlmu
static int vl_bytes(VkFormat v) {   // bytes per texel of an uncompressed colour format (float / unorm, uint or sint: kinds 0-2) of the textures (an image's own format or its sRGB view format), else 0
    for (int nf = 1; nf < 0x100; nf++) {
        fmt_ent e = fmt_ent_of(nf); int bw = 0, bh = 0, bpb;
        if (e.vk == VK_FORMAT_UNDEFINED || !(e.vk == v || (e.srgb && srgb_twin(e.vk) == v))) continue;
        return e.kind <= 2 && (bpb = nvn_fmt_bpb(nf, &bw, &bh)) && bw == 1 && bh == 1 ? bpb : 0;
    }
    return 0;
}
static int vl_pair_ok(VkFormat a, VkFormat b) { int n = vl_bytes(a); return n && a != b && n == vl_bytes(b); }
static void vl_save(void) {   // caller holds g_vlmu
    if (!g_vl_path[0]) return;
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.%d.tmp", g_vl_path, (int)getpid());
    FILE *f = fopen(tmp, "we"); if (!f) { VRED("learned view formats: cannot write %s (errno %d): the pairs learned now are not kept", tmp, errno); return; }
    for (int i = 0; i < g_nvl; i++) fprintf(f, "%u %u %u %u\n", (unsigned)g_vl[i].a, (unsigned)g_vl[i].b, g_vl[i].w, g_vl[i].h);
    int bad = fflush(f) != 0 || ferror(f); bad |= fclose(f) != 0;
    if (bad || rename(tmp, g_vl_path)) { VRED("learned view formats: cannot write %s (errno %d): the pairs learned now are not kept", g_vl_path, errno); unlink(tmp); }
}
static void vl_load(void) {   // caller holds g_vlmu
    if (g_vl_loaded) return; g_vl_loaded = 1;
    const char *t = getenv("DM_TEMP"); if (!t || !*t) return;
    snprintf(g_vl_path, sizeof g_vl_path, "%s/vk_view_formats.txt", t);
    FILE *f = fopen(g_vl_path, "re"); if (!f) return;
    char ln[128]; int dropped = 0;
    while (g_nvl < NVL && fgets(ln, sizeof ln, f)) {
        unsigned a, b, w, h; char more;
        if (sscanf(ln, "%u %u %u %u %c", &a, &b, &w, &h, &more) != 4 || !w || !h || !vl_pair_ok((VkFormat)a, (VkFormat)b)) { dropped++; continue; }
        int dup = 0, same = 0;
        for (int i = 0; i < g_nvl; i++) { dup |= g_vl[i].a == (VkFormat)a && g_vl[i].b == (VkFormat)b && g_vl[i].w == w && g_vl[i].h == h; same += g_vl[i].a == (VkFormat)a && g_vl[i].w == w && g_vl[i].h == h; }
        if (dup || same >= VL_PER_IMAGE) { dropped++; continue; }
        g_vl[g_nvl++] = (vlearn){(VkFormat)a, (VkFormat)b, w, h};
    }
    fclose(f);
    if (g_nvl || dropped) VLOG("learned view formats %s: %d pairs (images of those formats and sizes take the second format in their format list)%s", g_vl_path, g_nvl,
                               dropped ? "; dropped lines that are not a pair of uncompressed colour formats of one texel size, duplicates and those past 4 for one format and size (the file is written again without them)" : "");
    if (dropped) vl_save();
}
static int vl_formats(VkFormat a, uint32_t w, uint32_t h, VkFormat *out, int max) {   // caller holds g_vlmu
    if (!VKA_ENV("DM_VK_VIEW_LEARN", 1)) return 0;
    vl_load(); int n = 0;
    for (int i = 0; i < g_nvl && n < max; i++) if (g_vl[i].a == a && g_vl[i].w == w && g_vl[i].h == h) { int dup = 0; for (int k = 0; k < n; k++) dup |= out[k] == g_vl[i].b; if (!dup) out[n++] = g_vl[i].b; }   // (vl_learn and vl_load keep at most VL_PER_IMAGE a format and size)
    return n;
}
static int vl_learn(VkFormat a, VkFormat b, uint32_t w, uint32_t h) {   // caller holds g_vlmu; 1 = new
    if (!VKA_ENV("DM_VK_VIEW_LEARN", 1) || !vl_pair_ok(a, b)) return 0;
    vl_load();
    int same = 0;
    for (int i = 0; i < g_nvl; i++) { if (g_vl[i].a == a && g_vl[i].b == b && g_vl[i].w == w && g_vl[i].h == h) return 0; same += g_vl[i].a == a && g_vl[i].w == w && g_vl[i].h == h; }
    if (g_nvl == NVL || same >= VL_PER_IMAGE) {
        static int nr; if (nr++ < 4) VRED("learned view formats: VkFormat %d as a view of VkFormat %d (%ux%u) not learned: %s", b, a, w, h, same >= VL_PER_IMAGE ? "that image format and size has 4 already" : "the table is full (64 pairs)");
        return 0;
    }
    g_vl[g_nvl++] = (vlearn){a, b, w, h};
    vl_save();
    return 1;
}

static VkImageViewType view_type(int target, uint32_t layers) {
    switch (target) {
    case NVN_TEXTURE_TARGET_1D: return VK_IMAGE_VIEW_TYPE_2D; case NVN_TEXTURE_TARGET_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;   // one-row 2D images (img_create)
    case NVN_TEXTURE_TARGET_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case NVN_TEXTURE_TARGET_2D_ARRAY: case NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_CUBEMAP: return layers >= 6 ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case NVN_TEXTURE_TARGET_CUBEMAP_ARRAY: return layers >= 12 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

uint64_t nvn_pool_live(const void *pool, unsigned *flags, int *sparse); void nvn_pool_use(int on);   // hle_nvn.c: the replay reads a texture's pool only through it (the game may have finalized it)
uint64_t nvn_pool_fin(void);
static int pool_sparse(const void *pool) { int sp = 0; return pool && nvn_pool_live(pool, NULL, &sp) && sp; }
static unsigned pool_flags(const void *pool) { unsigned f = 0; nvn_pool_live(pool, &f, NULL); return f; }
uint64_t nvn_sparse_gen(void); uint64_t nvn_sparse_copy(const void *pool, void *dst, uint64_t a, uint64_t n);   // hle_nvn.c: sparse virtual pools
int nvn_sparse_since(const void *pool, uint64_t a, uint64_t n, uint64_t gen, uint64_t stamp); void nvn_sparse_protect(const void *pool, uint64_t a, uint64_t n);
int nvn_sparse_any(const void *pool, uint64_t a, uint64_t n); int nvn_sparse_mapped(const void *pool, uint64_t a, uint64_t n);
static void upload(vka_img *im, const tex_t *t, VkCommandBuffer cb);
static uint64_t g_rows_up;   // bytes of partial row re-uploads (upload_rows_tracked)

// ---------- Sparse textures: images of their mapped levels ----------
// A sampled texture of a sparse virtual pool holds what the physical pages mapped behind it hold (hle_nvn.c), and games map only part of it: Mario Kart World's 8192x8192 x 68-layer
// ASTC 8x8 arrays (1.45 GB each, 12 levels) have 25 to 130 MB mapped at the title, its levels from 2048 or 1024 texels down; 45 such textures were 8.8 GB uploaded in one frame
// ("Sparse texture arrays made at their full size" in docs/reference/nvn-objects.md). Vulkan's answer, sparse residency, does not fit them on the Adreno 840: its 3 GiB of sparse
// address space is under the 6.8 GB these textures span. So the image holds only the levels where pages are mapped: image level 0 is the texture's finest level with a mapped
// page in any layer (base), the finer ones are left out. A view or a target of a left-out level starts at the image's level 0 (the finest data there is). Sampling with an
// implicit level of detail picks the same texels as with the whole chain (normalized coordinates on an image 2^base times smaller: the level of detail is base lower, which is
// the level the image numbers from 0), except that the levels finer than base read base; an explicit level of detail, a texel fetch with a level or a size query sees the image's
// numbering (open, nvn-objects.md). Each level and layer is uploaded from the page table only when its pages or mappings change, unmapped pages as zero texels; when a finer level
// is mapped the image is made again with it (rebase), and when the finest mapped level becomes two or more levels coarser it is made again without the finer ones, which frees them.
// DM_VK_SPARSE_LEVELS=0 makes every sparse texture at its full size (the earlier behaviour)
static int sparse_sampled(const tex_t *t, const vka_fmt *f) {   // a sparse pool's texture whose content is its storage (storage_mode ST_SPARSE)
    const nvn_texdesc *d = &t->d;
    return t->mem && t->pool && pool_sparse(t->pool) && d->samples <= 1 && f->kind < 3 && d->target != NVN_TEXTURE_TARGET_BUFFER
        && !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE));
}
// A sparse pool's SPARSE texture whose content is the GPU's (a render target or shader image: COMPRESSIBLE or IMAGE, which sparse_sampled leaves out): on the Switch only
// its mapped 64 KB pages have memory. Mario Kart World 1.8.0 makes ten of them after its first frames (16384x16384 R8, 8192x8192 RG16 / R16 terrain render targets, kartnative's
// note: 8-26 MB mapped each), 3.4 GB as dense images. A residency image from level 0 (the game renders into it), its tiles bound behind the mapped pages and nothing uploaded (sparse_bind)
static int sparse_gpu(const tex_t *t, const vka_fmt *f) {
    const nvn_texdesc *d = &t->d;
    return t->mem && t->pool && (d->flags & NVN_TEXTURE_FLAGS_SPARSE) && (d->flags & (NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE)) && pool_sparse(t->pool) && d->samples <= 1
        && f->kind < 3 && (d->target == NVN_TEXTURE_TARGET_2D || d->target == NVN_TEXTURE_TARGET_2D_ARRAY) && !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET));
}
static int sparse_levels_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_SPARSE_LEVELS"); on = !e || atoi(e) != 0; } return on; }
static void sub_range(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t lv, uint32_t ly, uint64_t *off, uint64_t *len) {   // level lv of layer ly in the storage
    uint32_t n = d->levels ? d->levels : 1;
    uint64_t o = nvn_tex_level_offset(d, lv), e = lv + 1 < n ? nvn_tex_level_offset(d, lv + 1) : L->layer_size;
    *off = (uint64_t)ly * L->layer_size + o; *len = e > o ? e - o : 0;
}
// The finest level with a mapped page in any layer (the image's base); the coarsest level when nothing is mapped. 3D textures keep every level (their depth halves with the level too).
// *vmin: the finest level from which every level of every layer is wholly mapped (the coarsest when none is), where views start (nvn_mtl.m sparse_view: the translator drops
// TEX's level-of-detail clamp and residency predicate, so a game that clamps its samples to the mapped levels would read the unmapped tiles of a partly mapped level as zeros)
static uint32_t sparse_base(const void *pool, const uint8_t *mem, const nvn_texdesc *d, const nvn_texlayout *L, uint32_t *vmin) {
    uint32_t n = d->levels ? d->levels : 1, layers = L->layers ? L->layers : 1, b = n - 1, r = n;
    if (vmin) *vmin = 0;
    if (d->target == NVN_TEXTURE_TARGET_3D || !sparse_levels_on()) return 0;
    for (uint32_t lv = 0; lv + 1 < n && b == n - 1; lv++)
        for (uint32_t ly = 0; ly < layers; ly++) { uint64_t o, l; sub_range(d, L, lv, ly, &o, &l); if (l && nvn_sparse_any(pool, (uint64_t)(uintptr_t)mem + o, l)) { b = lv; break; } }
    for (int full = 1; r > b && full; ) {
        for (uint32_t ly = 0; ly < layers && full; ly++) { uint64_t o, l; sub_range(d, L, r - 1, ly, &o, &l); full = !l || nvn_sparse_mapped(pool, (uint64_t)(uintptr_t)mem + o, l); }
        if (full) r--;
    }
    if (vmin) *vmin = r < n ? r : n - 1;
    return b;
}
// A sparse residency image (vka_sparse.c) instead of a dense one: a sampled sparse pool texture, 2D or 2D array, single-sampled, with NVN tiled levels from base on, whose dense
// image from base would take DM_VK_SPARSE_RES_MB (default 32) or more; or a GPU-written one (sparse_gpu) from level 0. Smaller ones stay dense (the tiles' bookkeeping and binds cost more than they save)
static int res_candidate(const tex_t *t, const vka_fmt *f, uint32_t base) {
    const nvn_texdesc *d = &t->d; uint32_t tw, th, td;
    if (!vks_on() || !(sparse_sampled(t, f) || (base == 0 && sparse_gpu(t, f))) || (d->target != NVN_TEXTURE_TARGET_2D && d->target != NVN_TEXTURE_TARGET_2D_ARRAY) || d->samples > 1) return 0;
    if (nvn_tex_sparse_tiles(d, &tw, &th, &td) <= (int)base || td != 1) return 0;
    uint64_t lo = nvn_tex_level_offset(d, base), ly = t->L.layer_size > lo ? t->L.layer_size - lo : 0;
    return (double)ly * (t->L.layers ? t->L.layers : 1) >= VKA_ENVF("DM_VK_SPARSE_RES_MB", 32.0) * 1048576.0;
}
int vka_comp_ctl;   // VK_EXT_image_compression_control is on (vka_dev.c; DM_VK_COMP_CTL=0 leaves it off)
static vka_img *img_create_(const tex_t *t, const vka_fmt *f, uint32_t base, int res, int *why, uint64_t *need);
// A sparse texture with no residency image (its format has no sparse residency, or the residency image was refused) is a dense image from base: Mario Kart World's 8192x8192 x68
// terrain arrays are 1.45 GB of ASTC 8x8 and 6.08 GB of BC6H each that way, of which the game maps 3-12%. The Adreno 840 gives sparse residency to no block-compressed format
// (probe 2026-11-03: vkGetPhysicalDeviceSparseImageFormatProperties returns no properties for any BC, ETC2 or ASTC format, with any usage, flags or format list; RGBA8 and
// RGBA16F have 128x128 / 128x64 tiles), and an uncompressed residency image would take 16x (ASTC 8x8 to RGBA8) or 8x (BC6H to RGBA16F) the bytes of each mapped tile and more
// sparse address space than the device has (4 GiB). So a dense image of a sparse texture starts at the finest level from base whose levels take at most DM_VK_SPARSE_DENSE_MB
// (default 128; NVN storage bytes, which the Vulkan image's size is close to; 0: no cap): its finer levels are left out and sampled from that level, as for the address space (bfloor). A platform limit, logged
static uint64_t dense_bytes(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t b) {
    uint64_t lo = nvn_tex_level_offset(d, b); return (L->layer_size > lo ? L->layer_size - lo : 0) * (L->layers ? L->layers : 1);
}
static uint32_t dense_floor(const nvn_texdesc *d, const nvn_texlayout *L, uint32_t b) {
    double cap = VKA_ENVF("DM_VK_SPARSE_DENSE_MB", 128.0) * 1048576.0; uint32_t n = d->levels ? d->levels : 1;
    if (cap <= 0 || d->target == NVN_TEXTURE_TARGET_3D || !sparse_levels_on()) return b;
    while (b + 1 < n && (double)dense_bytes(d, L, b) > cap) b++;
    return b;
}
// The image of texture t from level base: a sparse residency image when it is one (res_candidate). One that does not fit the sparse address space starts at a coarser level
// (bfloor: its finer levels are left out, sampled from the coarser one; a platform limit, logged), down to where it is no candidate any more, then dense from there
static vka_img *img_create(const tex_t *t, const vka_fmt *f, uint32_t base) {
    uint32_t b = base; uint64_t need = 0; int wlast = 0;   // (the address space the last finer level asked for and did not get: once that much is free, a finer start is tried again, sparse_refresh)
    for (; res_candidate(t, f, b); b++) {
        int why = 0; vka_img *im = img_create_(t, f, b, 1, &why, &need); wlast = why;
        if (im) {
            im->bfloor = b > base ? b : 0; im->bneed = need;   // (0: nothing left out; a later rebase may go finer)
            if (b > base) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) { char st[256]; vks_stats(st, sizeof st);
                VRED("sparse texture serial %llu %ux%u layers %u format %#x: levels %u-%u left out, the sparse address space is full (%s)", (unsigned long long)t->serial, t->d.width, t->d.height,
                     im->layers, t->d.format, base, b - 1, st); } }
            return im;
        }
        if (why != 1 || !sparse_sampled(t, f)) { b = base; break; }   // refused for another reason (3: the format has no sparse residency at this shape), or a GPU-written one (drawn into at level 0: no coarser start): dense from base
    }
    uint32_t bd = sparse_sampled(t, f) ? dense_floor(&t->d, &t->L, b) : b;   // (at most DM_VK_SPARSE_DENSE_MB from there)
    if (bd > b) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
        VRED("sparse texture serial %llu %ux%u layers %u format %#x: no residency image; dense from level %u (levels %u-%u left out: %.0f MiB from level %u, %.0f MiB from level %u, DM_VK_SPARSE_DENSE_MB)",
             (unsigned long long)t->serial, t->d.width, t->d.height, t->L.layers, t->d.format, bd, b, bd - 1, dense_bytes(&t->d, &t->L, b) / 1048576.0, b, dense_bytes(&t->d, &t->L, bd) / 1048576.0, bd); }
    int capped = bd > b; b = bd;
    vka_img *im = img_create_(t, f, b, 0, NULL, NULL);
    // dcap only when residency is not to be tried again (a transient refusal, 2, retries it at the next finer start: sparse_refresh does not clamp it)
    if (im) { im->bfloor = b > base ? b : 0; im->bneed = need; im->dcap = (uint8_t)(capped && wlast != 2); }
    if (im && b > base && !capped) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16)
        VRED("sparse texture serial %llu %ux%u format %#x: dense from level %u (levels %u-%u left out: the sparse address space is full)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, b, base, b - 1); }
    return im;
}
// res: a sparse residency image; *why (with res, on NULL): 1 = the sparse address space is full, 2 = refused otherwise (a dense one may be made), 3 = the format has no sparse
// residency at this shape (a dense one may be made)
static vka_img *img_create_(const tex_t *t, const vka_fmt *f, uint32_t base, int res, int *why, uint64_t *need) {
    const nvn_texdesc *d = &t->d;
    if (d->target == NVN_TEXTURE_TARGET_BUFFER) { VRED_ONCE("texture buffers are not images yet (first: serial %llu)", (unsigned long long)t->serial); return NULL; }
    if (res && f->dec) { if (why) *why = 3; return NULL; }   // BC decoded on the CPU: a dense image (its tiles would be the decoded format's, not the blocks')
    vka_img *im = calloc(1, sizeof *im);
    im->serial = t->serial; im->mem = t->mem; im->d = *d; im->L = t->L; im->f = *f; im->refs = 1;
    if (t->pool && pool_sparse(t->pool)) im->vpool = t->pool;
    im->pool = t->pool; im->pfin = nvn_pool_fin(); im->pgen = nvn_pool_live(t->pool, NULL, NULL);   // (the count first: a pool event in between is seen at the next check)
    // 1D and 1D-array textures are one-row 2D / 2D-array images, as nvn_mtl.m makes them: the translator declares every such read as a 2D one (no Dim1D in any DKB module),
    // and Vulkan has no 2D view of a 1D image, so a 1D image read as unbound
    int is3d = d->target == NVN_TEXTURE_TARGET_3D, is1d = d->target == NVN_TEXTURE_TARGET_1D || d->target == NVN_TEXTURE_TARGET_1D_ARRAY;
    // Transcoded ASTC/EAC formats may not support 3D images on Mali: fall back to uncompressed CPU decode for 3D BC textures when unsupported
    vka_fmt f3d;
    if (is3d && f->dec_blk) {
        VkImageFormatProperties ip3;
        if (vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &ip3)) {
            VkFormat to = VK_FORMAT_UNDEFINED; uint8_t t2 = 0;
            int k = vka_bc_kind(fmt_ent_of(d->format).vk, &to, &t2);
            if (k) { f3d = *f; f3d.vk = to; f3d.view = f3d.srgb ? srgb_twin(to) : to; f3d.dec = (uint8_t)k; f3d.tb = t2; f3d.dec_blk = 0; f = &f3d; im->f = f3d; }
        }
    }
    im->w = d->width ? d->width : 1; im->h = is1d ? 1 : d->height ? d->height : 1; im->depth = is3d ? (d->depth ? d->depth : 1) : 1;
    im->layers = is3d ? 1 : t->L.layers ? t->L.layers : 1; im->levels = d->levels ? d->levels : 1; im->samples = d->samples > 1 ? (uint32_t)d->samples : 1;
    if (base >= im->levels || is3d) base = 0;
    im->base = base; im->levels -= base; im->w = im->w >> base ? im->w >> base : 1; im->h = im->h >> base ? im->h >> base : 1;
    im->aspect = aspect_of(f->kind);
    VkFormatFeatureFlags ff = feats(f->vk);
    VkImageUsageFlags u = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (ff & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) u |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if ((ff & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) && !compressed(f)) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (ff & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    // An sRGB texture's image too: it is made in the UNORM format (f->vk), which has storage support, and a storage binding views it in that format (view_of), the raw
    // bits a Maxwell / Ampere surface store writes (no sRGB encoding on stores); its sRGB views leave storage out (vka_view). Zelda: Ocarina of Time's NDVE final pass
    // (4f41ccf24f163e0d) stores into texture 1931, made RGBA8_SRGB (NVN 0x38) with the IMAGE flag, through an RGBA8 UNORM image view: with sRGB textures left out its
    // image had no storage use, storage_able refused remaking it with one, and that binding stayed unbound (the pass's output went nowhere)
    if ((ff & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && (d->flags & NVN_TEXTURE_FLAGS_IMAGE)) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    // Views in another format: only an 8-bit / BC / ASTC UNORM image as its sRGB twin (NVN sRGB formats are stored as UNORM, and UNORM textures have sRGB views; the
    // only reinterpretation DKB's level makes). A two-entry format list instead of a bare MUTABLE_FORMAT keeps Adreno's UBWC compression on the image; every other image
    // takes views of its own format only
    // DM_VK_UBWC=0: every colour image MUTABLE_FORMAT without a list, as before (any view format; no UBWC on Adreno)
    int ubwc = VKA_ENV("DM_VK_UBWC", 1);   // live: images made from now on
    VkFormat alt = f->kind == 0 && srgb_twin(f->vk) != f->vk ? srgb_twin(f->vk) : VK_FORMAT_UNDEFINED;
    if (!alt && V.img_atomic64 && (d->flags & NVN_TEXTURE_FLAGS_IMAGE) && (f->vk == VK_FORMAT_R32G32_UINT || f->vk == VK_FORMAT_R32G32_SINT)) {
        VkFormat r64 = f->vk == VK_FORMAT_R32G32_SINT ? VK_FORMAT_R64_SINT : VK_FORMAT_R64_UINT;
        if (feats(r64) & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT) alt = r64;
    }
    VkFormat fls[6] = {f->vk, alt}; int nfl = 2;
    if (ubwc && f->kind == 0) { pthread_mutex_lock(&g_vlmu); im->nx = vl_formats(f->vk, im->w, im->h, im->xfmt, VL_PER_IMAGE); pthread_mutex_unlock(&g_vlmu); for (int k = 0; k < im->nx; k++) fls[nfl++] = im->xfmt[k]; }   // learned view formats
    if (!alt && im->nx) fls[1] = fls[--nfl];   // (no sRGB twin: no UNDEFINED entry in the list)
    // A shader image whose own format has no storage support (B10G11R11_UFLOAT on Adreno) but a learned view format that has (R32_UINT): storage use through that view.
    // EXTENDED_USAGE lets the image take a use its own format lacks; only such an image gets it: every other mutable-format image (an sRGB twin, a learned float view, all
    // of them under DM_VK_UBWC=0) takes only uses its own format has, as before, so its compression and format-property answers stay what they were
    VkImageCreateFlags xu = 0;
    if (!(u & VK_IMAGE_USAGE_STORAGE_BIT) && (d->flags & NVN_TEXTURE_FLAGS_IMAGE)) for (int k = 0; k < im->nx; k++) if (feats(im->xfmt[k]) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) { u |= VK_IMAGE_USAGE_STORAGE_BIT; xu = VK_IMAGE_CREATE_EXTENDED_USAGE_BIT; break; }
    VkImageFormatListCreateInfo fli = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = (uint32_t)nfl, .pViewFormats = fls};
    VkImageCreateFlags fl = alt || im->nx || (!ubwc && f->kind == 0) ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | xu : 0;
    im->alt = ubwc ? alt : VK_FORMAT_UNDEFINED; im->any_fmt = !ubwc && f->kind == 0;
    if (!res && !is3d && !is1d && im->w == im->h && im->layers >= 6 && im->layers % 6 == 0 && im->samples == 1) fl |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    uint32_t rtw = 0, rth = 0, rtd = 0; int ntl = res ? nvn_tex_sparse_tiles(d, &rtw, &rth, &rtd) : 0;
    if (res) {   // the format takes sparse residency at this shape, with the usage it would have (storage use dropped: sampled sparse textures have none)
        VkImageFormatProperties sp = {0}; uint32_t nsp = 0;
        VkImageCreateFlags sfl = fl | VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT;
        int gpu = !sparse_sampled(t, f);   // (sparse_gpu: drawn into, so its attachment and storage use stay, or no residency image)
        if (!gpu) { u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT; sfl &= ~xu; }   // (with the storage use, the extended use it came with)
        VkResult r1 = vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u, sfl, &sp), r2 = r1;
        if (r1 && !gpu) { u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; r2 = vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u, sfl, &sp); }
        if (!r2 && sp.maxArrayLayers >= im->layers && sp.maxMipLevels >= im->levels)
            vk.vkGetPhysicalDeviceSparseImageFormatProperties(V.pd, f->vk, VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, u, VK_IMAGE_TILING_OPTIMAL, &nsp, NULL);
        if (!nsp || ntl <= (int)base) {   // logged once per VkFormat (up to 8 formats), with what refused it
            static _Atomic int seen[8]; int k = 0; for (; k < 8; k++) { int e = 0; if (atomic_compare_exchange_strong(&seen[k], &e, (int)f->vk) || e == (int)f->vk) break; }
            static _Atomic int logged[8]; if (k < 8 && !atomic_exchange(&logged[k], 1))
                VRED("VkFormat %d (serial %llu): no sparse residency at %ux%u x%u levels %u: format query %d/%d (layers %u levels %u), %u sparse format properties, usage %#x, flags %#x%s, NVN tiled levels %d from %u: dense images instead",
                     f->vk, (unsigned long long)t->serial, im->w, im->h, im->layers, im->levels, r1, r2, sp.maxArrayLayers, sp.maxMipLevels, nsp, u, sfl, alt || im->nx ? " (format list)" : "", ntl, base);
            *why = 3; free(im); return NULL; }
        fl = sfl;
    }
    // A 3D texture is drawn into slice by slice (NVN render target views of its slices, or all of them layered): 2D / 2D-array views of slices need this (Vulkan 1.1 maintenance1)
    if (is3d && (u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) fl |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    // Zero-shared images (below): a large GPU-content image the caller makes (g_zwant: vka_tex_get, its content ST_ZERO) is made to alias the zeroed memory of its create info
    // (the upper limit, vkz_max: 32 MiB for depth / stencil, none for color on Turnip, 32 MiB for color on other drivers; DM_VK_ZSHARE_MAX_MB sets the color one, 0 = none)
    // (DM_VK_ZSHARE_DEPTH_MB, diagnostic: the depth / stencil cap in MiB, 0 none, in place of 32: the A/B the cap waits for. Ocarina of Time's Kokiri Forest load on PanVK
    // makes a 12288x12288 DEPTH16 image, 297 MiB, that no draw had written when the process was killed for RAM)
    int64_t zdmb = (int64_t)VKA_ENVF("DM_VK_ZSHARE_DEPTH_MB", -1.0);
    uint64_t zmax = f->kind >= 3 && zdmb >= 0 ? (uint64_t)zdmb << 20 : vkz_max(f->kind >= 3, V.driver_id == VK_DRIVER_ID_MESA_TURNIP, (int64_t)VKA_ENVF("DM_VK_ZSHARE_MAX_MB", -1.0));
    int zs = g_zwant && VKA_ENV("DM_VK_ZSHARE", 1) && vkz_candidate(t->L.size, (uint64_t)(VKA_ENVF("DM_VK_ZSHARE_MB", 4.0) * 1048576.0),
                                                                    zmax, res, im->samples, is3d, compressed(f),
                                                                    (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_DISPLAY)) != 0);
    if (zs) fl |= VK_IMAGE_CREATE_ALIAS_BIT;
    VkImageType it = is3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    VkImageFormatProperties ip;
    for (int k = 0; k < 3 && vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, f->vk, it, VK_IMAGE_TILING_OPTIMAL, u, fl, &ip); k++) {
        if (k == 0) fl &= ~xu;   // (storage use dropped: the extended use it came with too)
        u &= k == 0 ? ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT : ~(VkImageUsageFlags)(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    }
    im->usage = u;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = (alt || im->nx) && ubwc ? &fli : NULL, .flags = fl, .imageType = it, .format = f->vk, .extent = {im->w, im->h, im->depth}, .mipLevels = im->levels,
        .arrayLayers = im->layers, .samples = (VkSampleCountFlagBits)im->samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = u, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    // An image stored through an R32_UINT view and sampled through an E5B9G9R9 one (Zelda: Ocarina of Time: a compute pass packs RGB9E5 words, agl's upscaler samples
    // them): Turnip keeps RGB9E5 out of UBWC, yet compresses the image by its own format (B10G11R11), and the RGB9E5 view then reads compressed blocks as plain words:
    // black and white blocks flickering before the UI (Banana Native 76159735, Link's house on the AYN Thor). The format list allows the views but cannot make their
    // compression agree, so such an image is made uncompressed where the driver lets us ask (VK_EXT_image_compression_control); every other image keeps the driver's choice
    VkImageCompressionControlEXT icc = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_CONTROL_EXT, .pNext = (void *)ci.pNext, .flags = VK_IMAGE_COMPRESSION_DISABLED_EXT};
    if (vka_comp_ctl && ci.pNext == &fli && (u & VK_IMAGE_USAGE_STORAGE_BIT)) {
        int e5 = 0, r32 = 0; for (int k = 0; k < nfl; k++) { e5 |= fls[k] == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32; r32 |= fls[k] == VK_FORMAT_R32_UINT; }
        if (e5 && r32) { ci.pNext = &icc; static _Atomic int once; if (!atomic_exchange(&once, 1)) VLOG("texture serial %llu: stored as R32_UINT and sampled as RGB9E5: made uncompressed (VK_EXT_image_compression_control)", (unsigned long long)t->serial); }
    }
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    if (r && res) { VRED_ONCE("sparse residency image of serial %llu: vkCreateImage %d: dense images instead", (unsigned long long)t->serial, r); *why = 2; free(im); return NULL; }
    if (r) { VRED("texture serial %llu %ux%ux%u format %#x (VkFormat %d) levels %u layers %u samples %u: vkCreateImage %d", (unsigned long long)t->serial, im->w, im->h, im->depth, d->format, f->vk, im->levels, im->layers, im->samples, r); free(im); return NULL; }
    vka_am_label((uint64_t)(uintptr_t)im->img, "texture serial %llu %ux%ux%u VkFormat %d levels %u layers %u usage %#x", (unsigned long long)t->serial, im->w, im->h, im->depth,
                 f->vk, im->levels, im->layers, u);   // (DM_VK_ADDR_REPORT: a fault's address names the texture, also once its image is gone)
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, 0, 0);
    if (res) {   // no memory of its own: tiles bound as the page table maps them (vks_tile), the rest now (vks_new)
        int ok = mt != UINT32_MAX && mr.alignment && 0x10000 % mr.alignment == 0;
        if (ok && !vks_va_take(mr.size)) { vk.vkDestroyImage(V.dev, im->img, NULL); free(im); *why = 1; *need = mr.size; return NULL; }
        if (ok && !(im->rs = vks_new(im->img, mt, im->w, im->h, im->levels, im->layers, rtw, rth, (uint32_t)ntl - base))) { vks_va_give(mr.size); ok = 0; }
        else if (!ok) VRED_ONCE("sparse residency image of serial %llu: memory alignment %llu, type %u: dense images instead", (unsigned long long)t->serial, (unsigned long long)mr.alignment, mt);
        if (!ok) { vk.vkDestroyImage(V.dev, im->img, NULL); free(im); *why = 2; return NULL; }
        im->va = mr.size; im->rs_tw = rtw; im->rs_th = rth; im->bytes = 0;
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32) { char st[256]; vks_stats(st, sizeof st);
            VLOG("sparse residency image: serial %llu %ux%u layers %u levels %u+%u format %#x, tiles %ux%u, %u levels by tile, %.0f MiB of address space (%s)", (unsigned long long)t->serial, im->w, im->h,
                 im->layers, base, im->levels, d->format, rtw, rth, vks_tiled(im->rs), mr.size / 1048576.0, st); }
        return im;
    }
    int fresh = 0;
    if (zs && mt != UINT32_MAX) {   // the key: the whole create info (ALIAS_BIT in its flags), the format list, the memory type and requirements (images that may alias consistently)
        struct { VkImageCreateFlags fl; VkFormat f; VkImageType it; uint32_t w, h, dp, lv, ly, sm; VkImageUsageFlags u; uint32_t mt, nfl; VkFormat fls[6]; VkDeviceSize size, al; } k;
        memset(&k, 0, sizeof k);
        k.fl = fl; k.f = f->vk; k.it = it; k.w = im->w; k.h = im->h; k.dp = im->depth; k.lv = im->levels; k.ly = im->layers; k.sm = im->samples; k.u = u; k.mt = mt; k.size = mr.size; k.al = mr.alignment;
        if (ci.pNext) { k.nfl = (uint32_t)nfl; memcpy(k.fls, fls, (size_t)nfl * sizeof *fls); }
        if ((r = vka_imem_bind_zero(im->img, mt, &mr, &k, (uint32_t)sizeof k, &im->m, &fresh))) zs = 0;   // (refused: the image's own memory, as before)
        else if (!im->m.z) zs = 0;   // (the table had no room: the allocation is its own)
    } else zs = 0;
    if (!im->m.dm && (r = vka_imem_bind(im->img, mt, &mr, &im->m))) {   // a run of a shared block, or a dedicated allocation (vka_imgmem.c)
        if (!g_move_quiet) VRED("texture serial %llu: %llu bytes of image memory not allocated (%d; %.0f MiB in %d images, %llu image allocations, at most %u allocations)", (unsigned long long)t->serial,
             (unsigned long long)mr.size, r, g_img_bytes / 1048576.0, g_nlive, (unsigned long long)vka_imem_allocations(), V.props.limits.maxMemoryAllocationCount);
        vk.vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL;
    }
    if (zs) {   // its bytes are the shared allocation's, counted once (vka_tex_mem)
        im->bytes = 0; if (fresh) vka_mem_grew(mr.size);
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)
            VLOG("zero-shared image: texture serial %llu %ux%u layers %u levels %u format %#x flags %#x: %.1f MiB of zeroed memory %s (memory of its own at its first write)", (unsigned long long)t->serial,
                 im->w, im->h, im->layers, im->levels, d->format, d->flags, mr.size / 1048576.0, fresh ? "made for its create info" : "shared with images of the same create info");
    } else { im->bytes = mr.size; g_img_bytes += mr.size; vka_mem_grew(mr.size); }
    if (mr.size >= (VkDeviceSize)(VKA_ENVF("DM_VK_BIGIMG_MB", 64.0) * 1048576.0)) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 32)   // large images, for memory walls
        VLOG("large image: texture serial %llu %ux%ux%u layers %u levels %u (base %u) samples %u format %#x target %d flags %#x: %.1f MiB of image memory (storage %.1f MiB at %p, pool flags %#x)",
             (unsigned long long)t->serial, im->w, im->h, im->depth, im->layers, im->levels, im->base, im->samples, t->d.format, t->d.target, t->d.flags, mr.size / 1048576.0,
             t->L.size / 1048576.0, (void *)t->mem, pool_flags(t->pool)); }
    { VkBuffer sb; VkDeviceSize so;   // could the image be bound on its storage's own pool memory (HANDOFF "pool-aliased images")? Measured only (vka_tex_alias_stats)
      im->pool_fit = t->mem && V.guest_type < 32 && (mr.memoryTypeBits >> V.guest_type & 1) && mr.size <= t->L.size && vka_addr((uintptr_t)t->mem, t->L.size ? t->L.size : 1, &sb, &so, NULL)
                     && mr.alignment && so % mr.alignment == 0; }
    if ((u & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && im->w >= 1024 && im->levels == 1 && im->layers == 1) { static int n; if (n++ < 6)   // UBWC shows as room for its metadata
        VLOG("target %ux%u VkFormat %d%s: %llu bytes (%.2f a texel)", im->w, im->h, f->vk, im->alt ? " (format list)" : fl ? " (mutable)" : "", (unsigned long long)mr.size, (double)mr.size / ((double)im->w * im->h)); }
    return im;
}

// Where a new image's content comes from (nvn_mtl.m tex_mtl_, tex_from_storage, tex_cpu_content, tex_init_fill, tex_linear). On the Switch a texture is its storage: the GPU reads
// what the pool holds, whoever wrote it. The replay keeps images in memory of their own, so content the CPU put into the storage is copied in:
//   ST_TRACK: uploaded now and again whenever the CPU writes its pages (write-protected after each upload, nvn_dirty.c; vka_tex_prepare re-uploads at the next submission):
//     a packaged layout (BNTX assets: the game loads the file into the pool and sets the layout; only compressed formats used to be uploaded, so every uncompressed asset
//     texture, font sheets among them, read zeros: Donkey Kong Bananza's menus had their panels but no text), CPU-written ones (WriteTexels, packaged data), linear textures in a
//     pool the CPU can write (Metal makes those on the pool buffer itself: SMBW's glyph cache, rasterized into an R8 linear texture by the CPU), and block-compressed textures
//     whose storage holds data at their first use (the GPU cannot render into them)
//   ST_FILL: uploaded once: what a CPU_NO_ACCESS or CPU_UNCACHED pool, or a range the CPU flushed before the first use, holds (the CPU cannot or did not say it would write it again)
//   ST_ZERO: GPU content (render targets, copy destinations): cleared
// The GPU writing an image (gpu_owned) ends its tracking, as on Metal: its content is the GPU's from then on. DM_VK_TEX_TRACK=0 uploads ST_TRACK textures once (no write protection)
enum { ST_ZERO, ST_FILL, ST_TRACK, ST_SPARSE };
int nvn_flushed(const void *p, uint64_t n);   // hle_nvn.c
static int mem_any(const uint8_t *p, uint64_t n) { uint64_t i = 0, v; for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); if (v) return 1; } for (; i < n; i++) if (p[i]) return 1; return 0; }
static uint64_t g_st_up[4], g_reup;
// Time and bytes of uploads from guest memory (deswizzle / row copy into scratch and the copy commands), on the replay thread: the [longframe] line's "texture uploads ... MB / ms"
// (hle_nvn.c mtl_upload_ns_take, mtl_upload_bytes; stubs that said 0 until 2026-11-03)
static _Atomic uint64_t g_up_ns, g_up_bytes;
uint64_t mtl_upload_ns_take(void) { return atomic_exchange(&g_up_ns, 0); }
uint64_t mtl_upload_bytes(void) { return atomic_load(&g_up_bytes); }
// mem_any over guest storage: pages the guest has not mapped are skipped (inaccessible; they read as zeros: unmapped_content)
static int mem_any_mapped(const uint8_t *c, const tex_t *t) {
    if (c != t->mem || !dm_guest_unmapped((uintptr_t)c, t->L.size)) return mem_any(c, t->L.size);
    for (uintptr_t p = (uintptr_t)c, e = p + t->L.size; p < e; ) {
        uintptr_t q = (p & ~(uintptr_t)0xFFF) + 0x1000; if (q > e) q = e;
        uint8_t pg[0x1000];   // copied, not read in place: the guest may unmap the page after the check (dm_guest_read_mapped)
        if (!dm_guest_unmapped(p, 1) && (dm_guest_read_mapped(pg, p, q - p), mem_any(pg, q - p))) return 1;
        p = q;
    }
    return 0;
}
// Switch 2 (NVN2) memory is coherent: the driver's FlushMappedRange / FlushTexels are bare returns, so the GPU reads what the CPU stored, flushed or not. A texture whose first
// use is a sample (a texture ID written into the sampled table: write_tex / id_view, g_first_sampled) that the GPU has not written holds what its storage holds, whatever its
// format. So on NVN2 an uncompressed texture in a pool the CPU can write is taken from its storage (tracked: re-uploaded when the CPU writes its pages, flushed or uncached pools
// too) when its first use is a sample, unless an image the GPU drew into already lies over the same storage (a render target sampled through another texture object keeps the GPU's
// content; one drawn only later is not seen here, and its draw ends the tracking: gpu_owned). Storage still all zero is tracked too: a later texture object of the same shape over a
// reused slot shares this image (same_shape) and never has a first use of its own, so the CPU's later fill must reach it through the tracking. The sampled table's descriptors are
// written for every dirty registered ID at each submission (vka_tex_prepare → write_tex), so a render target registered for sampling counts as sampled first when its draw comes later:
// its stale storage is uploaded (what the Switch shows too) until its first draw makes it GPU content.
// Mario Kart World stores its terrain tiles (260x260 R16 height, RG8 material, RGBA8 and R11G11B10F colour, 68x68 RGBA16; MINIMAL_LAYOUT, one CPU_CACHED | GPU_CACHED pool,
// flags 0x24) into reused slots before nvnTextureInitialize and never flushes them: as zero images its ground beside the roads came out flat and untextured. A texture first used
// as an attachment, a copy destination or a shader image stays GPU content. The rule and the finding follow kartnative (pahorema/kartnative, MIT: "Switch 2: uncompressed storage
// the CPU wrote before a texture's first sample", nvn_mtl.m tex_cpu_content). DM_VK_STORAGE_FIRST_USE=0 turns it off (to measure it)
static _Thread_local int g_first_sampled;
static int img_pool_dead(vka_img *im);
static int gpu_image_over(const uint8_t *mem) {   // caller holds g_tmu; images of finalized pools do not count (a new pool may lie at the same address)
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->mem == mem && g_live[i]->gpu_owned && !img_pool_dead(g_live[i])) return 1;
    return 0;
}
// Texture follow (vka_texfollow.h): an image the GPU wrote is in g_tfgw with its storage range (added at its first GPU write while the rule is on: tf_gpu_wrote_locked);
// tf_gpu_over is the newest GPU-write epoch of those over [mem, mem + n), self left out, and images of finalized pools not counted
static uint64_t tf_epoch_cb(const void *owner, void *ctx) {   // caller holds g_tmu
    vka_img *o = (vka_img *)owner;
    if (o == ctx || !o->gpu_owned || img_pool_dead(o)) return 0;
    return o->tf_gpu ? o->tf_gpu : 1;
}
static uint64_t tf_gpu_over(const uint8_t *mem, uint64_t n, vka_img *self) {   // caller holds g_tmu
    if (!mem || !n) return 0;
    return vka_gwr_max(&g_tfgw, (uint64_t)(uintptr_t)mem, (uint64_t)(uintptr_t)mem + n, tf_epoch_cb, self);
}
static void tf_gpu_wrote_locked(vka_img *im) {   // caller holds g_tmu: a GPU write into im (draw, copy, clear, shader store)
    im->tf_gpu = ++g_tf_epoch;
    if (!im->tf_in && im->mem && im->L.size && nvn_tex_follow()) im->tf_in = (uint8_t)vka_gwr_add(&g_tfgw, (uint64_t)(uintptr_t)im->mem, (uint64_t)(uintptr_t)im->mem + im->L.size, im);
}
// A followed image (vka_img.tf) whose storage the CPU wrote again: uploaded unless a GPU-written image over its storage was written after its last upload (vka_tf_reupload_ok).
// Declined, it stops following with no upload: the GPU's content there is newer than anything the storage can say (1 = declined). Caller holds g_tmu
static int tf_skip_locked(vka_img *im) {
    uint64_t g = tf_gpu_over(im->mem, im->L.size, im);
    if (vka_tf_reupload_ok(g, im->tf_up)) { g_tf_n[VKA_TF_REUP]++; return 0; }
    im->track = 0; im->tf = 0;
    uint64_t k = g_tf_n[VKA_TF_SKIP_GPU]++;
    if (k < 8) VLOG("texture follow: serial %llu %ux%u format %#x: the CPU wrote its storage after a GPU write over it (epoch %llu, its upload %llu): not uploaded, no longer follows its storage (%llu so far)",
                    (unsigned long long)im->serial, im->w, im->h, im->d.format, (unsigned long long)g, (unsigned long long)im->tf_up, (unsigned long long)k + 1);
    return 1;
}
static int nvn2_sampled_content(const tex_t *t, const vka_fmt *f, unsigned pf, int sampled) {
    static int on = -1; if (on < 0) on = VKA_ENV("DM_VK_STORAGE_FIRST_USE", 1) != 0 && vka_nvn2();   // (vka_nvn2: captures too)
    const nvn_texdesc *d = &t->d;
    if (!on || !sampled || !t->pool || t->has_layout || compressed(f) || f->kind >= 3) return 0;
    if (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) return 0;
    if (d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) return 0;
    return !gpu_image_over(t->mem);
}
static uint64_t g_nvn2_first[2];   // textures taken from their storage at a first sample (nvn2_sampled_content): [0] with data, [1] storage all zero (tracked from zeros)
// c: the storage's content as the GPU will see it (t->mem or gw_content's copy). rule_cpuw: cpuw came from the follow rule's flush mark alone (mtl_tex_flushed, g_tfcpuw): the
// mode-0 decisions run without it, so g_tf_rule says whether the rule alone tracked it
static int storage_mode(const tex_t *t, const uint8_t *c, const vka_fmt *f, int cpuw, int rule_cpuw, int sampled) {
    const nvn_texdesc *d = &t->d;
    if (!t->mem || d->samples > 1 || f->kind >= 3 || d->target == NVN_TEXTURE_TARGET_BUFFER) return ST_ZERO;
    // A sparse virtual pool's texture (nvn_mtl.m tex_from_storage): a sampled one holds what the CPU wrote into the physical pages mapped behind it (streamed textures), read
    // through the page table and uploaded again when its mappings or those pages change (ST_SPARSE); render targets and images are GPU content. Its address is reserved, inaccessible
    // memory where nothing is mapped (no host alias on Android), so mem_any and the other checks below must not read it
    int sp = 0; unsigned pf = 0; if (t->pool && !nvn_pool_live(t->pool, &pf, &sp)) return ST_ZERO;   // a finalized pool: its memory may be unmapped (treg_dead)
    if (sp) return sparse_sampled(t, f) ? ST_SPARSE : ST_ZERO;
    int linear = (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0, comp = compressed(f);
    int want = ST_ZERO, by_key = 0, follow_first = 0, tfm = nvn_tex_follow();
    if ((cpuw && !rule_cpuw) || t->has_layout) want = ST_TRACK;
    else if (linear && t->pool) want = ST_TRACK;
    else if (comp && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_SPARSE)) && mem_any_mapped(c, t)) want = ST_TRACK;
    // SPARSE selects the texture's byte layout in an ordinary pool too, not only in a virtual one (nvn_mtl.m tex_from_storage): a block-compressed texture with it in a pool the CPU
    // can write is filled through that pool, possibly after the texture is made (Bloodstained: Ritual of the Night's ASTC portraits stayed zero, magenta, on the Mac). Tracked from its
    // first use even while its storage is still empty, so the first CPU writes and later level uploads reach the image (docs/reference/nvn-objects.md)
    else if (comp && t->pool && (d->flags & NVN_TEXTURE_FLAGS_SPARSE) && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE))
             && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) && d->target != NVN_TEXTURE_TARGET_1D_ARRAY) {
        want = ST_TRACK;
        static _Atomic uint64_t nsl; uint64_t k = atomic_fetch_add(&nsl, 1);
        if (k < 4) VLOG("texture serial %llu %ux%ux%u format %#x pool flags %#x: sparse layout in an ordinary pool, block-compressed: tracked from its storage (%llu so far)",
                        (unsigned long long)t->serial, d->width, d->height, d->depth, d->format, pf, (unsigned long long)k + 1);
    }
    else if (nvn2_sampled_content(t, f, pf, sampled)) {
        int any = mem_any_mapped(c, t); uint64_t k = g_nvn2_first[!any]++; want = ST_TRACK;
        if (any && k < 4) VLOG("texture serial %llu %ux%ux%u format %#x pool flags %#x: written by the CPU before its first use, a sample (NVN2): uploaded from its storage, re-uploaded when it changes (%llu so far, %llu more with empty storage)",
                               (unsigned long long)t->serial, d->width, d->height, d->depth, d->format, pf, (unsigned long long)k + 1, (unsigned long long)g_nvn2_first[1]);
    }
    else if (vka_tf_key(tfm, DM_GAME_TEX_DIRTY_UPLOAD) && sampled && !(d->flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_SPARSE))
             && !(pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL))) { want = ST_TRACK; by_key = 1; }   // (profile tex_dirty_upload, while in force)
    else if (!(d->flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) && t->pool && ((pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED)) || nvn_flushed(t->mem, t->L.size))
             && mem_any_mapped(c, t)) want = ST_FILL;
    // Texture follow (vka_texfollow.h; Peanuts Native 513d1579, MIT): the shape tex_dirty_upload tracks, for every game whose profile key is not in force, unless a GPU-written
    // image of a live pool lies anywhere over the storage (not only at its start, as gpu_image_over asks). After ST_FILL, as in Peanuts Native: taking a CPU_UNCACHED or
    // flushed texture with data into tracking as well cost Tears of the Kingdom 1.8 million faults on a walk in the Depths there. On NVN2 the uncompressed ones are taken
    // above already (nvn2_sampled_content), so the rule adds block-compressed textures still empty at their first sample and every such texture on NVN1
    else if (vka_tf_follow(tfm, DM_GAME_TEX_DIRTY_UPLOAD) && vka_tf_first_shape(d->flags, pf, t->pool != NULL, t->has_layout, sampled, 0)) {
        if (gpu_image_over(t->mem) || tf_gpu_over(t->mem, t->L.size, NULL)) g_tf_n[VKA_TF_FIRST_GPU]++;
        else { want = ST_TRACK; follow_first = 1; }
    }
    if (want == ST_TRACK) {   // which path took it, for the counters and vka_img.tf (vka_tex_get); a following refused below (no tracked range) stays a fill
        if (follow_first) { g_tf_first = 1; g_tf_empty = !mem_any_mapped(c, t); } else if (by_key) g_tf_n[VKA_TF_FIRST_KEY]++;
    }
    // Texture follow: the rule's flush mark tracks it whatever the decisions above said (as tex_flush_upload's mark did); the image is the rule's alone only where the mode-0
    // decisions (above, without the rule's first-use path) would not track it (Peanuts Native 3476a783, MIT), so an image mode 0 tracks keeps mode 0's re-uploads
    int base_track = want == ST_TRACK && !follow_first, rule_mark = rule_cpuw && want != ST_TRACK;
    if (rule_mark) want = ST_TRACK;
    g_tf_rule = vka_tf_takes(want == ST_TRACK, base_track, follow_first, rule_mark);
    // No later CPU writes to follow: a pool the CPU cannot access, a virtual pool (its pages are not the storage's), storage outside every tracked pool, or tracking off
    int trk = VKA_ENV("DM_VK_TEX_TRACK", 1) != 0;   // live: textures made from now on
    if (want == ST_TRACK && (!trk || (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) || !nvn_dirty_span(t->mem, t->L.size))) want = ST_FILL;
    if (want != ST_TRACK) g_tf_first = g_tf_rule = 0;   // (texture follow: a fill does not follow)
    // Diagnostic DM_VK_ZEROLOG=<n>: the first n textures made as zero images whose storage holds data (virtual pools left out: their range may be reserved, inaccessible memory) (what they are, and whether their first use was a sample)
    { int zl = VKA_ENV("DM_VK_ZEROLOG", 0); static _Atomic int nz;
      if (zl > 0 && want == ST_ZERO && !(pf & NVN_MEMORY_POOL_FLAGS_VIRTUAL) && atomic_load(&nz) < zl && mem_any_mapped(c, t) && atomic_fetch_add(&nz, 1) < zl)
          VLOG("zero image over data: serial %llu %ux%ux%u levels %u format %#x target %d flags %#x pool flags %#x layout %d sampled %d cpuw %d gpu over %d",
               (unsigned long long)t->serial, d->width, d->height, d->depth, d->levels, d->format, d->target, d->flags, pf, t->has_layout, sampled, cpuw, gpu_image_over(t->mem)); }
    return want;
}
static uint64_t mem_hash(const uint8_t *p, uint64_t n) { uint64_t h = 1469598103934665603ull, v; uint64_t i = 0; for (; i + 8 <= n; i += 8) { memcpy(&v, p + i, 8); h = (h ^ v) * 1099511628211ull; } for (; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }
// GPU writes into guest memory. On the Switch a texture is its storage, so a copy, fill or inline update into that memory (or a shader's store into a storage buffer over it)
// changes what the texture reads from then on, in GPU order. Here a texture is an image of its own, which the CPU uploads from the storage when the replay records its first use
// (or again after a CPU write the dirty tracker saw). A GPU write is not a CPU write: it does not fault, and the CPU sees its bytes only when the submission holding it completes.
// Donkey Kong Bananza streams textures that way (a buffer copy into the pool, then the first draw with the texture, in the same submission): the image got the bytes the storage held
// before the copy (an earlier texture's or zeros; ASTC blocks of another block size or all zero decode to NaN on the Adreno 840, so its lamps, rocks and signs rendered as black
// cores with white bloom), and kept them, since no fault ever came. So each GPU write is kept here, in recording order (seq), with its submission's fence:
//   - an upload reads the storage as the GPU will see it at that point: the copies, fills and inline updates not yet done are applied over a copy of the storage (gw_content);
//   - once a write's fence is done, the images over its range whose upload did not include it (gw_seen) are uploaded again (vka_tex_prepare): writes whose bytes the host cannot
//     know at recording (shader stores, texture → buffer copies), and images first used before the write
// Images whose content is the GPU's (gpu_owned: render targets, copy destinations) keep it, as for CPU writes
enum { GW_COPY, GW_FILL, GW_UPDATE, GW_OPAQUE };
typedef struct { uint64_t lo, hi, src, seq, fence; uint32_t kind, value; uint8_t *data; } gw_t;
static gw_t *g_gw; static int g_ngw, g_gwcap; static uint64_t g_gwseq = 1, g_gw_redo, g_gw_over, g_gw_late;
static void mcopy_invalidate_locked(uint64_t lo, uint64_t n);
static uint64_t gw_add_locked(int kind, uint64_t dst, uint64_t n, uint64_t src, uint32_t value, const void *data, int merge) {
    if (!n) return 0;
    mcopy_invalidate_locked(dst, n);
    if (g_ngw == g_gwcap) { g_gwcap = g_gwcap ? 2 * g_gwcap : 256; g_gw = realloc(g_gw, (size_t)g_gwcap * sizeof *g_gw); }
    if (kind == GW_OPAQUE)   // the same range again in this submission (a storage buffer bound by draw after draw): one entry, at the newest place
        for (int i = g_ngw - 1; i >= 0 && i >= g_ngw - 16 && !g_gw[i].fence; i--) if (g_gw[i].kind == GW_OPAQUE && g_gw[i].lo == dst && g_gw[i].hi == dst + n) {
            gw_t w = g_gw[i]; memmove(&g_gw[i], &g_gw[i + 1], (size_t)(g_ngw - 1 - i) * sizeof *g_gw); w.seq = g_gwseq++; g_gw[g_ngw - 1] = w; return w.seq; }
    // The same inline update range again in this submission (upstream Banana Native v0.3.12, 03f5e80b: Splatoon Raiders' occlusion queries made 11,010 updates to 7 ranges):
    // the new bytes overwrite that entry, which moves to the newest place with a new seq, instead of one entry (and one malloc) per update. The list stays short, so
    // gw_shadow_read, gw_content and vka_tex_prepare walk fewer entries; our exec records every inline update here, kept in a pass or not (vka_exec.c OP_UPDATE_UB).
    // Safe because the walk stops at a copy (it may have read the old bytes as its source) and at any other write overlapping the range: between the old place and the end
    // nothing else touched these bytes, so the GPU-side content at the end is the same; an image uploaded in between has a gw_seen below the new seq and is uploaded again
    // once the fence is done, as for a new entry. DM_VK_GW_MERGE=0: one entry per update, as before (merge: read before g_tmu was taken)
    if (merge)
        for (int i = g_ngw - 1; i >= 0 && i >= g_ngw - 16 && !g_gw[i].fence; i--) {
            if (g_gw[i].kind == GW_COPY) break;
            if (g_gw[i].kind == GW_UPDATE && g_gw[i].lo == dst && g_gw[i].hi == dst + n && g_gw[i].data) {
                memcpy(g_gw[i].data, data, (size_t)n);
                gw_t w = g_gw[i]; memmove(&g_gw[i], &g_gw[i + 1], (size_t)(g_ngw - 1 - i) * sizeof *g_gw); w.seq = g_gwseq++; g_gw[g_ngw - 1] = w;
                return w.seq;
            }
            if (g_gw[i].lo < dst + n && dst < g_gw[i].hi) break;
        }
    uint8_t *cp = NULL; if (kind == GW_UPDATE && (cp = malloc(n))) memcpy(cp, data, n); else if (kind == GW_UPDATE) kind = GW_OPAQUE;
    uint64_t seq = g_gwseq++;
    g_gw[g_ngw++] = (gw_t){dst, dst + n, src, seq, 0, (uint32_t)kind, value, cp};
    return seq;
}
static void gw_add(int kind, uint64_t dst, uint64_t n, uint64_t src, uint32_t value, const void *data) {
    if (!n) return;
    vka_tbuf_wrote(dst, n);   // (images of buffer textures over it are copied again at their next use, vka_tbuf.c)
    int merge = kind == GW_UPDATE && data && VKA_ENV("DM_VK_GW_MERGE", 1);
    pthread_mutex_lock(&g_tmu);
    gw_add_locked(kind, dst, n, src, value, data, merge);
    pthread_mutex_unlock(&g_tmu);
}
// A buffer copy normally reads the guest pool. Find copies whose source also has GPU-written tiled mips in a separate image.
static void gw_log_mip_source(uint64_t src, uint64_t dst, uint64_t n, unsigned limit) {
    static unsigned shown;
    if (!n || n > UINT64_MAX - src) return;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nlive && shown < limit; i++) {
        vka_img *im = g_live[i];
        uint64_t start = (uint64_t)(uintptr_t)im->mem;
        if (!start || !im->gpu_owned || im->levels < 2 || im->d.target != NVN_TEXTURE_TARGET_2D ||
            (im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) ||
            !im->L.size || src + n <= start || (src >= start && src - start >= im->L.size) || img_pool_dead(im)) continue;
        shown++;
        VLOG("buffer copy overlaps GPU-written mip storage: frame %llu serial %llu %ux%u format %#x levels %u flags %#x pool generation %llu,"
             " image storage %#llx + %#llx, copy %#llx to %#llx + %#llx (%s)",
             (unsigned long long)vka_frame(), (unsigned long long)im->serial, im->w, im->h, im->d.format, im->levels,
             im->d.flags, (unsigned long long)im->pgen, (unsigned long long)start, (unsigned long long)im->L.size,
             (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n,
             src == start && n == im->L.size ? "whole storage" : "overlap");
    }
    pthread_mutex_unlock(&g_tmu);
}

void vka_tex_gw_copy(uint64_t src, uint64_t dst, uint64_t n) {
    int log = VKA_ENV("DM_VK_MIP_COPY_LOG", 0);
    if (log > 0) gw_log_mip_source(src, dst, n, (unsigned)log);
    gw_add(GW_COPY, dst, n, src, 0, NULL);
}
void vka_tex_gw_fill(uint64_t dst, uint64_t n, uint32_t value) { gw_add(GW_FILL, dst, n, 0, value, NULL); }
void vka_tex_gw_update(uint64_t dst, uint64_t n, const void *data) { gw_add(GW_UPDATE, dst, n, 0, 0, data); }
void vka_tex_gw_opaque(uint64_t dst, uint64_t n) { gw_add(GW_OPAQUE, dst, n, 0, 0, NULL); }
// A uniform range as the GPU will read it after the writes not done yet (vka_exec.c "Inline uniform updates": the shadow a draw reads while an update waits for the pass end;
// Erick's Ocarina fork 8ce6d80). Only inline updates and fills have bytes the host knows: a copy or an unknown-bytes write over the range (shader stores, texture → buffer
// copies, raw global stores) refuses it (0), and so does an update kept without its bytes. Writes of earlier submissions still in flight count, in recording order
static int gw_shadow_read(uint64_t addr, void *out, uint64_t n, int copy) {
    if (!n || addr > UINT64_MAX - n || n > SIZE_MAX) return 0;
    uint64_t done = vka_done(), end = addr + n;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if ((w->fence && w->fence <= done) || w->hi <= addr || w->lo >= end) continue;
        if (w->kind == GW_OPAQUE || w->kind == GW_COPY || (w->kind == GW_UPDATE && !w->data)) { pthread_mutex_unlock(&g_tmu); return 0; }
    }
    if (copy) {
        if (vka_addr(addr, n, NULL, NULL, NULL)) memcpy(out, (const void *)(uintptr_t)addr, (size_t)n);
        else if (plat_mem_read(addr, out, (size_t)n)) memset(out, 0, (size_t)n);
        for (int i = 0; i < g_ngw; i++) {
            const gw_t *w = &g_gw[i];
            if ((w->fence && w->fence <= done) || w->hi <= addr || w->lo >= end) continue;
            uint64_t lo = w->lo > addr ? w->lo : addr, hi = w->hi < end ? w->hi : end;
            if (w->kind == GW_UPDATE) memcpy((uint8_t *)out + (lo - addr), w->data + (lo - w->lo), (size_t)(hi - lo));
            else for (uint64_t k = lo; k < hi; k++) ((uint8_t *)out)[k - addr] = (uint8_t)(w->value >> (8 * ((k - w->lo) & 3)));   // GW_FILL: the 32-bit value, little-endian
        }
    }
    pthread_mutex_unlock(&g_tmu);
    return 1;
}
int vka_tex_gw_shadow_safe(uint64_t addr, uint64_t n) { return gw_shadow_read(addr, NULL, n, 0); }
int vka_tex_gw_shadow_read(uint64_t addr, void *out, uint64_t n) { return gw_shadow_read(addr, out, n, 1); }
// Stores through raw global memory (an address the shader loaded: dmsh_abi.h DMSH_GMEM_LOG_*) land where only the GPU knows: each draw or dispatch with such stores gets a write
// log of its own, read once its submission is done; its pages become writes of unknown bytes, done (the images over them are uploaded again)
enum { GML_N = 256, GML_BYTES = (1 + (1 << DMSH_GMEM_LOG_LOG2)) * 4 };
static struct { vka_span s; uint64_t fence; int used; } g_gml[GML_N]; static int g_gml_init; static uint64_t g_gml_pages, g_gml_full, g_gml_none;
int vka_tex_gml_take(VkDescriptorBufferInfo *bi) {   // 0 = no log free (the caller binds an unread one)
    pthread_mutex_lock(&g_tmu);
    if (!g_gml_init) { g_gml_init = 1; for (int i = 0; i < GML_N; i++) if (!vka_static(GML_BYTES, V.sb_align, &g_gml[i].s)) break; }
    for (int i = 0; i < GML_N; i++) if (!g_gml[i].used && g_gml[i].s.ptr) {
        g_gml[i].used = 1; g_gml[i].fence = 0; memset(g_gml[i].s.ptr, 0, GML_BYTES);
        *bi = (VkDescriptorBufferInfo){g_gml[i].s.buf, g_gml[i].s.off, GML_BYTES}; pthread_mutex_unlock(&g_tmu); return 1; }
    g_gml_none++; pthread_mutex_unlock(&g_tmu);
    VRED_ONCE("more than %d raw global memory write logs in flight: stores of later draws are not followed into textures", GML_N);
    return 0;
}
static int img_by_mem(const void *a, const void *b) { uintptr_t x = (uintptr_t)(*(vka_img *const *)a)->mem, y = (uintptr_t)(*(vka_img *const *)b)->mem; return x < y ? -1 : x > y; }
static void gml_poll(void) {   // caller holds g_tmu
    uint64_t done = vka_done();
    for (int i = 0; i < GML_N; i++) {
        if (!g_gml[i].used || !g_gml[i].fence || g_gml[i].fence > done) continue;
        const uint32_t *w = (const uint32_t *)g_gml[i].s.ptr; g_gml_full += w[0] != 0;
        if (w[0]) VRED_ONCE("a raw global memory write log ran out of slots: some stores are not followed into textures");
        for (int k = 1; k <= 1 << DMSH_GMEM_LOG_LOG2; k++) if (w[k]) {
            if (g_ngw == g_gwcap) { g_gwcap = g_gwcap ? 2 * g_gwcap : 256; g_gw = realloc(g_gw, (size_t)g_gwcap * sizeof *g_gw); }
            uint64_t a = (uint64_t)w[k] << 12; g_gw[g_ngw++] = (gw_t){a, a + 4096, 0, g_gwseq++, g_gml[i].fence, GW_OPAQUE, 0, NULL}; g_gml_pages++;
        }
        g_gml[i].used = 0;
    }
}
// DM_VK_NANSCAN storage watch: the first 64 bytes of every tracked texture's storage, checked at each submission; a change the dirty tracker did not see (no CPU fault) is logged
// with the compute shaders the submissions since its upload dispatched (a GPU writer)
enum { WD_N = 4096 }; static struct { uint64_t fence, key; } g_wd[WD_N]; static uint64_t g_nwd;
void vka_tex_watch_dispatch(uint64_t key) {
    uint64_t f = vka_fence_last() + 1;
    for (uint64_t i = g_nwd > 64 ? g_nwd - 64 : 0; i < g_nwd; i++) if (g_wd[i % WD_N].fence == f && g_wd[i % WD_N].key == key) return;
    g_wd[g_nwd % WD_N].fence = f; g_wd[g_nwd % WD_N].key = key; g_nwd++;
}
uint64_t vka_frame(void);
// The GPU's view of the same bytes: copied out of the pool's buffer in this submission, compared with what the CPU reads once it is done
typedef struct { vka_span s; const uint8_t *mem; uint64_t serial; } gv_t;
static void gview_report(void *arg) {
    gv_t *g = arg; char a[40], b[40]; for (int j = 0; j < 16; j++) { snprintf(a + 2 * j, 3, "%02x", g->s.ptr[j]); snprintf(b + 2 * j, 3, "%02x", g->mem[j]); }
    char sd[400]; void vka_mem_describe(uint64_t, char *, size_t); vka_mem_describe((uint64_t)(uintptr_t)g->mem, sd, sizeof sd);
    char mp_[200] = ""; { FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t ad = (uintptr_t)g->mem;
        while (f && fgets(ln, sizeof ln, f)) { unsigned long lo, hi; if (sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && ad >= lo && ad < hi) { ln[strcspn(ln, "\n")] = 0; snprintf(mp_, sizeof mp_, "%.120s", ln); break; } } if (f) fclose(f); }
    VLOG("NaN scan: watch: serial %llu at %p: the GPU reads %s, the CPU reads %s (%s); %s; maps %s", (unsigned long long)g->serial, (const void *)g->mem, a, b, memcmp(g->s.ptr, g->mem, 256) ? "DIFFERENT memory" : "the same", sd, mp_);
}
static void gview(VkCommandBuffer cb, const vka_img *im) {
    static gv_t g[16]; static int n; if (n >= 16 || !cb) return;
    VkBuffer b; VkDeviceSize o; if (!vka_addr((uint64_t)(uintptr_t)im->mem, 256, &b, &o, NULL)) return;
    gv_t *x = &g[n]; if (!vka_static(256, 16, &x->s)) return; n++;
    x->mem = im->mem; x->serial = im->serial;
    vka_barrier(cb); VkBufferCopy c = {o, x->s.off, 256}; vk.vkCmdCopyBuffer(cb, b, x->s.buf, 1, &c); vka_barrier(cb);
    vka_after(vka_fence_last() + 1, gview_report, x);
}
// DM_VK_NANSCAN: placed memory against mprotect, once. Six 4 KB pages of a placed pool: each written by the CPU, some protected read-only and back as the dirty tracker
// does, then copied by the GPU into a buffer; when the submission is done the GPU's bytes are compared with what the CPU reads
static uint8_t *g_pt; static vka_span g_pt_out;
static void ptest_report(void *arg) {
    (void)arg; static const char *what[6] = {"written, untouched", "written, then read-only, then read-write", "written, then read-only (still read-only)", "read-only then read-write, then written",
                                             "written, read-only, read-write, written again", "written, read-only and back 64 times"};
    for (int p = 0; p < 6; p++) { const uint8_t *c = g_pt + 4096 * p, *g = g_pt_out.ptr + 4096 * p; int d = 0; for (int i = 0; i < 4096; i++) d += c[i] != g[i];
        VLOG("NaN scan: placed memory test: page %d (%s): %d of 4096 bytes differ between the CPU (%02x%02x%02x%02x) and the GPU (%02x%02x%02x%02x)", p, what[p], d, c[0], c[1], c[2], c[3], g[0], g[1], g[2], g[3]); }
}
static void ptest(VkCommandBuffer cb) {
    static int done; if (done || !cb) return; done = 1;
    uint8_t *m = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (m == MAP_FAILED) return;
    memset(m, 0x11, 1 << 16);
    mtl_pool_add(m, 1 << 16);
    VkBuffer b; VkDeviceSize o; if (!vka_addr((uint64_t)(uintptr_t)m, 6 * 4096, &b, &o, NULL) || !vka_static(6 * 4096, 16, &g_pt_out)) { VLOG("NaN scan: placed memory test: not placed"); return; }
    g_pt = m; uint8_t *P[6]; for (int i = 0; i < 6; i++) P[i] = m + 4096 * i;
    memset(P[0], 0xa0, 4096);
    memset(P[1], 0xa1, 4096); mprotect(P[1], 4096, PROT_READ); mprotect(P[1], 4096, PROT_READ | PROT_WRITE);
    memset(P[2], 0xa2, 4096); mprotect(P[2], 4096, PROT_READ);
    mprotect(P[3], 4096, PROT_READ); mprotect(P[3], 4096, PROT_READ | PROT_WRITE); memset(P[3], 0xa3, 4096);
    memset(P[4], 0x44, 4096); mprotect(P[4], 4096, PROT_READ); mprotect(P[4], 4096, PROT_READ | PROT_WRITE); memset(P[4], 0xa4, 4096);
    memset(P[5], 0xa5, 4096); for (int k = 0; k < 64; k++) { mprotect(P[5], 4096, PROT_READ); mprotect(P[5], 4096, PROT_READ | PROT_WRITE); }
    vka_barrier(cb); VkBufferCopy c = {o, g_pt_out.off, 6 * 4096}; vk.vkCmdCopyBuffer(cb, b, g_pt_out.buf, 1, &c); vka_barrier(cb);
    vka_after(vka_fence_last() + 1, ptest_report, NULL);
}
// An image whose texture's pool was finalized since the image was made (or is another pool now): the game may have unmapped its storage, so it is not read again (re-uploads,
// scans); the image keeps its content. Caller holds g_tmu and nvn_pool_use from this check until it is done reading the storage. Cheap: the table is looked up only when a
// pool was finalized since the image's last check
static int img_pool_dead(vka_img *im) {
    if (im->pdead) return 1;
    if (!im->pool || !im->pgen) return 0;
    uint64_t f = nvn_pool_fin(); if (f == im->pfin) return 0;
    im->pfin = f;
    if (nvn_pool_live(im->pool, NULL, NULL) == im->pgen) return 0;
    im->pdead = 1; im->track = 0;   // (vtrack stays: view_of's level cut follows it; every loop that refreshes checks pdead first)
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("texture serial %llu (storage %p): its pool %p was finalized: its image keeps its content, its storage is not read again", (unsigned long long)im->serial, (void *)im->mem, im->pool);
    return 1;
}
static void watch_scan(VkCommandBuffer cb) {   // caller holds g_tmu and nvn_pool_use
    ptest(cb);
    static int nlog;
    if (nlog >= 24) return;
    for (int i = 0; i < g_nlive && nlog < 24; i++) {
        vka_img *im = g_live[i];
        if (!im->track || im->gpu_owned || !im->mem || !im->up_fence || img_pool_dead(im)) continue;
        uint64_t h = mem_hash(im->mem, im->L.size < 64 ? im->L.size : 64);
        if (h == im->head) continue;
        im->head = h;
        if (nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp)) continue;   // a CPU write the tracker saw
        char keys[300] = ""; size_t o = 0; int nk = 0;
        for (uint64_t j = g_nwd > WD_N ? g_nwd - WD_N : 0; j < g_nwd && nk < 12; j++) if (g_wd[j % WD_N].fence >= im->up_fence) { o += (size_t)snprintf(keys + o, sizeof keys - o, " %016llx@%llu", (unsigned long long)g_wd[j % WD_N].key, (unsigned long long)g_wd[j % WD_N].fence); nk++; }
        nlog++;
        char why[600], mp_[160] = ""; nvn_dirty_debug(im->span, im->mem, im->L.size, im->stamp, why, sizeof why);
        { FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t a = (uintptr_t)im->mem; int nv = 0;
          while (f && fgets(ln, sizeof ln, f)) { nv++; unsigned long lo, hi; if (!mp_[0] && sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) { ln[strcspn(ln, "\n")] = 0; snprintf(mp_, sizeof mp_, "%.100s", ln); } }
          if (f) fclose(f); size_t k = strlen(mp_); snprintf(mp_ + k, sizeof mp_ - k, " (%d mappings)", nv); }
        char df[200] = ""; if (im->snap) { size_t n = im->L.size < 256 ? im->L.size : 256, k = 0; while (k < n && im->snap[k] == im->mem[k]) k++; k &= ~(size_t)15;
            size_t o = (size_t)snprintf(df, sizeof df, "first change at +%#zx: ", k); for (size_t j = k; j < k + 16 && j < n; j++) o += (size_t)snprintf(df + o, sizeof df - o, "%02x", im->snap[j]);
            o += (size_t)snprintf(df + o, sizeof df - o, " -> "); for (size_t j = k; j < k + 16 && j < n; j++) o += (size_t)snprintf(df + o, sizeof df - o, "%02x", im->mem[j]);
            memcpy(im->snap, im->mem, n); }
        VLOG("NaN scan: watch: %s; frame %llu", df, (unsigned long long)vka_frame());
        gview(cb, im);
        VLOG("NaN scan: watch: storage of texture serial %llu (%p+%#llx, format %#x %ux%u) changed with no CPU fault; uploaded in submission %llu, now %llu done / %llu recorded; compute since:%s; %s; maps: %s",
             (unsigned long long)im->serial, (const void *)im->mem, (unsigned long long)im->L.size, im->d.format, im->w, im->h, (unsigned long long)im->up_fence, (unsigned long long)vka_done(), (unsigned long long)vka_fence_last(), keys, why, mp_);
    }
}
// ---------- Tiled 2D color mip-chain GOB packing & explicit GPU buffer copies ----------
// Independent MIT implementation; motivated by Asterwake v1.3.3/v1.3.4 findings on GPU-written
// tiled mip chains read back via buffer copies or CPU reads.
static VkDescriptorSetLayout g_gp_dsl;
static VkPipelineLayout g_gp_lay;
static VkPipeline g_gp_pipe;
static int g_gp_broken;

void vka_tex_gobpack_init(void) {
    if (!V.dev || !V.push_desc || !vk.vkCmdPushDescriptorSetKHR || g_gp_pipe || g_gp_broken) return;
    VkDescriptorSetLayoutBinding bs[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = bs};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(vka_gobpack_pc)};
    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_gp_dsl);
    if (!r) {
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1, .pSetLayouts = &g_gp_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
        r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_gp_lay);
    }
    if (!r) {
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_gobpack_spv, .pCode = vka_gobpack_spv};
        r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &mod);
    }
    if (!r) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"},
            .layout = g_gp_lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_gp_pipe);
    }
    if (mod) vk.vkDestroyShaderModule(V.dev, mod, NULL);
    if (r) { VRED("tiled mip GOB-pack pipeline init failed: %d", r); g_gp_broken = 1; }
}

static int gobpack_dispatch(VkCommandBuffer cb, const vka_mip_plan *plan, VkBuffer src_buf, VkDeviceSize src_off, VkBuffer dst_buf, VkDeviceSize dst_off) {
    if (!g_gp_pipe) vka_tex_gobpack_init();
    if (!g_gp_pipe || (src_off & 3u) || (dst_off & 3u)) return 0;
    VkDeviceSize align = V.sb_align > 4 ? V.sb_align : 4;
    VkDeviceSize sa = src_off & ~(align - 1), da = dst_off & ~(align - 1);
    uint32_t s_extra = (uint32_t)(src_off - sa), d_extra = (uint32_t)(dst_off - da);
    VkDeviceSize s_range = s_extra + plan->staging_size;
    VkDeviceSize d_range = d_extra + plan->dst_size;
    VkDescriptorBufferInfo bi[2] = {{src_buf, sa, s_range}, {dst_buf, da, d_range}};
    VkWriteDescriptorSet wr[2] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[0]},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[1]},
    };
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gp_pipe);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gp_lay, 0, 2, wr);
    for (uint32_t l = 0; l < plan->levels; l++) {
        const vka_mip_level *lv = &plan->lv[l];
        vka_gobpack_pc pc = {
            .src_word_base = (s_extra + lv->staging_off) >> 2u,
            .src_pitch_words = lv->pitch_words,
            .dst_byte_base = d_extra + lv->dst_off,
            .row_bytes = lv->row_bytes,
            .rows = lv->h,
            .gobs_x = lv->gobs_x,
            .tile_h = lv->tile_h,
            .switch2 = plan->switch2,
            .dst_size_words = (uint32_t)(d_range >> 2u),
        };
        uint32_t wx = (lv->row_bytes + 3u) >> 2u;
        vk.vkCmdPushConstants(cb, g_gp_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
        vk.vkCmdDispatch(cb, (wx + 15u) >> 4u, (lv->h + 3u) >> 2u, 1u);
    }
    vka_dyn_invalidate();
    return 1;
}

static void mip_fill_regions(const vka_mip_plan *plan, VkDeviceSize base_off, VkImageAspectFlags aspect, VkBufferImageCopy regs[VKA_MIP_MAX_LEVELS]) {
    for (uint32_t l = 0; l < plan->levels; l++) {
        const vka_mip_level *lv = &plan->lv[l];
        regs[l] = (VkBufferImageCopy){
            .bufferOffset = base_off + lv->staging_off,
            .bufferRowLength = lv->row_texels,
            .bufferImageHeight = lv->h,
            .imageSubresource = {aspect, l, 0, 1},
            .imageOffset = {0, 0, 0},
            .imageExtent = {lv->w, lv->h, 1},
        };
    }
}

typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize size; uint64_t use_fence; int in_cur_sub; } mip_stage_t;
typedef struct {
    uint64_t dst, size, seq, prod_fence, pfin;
    nvn_texdesc d; vka_fmt f; vka_mip_plan plan;
    mip_stage_t *stage;
} mip_copy_t;
static mip_copy_t *g_mcopy; static int g_nmcopy, g_mcopy_cap;
static mip_stage_t **g_mstage_ret; static int g_nmstage_ret, g_mstage_ret_cap;
static uint64_t g_mip_copy_n, g_mip_copy_reuse, g_mip_wb_n;

static void mip_stage_destroy(void *arg) {
    mip_stage_t *st = arg;
    if (!st) return;
    if (st->buf) vk.vkDestroyBuffer(V.dev, st->buf, NULL);
    if (st->mem) vk.vkFreeMemory(V.dev, st->mem, NULL);
    free(st);
}
static mip_stage_t *mip_stage_alloc(VkDeviceSize size) {
    mip_stage_t *st = calloc(1, sizeof *st);
    if (!st) return NULL;
    st->size = size;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &st->buf)) { free(st); return NULL; }
    VkMemoryRequirements mr;
    vk.vkGetBufferMemoryRequirements(V.dev, st->buf, &mr);
    uint32_t mt = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (mt == UINT32_MAX) mt = vka_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
    if (mt == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &st->mem) || vk.vkBindBufferMemory(V.dev, st->buf, st->mem, 0)) {
        if (st->mem) vk.vkFreeMemory(V.dev, st->mem, NULL);
        vk.vkDestroyBuffer(V.dev, st->buf, NULL);
        free(st);
        return NULL;
    }
    return st;
}
static void mcopy_retire_stage_locked(mip_stage_t *st) {
    if (!st) return;
    if (st->in_cur_sub) {
        if (g_nmstage_ret == g_mstage_ret_cap) { g_mstage_ret_cap = g_mstage_ret_cap ? g_mstage_ret_cap * 2 : 16; g_mstage_ret = realloc(g_mstage_ret, (size_t)g_mstage_ret_cap * sizeof *g_mstage_ret); }
        g_mstage_ret[g_nmstage_ret++] = st;
    } else {
        vka_after(st->use_fence, mip_stage_destroy, st);
    }
}
static void mcopy_invalidate_locked(uint64_t lo, uint64_t n) {
    if (!g_nmcopy || !n) return;
    int k = 0;
    for (int i = 0; i < g_nmcopy; i++) {
        if (vka_mip_range_overlaps(g_mcopy[i].dst, g_mcopy[i].size, lo, n)) mcopy_retire_stage_locked(g_mcopy[i].stage);
        else g_mcopy[k++] = g_mcopy[i];
    }
    g_nmcopy = k;
}
static void mcopy_commit_locked(uint64_t fence) {
    uint64_t done = vka_done();
    int k = 0;
    for (int i = 0; i < g_nmcopy; i++) {
        mip_copy_t *mc = &g_mcopy[i];
        if (!mc->prod_fence) mc->prod_fence = fence;
        if (mc->stage->in_cur_sub) { if (fence > mc->stage->use_fence) mc->stage->use_fence = fence; mc->stage->in_cur_sub = 0; }
        if (mc->prod_fence <= done) { vka_after(mc->stage->use_fence, mip_stage_destroy, mc->stage); }
        else g_mcopy[k++] = *mc;
    }
    g_nmcopy = k;
    for (int i = 0; i < g_nmstage_ret; i++) {
        mip_stage_t *st = g_mstage_ret[i];
        if (fence > st->use_fence) st->use_fence = fence;
        st->in_cur_sub = 0;
        vka_after(st->use_fence, mip_stage_destroy, st);
    }
    g_nmstage_ret = 0;
}
static mip_copy_t *mcopy_find_locked(const tex_t *t, const vka_fmt *f) {
    if (!g_nmcopy || !t || !t->mem || !t->L.size || !f) return NULL;
    if (t->d.target != NVN_TEXTURE_TARGET_2D || (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE))) return NULL;
    if (f->kind != 0 || f->bw != 1 || f->bh != 1 || f->dec) return NULL;
    uint64_t addr = (uint64_t)(uintptr_t)t->mem, done = vka_done(), pfin = nvn_pool_fin();
    int s2 = nvn_gob_order(&t->d) ? 1 : 0;
    for (int i = g_nmcopy - 1; i >= 0; i--) {
        mip_copy_t *mc = &g_mcopy[i];
        if (mc->dst != addr || mc->size != t->L.size) continue;
        if (mc->pfin != pfin) continue;
        if (mc->prod_fence && mc->prod_fence <= done) continue;
        if (mc->d.width != t->d.width || mc->d.height != t->d.height || mc->d.levels != t->d.levels || mc->d.samples != t->d.samples) continue;
        if (mc->f.bpb != f->bpb || (int)mc->plan.switch2 != s2) continue;
        return mc;
    }
    return NULL;
}
static int img_competing_gpu_writer_locked(const vka_img *im, uint64_t lo, uint64_t n) {
    for (int i = 0; i < g_nlive; i++) {
        vka_img *o = g_live[i];
        if (o == im || !o->gpu_owned || !o->mem || !o->L.size || img_pool_dead(o)) continue;
        if (!vka_mip_range_overlaps((uint64_t)(uintptr_t)o->mem, o->L.size, lo, n)) continue;
        if (o->refs > 0 || o->tf_gpu > im->tf_gpu) return 1;
    }
    return 0;
}
static int gw_newer_over_locked(uint64_t lo, uint64_t n, uint64_t since_seq) {
    if (!since_seq) return 0;
    for (int i = 0; i < g_ngw; i++) {
        const gw_t *w = &g_gw[i];
        if (w->seq < since_seq) continue;
        if (vka_mip_range_overlaps(w->lo, w->hi - w->lo, lo, n)) return 1;
    }
    return 0;
}
static int img_cpu_edited_after_wb_locked(const vka_img *im) {
    return im->wb_fence && !im->wb_pending && vka_done() >= im->wb_fence && im->span && im->stamp
        && nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);
}
static int img_tiled_mip_copyable(const vka_img *im, vka_mip_plan *plan) {
    if (!im || !im->inited || !im->gpu_owned || !im->img || !im->mem || !im->L.size) return 0;
    if (im->vpool || im->vbind || im->rs || im->m.z || im->soft || im->base) return 0;
    if (!(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return 0;
    return vka_mip_build_plan(&im->d, &im->L, im->f.bpb, im->f.bw, im->f.bh, im->f.kind, im->f.dec, plan);
}
static int img_tiled_mip_wb_kind(const vka_img *im) {
    vka_mip_plan plan;
    if (!VKA_ENV("DM_VK_MIP_WB", 1) || !img_tiled_mip_copyable(im, &plan)) return 0;
    if (im->pool) {
        unsigned pf = 0; int sp = 0;
        if (nvn_pool_live(im->pool, &pf, &sp) != im->pgen || sp) return 0;
        if (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) return 0;
    }
    return 1;
}
static int img_own(vka_img *im, VkCommandBuffer cb);
int vka_tex_mip_copy(VkCommandBuffer cb, uint64_t src, uint64_t dst, uint64_t n) {
    if (!cb || !n || !VKA_ENV("DM_VK_MIP_COPY", 1) || !V.push_desc || !vk.vkCmdPushDescriptorSetKHR || g_gp_broken) return 0;
    if (n > UINT64_MAX - src || n > UINT64_MAX - dst || (n & 3u)) return 0;
    VkBuffer sb, db; VkDeviceSize so, dof;
    if (!vka_addr(src, n, &sb, &so, NULL) || !vka_addr(dst, n, &db, &dof, NULL) || (dof & 3u)) return 0;

    pthread_mutex_lock(&g_tmu);
    vka_img *cand = NULL; vka_mip_plan plan;
    int overlap_gpu = 0;
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        uint64_t start = (uint64_t)(uintptr_t)im->mem;
        if (!start || !im->gpu_owned || !im->L.size || img_pool_dead(im)) continue;
        if (!vka_mip_range_overlaps(start, im->L.size, src, n)) continue;
        if (start == src && im->L.size == n && img_tiled_mip_copyable(im, &plan)) {
            if (!cand || im->tf_gpu > cand->tf_gpu) {
                if (cand && (cand->refs > 0 || im->refs > 0)) overlap_gpu = 1;
                cand = im;
            } else if (im->refs > 0) {
                overlap_gpu = 1;
            }
        } else if (im->refs > 0) {
            overlap_gpu = 1;
        }
    }
    if (!cand || !img_tiled_mip_copyable(cand, &plan)) { pthread_mutex_unlock(&g_tmu); return 0; }
    uint64_t cstart = (uint64_t)(uintptr_t)cand->mem;
    int competing = overlap_gpu || img_competing_gpu_writer_locked(cand, src, n);
    int newer_gw = gw_newer_over_locked(src, n, cand->gpu_wseq);
    int cpu_ed = img_cpu_edited_after_wb_locked(cand);
    int dec = vka_mip_copy_decision(src, n, cstart, cand->L.size, img_pool_dead(cand), competing, newer_gw, cpu_ed);
    if (dec != VKA_MIP_OK) { pthread_mutex_unlock(&g_tmu); return 0; }

    mip_stage_t *stage = mip_stage_alloc(plan.staging_size);
    if (!stage) { pthread_mutex_unlock(&g_tmu); return 0; }
    if (!g_gp_pipe) vka_tex_gobpack_init();
    if (!g_gp_pipe) { mip_stage_destroy(stage); pthread_mutex_unlock(&g_tmu); return 0; }

    img_touch(cand);
    // 1. Copy raw guest storage src -> dst first so every unused GOB/row padding byte is preserved identically.
    if (src != dst) {
        VkBufferCopy raw = {so, dof, n};
        vk.vkCmdCopyBuffer(cb, sb, db, 1, &raw);
    }
    vka_barrier(cb);
    // 2. Copy all mip levels from the GPU-owned source image into the immutable linear staging buffer.
    VkBufferImageCopy regs[VKA_MIP_MAX_LEVELS];
    mip_fill_regions(&plan, 0, cand->aspect, regs);
    vk.vkCmdCopyImageToBuffer(cb, cand->img, VK_IMAGE_LAYOUT_GENERAL, stage->buf, plan.levels, regs);
    vka_barrier(cb);
    // 3. Pack linear mip levels into block-linear dst while preserving partial 32-bit padding words.
    if (!gobpack_dispatch(cb, &plan, stage->buf, 0, db, dof)) {
        mip_stage_destroy(stage); pthread_mutex_unlock(&g_tmu); return 0;
    }
    vka_barrier(cb);

    uint64_t seq = gw_add_locked(GW_OPAQUE, dst, n, 0, 0, NULL, 0);
    stage->in_cur_sub = 1;
    if (g_nmcopy == g_mcopy_cap) { g_mcopy_cap = g_mcopy_cap ? g_mcopy_cap * 2 : 16; g_mcopy = realloc(g_mcopy, (size_t)g_mcopy_cap * sizeof *g_mcopy); }
    g_mcopy[g_nmcopy++] = (mip_copy_t){dst, n, seq, 0, nvn_pool_fin(), cand->d, cand->f, plan, stage};

    // Update any existing live read-only destination image at dst in the same submission.
    for (int i = 0; i < g_nlive; i++) {
        vka_img *o = g_live[i];
        if (o == cand || o->gpu_owned || !o->inited || !o->img || !o->mem || o->vpool || img_pool_dead(o)) continue;
        uint64_t om = (uint64_t)(uintptr_t)o->mem;
        if (!vka_mip_range_overlaps(om, o->L.size, dst, n)) continue;
        if (om == dst && o->L.size == n && !o->vbind && !o->rs && !o->soft && !o->base &&
            o->d.target == NVN_TEXTURE_TARGET_2D && !(o->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET | NVN_TEXTURE_FLAGS_SPARSE)) &&
            o->w == cand->w && o->h == cand->h && o->levels == cand->levels && o->samples == cand->samples &&
            o->f.kind == 0 && o->f.bw == 1 && o->f.bh == 1 && !o->f.dec && o->f.bpb == cand->f.bpb &&
            (int)nvn_gob_order(&o->d) == (int)plan.switch2) {
            if (!o->m.z || img_own(o, cb)) {
                img_touch(o);
                VkBufferImageCopy dregs[VKA_MIP_MAX_LEVELS];
                mip_fill_regions(&plan, 0, o->aspect, dregs);
                vk.vkCmdCopyBufferToImage(cb, stage->buf, o->img, VK_IMAGE_LAYOUT_GENERAL, plan.levels, dregs);
                o->gw_seen = seq; o->from_mem = 1;
                g_mip_copy_reuse++;
            }
        } else {
            o->from_mem = 1;   // other read-only aliases re-upload from packed dst once the fence completes
        }
    }
    uint64_t k = ++g_mip_copy_n;
    if (k <= 8 || !(k & (k - 1)))
        VLOG("tiled mip buffer copy: serial %llu %ux%u format %#x levels %u (%#llx -> %#llx, %#llx bytes): packed via GPU (%llu so far, %llu same-submission reuses)",
             (unsigned long long)cand->serial, cand->w, cand->h, cand->d.format, cand->levels,
             (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n,
             (unsigned long long)k, (unsigned long long)g_mip_copy_reuse);
    pthread_mutex_unlock(&g_tmu);
    vka_tbuf_wrote(dst, n);
    return 1;
}

void vka_tex_gw_commit(uint64_t fence) {   // the writes recorded since the last commit belong to this submission
    pthread_mutex_lock(&g_tmu);
    for (int i = g_ngw - 1; i >= 0 && !g_gw[i].fence; i--) g_gw[i].fence = fence;
    for (int i = 0; i < GML_N; i++) if (g_gml[i].used && !g_gml[i].fence) g_gml[i].fence = fence;
    mcopy_commit_locked(fence);
    pthread_mutex_unlock(&g_tmu);
}
// The storage [mem, mem + n) as the GPU sees it after the writes recorded so far: NULL = memory as it is (no pending write over it), else a malloc'd copy with the pending writes
// applied in order. *seen = the newest write the content includes with every older one (the writes not done and not applied, opaque ones, cap it). Caller holds g_tmu
static uint8_t *gw_content(const uint8_t *mem, uint64_t n, uint64_t *seen) {
    uint64_t a = (uint64_t)(uintptr_t)mem, b = a + n, done = vka_done(), cap = g_gwseq - 1; uint8_t *c = NULL;
    for (int i = 0; i < g_ngw; i++) {
        gw_t *w = &g_gw[i];
        if (w->fence && w->fence <= done) continue;   // landed: memory has it
        if (w->hi <= a || w->lo >= b) continue;
        if (w->kind == GW_OPAQUE) { if (w->seq - 1 < cap) cap = w->seq - 1; continue; }
        if (!c) { if (!(c = malloc(n))) { cap = 0; break; } dm_guest_read_mapped(c, (uintptr_t)mem, n); }
        uint64_t lo = w->lo > a ? w->lo : a, hi = w->hi < b ? w->hi : b;
        if (w->kind == GW_FILL) { for (uint64_t k = lo; k < hi; k++) { uint32_t v = w->value; c[k - a] = ((const uint8_t *)&v)[(k - w->lo) & 3]; } }
        else if (w->kind == GW_UPDATE) memcpy(c + (lo - a), w->data + (lo - w->lo), hi - lo);
        else {   // a copy: its source as the GPU will read it, which an earlier pending write over the source would change (then the write lands later: re-uploaded)
            const uint8_t *s = (const uint8_t *)(uintptr_t)(w->src + (lo - w->lo));
            for (int j = 0; j < i; j++) { const gw_t *x = &g_gw[j]; if ((!x->fence || x->fence > done) && x->lo < w->src + (hi - w->lo) && x->hi > w->src + (lo - w->lo)) { if (w->seq - 1 < cap) cap = w->seq - 1; break; } }
            memmove(c + (lo - a), s, hi - lo);
        }
    }
    *seen = cap;
    return c;
}
// Storage the guest has not mapped (all or part of it): its content as zeros, in a copy (NULL: all mapped). A memory pool is placed memory only once the GPU gets an address
// in it (vka_mem.c mtl_pool_need); before, placing mapped the whole pool read-write, and Mario Kart World 1.8.0 uploads a texture of a CPU_NO_ACCESS pool whose pages its
// SDK has not mapped (SIGSEGV in the deswizzle at 0x4074003000, phone m22)
static uint8_t *unmapped_content(const tex_t *t) {
    uint64_t u = dm_guest_unmapped((uintptr_t)t->mem, t->L.size); if (!u) return NULL;
    uint8_t *c = malloc(t->L.size); if (!c) return NULL;
    dm_guest_read_mapped(c, (uintptr_t)t->mem, t->L.size);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("texture serial %llu: %llu of its %llu storage pages at %p are not mapped by the guest: read as zeros", (unsigned long long)t->serial,
                                                              (unsigned long long)u, (unsigned long long)((t->L.size + 4095) >> 12), (const void *)t->mem);
    return c;
}
// ---------- Edge blocks of a tracked texture (Banana Native 818f6317 / 65b10898, MIT) ----------
// The dirty tracker protects and stamps whole blocks (pages, or nvn_dirty_block_bytes once it groups them), and a texture's storage seldom starts and ends on a block's
// edge: the block at either end is shared with whatever lies beside it (another texture, a buffer, command memory), and a CPU write there marks the texture written. At each
// tracked upload the texture's own bytes in those two blocks are hashed (img_edges_take); when the next check finds written blocks only there and its bytes unchanged, it is
// protected and stamped again instead of uploaded (img_edges_clean). DM_VK_TEX_EDGES=0 (live) uploads it as before. Storage with a page the guest has not mapped is left out
// (the bytes are read in place). Caller holds g_tmu
static uint64_t g_edge_skips;
static uint64_t edge_hash(uintptr_t lo, uintptr_t hi) {
    const uint8_t *p = (const uint8_t *)lo; size_t n = hi - lo, i = 0; uint64_t h = 0x9e3779b97f4a7c15ull ^ n, w;
    for (; i + 8 <= n; i += 8) { memcpy(&w, p + i, 8); h ^= w * 0x87c37b91114253d5ull; h = ((h << 31) | (h >> 33)) * 0x4cf5ad432745937full; }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ (h >> 29);
}
static uintptr_t edge_block(void) { uintptr_t pg = nvn_dirty_block_bytes(); return pg ? pg : (uintptr_t)getpagesize(); }
static void img_edges_take(vka_img *im) {   // after the stamp and the protection of a tracked upload
    im->edged = 0;
    if (!VKA_ENV("DM_VK_TEX_EDGES", 1) || im->vpool || !im->span || !im->mem || dm_guest_unmapped((uintptr_t)im->mem, im->L.size)) return;
    uintptr_t r[2][2], ia, ie; vktr_edges((uintptr_t)im->mem, (uintptr_t)im->mem + im->L.size, edge_block(), r, &ia, &ie);
    for (int i = 0; i < 2; i++) im->edge_h[i] = r[i][1] > r[i][0] ? edge_hash(r[i][0], r[i][1]) : 0;
    im->edged = !nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);   // (a write since the stamp may be in the hashes or not: not used)
}
static int img_edges_clean(vka_img *im) {   // 1 = only its shared end blocks were written, its bytes there unchanged: protected and stamped again, nothing uploaded
    if (!im->edged || !VKA_ENV("DM_VK_TEX_EDGES", 1) || im->vpool || !im->span || !im->mem || dm_guest_unmapped((uintptr_t)im->mem, im->L.size)) return 0;
    uintptr_t r[2][2], ia, ie; vktr_edges((uintptr_t)im->mem, (uintptr_t)im->mem + im->L.size, edge_block(), r, &ia, &ie);
    uint64_t st = nvn_dirty_now();
    nvn_dirty_protect(im->mem, im->L.size);   // (stamp, protect, then read: a write from here on is seen at the next check)
    if (ie > ia && nvn_dirty_since_span(im->span, (const void *)ia, ie - ia, im->stamp)) return 0;
    for (int i = 0; i < 2; i++) if (r[i][1] > r[i][0] && edge_hash(r[i][0], r[i][1]) != im->edge_h[i]) return 0;   // (a block size changed since: other ranges, other hashes)
    im->stamp = st;
    img_edges_take(im);
    uint64_t k = ++g_edge_skips;
    if (k <= 8 || !(k & (k - 1))) VLOG("texture serial %llu %ux%u format %#x: only the tracker blocks it shares at its ends were written, its own bytes there unchanged: not uploaded again (%llu so far; DM_VK_TEX_EDGES=0 uploads)",
                                       (unsigned long long)im->serial, im->w, im->h, im->d.format, (unsigned long long)k);
    return 1;
}
// ---------- BC blocks decoded on the CPU (im->f.dec; vka_bcdec.h) ----------
// The blocks at src (bx a block row, pitch bytes a row, rows block rows a slice, nz slices one after the other) become texels in scratch memory, copied into level lv,
// layer ly at texel (px, py, pz), w x h texels a slice. src is read once, in order: the callers deswizzle into heap memory for a decoded image, not into scratch memory,
// which a driver may map uncached (Mali's coherent type has no cached twin: reads from it are slow). Counted, and logged at each power of two of uploads
static _Atomic uint64_t g_bc_n, g_bc_bytes, g_bc_ns;
static _Atomic uint64_t g_bctx_n, g_bctx_bytes, g_bctx_ns;
static int bc_copy(VkCommandBuffer cb, vka_img *im, const uint8_t *src, size_t pitch, uint32_t bx, uint32_t rows, uint32_t nz, uint32_t lv, uint32_t ly, int32_t px, int32_t py, int32_t pz, uint32_t w, uint32_t h) {
    const vka_fmt *f = &im->f;
    if (!f->dec || !bx || !rows || !nz) return 0;
    if (f->dec_blk) {
        size_t tp = (size_t)bx * f->dec_blk, slice = tp * rows; vka_span s;
        if (!vka_scratch(slice * nz, 16, &s)) { VRED_ONCE("BC transcode: no scratch memory for %zu bytes of blocks (texture serial %llu): not uploaded", slice * nz, (unsigned long long)im->serial); return 0; }
        uint64_t t0 = now_ns();
        for (uint32_t k = 0; k < nz; k++) vka_bc_transcode_rows(f->dec, src + (size_t)k * pitch * rows, pitch, bx, rows, s.ptr + (size_t)k * slice, tp);
        VkBufferImageCopy c = {s.off, bx * 4, rows * 4, {im->aspect, lv, ly, 1}, {px, py, pz}, {w, h, nz}};
        vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        uint64_t dt = now_ns() - t0;
        uint64_t n = atomic_fetch_add(&g_bctx_n, 1) + 1, by = atomic_fetch_add(&g_bctx_bytes, slice * nz) + slice * nz, ns = atomic_fetch_add(&g_bctx_ns, dt) + dt;
        if (n >= 64 && !(n & (n - 1))) VLOG("BC textures transcoded on the CPU (ASTC/EAC): %llu uploads, %.1f MiB of blocks, %.0f ms in all (%.0f MiB a second; EAC fits %llu)",
            (unsigned long long)n, by / 1048576.0, ns / 1e6, ns ? by / 1048576.0 / (ns / 1e9) : 0, (unsigned long long)bc_eac_fits());
        return 1;
    }
    size_t tp = (size_t)bx * 4 * f->tb, slice = tp * rows * 4; vka_span s;
    if (!vka_scratch(slice * nz, 16, &s)) { VRED_ONCE("BC decode: no scratch memory for %zu bytes of texels (texture serial %llu): not uploaded", slice * nz, (unsigned long long)im->serial); return 0; }
    uint64_t t0 = now_ns();
    for (uint32_t k = 0; k < nz; k++) vka_bc_rows(f->dec, src + (size_t)k * pitch * rows, pitch, bx, rows, s.ptr + (size_t)k * slice, tp);
    VkBufferImageCopy c = {s.off, bx * 4, rows * 4, {im->aspect, lv, ly, 1}, {px, py, pz}, {w, h, nz}};
    vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    uint64_t dt = now_ns() - t0;
    uint64_t n = atomic_fetch_add(&g_bc_n, 1) + 1, by = atomic_fetch_add(&g_bc_bytes, slice * nz) + slice * nz, ns = atomic_fetch_add(&g_bc_ns, dt) + dt;
    if (n >= 64 && !(n & (n - 1))) VLOG("BC textures decoded on the CPU: %llu uploads, %.1f MiB of texels, %.0f ms in all (%.0f MiB a second)", (unsigned long long)n, by / 1048576.0, ns / 1e6, ns ? by / 1048576.0 / (ns / 1e9) : 0);
    return 1;
}
int vka_tex_bc_copy(VkCommandBuffer cb, vka_img *im, const uint8_t *src, size_t pitch, uint32_t bx, uint32_t rows, uint32_t nz, uint32_t lv, uint32_t ly, int32_t px, int32_t py, int32_t pz, uint32_t w, uint32_t h) {
    return bc_copy(cb, im, src, pitch, bx, rows, nz, lv, ly, px, py, pz, w, h);
}
static void upload_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // stamp, protect, then read (nvn_mtl.m pkg_upload): a write during the copy is seen at the next check
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size);
    img_edges_take(im);
    im->tf_up = g_tf_epoch;   // (texture follow: GPU writes over the storage after this one win over a later CPU write, vka_tf_reupload_ok)
    if (vka_nan_on()) im->hash = mem_hash(t->mem, t->L.size);
    uint8_t *c = im->vpool ? NULL : gw_content(t->mem, t->L.size, &im->gw_seen);   // (a sparse pool's storage is read through its page table: upload_)
    if (!c && !im->vpool) c = unmapped_content(t);
    if (c) { tex_t tc = *t; tc.mem = c; upload(im, &tc, cb); free(c); g_gw_over++; } else upload(im, t, cb);
    if (vka_nan_on()) { im->head = mem_hash(t->mem, t->L.size < 64 ? t->L.size : 64); im->up_fence = vka_fence_last() + 1;
        if (!im->snap) im->snap = malloc(256); if (im->snap) memcpy(im->snap, t->mem, t->L.size < 256 ? t->L.size : 256); }
}
static void upload_fill(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // the same without tracking (ST_FILL)
    im->tf_up = g_tf_epoch;
    uint8_t *c = im->vpool ? NULL : gw_content(t->mem, t->L.size, &im->gw_seen);
    if (!c && !im->vpool) c = unmapped_content(t);
    if (c) { tex_t tc = *t; tc.mem = c; upload(im, &tc, cb); free(c); g_gw_over++; } else upload(im, t, cb);
}
// A linear 2D texture of one level and layer whose pages the CPU wrote between byte lo and hi of its storage: only those rows again (Donkey Kong Bananza's glyph cache,
// 1024x8192 R8: the whole 8 MB was deswizzled and copied each time a glyph was rasterized into it). 0 = not such a texture (the caller uploads all of it)
static int upload_rows_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, size_t lo, size_t hi) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    if (!(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || im->levels > 1 || im->layers > 1 || im->depth > 1 || f->kind >= 3 || f->dec) return 0;
    uint32_t bx = (im->w + f->bw - 1) / f->bw, by = (im->h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb, st = nvn_tex_linear_stride(d);
    if (st < pitch) return 0;
    uint32_t r0 = (uint32_t)(lo / st), r1 = (uint32_t)((hi + st - 1) / st); if (r1 > by) r1 = by;
    if (r0 >= r1) r0 = 0, r1 = by;
    img_touch(im);   // A CPU re-upload is GPU use too, even when no draw samples the texture this frame.
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size);   // stamp, protect, then read (upload_tracked)
    img_edges_take(im);
    im->tf_up = g_tf_epoch;
    vka_span s; if (!vka_scratch(pitch * (r1 - r0), vka_t2t_scratch_align(f->bpb), &s)) return 1;
    for (uint32_t y = r0; y < r1; y++) memcpy(s.ptr + (size_t)(y - r0) * pitch, t->mem + (size_t)y * st, pitch);
    uint32_t y0 = r0 * f->bh, y1 = r1 * f->bh > im->h ? im->h : r1 * f->bh;
    VkBufferImageCopy c = {s.off, bx * f->bw, (r1 - r0) * f->bh, {im->aspect, 0, 0, 1}, {0, (int32_t)y0, 0}, {im->w, y1 - y0, 1}};
    vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    g_rows_up += pitch * (r1 - r0);
    return 1;
}
// Band-granular re-uploads (Banana Native 818f6317 / 3ea0031f, MIT; image level i is texture level i + base here, a soft texture's, and a BC image decoded on the CPU takes
// its bands through bc_copy). A dense block-linear 2D texture whose pages the CPU wrote since old (its stamp before this upload), within bytes lo..hi of its storage: only the
// bands (one row of GOB blocks, one range of the storage: nvn_deswizzle_bands) with a written page are deswizzled and copied, in runs through scratch memory as
// upload_sparse_parts does, and only in the levels and layers that hold one. Splatoon Raiders keeps an 8192x8192 block-compressed atlas (85.3 MiB with its levels) beside data
// the CPU writes every frame, and the whole texture was deswizzled and copied 9-10 times a frame for a few 64 KiB blocks (Banana Native's measurement). DM_VK_BANDS=0 (live)
// re-uploads the whole texture. 0 = not such a texture (under 1 MiB, linear, 3D, depth / stencil, sparse, zero-shared, GPU content), GPU writes pending over its storage,
// pages the guest has not mapped, or staging / a deswizzle that failed: the caller uploads all of it (which stamps it again). Caller holds g_tmu and nvn_pool_use
static uint64_t g_band_n, g_band_bytes;
static int upload_bands_tracked(vka_img *im, const tex_t *t, VkCommandBuffer cb, size_t lo, size_t hi, uint64_t old) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    if (!VKA_ENV("DM_VK_BANDS", 1) || im->gpu_owned || im->vpool || im->vbind || im->rs || im->m.z || vka_nan_on() || f->kind >= 3 || d->target == NVN_TEXTURE_TARGET_3D ||
        im->depth > 1 || im->samples > 1 || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || im->L.size < (1u << 20)) return 0;
    uint64_t seen; uint8_t *c = gw_content(t->mem, t->L.size, &seen);
    if (c) { free(c); return 0; }
    if (dm_guest_unmapped((uintptr_t)t->mem, t->L.size)) return 0;
    img_touch(im);   // (a re-upload is use of the image too: upload)
    im->gw_seen = seen;
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size);   // stamp, protect, then read (upload_tracked)
    img_edges_take(im);
    im->tf_up = g_tf_epoch;
    uint64_t t0 = now_ns(), up = 0; uint8_t *bst = NULL, *dec = NULL; uint32_t bst_cap = 0; int ok = 0;
    for (uint32_t i = 0; i < im->levels; i++) {
        uint32_t tl = i + im->base, w = im->w >> i ? im->w >> i : 1, h = im->h >> i ? im->h >> i : 1;   // (image level i is texture level i + base)
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb;
        uint32_t band_rows = by; uint64_t band_bytes = 0;
        if (nvn_deswizzle_block_rows(d, tl) != (int)by || nvn_deswizzle_bands(d, tl, &band_rows, &band_bytes)) band_rows = by, band_bytes = 0;
        uint32_t nb = band_bytes ? (by + band_rows - 1) / band_rows : 1;
        for (uint32_t ly = 0; ly < im->layers; ly++) {
            uint64_t off, len; sub_range(d, &im->L, tl, ly, &off, &len);
            if (!len || off + len <= lo || off >= hi) continue;
            if (bst_cap < nb) { free(bst); bst_cap = nb; if (!(bst = malloc(bst_cap))) goto out; }
            int any = 0;
            for (uint32_t k = 0; k < nb; k++) {
                uint64_t bo, bl; vktr_band(len, band_bytes, k, &bo, &bl);
                bst[k] = bl && off + bo + bl > lo && off + bo < hi && nvn_dirty_since_span(im->span, t->mem + off + bo, bl, old);
                any |= bst[k];
            }
            if (!any) continue;
            for (uint32_t k = 0, k1; k < nb; k = k1) {
                k1 = k + 1;
                if (!bst[k]) continue;
                k1 = vktr_run_end(bst, k, nb, band_rows, pitch, band_bytes != 0);
                uint32_t y0 = k * band_rows, y1 = k1 * band_rows < by ? k1 * band_rows : by;
                size_t sz = (size_t)(y1 - y0) * pitch;
                uint32_t py0 = y0 * f->bh, py1 = y1 * f->bh > h ? h : y1 * f->bh;
                if (f->dec) {   // (decoded from heap memory: bc_copy)
                    free(dec); if (!(dec = malloc(sz))) goto out;
                    if (nvn_deswizzle_rows(d, tl, ly, t->mem, dec - (size_t)y0 * pitch, pitch, y0, y1)) goto nodes;
                    if (!bc_copy(cb, im, dec, pitch, bx, y1 - y0, 1, i, ly, 0, (int32_t)py0, 0, w, py1 - py0)) goto out;
                } else {
                    vka_span s; if (!vka_scratch(sz, vka_t2t_scratch_align(f->bpb), &s)) goto out;
                    if (nvn_deswizzle_rows(d, tl, ly, t->mem, s.ptr - (size_t)y0 * pitch, pitch, y0, y1)) goto nodes;
                    VkBufferImageCopy cp = {s.off, bx * f->bw, (y1 - y0) * f->bh, {im->aspect, i, ly, 1}, {0, (int32_t)py0, 0}, {w, py1 - py0, 1}};
                    vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
                }
                up += sz;
                if (!(cb = vka_up_point(cb))) goto out;
            }
        }
    }
    ok = 1;
    goto out;
nodes:
    VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target);
out:
    free(bst); free(dec);
    if (!ok && up && cb) vka_barrier(cb);   // (the bands copied so far before the caller's whole upload of the same texels: two transfer writes have no order of their own)
    atomic_fetch_add_explicit(&g_up_ns, now_ns() - t0, memory_order_relaxed); atomic_fetch_add_explicit(&g_up_bytes, up, memory_order_relaxed);
    if (ok) { uint64_t k = ++g_band_n; g_band_bytes += up;
        if (k <= 8 || !(k & (k - 1))) VLOG("texture serial %llu %ux%u format %#x: only the bands of its storage the CPU wrote uploaded again, %.2f MiB (%llu such re-uploads, %.1f MiB in all; DM_VK_BANDS=0 uploads it whole)",
                                           (unsigned long long)im->serial, im->w, im->h, im->d.format, up / 1048576.0, (unsigned long long)k, g_band_bytes / 1048576.0); }
    return ok;
}
// A zero texel block: zeros, except ASTC, whose all-zero block is a reserved mode (the error colour): a void-extent block of colour (0, 0, 0, 0) there
static int is_astc(VkFormat v) { return v >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && v <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; }
static const uint8_t k_astc_zero[16] = {0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static void astc_zero_blocks(uint8_t *p, size_t n) {   // the zeros of unmapped pages, as zero texels
    for (size_t i = 0; i + 16 <= n; i += 16) { uint64_t a, b; memcpy(&a, p + i, 8); memcpy(&b, p + i + 8, 8); if (!(a | b)) memcpy(p + i, k_astc_zero, 16); }
}
// Zero texels without staging: a buffer of zero blocks (first half) and of ASTC's zero blocks (second half), the source of every unmapped part of a sparse texture
enum { ZHALF = 2 << 20 };
static VkBuffer g_zbuf; static int g_zstate;   // 0 not tried, 1 made, -1 failed
static int zero_src(void) {
    if (g_zstate) return g_zstate > 0;
    g_zstate = -1;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 2 * ZHALF, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    VkBuffer b; VkDeviceMemory m = VK_NULL_HANDLE; void *p = NULL;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) return 0;
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &m) || vk.vkBindBufferMemory(V.dev, b, m, 0) || vk.vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)) {
        VRED("zero texel buffer not made: unmapped parts of sparse textures go through scratch memory"); if (m) vk.vkFreeMemory(V.dev, m, NULL); vk.vkDestroyBuffer(V.dev, b, NULL); return 0; }
    memset(p, 0, ZHALF);
    for (size_t k = 0; k < ZHALF; k += 16) memcpy((uint8_t *)p + ZHALF + k, k_astc_zero, 16);
    vk.vkUnmapMemory(V.dev, m);
    g_zbuf = b; g_zstate = 1; return 1;
}
// Block rows [y0, y1) of image level i, layer ly (w x h texels, bx blocks a row, pitch bytes a row) as zero texels from the zero buffer: 0 = not done (no buffer, or a row wider
// than it), the caller zeroes them through scratch memory
static int zero_rows(vka_img *im, VkCommandBuffer cb, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, uint32_t bx, size_t pitch, uint32_t y0, uint32_t y1) {
    const vka_fmt *f = &im->f; uint32_t per = (uint32_t)(ZHALF / pitch);
    if (!per || f->dec || !zero_src()) return 0;   // (a decoded BC image takes texels: the caller's zero blocks go through the decode)
    VkBufferImageCopy rg[64]; uint32_t n = 0;
    for (uint32_t y = y0; y < y1; y += per) {
        uint32_t ye = y + per < y1 ? y + per : y1, py0 = y * f->bh, py1 = ye * f->bh > h ? h : ye * f->bh;
        rg[n++] = (VkBufferImageCopy){is_astc(f->vk) ? ZHALF : 0, bx * f->bw, 0, {im->aspect, i, ly, 1}, {0, (int32_t)py0, 0}, {w, py1 - py0, 1}};
        if (n == 64) { vk.vkCmdCopyBufferToImage(cb, g_zbuf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg); n = 0; }
    }
    if (n) vk.vkCmdCopyBufferToImage(cb, g_zbuf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg);
    return 1;
}
// Tiles across image level i of a sparse residency image (its tile width in texels from the format's granularity)
static uint32_t rs_ntx(const vka_img *im, uint32_t i) { uint32_t w = im->w >> i ? im->w >> i : 1; return (w + im->rs_tw - 1) / im->rs_tw; }
// Image level i is bound tile by tile, and its bands are its rows of 64 KB tiles (one band = one tile high, tiles across x 64 KB): 1. A tiled level whose bands are not that
// shape (never seen) has all its tiles bound and is uploaded as a dense one
static int res_level(vka_img *im, uint32_t i, uint32_t band_rows, uint64_t band_bytes) {
    if (!im->rs || i >= vks_tiled(im->rs)) return 0;
    uint32_t ntx = rs_ntx(im, i), h = im->h >> i ? im->h >> i : 1, nty = (h + im->rs_th - 1) / im->rs_th;
    if (band_rows * im->f.bh == im->rs_th && band_bytes == (uint64_t)ntx * 0x10000) return 1;
    VRED_ONCE("sparse texture serial %llu level %u: bands of %u block rows / %llu bytes are not rows of %ux%u tiles: the level is bound whole", (unsigned long long)im->serial, i + im->base,
              band_rows, (unsigned long long)band_bytes, im->rs_tw, im->rs_th);
    for (uint32_t ly = 0; ly < im->layers; ly++) for (uint32_t ty = 0; ty < nty; ty++) for (uint32_t tx = 0; tx < ntx; tx++) vks_tile(im->rs, i, ly, tx, ty, 1);
    return 0;
}
// The bound tiles of bands [k, k1) of image level i, layer ly from staging s (rows from block row y0 at pitch): one copy region per run of bound tiles in a band
static void copy_bound(vka_img *im, VkCommandBuffer cb, const vka_span *s, uint32_t i, uint32_t ly, uint32_t w, uint32_t h, size_t pitch, uint32_t band_rows, uint32_t k, uint32_t k1, uint32_t y0) {
    const vka_fmt *f = &im->f; uint32_t ntx = rs_ntx(im, i), bx = (w + f->bw - 1) / f->bw;
    VkBufferImageCopy rg[32]; uint32_t n = 0;
    for (uint32_t kk = k; kk < k1; kk++) {
        uint32_t r0 = kk * band_rows, py0 = r0 * f->bh; if (py0 >= h) break;
        uint32_t py1 = (r0 + band_rows) * f->bh > h ? h : (r0 + band_rows) * f->bh;
        for (uint32_t tx = 0, t1; tx < ntx; tx = t1 + 1) {
            for (t1 = tx; t1 < ntx && vks_tile_bound(im->rs, i, ly, t1, kk); t1++) {}
            if (t1 == tx) continue;
            uint32_t px0 = tx * im->rs_tw, px1 = t1 * im->rs_tw > w ? w : t1 * im->rs_tw;
            rg[n++] = (VkBufferImageCopy){s->off + (VkDeviceSize)(r0 - y0) * pitch + (VkDeviceSize)(px0 / f->bw) * f->bpb, bx * f->bw, (py1 - py0 + f->bh - 1) / f->bh * f->bh,
                                          {im->aspect, i, ly, 1}, {(int32_t)px0, (int32_t)py0, 0}, {px1 - px0, py1 - py0, 1}};
            if (n == 32) { vk.vkCmdCopyBufferToImage(cb, s->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg); n = 0; }
        }
    }
    if (n) vk.vkCmdCopyBufferToImage(cb, s->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, n, rg);
}
// Levels and layers of a sparse texture's image whose pages or mappings changed since (gen, stamp), or all of them, gathered from the page table and deswizzled by bands:
// a band is one row of GOB blocks (8 << block height block rows), which is one range of the storage. Bands with nothing mapped are zero texels from the zero buffer, bands that
// did not change (all = 0) are left alone, and runs of mapped bands go through scratch memory of at most 16 MiB a run, gathered from the page table (unmapped pages of a
// band as zero texels): the staging is about what is mapped, never a whole level (Mario Kart World 1.8.0's 6144x6144 RGBA8 array levels, 144 MiB each, have about half of
// their pages mapped at boot, and its 8192x8192 x68 arrays' levels a few MiB in all). 3D textures go by whole levels, as before. Each run is a point where the upload
// batch may go to the queue (vka_up_point)
static void upload_sparse_parts(vka_img *im, VkCommandBuffer cb, uint64_t gen, uint64_t stamp, int all, int bind_only) {
    img_touch(im);
    const nvn_texdesc *d = &im->d; const vka_fmt *f = &im->f; uint64_t mem = (uint64_t)(uintptr_t)im->mem;
    uint8_t *part = NULL, *bst = NULL; uint64_t cap = 0, up = 0, mapped = 0, zeroed = 0; unsigned nsub = 0, nzero = 0; uint32_t bst_cap = 0;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    for (uint32_t i = 0; i < im->levels && cb; i++) {
        uint32_t lv = i + im->base, w = im->w >> i ? im->w >> i : 1, h = im->h >> i ? im->h >> i : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh;
        size_t pitch = (size_t)bx * f->bpb;
        // Bands: block rows and storage bytes of each (a 3D level: one band of all of it)
        uint32_t band_rows = by; uint64_t band_bytes = 0;
        if (is3d || nvn_deswizzle_block_rows(d, lv) != (int)by || nvn_deswizzle_bands(d, lv, &band_rows, &band_bytes)) band_rows = by, band_bytes = 0;
        for (uint32_t ly = 0; ly < im->layers && cb; ly++) {
            uint64_t off, len; sub_range(d, &im->L, lv, ly, &off, &len);
            if (!len || (!all && !nvn_sparse_since(im->vpool, mem + off, len, gen, stamp))) continue;
            uint32_t nb = band_bytes ? (by + band_rows - 1) / band_rows : 1;
            // Band k: 0 = left alone, 1 = zero texels, 2 = from the page table
            #define BAND_OFF(k) ((uint64_t)(k) * band_bytes)
            #define BAND_LEN(k) (band_bytes ? (BAND_OFF(k) < len ? (len - BAND_OFF(k) < band_bytes ? len - BAND_OFF(k) : band_bytes) : 0) : len)
            // (a band is redone only when it changed: unmapped since the last upload counts, so a run never mixes changed and unchanged bands)
            #define BAND_CHANGED(k) (all || nvn_sparse_since(im->vpool, mem + off + BAND_OFF(k), BAND_LEN(k), gen, stamp))
            #define BAND_STATE(k) (!BAND_LEN(k) ? all : !BAND_CHANGED(k) ? 0 : nvn_sparse_any(im->vpool, mem + off + BAND_OFF(k), BAND_LEN(k)) ? 2 : 1)
            int any = 0;
            // A sparse residency image's tiled level (vka_sparse.c): a band is one row of 64 KB tiles. Each changed tile is bound when a page of it is mapped and unbound when
            // none is; a band with a bound tile is gathered (2) and only its bound tiles copied, the rest is left alone (0: unbound tiles read 0, no zero texels)
            int rt = res_level(im, i, band_rows, band_bytes);
            if (bind_only && !rt) continue;   // (a GPU-written image's levels past the tiled ones are bound whole, vks_new; their content is the GPU's)
            if (bst_cap < nb) { free(bst); bst_cap = nb; if (!(bst = malloc(bst_cap))) { bst_cap = 0; VRED("sparse texture serial %llu: band states not allocated", (unsigned long long)im->serial); goto out; } }
            for (uint32_t k = 0; k < nb; k++) {
                if (!rt) { bst[k] = (uint8_t)BAND_STATE(k); continue; }
                int b2 = 0;
                if (BAND_CHANGED(k)) for (uint32_t tx = 0; tx < rs_ntx(im, i); tx++) {
                    uint64_t po = off + BAND_OFF(k) + (uint64_t)tx * 0x10000;
                    b2 |= vks_tile(im->rs, i, ly, tx, k, po < off + len && nvn_sparse_any(im->vpool, mem + po, 0x10000));
                }
                bst[k] = b2 ? 2 : 0;
            }
            if (bind_only) continue;
            for (uint32_t k = 0, k1; k < nb && cb; k = k1) {
                int st = bst[k]; k1 = k + 1;
                size_t maxrun = 16u << 20; if (maxrun < (size_t)band_rows * pitch) maxrun = (size_t)band_rows * pitch;
                while (k1 < nb && (size_t)(k1 + 1 - k) * band_rows * pitch <= maxrun && bst[k1] == st) k1++;
                if (!band_bytes) k1 = nb;
                uint32_t y0 = k * band_rows, y1 = k1 * band_rows < by ? k1 * band_rows : by;
                if (!st) continue;
                any = 1;
                size_t sz = (size_t)(y1 - y0) * pitch * (is3d ? (im->depth >> i ? im->depth >> i : 1) : 1);
                if (st == 1 && !is3d && zero_rows(im, cb, i, ly, w, h, bx, pitch, y0, y1)) { zeroed += sz; continue; }
                vka_span s; if (!vka_scratch(sz, vka_t2t_scratch_align(f->bpb), &s)) { VRED("sparse texture serial %llu: no scratch memory for level %u layer %u (%zu bytes)", (unsigned long long)im->serial, lv, ly, sz); goto out; }
                if (st == 1) { if (is_astc(f->vk)) for (size_t q = 0; q + 16 <= sz; q += 16) memcpy(s.ptr + q, k_astc_zero, 16); else memset(s.ptr, 0, sz); zeroed += sz; }
                else {
                    uint64_t so = off + BAND_OFF(k), sl = band_bytes ? BAND_OFF(k1) - BAND_OFF(k) : len;
                    if (so + sl > off + len) sl = off + len - so;
                    if (sl > cap) { free(part); cap = sl; if (!(part = malloc(cap))) { VRED("sparse texture serial %llu: copy of %llu bytes not allocated", (unsigned long long)im->serial, (unsigned long long)sl); goto out; } }
                    mapped += sl - nvn_sparse_copy(im->vpool, part, mem + so, sl);
                    if (is_astc(f->vk)) astc_zero_blocks(part, sl);
                    // the deswizzler reads level lv of layer ly at its offset in the whole storage, and writes row y at y * pitch: part holds just this run's bytes
                    if (nvn_deswizzle_rows(d, lv, ly, (const uint8_t *)((uintptr_t)part - (uintptr_t)so), s.ptr - (size_t)y0 * pitch, pitch, y0, y1)) {
                        VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)im->serial, d->format, d->target); goto out; }
                    up += sz;
                }
                uint32_t py0 = y0 * f->bh, py1 = y1 * f->bh > h ? h : y1 * f->bh;
                uint32_t dz = is3d ? (im->depth >> i ? im->depth >> i : 1) : 1;
                VkBufferImageCopy c = {s.off, bx * f->bw, (y1 - y0) * f->bh, {im->aspect, i, ly, 1}, {0, (int32_t)py0, 0}, {w, py1 - py0, dz}};
                if (rt) copy_bound(im, cb, &s, i, ly, w, h, pitch, band_rows, k, k1, y0);   // only the bound tiles (an unbound one takes no write)
                else if (f->dec) bc_copy(cb, im, s.ptr, pitch, bx, y1 - y0, dz, i, ly, 0, (int32_t)py0, 0, w, py1 - py0);   // (a sparse pool's BC texture: decoded from the staged rows)
                else vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
                cb = vka_up_point(cb);
            }
            #undef BAND_STATE
            #undef BAND_CHANGED
            #undef BAND_LEN
            #undef BAND_OFF
            nsub += any; if (any && !nvn_sparse_any(im->vpool, mem + off, len)) nzero++;
        }
    }
out:
    free(part); free(bst);
    static _Atomic int nl; if (nsub && atomic_fetch_add(&nl, 1) < 64)
        VLOG("sparse texture serial %llu %ux%u layers %u levels %u+%u of %u format %#x: %u levels x layers uploaded (%u with nothing mapped), %.1f MiB through staging, %.1f MiB of zero texels, %.1f MiB of pages mapped behind them%s",
             (unsigned long long)im->serial, im->d.width, im->d.height, im->layers, im->base, im->levels, im->base + im->levels, d->format, nsub, nzero, up / 1048576.0, zeroed / 1048576.0, mapped / 1048576.0, all ? "" : " (changed since the last upload)");
}
static void upload_sparse(vka_img *im, VkCommandBuffer cb, int all) {   // generation and stamp, protect the physical pages behind it, then read (nvn_mtl.m pkg_upload)
    uint64_t gen = im->vgen, stamp = im->stamp;
    im->vgen = nvn_sparse_gen(); im->stamp = nvn_dirty_now(); nvn_sparse_protect(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size);
    upload_sparse_parts(im, cb, gen, stamp, all, 0);
}
// A GPU-written sparse texture's residency image (sparse_gpu): its tiles bound where pages are mapped and unbound where none is, nothing read (all: every tile; else those whose
// mappings changed since). Open: a tile bound again starts with what its memory slot held (the Switch keeps the physical page's content), not cleared
static void sparse_bind(vka_img *im, VkCommandBuffer cb, int all) {
    uint64_t gen = im->vgen, stamp = im->stamp;
    im->vgen = nvn_sparse_gen(); im->stamp = nvn_dirty_now();
    upload_sparse_parts(im, cb, gen, stamp, all, 1);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 24)
        VLOG("sparse GPU-written texture serial %llu %ux%u layers %u levels %u format %#x: tiles bound %s, %.1f MiB bound of %.1f MiB of address space", (unsigned long long)im->serial, im->w, im->h, im->layers,
             im->levels, im->d.format, all ? "at its first use" : "again (its mappings changed)", vks_img_bytes(im->rs) / 1048576.0, im->va / 1048576.0);
}
static void dirty(int **list, int *n, int *cap, uint8_t **flag, int nslots, int id);
static int *g_tdirty, g_ntd, g_tdcap; static uint8_t *g_tdflag;
typedef struct { tex_t t; view_t v; uint8_t has_v, img; uint64_t pgen; } treg_ent;   // pgen: the texture's pool's Initialize serial at registration (nvn_pool_live)
static treg_ent *g_treg; static int g_ntreg;   // indexed by host texture ID
// A bit for each ID whose last registration was a buffer texture: vka_tex_id_is_buffer, read for each of a draw's textures without the lock (a stale bit only costs the lookup)
static _Atomic uint64_t g_tbufid[(1 << 20) / 64];
static void tbuf_bit(int id, int on) {
    if (id <= 0 || id >= 1 << 20) return;
    if (on) atomic_fetch_or_explicit(&g_tbufid[id >> 6], 1ull << (id & 63), memory_order_relaxed);
    else if (atomic_load_explicit(&g_tbufid[id >> 6], memory_order_relaxed) >> (id & 63) & 1) atomic_fetch_and_explicit(&g_tbufid[id >> 6], ~(1ull << (id & 63)), memory_order_relaxed);
}
int vka_tex_id_is_buffer(int id) { return id > 0 && id < 1 << 20 && (atomic_load_explicit(&g_tbufid[id >> 6], memory_order_relaxed) >> (id & 63) & 1); }
// What each pool slot holds now, per texture ID: [0] binding 0 (sampled), [1] binding 2 (storage), the view written there and its g_vgen_h bucket when it was ("Pool slot writes" at
// vka_tex_prepare). Grown with g_treg (under g_tmu); NULL / 0 after a failed allocation, which writes every slot as before
// held: the view last sent to the slot, whatever the memo's validity (slots_let_go)
// sig: what the ID was registered as when the slot was last written (reg_sig; "Pool slots keep the image the GPU still reads")
typedef struct { VkImageView view[2]; uint32_t gen[2]; uint8_t valid; VkImageView held[2]; uint64_t sig[2]; } pool_written;
static pool_written *g_pool_written; static int g_pool_written_cap;
static uint64_t g_pool_slot_write, g_pool_slot_skip;   // (under g_tmu) slot writes sent and skipped as unchanged (DM_VK_POOL_SLOT_DEDUP)
// Pool slots of an image that goes. A texture's Finalize (mtl_tex_release) let its image go (img_destroy once the submission being recorded is done) but left every pool
// slot that named one of its views as it was: the slot was written again only when the game registered its ID again. Until then the bindless table held a descriptor of a
// destroyed view, whose memory was freed with it: a shader that read that ID through the pool (an unused material layer, a stale handle) read freed memory, which on the
// Switch reads the texture's old storage but on an Adreno is a GPU page fault and a lost device. Mario Kart World 1.8.0 lost the device loading into a race with the GPU
// clock floor on (4 of 16 runs on the POCO F7 Ultra, Turnip; dm/games/0400C3F00006E000/README.md), while it finalized hundreds of textures (images 1,229 -> 1,061 MiB
// in the last 60 frames before the loss). The prune and the pool's drop already wrote such slots again (redirty_ids, img_detach_locked_at); the Finalize, a parked image's
// expiry and a holder's last drop did not. Now every image that goes for good (unref_locked_at) dirties the IDs whose slot holds one of its views: the next
// vka_tex_prepare, which comes before the submission that the destruction waits for completes, writes there what write_tex finds now: the null view with the pool reads
// reported (a reported read of it then makes the image from its storage again, as for any slot), or the image remade from its storage when every slot is made (eager).
// Caller holds g_tmu. DM_VK_SLOT_LETGO=0 (live, default 1): slots left as they were, as before
// g_letgo_id: per texture ID, its slot was let go and not registered again since; a pool read of it the GPU reports (pfb_hit) is counted (g_letgo_reads): such a read
// found a destroyed view's descriptor there before this change
static uint64_t g_letgo_imgs, g_letgo_slots, g_letgo_reads;   // (under g_tmu)
static uint8_t *g_letgo_id;
static int g_pool_held_hi;   // (under g_tmu) the highest ID a view was sent to: the scan's end
static unsigned slots_let_go(vka_img *im) {
    if (!im->pooled || !g_pool_written || !VKA_ENV("DM_VK_SLOT_LETGO", 1)) return 0;
    unsigned n = 0;
    for (int id = 1; id <= g_pool_held_hi && id < g_pool_written_cap; id++)
        for (int k = 0; k < 2; k++) {
            VkImageView h = g_pool_written[id].held[k]; if (!h) continue;
            for (view_ent *v = (view_ent *)im->views; v; v = v->next) if (v->v == h) {
                g_pool_written[id].held[k] = VK_NULL_HANDLE; g_pool_written[id].valid &= (uint8_t)~(1u << k);
                dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); n++;
                if (!g_letgo_id) g_letgo_id = calloc(1u << 20, 1);
                if (g_letgo_id) g_letgo_id[id] = 1;
                break;
            }
        }
    if (n) {
        uint64_t k = ++g_letgo_imgs; g_letgo_slots += n;
        if (k <= 8 || !(k & (k - 1))) VLOG("texture serial %llu %ux%u format %#x: its image goes while %u pool slot%s named it: written again before it is destroyed (%llu images, %llu slots so far; DM_VK_SLOT_LETGO)",
                                          (unsigned long long)im->serial, im->w, im->h, im->d.format, n, n == 1 ? "" : "s", (unsigned long long)k, (unsigned long long)g_letgo_slots);
    }
    return n;
}
// Pool slots keep the image the GPU still reads. The texture table is one update-after-bind set, so a slot's write is seen at once by the submissions already on the GPU,
// not only by the one being recorded. A streamed sparse texture whose finer levels were mapped gets a new image (img_rebase) or a view that starts finer (sparse_refresh),
// and both are filled in the submission being recorded: written at once, the slot had the frames in flight read an image nothing had been copied into. Resident Evil
// Requiem on the POCO F7 Ultra: clothes, faces, a motorcycle or a whole passer-by magenta (garbage ASTC blocks) or black for one frame, each time a texture sharpened.
// So such a slot keeps the view it holds (coarser, its content right) until the submission that fills the new one is done (vkss_keep, vka_img.slot_ready), staying in the
// dirty list; the submission being recorded reads the coarser one too. The image left behind goes on g_swap_old and is destroyed once no kept slot names it.
// A slot registered since with another texture, format or view is the game's own change, which it orders against the GPU itself: written at once. The same texture registered
// again is not: Requiem does so as it streams levels in (about 1,000 swaps in a minute of its street, 2026-12-30), hence the comparison of what was registered (reg_sig)
// rather than of g_tver. The levels of a view may differ: the view held is of the same storage. DM_VK_SLOT_KEEP=0 (live): written at once, as before
static vka_img **g_swap_old; static int g_nswap, g_swap_cap;   // (under g_tmu)
static uint64_t g_slot_kept;   // (under g_tmu) slot writes put off
static uint64_t reg_sig(const treg_ent *e) {   // never 0
    const nvn_texdesc *d = &e->t.d; const view_t *v = &e->v; uint64_t h = 1469598103934665603ull;
    const uint64_t f[] = {e->t.serial, (uint64_t)(uintptr_t)e->t.mem, e->pgen, (uint32_t)d->target | (uint64_t)(uint32_t)d->format << 32, (uint32_t)d->flags | (uint64_t)(uint32_t)d->samples << 32,
        d->width | (uint64_t)d->height << 32, d->depth | (uint64_t)d->levels << 32, e->t.swz | (uint64_t)e->t.set_swz << 16 | (uint64_t)e->t.stencil << 17 | (uint64_t)e->img << 18 | (uint64_t)e->has_v << 19,
        !e->has_v ? 0 : v->set_layers | (uint64_t)v->set_format << 1 | (uint64_t)v->set_target << 2 | (uint64_t)v->set_swizzle << 3 | (uint64_t)v->set_dsmode << 4 | (uint64_t)v->dsmode << 5 |
            (uint64_t)v->target << 8 | (uint64_t)v->format << 16 | (uint64_t)v->min_layer << 32 | (uint64_t)v->nlayers << 48,
        !e->has_v ? 0 : v->swz[0] | (uint64_t)v->swz[1] << 8 | (uint64_t)v->swz[2] << 16 | (uint64_t)v->swz[3] << 24};
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) { h ^= f[i]; h *= 1099511628211ull; h ^= h >> 32; }
    return h ? h : 1;
}
static int slot_keep_on(void) { return VKA_ENV("DM_VK_SLOT_KEEP", 1) != 0; }
static void swap_old_add(vka_img *old) {
    if (g_nswap == g_swap_cap) { int c = g_swap_cap ? g_swap_cap * 2 : 64; vka_img **p = realloc(g_swap_old, (size_t)c * sizeof *p);
        if (!p) { vka_after(vka_fence_last() + 1, img_destroy, old); return; }
        g_swap_old = p; g_swap_cap = c; }
    g_swap_old[g_nswap++] = old;
}
// After the slot writes of vka_tex_prepare: the images left behind that none of the slots kept (the nk IDs at the head of g_tdirty) names go after the submission being recorded
static void swap_old_sweep(int nk) {
    int k = 0;
    for (int j = 0; j < g_nswap; j++) {
        vka_img *o = g_swap_old[j]; int named = 0;
        for (int i = 0; i < nk && !named && g_pool_written; i++) { int id = g_tdirty[i]; if (id >= g_pool_written_cap) continue;
            for (view_ent *v = (view_ent *)o->views; v && !named; v = v->next) named = g_pool_written[id].held[0] == v->v || g_pool_written[id].held[1] == v->v; }
        if (named) g_swap_old[k++] = o; else vka_after(vka_fence_last() + 1, img_destroy, o);
    }
    g_nswap = k;
}
// The image made again from texture level base (caller holds g_tmu): the old image, its memory and views go when the GPU is done with them, and the texture IDs that name it
// are written again at this submission (vka_tex_prepare); then everything is uploaded
static uint64_t g_rebase;
static unsigned redirty_ids(vka_img *im) {   // the texture IDs registered with im's texture, written again at this submission (caller holds g_tmu)
    if (!im->smap_n) return 0;   // (no serial names it: no ID can)
    smap_ent *only = vksm_single(&g_smap, im);   // (its one entry is its own serial: only IDs of that serial, without a map lookup each)
    unsigned nid = 0;
    for (int id = 1; id < g_ntreg; id++) { if (!g_treg[id].t.serial || (only && g_treg[id].t.serial != only->serial)) continue; smap_ent *e = only ? only : map_get(g_treg[id].t.serial); if (e && e->im == im) { dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); nid++; } }
    return nid;
}
static int img_rebase(vka_img *im, uint32_t base, VkCommandBuffer cb) {
    tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem; t.pool = (pool_t *)im->vpool;   // (the pool: a sparse residency image again)
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // (made with storage use, or upgraded to it: its storage use and learned formats stay)
    vka_img *n = img_create(&t, &im->f, base);
    if (!n) return 0;
    // Going finer but the address space (which still counts this image's own) did not take it: the image stays as it is, rather than one at a coarser level or dense
    // (and a sparse image is not swapped for a dense one from a finer level: a large memory jump when only the residency image was refused)
    if ((base < im->base && (n->base >= im->base || (im->rs && !n->rs))) || (n->base == im->base && n->levels == im->levels && !!n->rs == !!im->rs)) {
        int floored = base < im->base;
        uint64_t need = n->bneed > im->va ? n->bneed : im->va + 1;   // (a start finer than im->base asks for more than im itself: n's ask may be of a coarser level)
        if (n->dcap) im->dcap = 1;   // (its dense images are capped: sparse_refresh does not make this one again)
        g_img_bytes -= n->bytes; img_destroy(n);
        if (floored) { im->bfloor = im->base; im->bneed = need; }   // (tried again once what the finer level asked for is free)
        return 0;
    }
    vka_img *old = calloc(1, sizeof *old);
    if (!old) { g_img_bytes -= n->bytes; img_destroy(n); return 0; }
    old->img = im->img; old->m = im->m; old->views = im->views; old->rs = im->rs; old->va = im->va;
    uint32_t ob = im->base, ol = im->levels; uint64_t obytes = im->bytes;
    g_img_bytes -= im->bytes;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->w = n->w; im->h = n->h; im->levels = n->levels; im->base = n->base; im->bytes = n->bytes;
    im->alt = n->alt; im->any_fmt = n->any_fmt; im->nx = n->nx; memcpy(im->xfmt, n->xfmt, sizeof im->xfmt);
    im->rs = n->rs; im->va = n->va; im->rs_tw = n->rs_tw; im->rs_th = n->rs_th; im->bfloor = n->bfloor; im->bneed = n->bneed; im->dcap = n->dcap;   // (old's address space, still counted, goes back
                                                                                                                           // at its img_destroy: a finer start is tried again once enough is free)
    free(n);
    im->slot_ready = vka_fence_last() + 1; swap_old_add(old);   // (its pool slots name the old image until this one is filled)
    vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    unsigned nid = redirty_ids(im);
    if (g_rebase++ < 32) VLOG("sparse texture serial %llu %ux%u format %#x: levels %u+%u → %u+%u (%.1f → %.1f MiB of image memory, %u texture IDs written again)", (unsigned long long)im->serial, im->d.width, im->d.height,
                              im->d.format, ob, ol, im->base, im->levels, obytes / 1048576.0, im->bytes / 1048576.0, nid);
    return 1;
}
// A sparse texture whose pages or mappings changed: its finest mapped level moved finer, or two or more levels coarser, → made again; else the changed parts uploaded
static void sparse_refresh(vka_img *im, VkCommandBuffer cb) {
    img_touch(im);
    uint32_t vmin, b = sparse_base(im->vpool, im->mem, &im->d, &im->L, &vmin);
    if (b < im->bfloor && vks_va_free() < im->bneed) b = im->bfloor;   // (levels left out for the sparse address space; tried again once what the finer level asked for is free: a
                                                                          // rebase counts the old image's address space until it goes, vka_after, and a finer start must fit beside the current image)
    if (im->dcap && !im->rs) { uint32_t bd = dense_floor(&im->d, &im->L, b); if (bd > b) b = bd; }   // (a dense image under DM_VK_SPARSE_DENSE_MB: no rebase to a start the cap moves back)
    if (vmin != im->vmin) {   // the views start elsewhere: the texture IDs that name it are written again
        if (g_rebase < 32) VLOG("sparse texture serial %llu %ux%u format %#x: sampled from level %u (was %u)", (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, vmin, im->vmin);
        if (vmin < im->vmin) im->slot_ready = vka_fence_last() + 1;   // (finer levels, filled by this submission's upload; coarser: levels it holds already)
        im->vmin = vmin; redirty_ids(im);
    }
    // A new image (rebase): its barrier and its whole upload in the upload batch when cb is the replay's (nothing recorded before reads the new image)
    if (im->d.target != NVN_TEXTURE_TARGET_3D && (b < im->base || b >= im->base + 2)) {
        VkCommandBuffer ucb = cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE;
        int made = img_rebase(im, b, ucb ? ucb : cb);
        if (made) upload_sparse(im, ucb ? ucb : cb, 1);
        if (ucb) vka_up_end();
        if (made) return;
    }
    upload_sparse(im, cb, 0);
}
// ---------- Large images (diagnostic, DM_VK_BIGIMG_MB) ----------
// For each image of at least DM_VK_BIGIMG_MB (default 64; memrun-style runs set 16): its first GPU write (vka_img_written_at: frame and site), the draws that bound it for sampling
// (id_view), and the other textures found over its storage (a texture of the same storage and shape shares the image, same_shape; one of another shape or format gets an image
// of its own, so content drawn through one is not in the other). The ctl stats add the largest ones the GPU has not written (vka_tex_big_stats). Caller holds g_tmu
static uint64_t big_min(void) { double mb = VKA_ENVF("DM_VK_BIGIMG_MB", 64.0); return mb > 0 ? (uint64_t)(mb * 1048576.0) : UINT64_MAX; }
static int ranges_meet(const uint8_t *a, uint64_t an, const uint8_t *b, uint64_t bn) { return a && b && a < b + bn && b < a + an; }
static void ovl_add(vka_img *big, uint64_t serial) { if (big->novl < 4) big->ovl[big->novl] = serial; big->novl++; }
static void big_note(vka_img *im, const tex_t *t) {   // a new image of texture t
    uint64_t mn = big_min(); static _Atomic int nl;
    if (!t->mem || mn == UINT64_MAX) return;
    for (int i = 0; i < g_nbig; i++) { vka_img *b = g_big[i];
        if (b == im || !ranges_meet(b->mem, b->L.size, t->mem, t->L.size)) continue;
        ovl_add(b, t->serial);
        if (atomic_fetch_add(&nl, 1) < 32) VLOG("large image serial %llu (%ux%u format %#x, storage %p+%#llx): texture serial %llu %ux%ux%u layers %u format %#x flags %#x target %d over its storage (%p+%#llx), an image of its own%s",
            (unsigned long long)b->serial, b->w, b->h, b->d.format, (const void *)b->mem, (unsigned long long)b->L.size, (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->L.layers,
            t->d.format, t->d.flags, t->d.target, (const void *)t->mem, (unsigned long long)t->L.size, im->m.z ? " (zero-shared)" : ""); }
    if (im->m.size < mn) return;
    for (int i = 0; i < g_nlive; i++) { vka_img *o = g_live[i];
        if (o == im || !ranges_meet(o->mem, o->L.size, t->mem, t->L.size)) continue;
        ovl_add(im, o->serial);
        if (atomic_fetch_add(&nl, 1) < 32) VLOG("large image serial %llu (%ux%u format %#x, storage %p+%#llx): made over the storage of texture serial %llu %ux%u format %#x flags %#x (%p+%#llx, %s)",
            (unsigned long long)im->serial, im->w, im->h, im->d.format, (const void *)t->mem, (unsigned long long)t->L.size, (unsigned long long)o->serial, o->w, o->h, o->d.format, o->d.flags,
            (const void *)o->mem, (unsigned long long)o->L.size, o->gpu_owned ? "GPU-written" : "not GPU-written"); }
    if (g_nbig < 64) g_big[g_nbig++] = im;
}
static void big_share(vka_img *im, const tex_t *t) {   // texture t shares im (same storage and shape)
    if (im->m.size < big_min() || t->serial == im->serial) return;
    ovl_add(im, t->serial);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 16) VLOG("large image serial %llu (%ux%u format %#x): texture serial %llu (format %#x) of the same storage and shape shares it", (unsigned long long)im->serial,
                                                                  im->w, im->h, im->d.format, (unsigned long long)t->serial, t->d.format);
}
// The largest live images, whatever their content (the memory census lists them when the images grow by 128 MiB: vka_ctl.c): which textures a scene's image memory is
void vka_tex_top_stats(char *b, size_t n) {
    if (!n) return;
    b[0] = 0;
    pthread_mutex_lock(&g_tmu);
    vka_img *top[8]; int nt = 0; uint64_t all = 0;
    for (int i = 0; i < g_nlive; i++) { vka_img *im = g_live[i]; all += im->m.size;
        int k = nt < 8 ? nt++ : 8; if (k == 8) { if (im->m.size <= top[7]->m.size) continue; k = 7; }
        while (k > 0 && top[k - 1]->m.size < im->m.size) { top[k] = top[k - 1]; k--; }
        top[k] = im; }
    static const char *const mode[] = {"GPU content", "filled", "tracked", "sparse"};
    size_t l = (size_t)snprintf(b, n, "the %d largest of %d live images (%.0f MiB)", nt, g_nlive, all / 1048576.0);
    for (int i = 0; i < nt && l < n; i++) { vka_img *im = top[i];
        l += (size_t)snprintf(b + l, n - l, "; serial %llu %ux%ux%u, %u layers, %u levels, target %d, format %d: %.1f MiB, %s%s%s%s, %d refs, sampled by %u draws", (unsigned long long)im->serial,
                              im->w, im->h, im->depth, im->layers, im->levels, im->d.target, im->d.format, im->m.size / 1048576.0, im->mode < 4 ? mode[im->mode] : "?",
                              im->gpu_owned ? ", GPU-written" : "", im->m.z ? ", zero-shared" : "", im->superseded ? ", superseded" : "", im->refs, im->nsamp); }
    pthread_mutex_unlock(&g_tmu);
}
void vka_tex_big_stats(char *b, size_t n) {
    uint64_t mn = big_min(); if (n) b[0] = 0;
    if (mn == UINT64_MAX || !n) return;
    pthread_mutex_lock(&g_tmu);
    vka_img *top[8]; int nt = 0, all = 0;
    for (int i = 0; i < g_nlive; i++) { vka_img *im = g_live[i];
        if (im->gpu_owned || im->mode != ST_ZERO || im->from_mem || im->m.size < mn) continue;
        all++;
        int k = nt < 8 ? nt++ : 8; if (k == 8) { if (im->m.size <= top[7]->m.size) continue; k = 7; }
        while (k > 0 && top[k - 1]->m.size < im->m.size) { top[k] = top[k - 1]; k--; }
        top[k] = im; }
    size_t l = (size_t)snprintf(b, n, "large images the GPU has not written: %d", all);
    for (int i = 0; i < nt && l < n; i++) { vka_img *im = top[i];
        l += (size_t)snprintf(b + l, n - l, "; serial %llu %ux%u format %#x %.0f MiB%s, sampled by %u draws, %d refs, %u other textures over its storage", (unsigned long long)im->serial, im->w, im->h, im->d.format,
                              im->m.size / 1048576.0, im->m.z ? " zero-shared" : "", im->nsamp, im->refs, im->novl);
        for (uint32_t k = 0; k < im->novl && k < 4 && l < n; k++) { smap_ent *e = map_get(im->ovl[k]);
            l += (size_t)snprintf(b + l, n - l, "%s%llu%s", k ? " " : " (", (unsigned long long)im->ovl[k], !e || !e->im ? "?" : e->im == im ? "=" : e->im->gpu_owned ? "W" : "-"); }
        if (im->novl && l < n) l += (size_t)snprintf(b + l, n - l, ")"); }
    pthread_mutex_unlock(&g_tmu);
}

// ---------- Zero-shared images ----------
// A large image whose content is the GPU's (ST_ZERO: render targets, copy destinations, shader images) holds zeros until the GPU first writes it, and many engines make such
// targets long before they draw into them, or never: Mario Kart World 1.8.0 keeps four 16384² R8 terrain targets (341 MiB each, flags SPARSE | COMPRESSIBLE, no sparse
// residency for 8-bit formats on the Adreno 840) and about 300 MB of other cleared images that its scene never writes. On the Switch such a texture costs only its pool
// storage. So a new image of at least DM_VK_ZSHARE_MB (default 4; NVN storage bytes) that is dense, single-sampled, not 3D, not block-compressed, not linear and not a display
// texture, made with ST_ZERO content, is created with VK_IMAGE_CREATE_ALIAS_BIT and bound at offset 0 of one zeroed allocation per identical create info (vka_imgmem.c
// vka_imem_bind_zero; Vulkan's "Memory Aliasing": images of identical create info with ALIAS_BIT bound at the same offset read the memory alike). Each image's first use clears
// it to zero behind a full barrier as before (zeros onto zeros, which also sets that image's layout and the driver's compression metadata). Before its first write (vka_tex_own:
// an attachment at render-pass begin, a clear, a copy or blit destination, a buffer-to-image copy, a shader image, a CPU re-upload) it gets memory of its own (img_own): a new
// image of the same texture, cleared to zero in the upload batch (nothing recorded before reads it), swapped in place as img_storage_upgrade does (every serial and view that
// shares it follows; the recording memo and the texture IDs that name it are made again), the old one destroyed after the submission, or once its holders let it go.
// A write that comes without it is logged [RED] (vka_img_written_at). DM_VK_ZSHARE=0 (live: images made from then on): every image has memory of its own, as before
static uint64_t g_zown;
// A depth / stencil image's first content (its zero clear at its first use, img_first_use, or with the memory of its own a zero-shared one gets, img_own) is recorded into
// the submission being recorded when no pass is open there, not into the upload batch: a clear has no staging for the batch to retire. On Turnip (Adreno 840, Mainline
// Turnip v32) upstream saw a depth image first cleared in the upload batch (another command buffer, earlier on the queue) and then cleared and drawn into with LRZ by a pass
// right after a pass over another depth target lose the device (upstream's docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"); with the clear in
// the pass's own command buffer it did not. No broken valid-usage rule was found (queue order, a full barrier at the batch's end), so this is a workaround for the driver,
// whose cause is open; it holds for every driver. A sole zero allocation adopted in place (vka_imem_adopt_zero) is cleared again into that submission too: its first clear
// may have gone into an earlier one (write_tex at an earlier vka_tex_prepare, or vka_tex_get while a pass was open). DM_VK_DS_FIRST_HERE=0 (live): through the upload batch, as before
static int ds_here(const vka_img *im, VkCommandBuffer cb) { return im->f.kind >= 3 && cb && cb == vka_rp_cb() && !vka_rp_is_open() && VKA_ENV("DM_VK_DS_FIRST_HERE", 1); }
static int img_own(vka_img *im, VkCommandBuffer cb) {   // caller holds g_tmu; 1 = im has memory of its own
    if (!im->m.z) return 1;
    if (vka_imem_adopt_zero(&im->m)) {
        im->bytes = im->m.size; g_img_bytes += im->bytes; img_touch(im);
        if (ds_here(im, cb)) {   // (its first clear may be in an earlier command buffer: clear it again here, as a new image would be; the memory holds zeros already)
            vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            VkImageSubresourceRange rg = {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
            VkClearDepthStencilValue z = {0, 0}; vk.vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg);
            vka_barrier(cb);
        }
        if (g_zown++ < 16) VLOG("zero-shared image serial %llu: sole allocation adopted in place (%.1f MiB), no duplicate allocation", (unsigned long long)im->serial, im->bytes / 1048576.0);
        return 1;
    }
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // (made with storage use, or upgraded to it)
    VkCommandBuffer ucb = !vka_scr_up && !ds_here(im, cb) && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE, rc = ucb ? ucb : cb;
    vka_img *n = rc ? img_create(&t, &im->f, im->base) : NULL;   // (g_zwant is 0: memory of its own)
    if (!n) { if (ucb) vka_up_end();
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("zero-shared image serial %llu %ux%u format %#x: no memory of its own (%.0f MiB%s): its writes go to the memory it shares", (unsigned long long)im->serial,
                                                                      im->w, im->h, im->d.format, im->m.size / 1048576.0, rc ? "" : ", no command buffer");
        return 0; }
    vka_img_barrier(rc, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    VkImageSubresourceRange rg = {n->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (n->f.kind >= 3) { VkClearDepthStencilValue z = {0, 0}; vk.vkCmdClearDepthStencilImage(rc, n->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else { VkClearColorValue z = {{0}}; vk.vkCmdClearColorImage(rc, n->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    vka_barrier(rc);
    if (ucb) vka_up_end();
    n->inited = 1;
    VkImage oi = im->img; vka_imem om = im->m; void *ov = im->views;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->bytes = n->bytes; im->alt = n->alt; im->any_fmt = n->any_fmt; im->nx = n->nx; memcpy(im->xfmt, n->xfmt, sizeof im->xfmt);
    n->img = oi; n->m = om; n->views = ov; n->bytes = 0; im->slot_ready = 0;   // (as img_swap_in)
    if (im->holds) { n->zold = im->zold; im->zold = n; }   // (a holder may read im->img unlocked: the old image stays until it lets go, vka_tex_drop)
    else vka_after(vka_fence_last() + 1, img_destroy, n);   // (after the submission being recorded, which may hold commands that read it)
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release);
    unsigned nid = redirty_ids(im);
    vka_imem_zowned();
    if (g_zown++ < 16) VLOG("zero-shared image serial %llu %ux%u layers %u format %#x: memory of its own at its first write (%.1f MiB, frame %llu, %u texture IDs written again)", (unsigned long long)im->serial,
                            im->w, im->h, im->layers, im->d.format, im->bytes / 1048576.0, (unsigned long long)vka_frame(), nid);
    return 1;
}
void vka_tex_own(vka_img *im, VkCommandBuffer cb) {
    if (!im || !im->m.z) return;   // (m.z changes on the recording thread only)
    if (!vka_up_on() && cb && cb == vka_rp_cb() && vka_rp_is_open()) vka_rp_end();   // (no upload batch: the clear goes into cb, outside a pass)
    pthread_mutex_lock(&g_tmu); img_own(im, cb); pthread_mutex_unlock(&g_tmu);
}

// The content a new image of t starts with (storage_mode), decided before the image is made (vka_tex_get: a zero-shared image is made only for ST_ZERO)
// Block-compressed textures written through an uncompressed alias (Banana Native 89256fba, from Peanuts Native; docs/reference/nvn-objects.md): Unreal's runtime virtual texture
// pools (PF_DXT5 / PF_BC5) are rendered as one texel per 4x4 block through an uncompressed texture over the same storage and sampled as BC. Here the two are separate images, so an
// uncompressed image with such an alias (vka_img.bc_src, marked when either image is made) is queued at each GPU write and copied into its aliases at the next prepare
static vka_img *g_bc_sync[64]; static int g_nbc_sync;   // (under g_tmu; each entry holds a reference)
static int bc_alias_match(const vka_img *src, const vka_img *dst) {   // dst: block-compressed, over src's storage, a texel of src per block, the same levels and layers
    if (!src || !dst || src == dst || !src->mem || src->mem != dst->mem) return 0;
    if (compressed(&src->f) || !compressed(&dst->f) || src->f.bpb != dst->f.bpb) return 0;
    if (src->levels != dst->levels || src->layers != dst->layers) return 0;
    uint32_t bw = (dst->w + dst->f.bw - 1) / dst->f.bw, bh = (dst->h + dst->f.bh - 1) / dst->f.bh;
    return src->w == bw && src->h == bh;
}
static void bc_sync_queue_locked(vka_img *src) {
    for (int i = 0; i < g_nbc_sync; i++) if (g_bc_sync[i] == src) return;
    if (g_nbc_sync >= 64) { static _Atomic int full; if (!atomic_exchange(&full, 1)) VRED("bc alias sync: more than 64 images wait for a copy into their block-compressed alias; the rest are skipped until the queue drains"); return; }
    src->refs++; g_bc_sync[g_nbc_sync++] = src;
}
static int img_pool_dead(vka_img *im);
static void bc_alias_note(vka_img *im) {   // a new image: the pairs it forms with the live ones (caller holds g_tmu)
    if (!im->mem) return;
    for (int i = 0; i < g_nlive; i++) {
        vka_img *o = g_live[i];
        if (o == im || o->mem != im->mem) continue;
        if (bc_alias_match(o, im)) { o->bc_src = 1; if (o->gpu_owned) bc_sync_queue_locked(o); }
        else if (bc_alias_match(im, o)) im->bc_src = 1;
    }
}
static void bc_sync_flush(VkCommandBuffer cb) {   // the prepare (caller holds g_tmu and nvn_pool_use; no pass open in cb): each queued image copied into its aliases, then let go
    if (!g_nbc_sync) return;
    int any = 0;
    for (int i = 0; i < g_nbc_sync; i++) {
        vka_img *src = g_bc_sync[i];
        if (src->inited && src->mem && !img_pool_dead(src)) for (int k = 0; k < g_nlive; k++) {
            vka_img *dst = g_live[k];
            if (!dst->inited || !bc_alias_match(src, dst) || img_pool_dead(dst) || !img_own(dst, cb)) continue;
            if (!any) { vka_barrier(cb); any = 1; }
            VkImageCopy reg[16]; uint32_t nreg = 0;
            for (uint32_t l = 0; l < src->levels && nreg < 16; l++) {   // level l of the uncompressed image holds a texel per block of the alias's level l, while the block grid lines up
                uint32_t sw = src->w >> l ? src->w >> l : 1, sh = src->h >> l ? src->h >> l : 1, dw = dst->w >> l ? dst->w >> l : 1, dh = dst->h >> l ? dst->h >> l : 1;
                if (sw != (dw + dst->f.bw - 1) / dst->f.bw || sh != (dh + dst->f.bh - 1) / dst->f.bh) break;
                reg[nreg++] = (VkImageCopy){{src->aspect, l, 0, src->layers}, {0, 0, 0}, {dst->aspect, l, 0, dst->layers}, {0, 0, 0}, {sw, sh, 1}};
            }
            if (!nreg) continue;
            vk.vkCmdCopyImage(cb, src->img, VK_IMAGE_LAYOUT_GENERAL, dst->img, VK_IMAGE_LAYOUT_GENERAL, nreg, reg);
            if (dst->lvo) vlo_wrote(dst->lvo, -1, g_gwseq);
            dst->gpu_owned = 1; tf_gpu_wrote_locked(dst); img_touch(dst); img_touch(src);   // (the alias's content is the GPU's from now on: no upload from storage over it)
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("bc alias sync: serial %llu (%ux%u format %d) copied into the block-compressed serial %llu (%ux%u format %d) over the same storage",
                                                                    (unsigned long long)src->serial, src->w, src->h, src->f.vk, (unsigned long long)dst->serial, dst->w, dst->h, dst->f.vk);
        }
        unref_locked(src);
    }
    if (any) vka_barrier(cb);
    g_nbc_sync = 0;
}
static int first_mode(const tex_t *t, const vka_fmt *f, int cpu, int rule_cpu) {   // rule_cpu: cpu is the follow rule's flush mark alone (g_tfcpuw)
    int samples = t->d.samples > 1 ? t->d.samples : 1, vpool = t->pool && pool_sparse(t->pool);
    uint64_t seen; uint8_t *c = samples == 1 && t->mem && !vpool ? gw_content(t->mem, t->L.size, &seen) : NULL;   // the content the mode's "holds data" checks look at
    g_tf_first = g_tf_empty = g_tf_rule = 0;   // (texture follow: storage_mode sets them for this texture)
    int mode = samples == 1 ? storage_mode(t, c ? c : t->mem, f, cpu, cpu && rule_cpu, g_first_sampled) : ST_ZERO;
    free(c);
    return mode;
}
static void img_first_use(vka_img *im, const tex_t *t, VkCommandBuffer cb, int mode) {
    vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    im->inited = 1;
    if (mode != ST_ZERO) im->from_mem = 1;
    im->mode = (uint8_t)mode;
    if (im->rs && mode == ST_ZERO && sparse_gpu(t, &im->f)) { im->vbind = 1; sparse_bind(im, cb, 1); }   // (a GPU-written sparse texture: its tiles bound before the clear below)
    // (an upload into the upload batch may send it and go on in the next one: vka_up_cur is where it ended; NULL: none could be begun after a GPU hang)
    if (mode == ST_TRACK) { im->track = 1; im->span = nvn_dirty_span(t->mem, t->L.size); upload_tracked(im, t, cb); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }
    if (mode == ST_SPARSE) { im->vtrack = 1; upload_sparse(im, cb, 1); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }
    if (mode == ST_FILL) { upload_fill(im, t, cb); g_st_up[mode]++; if ((cb = vka_up_cur(cb))) vka_barrier(cb); return; }   // the copy before the draw or copy that reads it
    g_st_up[ST_ZERO]++;
    VkImageSubresourceRange rg = {im->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (im->f.kind >= 3) { VkClearDepthStencilValue z = {0, 0}; vk.vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }
    else if (!compressed(&im->f) || (im->f.dec && !im->f.dec_blk)) { VkClearColorValue z = {{0}}; vk.vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &rg); }   // (uncompressed, or BC decoded to uncompressed texels)
    else if (t->mem) { im->from_mem = 1; upload_fill(im, t, cb); cb = vka_up_cur(cb); }   // a compressed texture with no data yet: its storage (zeros) is a valid block pattern; Vulkan cannot clear it
    if (cb) vka_barrier(cb);
}

// Drop only serial-map ownership. Presentation/capture and writeback references retain their image until released.
// Called on the recording thread, never midway through a draw; invalidating g_tgen also invalidates borrowed view memos.
// ids 0: the caller has written the texture IDs that name im again already (img_drain_blocks: one scan for all the images of a pass)
static int img_detach_ids(vka_img *im, uint64_t fence, int ids) {
    int owners = vksm_count_im(&g_smap, im);
    if (!owners) return 0;
    if (im->refs < owners + im->holds + !!im->wb_pending) {
        VRED_ONCE("image cache ownership mismatch: %d refs, %d serials, %d holds, writeback %d", im->refs, owners, im->holds, im->wb_pending);
        return 0;
    }
    if (ids) redirty_ids(im);
    map_del_im(im);
    im->refs -= owners - 1;
    unref_locked_at(im, fence);
    return 1;
}
static int img_detach_locked_at(vka_img *im, uint64_t fence) { return img_detach_ids(im, fence, 1); }
static int img_detach_locked(vka_img *im) { return img_detach_locked_at(im, vka_fence_last() + 1); }
void vka_tex_drop_pool(const void *pool) {
    // Finalization can race recording. Defer lookup/removal until prepare owns both the pool-use and image locks.
    // img_pool_dead checks the generation too, so a new pool at the same address is never discarded.
    if (pool) atomic_store(&g_dead_pools, 1);
}
static uint64_t g_img_lim, g_lim_frame, g_lim_ns, g_prune_frame = UINT64_MAX, g_prune_bytes, g_prune_ns;
static int g_psi_pressed;   // memory pressure past VKTL_PSI_HOLD at the last limit update: measured every 15 frames instead of 60
// The idle age and the churn guard (vka_texlimit.h vktl_min_idle, vktl_churn, vktl_recent), under g_tmu: the pressure of the last limit update (-1 not known, or
// DM_VK_IMG_LIMIT_MB), the evictions and remakes, and the storage and shape of the images evicted lately
static double g_img_psi = -1;
static int g_img_short;   // vktl_ram_short at the last limit update: RAM is short, the churn guard does not hold
static int g_img_gpu_gate;   // vktl_gpu_gate at the last limit update: GPU-written images may go
static uint64_t g_gpu_evicted;
static vktl_churn g_churn;
static vktl_recent g_recent;
static uint64_t img_key(const uint8_t *mem, const nvn_texdesc *d) {
    return vktl_key((uint64_t)(uintptr_t)mem, (uint64_t)d->width | (uint64_t)d->height << 16 | (uint64_t)d->depth << 32 | (uint64_t)d->levels << 44 | (uint64_t)(uint32_t)d->format << 50);
}
// An image is made for t: was its storage and shape evicted lately? Counted, and logged when it starts a hold (vka_tex_get)
static void churn_note_make(const tex_t *t, uint64_t frame) {
    if (!t->mem || !g_churn.n_ev || !vktl_recent_take(&g_recent, img_key(t->mem, &t->d), frame) || !vktl_churn_remade(&g_churn, frame)) return;
    static _Atomic int nl;
    if (atomic_fetch_add(&nl, 1) < 16)
        VLOG("image cache churn: %u images made again in the last %llu frames within %d frames of their eviction (%u evicted then, %llu of %llu evicted so far made again): "
             "%s for %d frames unless memory pressure reaches %.0f %% (%.1f %%); images %.0f MiB, limit %.0f MiB",
             g_churn.re, (unsigned long long)(frame - g_churn.win0 + 1), VKTL_REMAKE_FRAMES, g_churn.ev + g_churn.ev_prev, (unsigned long long)g_churn.n_re,
             (unsigned long long)g_churn.n_ev, VKA_ENV("DM_VK_IMG_CHURN", 1) ? "no eviction" : "eviction goes on (DM_VK_IMG_CHURN=0), else none", VKTL_CHURN_HOLD, VKTL_PSI_HOLD,
             g_img_psi < 0 ? 0 : g_img_psi, (g_img_bytes + vka_imem_zbytes()) / 1048576.0, g_img_lim / 1048576.0);
}
// The RAM saver's process budget (vka_texlimit.h vktl_saver_*; the idea from Asterwake 1.0.12, GPL-3.0: our own code), under g_tmu. DM_VK_RAM_SAVER=1 (live; the
// launcher's RAM saver sets it beside its file-backed pools): img_limit_update takes the smaller of the measured limit and the budget's live limit (g_saver_lim); when only
// the budget's is passed the prune takes only images that can be uploaded again and that went unused for DM_VK_RAM_SAVER_KEEP_FRAMES (VKTL_SAVER_KEEP), and those it
// evicts are remembered (g_saver_back): one made again within VKTL_SAVER_BACK frames is counted and kept that long unused before the budget may take it again
static int g_saver;   // on at the last limit update
static uint64_t g_mem_total;   // MemTotal at the last limit update
static int g_fb_counted;   // vktl_fb_counted at the last limit update: file-backed pools left out of MemAvailable, the prune keeps the keep window
static uint64_t g_saver_lim, g_lim_measured;   // the budget's live limit (0: off), the limit without it
static uint64_t g_saver_ev, g_saver_ev_bytes, g_saver_back_n, g_saver_ns;   // evicted for the budget (images, bytes), made again within VKTL_SAVER_BACK frames; the last line's time
static vktl_recent g_saver_back;
static void saver_back_note(vka_img *im, const tex_t *t, uint64_t frame) {   // (caller holds g_tmu) an image made for t: evicted for the budget lately?
    if (!im || !t->mem || !g_saver_ev || !vktl_recent_take_win(&g_saver_back, img_key(t->mem, &t->d), frame, VKTL_SAVER_BACK)) return;
    im->saver_back = 1; g_saver_back_n++;
}
// The bytes of the live images used within the last win frames (the keep window: what the scene in view needs)
static uint64_t img_recent_bytes(uint64_t frame, uint64_t win) {
    uint64_t b = 0;
    for (int i = 0; i < g_nlive; i++) { uint64_t last = atomic_load(&g_live[i]->last_frame); if (last && last + win >= frame) b += g_live[i]->bytes; }
    return b;
}
// /proc/self/status's RssAnon and VmSwap; a failed read keeps the last
static uint64_t meminfo_kb(const char *b, const char *key);
static void proc_anon_swap(uint64_t *anon, uint64_t *swap) {
    static uint64_t la, ls;
    int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { char b[4096]; ssize_t n = read(fd, b, sizeof b - 1); close(fd);
        if (n > 0) { b[n] = 0; uint64_t a = meminfo_kb(b, "RssAnon:") << 10, s = meminfo_kb(b, "VmSwap:") << 10; if (a) { la = a; ls = s; } } }
    *anon = la; *swap = ls;
}
// KGSL's count of the process's GPU memory (Qualcomm: /sys/class/kgsl/kgsl/proc/<pid>/gpumem_mapped + gpumem_unmapped, in bytes); 0 = not read yet (a failed read
// keeps the last)
static int kgsl_gpumem(uint64_t *out) {
    static uint64_t last; static int have, dead;
    if (!dead) {
        char p[96]; uint64_t sum = 0; int ok = 0;
        static const char *const f[] = {"gpumem_mapped", "gpumem_unmapped"};
        for (int i = 0; i < 2; i++) {
            snprintf(p, sizeof p, "/sys/class/kgsl/kgsl/proc/%d/%s", (int)getpid(), f[i]);
            int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) continue;
            char b[32]; ssize_t n = read(fd, b, sizeof b - 1); close(fd);
            if (n > 0) { b[n] = 0; sum += strtoull(b, NULL, 10); ok++; }
        }
        if (ok) { last = sum; have = 1; }
        else if (!have) dead = 1;   // (no KGSL, or not readable: not tried again)
    }
    *out = last; return have;
}
static uint64_t img_time_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
static uint64_t meminfo_kb(const char *b, const char *key) { const char *p = strstr(b, key); return p ? strtoull(p + strlen(key), NULL, 10) : 0; }
// Memory pressure (vka_texlimit.h vktl_pressure_limit): "some avg10=" of /proc/pressure/memory, in percent; -1 when the kernel has no PSI or the app may not read it
static double psi_some10(void) {
    int fd = open("/proc/pressure/memory", O_RDONLY | O_CLOEXEC), err = 0;
    char b[256]; ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (n < 0) err = errno;
    if (fd >= 0) close(fd);
    const char *a = n > 0 ? (b[n] = 0, strstr(b, "some avg10=")) : NULL;
    if (!a) { static _Atomic int k; if (!atomic_exchange(&k, 1)) VLOG("image cache: /proc/pressure/memory not readable (%s): the limit follows MemAvailable, the heap budget and, for memory pressure, the process's major faults (vktl_fault_psi; DM_VK_IMG_FAULTS=0: none)", err ? strerror(err) : "no some avg10"); return -1; }
    return strtod(a + 11, NULL);
}
// Where PSI cannot be read: the process's major faults as its stand-in (vka_texlimit.h vktl_fault_psi), averaged over the limit updates. Under the image lock (img_limit_update)
static double fault_some10(uint64_t now) {
    static uint64_t last_n, last_ns; static double avg;
    struct rusage u = {0};
    if (getrusage(RUSAGE_SELF, &u)) return -1;
    uint64_t n = (uint64_t)u.ru_majflt;
    if (last_ns && now > last_ns && n >= last_n) avg = vktl_fault_psi(avg, n - last_n, (now - last_ns) / 1e9);
    last_n = n; last_ns = now;
    return avg;
}
// The profile's low-RAM values: the pack's (game_profile.tsv), or the APK's profile where the launcher passes them (DM_VK_LOW_RAM_PART_MB, DM_VK_LOW_RAM_IMG_MAX_MB:
// a pack's game_profile.tsv is written once, when it is prepared, so a pack made before the rows has none; GameActivity.java). Read once, with vka_low_ram; a value out of
// game.py's range keeps the pack's. Still behind the gate (vklr_applies, DM_VK_LOW_RAM), unlike DM_VK_PLACE_PART_MB / DM_VK_IMG_LIMIT_MB
static int g_lr_part = -1, g_lr_img = -1;
static void low_ram_values(void) {
    if (g_lr_part >= 0) return;
    int p = VKA_ENV("DM_VK_LOW_RAM_PART_MB", -1), i = VKA_ENV("DM_VK_LOW_RAM_IMG_MAX_MB", -1);
    g_lr_img = i == 0 || (i >= 512 && i <= 65536) ? i : (int)DM_GAME_LOW_RAM_IMG_CACHE_MAX_MB;
    g_lr_part = p == 0 || (p >= 16 && p <= 65536) ? p : (int)DM_GAME_LOW_RAM_PLACE_PART_MB;
}
// The profile's low-RAM keys (vka_lowram.h): decided once, from MemTotal, which does not change. One line says whether they apply, for a profile that sets them
int vka_low_ram(void) {
    static _Atomic int on = -1;
    int r = atomic_load(&on);
    if (r >= 0) return r;
    low_ram_values();
    int has = g_lr_part || g_lr_img, force = VKA_ENV("DM_VK_LOW_RAM", -1);
    uint64_t total = 0;
    if (has) {
        int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) { char b[2048]; ssize_t n = read(fd, b, sizeof b - 1); close(fd); if (n > 0) { b[n] = 0; total = meminfo_kb(b, "MemTotal:") << 10; } }
    }
    r = vklr_applies(has, total, force);
    int exp = -1;
    if (atomic_compare_exchange_strong(&on, &exp, r) && has)
        VLOG("low-RAM profile keys %s: MemTotal %.0f MiB%s (placed parts from %d MiB, image cache at most %d MiB; DM_VK_LOW_RAM=0 / 1 overrides)", r ? "apply" : "do not apply",
             total / 1048576.0, force >= 0 ? (force ? ", DM_VK_LOW_RAM=1" : ", DM_VK_LOW_RAM=0") : total && total <= VKLR_MEM_TOTAL_MAX ? ", 12 GiB or less" : ", over 12 GiB",
             g_lr_part, g_lr_img);
    return atomic_load(&on);
}
int vka_low_ram_place_part_mb(void) { return vka_low_ram() ? g_lr_part : 0; }
static int low_ram_img_max_mb(void) { return vka_low_ram() ? g_lr_img : 0; }
static void img_limit_update(uint64_t frame) {
    uint64_t now = img_time_ns();
    if (g_img_lim && frame < g_lim_frame + (g_psi_pressed ? 15 : 60) && now - g_lim_ns < 1000000000ull) return;
    g_lim_frame = frame; g_lim_ns = now;
    int override = VKA_ENV("DM_VK_IMG_LIMIT_MB", 0);
    vktl_in in = {.img_bytes = g_img_bytes + vka_imem_zbytes() + atomic_load(&g_retired_bytes), .psi_some10 = -1};
    uint64_t dev_usage = 0; int have_dev = 0;
    int fd = open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { char b[2048]; ssize_t n = read(fd, b, sizeof b - 1); close(fd);
        if (n > 0) { b[n] = 0; in.mem_total = meminfo_kb(b, "MemTotal:") << 10; in.mem_avail = meminfo_kb(b, "MemAvailable:") << 10; } }
    // (DM_VK_IMG_PSI=0: the RAM and budget rules only.) PSI not readable: the process's major faults stand in for it (fault_some10; DM_VK_IMG_FAULTS=0: no pressure term then)
    int src_faults = 0;
    if (override <= 0 && VKA_ENV("DM_VK_IMG_PSI", 1)) {
        in.psi_some10 = psi_some10();
        if (in.psi_some10 < 0 && VKA_ENV("DM_VK_IMG_FAULTS", 1)) { in.psi_some10 = fault_some10(now); src_faults = 1; }
    }
    uint32_t heap = V.local_type < V.memp.memoryTypeCount ? V.memp.memoryTypes[V.local_type].heapIndex : 0;
    if (heap < V.memp.memoryHeapCount) in.heap_size = V.memp.memoryHeaps[heap].size;
    PFN_vkGetPhysicalDeviceMemoryProperties2 memory_properties = V.mem_budget
        ? (PFN_vkGetPhysicalDeviceMemoryProperties2)vk.vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceMemoryProperties2") : NULL;
    if (memory_properties) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT bp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 mp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, .pNext = &bp};
        memory_properties(V.pd, &mp);
        in.heap_budget = bp.heapBudget[heap]; in.heap_usage = bp.heapUsage[heap];
        for (uint32_t h = 0; h < V.memp.memoryHeapCount && h < VK_MAX_MEMORY_HEAPS; h++)   // (the RAM saver's GPU figure where KGSL cannot be read)
            if (V.memp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) { dev_usage += bp.heapUsage[h]; have_dev = 1; }
    }
    // File-backed pools left out of MemAvailable (vka_texlimit.h vktl_fb_counted; the idea from Asterwake 1.0.13, GPL-3.0: our own code). DM_VK_IMG_FB_AVAIL (live):
    // on by default when texture pools go to files (DM_MEM_FILEBACK_KINDS texture, the launcher's RAM saver), 0 off; the keep window DM_VK_IMG_KEEP_FRAMES (live)
    int fb_keep = VKA_ENV("DM_VK_IMG_KEEP_FRAMES", VKTL_FB_KEEP);
    if (override <= 0 && VKA_ENV("DM_VK_IMG_FB_AVAIL", (vka_fileback_kinds() & 2) ? 1 : 0) > 0 && (in.fb_bytes = vka_fileback_bytes()))
        in.recent_bytes = img_recent_bytes(frame, fb_keep > 0 ? (uint64_t)fb_keep : 0);
    uint64_t old = g_img_lim;
    g_img_lim = override > 0 ? (uint64_t)override << 20 : vktl_limit(&in);
    // The profile's low-RAM ceiling (low_ram_img_cache_max_mb, vka_lowram.h): on top of the measured limit, which still acts below it; DM_VK_IMG_LIMIT_MB replaces both
    uint64_t measured = g_img_lim, ceil_mb = override <= 0 ? (uint64_t)low_ram_img_max_mb() : 0;
    g_img_lim = vklr_ceiling(g_img_lim, ceil_mb << 20);
    int pressed = override <= 0 && in.psi_some10 >= VKTL_PSI_HOLD;
    int ga = VKA_ENV("DM_VK_IMG_GPU_AVAIL_MB", 0), gate = override <= 0 && vktl_gpu_gate(in.mem_avail, ga > 0 ? (uint64_t)ga << 20 : 0);
    if (gate != g_img_gpu_gate) {
        static _Atomic int ng;
        if (atomic_fetch_add(&ng, 1) < 64) VLOG("image cache: GPU-written images %s (MemAvailable %.0f MiB, DM_VK_IMG_GPU_AVAIL_MB %d, %llu GPU-written evicted so far)",
                                                gate ? "may go after 120 unused frames" : "kept again", in.mem_avail / 1048576.0, ga, (unsigned long long)g_gpu_evicted);
        g_img_gpu_gate = gate;
    }
    g_mem_total = in.mem_total;
    g_img_psi = override <= 0 ? in.psi_some10 : -1; g_img_short = vktl_ram_short(&in);   // (the prune's idle age and churn guard: vktl_min_idle, vktl_churn_holding; the raw MemAvailable)
    int fbc = vktl_fb_counted(&in);
    if (fbc != g_fb_counted) {
        static _Atomic int nf;
        if (atomic_fetch_add(&nf, 1) < 16)
            VLOG("image cache: file-backed pools %.0f MiB %s MemAvailable %.0f MiB for the RAM rule (reserve %.0f MiB; DM_VK_IMG_FB_AVAIL=0: always counted)%s; limit %llu MiB, images %.0f MiB, used in the last %d frames %.0f MiB",
                 in.fb_bytes / 1048576.0, fbc ? "now left out of" : "back under the reserve: counted again in", in.mem_avail / 1048576.0, vktl_reserve(in.mem_total) / 1048576.0,
                 fbc ? ", the prune keeps what that window used unless memory pressure or RAM short says otherwise" : "", (unsigned long long)(g_img_lim >> 20), in.img_bytes / 1048576.0,
                 fb_keep, in.recent_bytes / 1048576.0);
        g_fb_counted = fbc;
    }
    // The RAM saver's process budget ("RAM saver" above): the smaller limit wins
    g_lim_measured = g_img_lim; g_saver_lim = 0;
    int saver = override <= 0 && VKA_ENV("DM_VK_RAM_SAVER", 0) > 0;
    if (saver) {
        int bmb = VKA_ENV("DM_VK_RAM_BUDGET_MB", 0), kf = VKA_ENV("DM_VK_RAM_SAVER_KEEP_FRAMES", VKTL_SAVER_KEEP);
        uint64_t budget = vktl_saver_budget(in.mem_total, bmb > 0 ? (uint64_t)bmb : 0);
        if (budget) {
            uint64_t anon, swap, kg = 0, slack = 0; proc_anon_swap(&anon, &swap);
            uint64_t cache = vka_imem_cache_bytes(&slack); int src;
            uint64_t gpu = vktl_saver_gpu(kgsl_gpumem(&kg), kg, have_dev, dev_usage, cache, &src);
            uint64_t keep = vktl_saver_keep(img_recent_bytes(frame, kf > 0 ? (uint64_t)kf : 0));
            uint64_t cap = vktl_saver_cap(budget, anon + swap + gpu, cache, keep);
            g_saver_lim = vktl_saver_live(cap, slack, keep);
            if (g_saver_lim < g_img_lim) g_img_lim = g_saver_lim;
            if (!g_saver_ns || now - g_saver_ns >= 30000000000ull) {
                g_saver_ns = now;
                VLOG("RAM saver: budget %.0f MiB (%s), process %.0f anon + %.0f swap + %.0f GPU (%s), cache %.0f MiB (%.0f free in blocks), cap %.0f, live %.0f, keep %.0f; binding %s; evicted %llu (%.0f MiB), back within %d frames %llu",
                     budget / 1048576.0, bmb > 0 ? "DM_VK_RAM_BUDGET_MB" : "70% of MemTotal", anon / 1048576.0, swap / 1048576.0, gpu / 1048576.0,
                     src == 2 ? "KGSL" : src == 1 ? "VK_EXT_memory_budget" : "cache estimate", cache / 1048576.0, slack / 1048576.0, cap / 1048576.0, g_saver_lim / 1048576.0,
                     keep / 1048576.0, g_saver_lim < g_lim_measured ? "yes" : "no", (unsigned long long)g_saver_ev, g_saver_ev_bytes / 1048576.0, VKTL_SAVER_BACK,
                     (unsigned long long)g_saver_back_n);
            }
        }
    }
    if (saver != g_saver) {
        VLOG("RAM saver %s (DM_VK_RAM_SAVER): the texture cache %s", saver ? "on" : "off",
             saver ? "also answers to a process budget (DM_VK_RAM_BUDGET_MB, else 70% of MemTotal); images unused for DM_VK_RAM_SAVER_KEEP_FRAMES may go for it" : "follows the system's memory alone");
        g_saver = saver;
    }
    if (pressed != g_psi_pressed) {
        static _Atomic int np;
        if (atomic_fetch_add(&np, 1) < 32) VLOG("image cache: memory pressure %.1f %% (%s): %s, limit %llu MiB, images %.0f MiB", in.psi_some10 < 0 ? 0 : in.psi_some10,
                                                 src_faults ? "the process's major faults as some avg10, PSI not readable" : "some avg10",
                                                 pressed ? (in.psi_some10 >= VKTL_PSI_SHRINK ? "shrinking" : "holding") : "eased, the RAM rule again", (unsigned long long)(g_img_lim >> 20), in.img_bytes / 1048576.0);
        g_psi_pressed = pressed;
    }
    uint64_t diff = old > g_img_lim ? old - g_img_lim : g_img_lim - old;
    if (!old || diff >= 256 * VKTL_MIB)
        VLOG("image cache limit %llu MiB%s: live %.0f MiB, retired %.0f MiB, available %.0f MiB, heap budget %.0f MiB",
             (unsigned long long)(g_img_lim >> 20), g_img_lim < measured ? " (the profile's low_ram_img_cache_max_mb, the low-RAM keys apply)" : "", (g_img_bytes + vka_imem_zbytes()) / 1048576.0,
             atomic_load(&g_retired_bytes) / 1048576.0, in.mem_avail / 1048576.0, in.heap_budget / 1048576.0);
}
typedef struct { vka_img *im; uint64_t last; int gpu; } prune_ent;
static int prune_cmp(const void *a, const void *b) {
    const prune_ent *x = a, *y = b;
    return vktl_order(x->gpu, x->last, y->gpu, y->last);
}
static void vka_tex_prune_pressure_locked(void);
static void vka_tex_prune_locked(void) {
    if (g_npark) park_expire(vka_frame());
    if (atomic_exchange(&g_dead_pools, 0)) {
        int removed = 0;
        for (int i = 0; i < g_nlive; ) {
            vka_img *im = g_live[i];
            if (img_pool_dead(im)) {
                int detached = img_detach_locked(im); removed += detached;
                if (i < g_nlive && g_live[i] != im) continue;
            }
            i++;
        }
        if (removed) VLOG("finalized pool cleanup: detached %d images; external holds/writebacks and GPU fences preserved", removed);
    }
    vka_tex_prune_pressure_locked();
}
// Called at prepare and before a new image allocation. A large single-frame streaming burst must not bypass the cache budget.
// Repeat a same-frame scan only after 16 MiB growth or one second; retained working-set images are not rescanned for every miss.
static uint64_t g_prune_dry = UINT64_MAX;   // the frame whose scan left the cache over its limit with nothing more to evict
static vktl_clock g_img_clock;   // the recent frames' times, for the idle age in time (vka_texlimit.h vktl_min_idle_time; under g_tmu)
static int tex_eager(void);   // ("Texture pool reads" below)
static void vka_tex_prune_pressure_locked(void) {
    uint64_t frame = vka_frame(), now = img_time_ns();
    // What the prune can give back: images already retired wait for their fence (g_retired_bytes) and go by themselves, so they are not counted here (they kept the
    // cache over its limit and every miss rescanned for nothing; upstream eden/v0.3.11 leaves them out too). The limit itself (img_limit_update) still sees them.
    // DM_VK_PRUNE_RETIRED=1 (live): counted, as before 2026-11-12
    const int with_retired = VKA_ENV("DM_VK_PRUNE_RETIRED", 0) != 0;
    uint64_t total = g_img_bytes + vka_imem_zbytes() + (with_retired ? atomic_load(&g_retired_bytes) : 0);
    // A scan of this frame that found nothing more to evict (dry, g_prune_dry): a miss later in the same frame finds nothing new either (what it could evict is unused
    // for 2 frames), so the 16 MiB growth trigger waits for the next frame; the 1 s trigger stays (a long loading stall in one frame, fences completing meanwhile).
    // DM_VK_PRUNE_DRY=0 (live): every 16 MiB of growth scans again, as before
    const int dry = frame == g_prune_dry && VKA_ENV("DM_VK_PRUNE_DRY", 1);
    if (!frame || (frame == g_prune_frame && (total < g_prune_bytes + 16 * VKTL_MIB || dry) && now - g_prune_ns < 1000000000ull)) return;
    g_prune_frame = frame; g_prune_bytes = total; g_prune_ns = now;
    vktl_clock_put(&g_img_clock, frame, now);
    img_limit_update(frame);
    if (total <= g_img_lim) return;
    // Churn (vka_texlimit.h vktl_churn): evicted images kept being made again, so none goes until the hold ends, memory pressure reaches the hold mark or RAM runs short
    // (DM_VK_IMG_CHURN=0, live: no hold; nor with DM_VK_IMG_LIMIT_MB, a fixed limit to test against). Dry for the frame, as when nothing could go
    if (vktl_churn_holding(&g_churn, frame, g_img_psi, g_img_short) &&VKA_ENV("DM_VK_IMG_CHURN", 1) && VKA_ENV("DM_VK_IMG_LIMIT_MB", 0) <= 0) { g_prune_dry = frame; return; }
    // The idle age: VKTL_IDLE_FRAMES (DM_VK_IMG_IDLE=<frames>, live, at least VKTL_KEEP_FRAMES), the old 2 frames past VKTL_PSI_SHRINK or with RAM short
    // (vktl_min_idle_futile; DM_VK_IMG_SHORT_IDLE=0, live: RAM short does not lower it, as before 2026-12-07), and at most the frames since VKTL_IDLE_MS ago
    // (vktl_min_idle_time; DM_VK_IMG_IDLE_MS=<ms>, live, 0: frames only, as before)
    int idle_env = VKA_ENV("DM_VK_IMG_IDLE", VKTL_IDLE_FRAMES);
    int futile = vktl_churn_futile(&g_churn, frame) && VKA_ENV("DM_VK_IMG_FUTILE", 1);   // (0, live: as before, 2 frames under hard pressure whatever comes back)
    uint64_t min_age = vktl_min_idle_futile(g_img_psi, idle_env < VKTL_KEEP_FRAMES ? VKTL_KEEP_FRAMES : (uint64_t)idle_env, futile,
                                            g_img_short && VKA_ENV("DM_VK_IMG_SHORT_IDLE", 1));
    int idle_ms = VKA_ENV("DM_VK_IMG_IDLE_MS", VKTL_IDLE_MS);
    if (idle_ms > 0) { uint64_t span = (uint64_t)idle_ms * 1000000ull;
        min_age = vktl_min_idle_time(min_age, frame, now > span ? vktl_clock_frame_at(&g_img_clock, now - span) : 0, futile); }
    // File-backed pools left out of MemAvailable (vktl_fb_counted): what the keep window used stays, unless memory pressure is past the shrink mark or RAM is short
    if (g_fb_counted && g_img_psi < VKTL_PSI_SHRINK && !g_img_short) { int kf = VKA_ENV("DM_VK_IMG_KEEP_FRAMES", VKTL_FB_KEEP); if (kf > 0 && min_age < (uint64_t)kf) min_age = (uint64_t)kf; }
    // Over the RAM saver's budget alone ("RAM saver"): only images that can be uploaded again, unused for its keep window (VKTL_SAVER_BACK frames for one that came back)
    int saver_only = g_saver_lim && total <= g_lim_measured;
    int saver_keep = VKA_ENV("DM_VK_RAM_SAVER_KEEP_FRAMES", VKTL_SAVER_KEEP);
    static prune_ent *c; static int ccap;   // (kept: a scan a frame over the limit, thousands of images)
    if (ccap < g_nlive || !c) { int n = g_nlive + 256; prune_ent *p = realloc(c, (size_t)n * sizeof *c); if (!p) return; c = p; ccap = n; }
    int nc = 0; uint64_t done = vka_done();
    // A texture a shader reads only through the pool (a bindless handle from a record in a storage buffer: Ocarina of Time's lightmaps) is never bound by a draw,
    // so its last_frame does not move: evicting it rewrote its slot (redirty_ids), write_tex made it again at the next submission, and the cache evicted and
    // remade thousands of images a second (Turnip under 1 fps, a crash in Qualcomm's driver). With eager slots (tex_eager: DM_VK_POOL_FB=0 or DM_VK_EAGER_TEX=1) an
    // image a live pool slot names is in use: it stays, and a working set over the limit is kept (logged below). With the pool reads reported, a pool read stamps the
    // image used (pfb_hit) and nothing makes an image for a slot alone, so nothing is kept for its slot and nothing is scanned for it
    int eager = tex_eager(), pool_keep = eager, npool = 0;
    if (pool_keep)
        for (int id = 1; id < g_ntreg; id++) {
            const treg_ent *te = &g_treg[id];
            if (!te->t.serial || (te->t.pool && te->pgen && nvn_pool_live(te->t.pool, NULL, NULL) != te->pgen)) continue;   // (a finalized pool's slot has the null view: treg_dead)
            smap_ent *se = map_get(te->t.serial);
            if (se && se->im && se->im->pool_frame != frame) { se->im->pool_frame = frame; npool++; }
        }
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i]; uint64_t last = atomic_load(&im->last_frame);
        if (pool_keep && im->pool_frame == frame) continue;
        // Never evict the only copy of live GPU-written content, but for one superseded (DM_VK_IMG_SUPERSEDE) or past the low-memory gate (DM_VK_IMG_GPU_AVAIL_MB). Linear
        // images may belong to the video decoder
        int sup = im->gpu_owned && im->superseded && frame - last >= 30, gpu = im->gpu_owned && !sup;
        if ((gpu && !g_img_gpu_gate) || im->wb_pending || (im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) continue;
        if (saver_only) {
            if (vktl_saver_evictable(frame, last, im->holds, im->gpu_owned, 0, done < atomic_load(&im->last_fence), saver_keep > 0 ? (uint64_t)saver_keep : VKTL_KEEP_FRAMES, im->saver_back, VKTL_SAVER_BACK))
                c[nc++] = (prune_ent){im, last, 0};
            continue;
        }
        if (vktl_evictable_age(frame, last, im->holds, gpu, 0, done < atomic_load(&im->last_fence), sup ? VKTL_KEEP_FRAMES : min_age)) c[nc++] = (prune_ent){im, last, gpu};
    }
    qsort(c, (size_t)nc, sizeof *c, prune_cmp);
    uint64_t target = vktl_target(g_img_lim), released = 0; int n = 0;
    // (without eager slots: an image a pool slot names may be read through the pool by a submission in flight that no stamp shows yet, and its slot keeps the view
    // until the next vka_tex_prepare writes the null descriptor there (redirty_ids, slot_write_keep), before any later submission records: it goes once every
    // submission recorded so far is done)
    uint64_t later = eager ? 0 : vka_fence_last() + 1;
    for (int i = 0; i < nc && total - released > target; i++) {
        vka_img *im = c[i].im; uint64_t bytes = im->bytes, at = atomic_load(&im->last_fence);
        // Eligibility above proves its last GPU use completed, with no current-frame commands or external holds.
        // Waiting for an unrelated future submission retains memory throughout loading/compilation stalls.
        if (at < later) at = later;
        uint64_t key = im->mem ? img_key(im->mem, &im->d) : 0;   // (read before the detach: the image may go with it)
        int gpu = c[i].gpu, sup = im->superseded;
        if (gpu) {
            static _Atomic int ng;
            if (atomic_fetch_add(&ng, 1) < 8) VRED("image cache: GPU-written image serial %llu %ux%u format %#x evicted under low memory: it is made again empty when the game uses it",
                                                   (unsigned long long)im->serial, im->w, im->h, im->d.format);
        }
        if (img_detach_locked_at(im, at)) { released += bytes; n++; g_gpu_evicted += (uint64_t)gpu; g_sup_ev += (uint64_t)(sup && !gpu); if (key) vktl_recent_put(&g_recent, key, frame);
            if (saver_only) { g_saver_ev++; g_saver_ev_bytes += bytes; if (key) vktl_recent_put(&g_saver_back, key, frame); } }
    }
    if (n) vktl_churn_evicted(&g_churn, frame, (uint32_t)n);
    g_prune_bytes = g_img_bytes + vka_imem_zbytes() + (with_retired ? atomic_load(&g_retired_bytes) : 0);
    if (n) VLOG("image cache pruned: %d completed CPU-backed images unused for %llu frames or more detached, %.0f MiB reclaimed from cache; live %.0f MiB, pending %.0f MiB; "
                "%llu evicted so far, %llu of them made again within %d frames%s; GPU-written %llu, superseded %llu of %llu; parked %d now, %llu in all, %llu taken again%s",
                n, (unsigned long long)(saver_only ? (uint64_t)saver_keep : min_age), released / 1048576.0, g_img_bytes / 1048576.0, atomic_load(&g_retired_bytes) / 1048576.0,
                (unsigned long long)g_churn.n_ev, (unsigned long long)g_churn.n_re, VKTL_REMAKE_FRAMES, futile ? " (futile: idle age raised)" : "", (unsigned long long)g_gpu_evicted,
                (unsigned long long)g_sup_ev, (unsigned long long)g_sup_n, g_npark, (unsigned long long)g_park_n, (unsigned long long)g_park_revived,
                saver_only ? "; over the RAM saver's budget alone (uploadable images only)" : "");
    if (g_prune_bytes > g_img_lim) {   // every candidate went and the cache is still over: dry for the rest of this frame (logged when the excess first appears and each 256 MiB more)
        g_prune_dry = frame;
        static uint64_t logged; static _Atomic int nl;
        if (g_prune_bytes >= logged + 256 * VKTL_MIB && atomic_fetch_add(&nl, 1) < 16) {
            logged = g_prune_bytes;
            VLOG("image cache over its limit: %.0f MiB of images, limit %.0f MiB; the rest was used in the last %llu frames, is held, GPU-written%s, so it stays (evicting it would upload it again)",
                 g_prune_bytes / 1048576.0, g_img_lim / 1048576.0, (unsigned long long)min_age, pool_keep ? " or named by a texture pool slot (eager slots)" : "");
            if (pool_keep) VLOG("image cache over its limit: %d images named by live texture pool slots this frame", npool);
        }
    }
}

// ---------- Soft textures (DM_VK_TEX_SOFT) ----------
// The idea from Asterwake 1.0.12 (GPL-3.0): our own code. A large packaged block-compressed texture (vka_softtex.h vkst_candidate: an asset the game loaded, 2D or a 2D array,
// 3 levels or more, at least 512 x 256 texels) is made without its finest level (DM_VK_TEX_SOFT_LEVELS=1, the default; 2 or 3 leave out more, always 2 levels or more left), the
// way a sparse texture's image starts at its finest mapped level (vka_img.base, img_create): sampling with the same normalized coordinates reads texture level 1 where level 0
// was, in about a quarter of the bytes (level 0 is about three quarters of a mipped texture). Uploads deswizzle texture level lv + base into image level lv
// (upload_, upload_mt); views, copies and render targets map texture levels through vka_img_lv and vkst_view (a view starting at a left-out level starts at image level 0).
// A copy that names a left-out level (vka_exec.c: texture to texture, texture to buffer, buffer to texture) first makes the texture whole again (soft_whole: a whole image from
// level 0, uploaded from its storage, what the GPU wrote since copied over, swapped in place, its texture IDs written again), and its storage goes into a set (g_soft_whole) so the
// textures made over it later stay whole. Not a texture the GPU writes (only packaged content), nor one over the storage of a GPU-written image (an uncompressed alias the
// GPU draws a block-compressed texture through: bc_alias_match pairs images of the same levels only). Open, as for sparse textures: an explicit level of detail, a texel fetch
// with a level and a size query see the image's numbering (docs/reference/memory.md "Soft textures"). DM_VK_TEX_SOFT=1 (live: textures made from then on) or the profile's
// tex_soft key (DM_GAME_TEX_SOFT, off by default) turns it on; DM_VK_TEX_SOFT=0 turns it off for a profile that sets the key
static vkst_set g_soft_whole;   // (under g_tmu) the storages whose soft image a copy made whole (counters: g_soft_made, g_soft_whole_n, g_soft_kept)
static int soft_on(void) { return VKA_ENV("DM_VK_TEX_SOFT", DM_GAME_TEX_SOFT) > 0; }
// The finest levels a new image of t leaves out (0: whole). mode: its first content (storage_mode). Caller holds g_tmu
static uint32_t soft_base(const tex_t *t, const vka_fmt *f, int mode) {
    if (!soft_on()) return 0;
    const nvn_texdesc *d = &t->d;
    // (DM_VK_TEX_SOFT=2: also textures without a packaged layout: block-compressed content from guest storage is never a render target, and a copy that names a
    // left-out level still makes the texture whole; Ocarina of Time packages fewer than a hundred of its textures)
    vkst_tex s = {mode == ST_TRACK || mode == ST_FILL, t->has_layout != 0 || VKA_ENV("DM_VK_TEX_SOFT", DM_GAME_TEX_SOFT) >= 2, f->bw, d->target == NVN_TEXTURE_TARGET_2D || d->target == NVN_TEXTURE_TARGET_2D_ARRAY,
                  d->samples > 1 ? (uint32_t)d->samples : 1, d->levels ? d->levels : 1, d->width, d->height,
                  (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0, t->pool && pool_sparse(t->pool),
                  // (COMPRESSIBLE asks for render-target compression, which a block-compressed format never has: it counts only for an uncompressed one)
                  (d->flags & NVN_TEXTURE_FLAGS_IMAGE) || (f->bw < 2 && (d->flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE))};
    int why = !t->mem ? 1 : f->kind >= 3 ? 2 : !vkst_candidate(&s) ? 3 : 0;
    if (!why && vkst_has(&g_soft_whole, (uint64_t)(uintptr_t)t->mem)) { g_soft_kept++; return 0; }
    if (!why && gpu_image_over(t->mem)) why = 4;
    if (why) {   // the first large block-compressed textures left whole, with why (the rule's fields), so a game where none qualifies shows the reason
        static _Atomic int told;
        uint32_t lo = d->width < d->height ? d->width : d->height, hi = d->width < d->height ? d->height : d->width;
        if (f->bw >= 2 && hi >= VKST_MIN_LONG && lo >= VKST_MIN_SHORT && atomic_fetch_add(&told, 1) < 8)
            VLOG("soft textures: %ux%u, %u levels, target %d, flags 0x%x left whole: %s (first content %d, packaged %d, sparse pool %d, samples %u)", d->width, d->height,
                 s.levels, (int)d->target, (unsigned)d->flags, why == 1 ? "no storage" : why == 2 ? "depth / stencil" : why == 4 ? "a GPU-written image over its storage" : "the rule",
                 mode, s.packaged, s.sparse_pool, s.samples);
        return 0;
    }
    int want = VKA_ENV("DM_VK_TEX_SOFT_LEVELS", 1);
    uint32_t b = vkst_levels(want, s.levels);
    static _Atomic int once;
    if (b && !atomic_exchange(&once, 1))
        VLOG("soft textures on (%s): large packaged block-compressed textures leave out their %d finest level%s (DM_VK_TEX_SOFT_LEVELS, 1-3; always 2 levels or more left); a copy that names a left-out level makes the texture whole again",
             VKA_ENV("DM_VK_TEX_SOFT", -1) > 0 ? "DM_VK_TEX_SOFT" : "profile tex_soft", want < 1 ? 1 : want > VKST_MAX_DROP ? VKST_MAX_DROP : want, want > 1 ? "s" : "");
    return b;
}
static uint64_t soft_left_bytes(const vka_img *im) {   // the storage bytes of a soft image's left-out levels (every layer)
    return im->soft && im->base ? nvn_tex_level_offset(&im->d, im->base) * (im->L.layers ? im->L.layers : 1) : 0;
}
static void soft_line(const char *what) {   // (caller holds g_tmu) the live soft images, the storage they leave out, the copies that made one whole
    int n = 0; uint64_t left = 0;
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->soft) { n++; left += soft_left_bytes(g_live[i]); }
    VLOG("soft textures: %d live, %.1f MiB of storage left out, %llu made whole again (copied from or into a left-out level), %llu made whole for their storage (%s)", n, left / 1048576.0,
         (unsigned long long)g_soft_whole_n, (unsigned long long)g_soft_kept, what);
}
static void soft_note(vka_img *im) {   // a new soft image (caller holds g_tmu): logged at powers of two
    im->soft = 1;
    uint64_t k = ++g_soft_made;
    if (k <= 4 || !(k & (k - 1))) soft_line("at a power of two of those made");
}
static void saver_back_note(vka_img *im, const tex_t *t, uint64_t frame);   // ("RAM saver", below)

// ---------- Images made again with a view's format ----------
// An image cannot take a new format once made (Learned view formats). Until 2026-12-28 one made before the pair was learned kept its list for life, so the first run of a
// game on a phone, and the first at another scene resolution, drew wrong until a later start: Ocarina of Time packs its scene as RGB9E5 through an R32_UINT view, over the
// memory of an R11G11B10 target; the first start with an empty DM_TEMP showed the 3D scene pure red (the packed words stored through a float view: red saturated, green and
// blue 0), the second one black (the R11G11B10 image had taken RGB9E5 by then, but not R32_UINT), and later ones were right (a Redmagic 10 Pro and a POCO F7 Ultra).
// Now the image is made again at once with every format learned for it, its content copied, and swapped in place as img_storage_upgrade does: the serials and views that share
// it follow, and the old image goes after the submission being recorded. Asked at a texture made over its memory in another format (tex_shares), a texture ID's view
// (id_view, write_tex), a colour target's view (rp_begin) and a clear's (vka_exec.c). Not inside a render pass (a copy there is invalid): a draw that binds such an ID ends
// its pass first (make_images, vka_tex_id_relist_pending). It loses UBWC, as the images made with the pair do. DM_VK_VIEW_REMAKE=0 (live): never, as before
static int g_rp_open;
static void img_copy_all(VkCommandBuffer cb, const vka_img *im, VkImage src, VkImage dst);
static void img_swap_in(vka_img *im, vka_img *n);
static uint64_t g_relist_n;
static vkrl_in relist_in(const vka_img *im, VkFormat v, VkCommandBuffer cb, int mine) {   // caller holds g_tmu; mine: the holds the caller took itself
    vkrl_in s = {.listed = img_lists(im, v)};
    if (s.listed) return s;
    s.off = !VKA_ENV("DM_VK_VIEW_REMAKE", 1) || !VKA_ENV("DM_VK_VIEW_LEARN", 1) || !VKA_ENV("DM_VK_UBWC", 1);
    s.refused = im->no_relist; s.special = im->rs || im->vbind || im->f.dec || !im->inited || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT;
    s.pair = !s.off && !s.refused && !s.special && im->f.kind == 0 && !compressed(&im->f) && vl_pair_ok(im->f.vk, v);
    s.cb = cb != VK_NULL_HANDLE; s.pass = g_rp_open; s.held = im->holds > mine;
    return s;
}
// 1 = im's list has v now. storage: the asker binds it as a shader image (made with storage use too, in one step). Caller holds g_tmu
static int img_relist(vka_img *im, VkFormat v, int storage, VkCommandBuffer cb, int mine) {
    vkrl_in s = relist_in(im, v, cb, mine); int w = vkrl_when(&s);
    if (w != VKRL_NOW) return w == VKRL_LISTED;
    if (im->m.z) { if (!img_own(im, cb)) { im->no_relist = 1; return 0; } if (img_lists(im, v)) return 1; }   // (a zero-shared image: memory of its own first, whose list may have the format)
    VkFormat x[VL_PER_IMAGE]; int have = 0;
    pthread_mutex_lock(&g_vlmu); vl_learn(im->f.vk, v, im->w, im->h); int nx = vl_formats(im->f.vk, im->w, im->h, x, VL_PER_IMAGE); pthread_mutex_unlock(&g_vlmu);
    for (int k = 0; k < nx; k++) have |= x[k] == v;
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    if (storage || (im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;
    vka_img *n = have ? img_create(&t, &im->f, im->base) : NULL;   // (g_zwant is 0: memory of its own)
    if (!n || n->base != im->base || n->levels != im->levels || n->layers != im->layers || (im->usage & ~n->usage) || !img_lists(n, v)) {
        if (n) { g_img_bytes -= n->bytes; img_destroy(n); }
        im->no_relist = 1;
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("texture serial %llu %ux%u VkFormat %d: not made again with VkFormat %d in its format list (%s): its views in it use its own format", (unsigned long long)im->serial,
                                                                     im->w, im->h, im->f.vk, v, have ? "no image" : "the learned formats are full");
        return 0;
    }
    vka_barrier(cb);
    vka_img_barrier(cb, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    img_copy_all(cb, im, im->img, n->img);
    vka_barrier(cb);
    img_swap_in(im, n);
    n->retired_bytes = n->bytes; atomic_fetch_add(&g_retired_bytes, n->retired_bytes);   // (counted until img_destroy runs)
    if (im->holds) { n->zold = im->zold; im->zold = n; }   // (the caller's own hold: goes with it)
    else vka_after(vka_fence_last() + 1, img_destroy, n);
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release);
    unsigned nid = redirty_ids(im);
    if (++g_relist_n <= 16 || !(g_relist_n & (g_relist_n - 1)))
        VLOG("texture serial %llu %ux%u format %#x (VkFormat %d): asked for as VkFormat %d, which its format list lacked: made again with it (content copied, %u texture IDs written again, %llu so far)",
             (unsigned long long)im->serial, im->w, im->h, im->d.format, im->f.vk, v, nid, (unsigned long long)g_relist_n);
    return 1;
}
void vka_tex_relist(vka_img *im, VkFormat v, VkCommandBuffer cb) {
    if (!im) return;
    pthread_mutex_lock(&g_tmu); img_relist(im, v, 0, cb, 0); pthread_mutex_unlock(&g_tmu);
}
// Texture t (format f) takes live image a: one memory and shape, and a's list takes its formats, or a is made again so that it does. Caller holds g_tmu
static int tex_shares(vka_img *a, const tex_t *t, const vka_fmt *f, VkCommandBuffer cb) {
    if (!same_place(a, t)) return 0;
    if (same_shape(a, t, f, 0)) return 1;
    if (same_texels(a, f) && !img_pool_dead(a) && !(a->base && sparse_gpu(t, f))) {
        vkrl_in s = relist_in(a, f->vk, cb, 0);
        if (f->view != f->vk && vkrl_when(&s) == VKRL_NOW) { pthread_mutex_lock(&g_vlmu); vl_learn(a->f.vk, f->view, a->w, a->h); pthread_mutex_unlock(&g_vlmu); }   // (both formats in one step)
        if (img_relist(a, f->vk, 0, cb, 0) && img_relist(a, f->view, 0, cb, 0)) return 1;
    }
    return same_shape(a, t, f, 1);
}

vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb) {
    if (!t || !t->serial || !vka_ok()) return NULL;
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    if (e) { vka_img *im = e->im; img_touch(im); pthread_mutex_unlock(&g_tmu); return im; }
    vka_fmt f; vka_img *im = NULL; int throttle = 0;
    if (vka_fmt_of(t->d.format, &f)) {
        // (not an image whose pool was finalized: a new pool over the same memory has new content. Shared with a texture of another live pool, the image follows the newest one's)
        int parked_cpu_edit = 0;
        for (int i = 0; i < g_nlive && !im; i++) if (t->mem && tex_shares(g_live[i], t, &f, cb) && !img_pool_dead(g_live[i]) && !(g_live[i]->base && sparse_gpu(t, &f))) {   // (drawn into at level 0)
            vka_img *cand = g_live[i];
            if (cand->refs == 0 && cand->gpu_owned) {
                int cw_mark = vksm_get(&g_cpuw, t->serial) != NULL;
                int cpu_ed = cand->span && cand->stamp && nvn_dirty_since_span(cand->span, cand->mem, cand->L.size, cand->stamp);
                if (vka_mip_parked_stale(cand->refs, cand->gpu_owned, cw_mark, cand->wb_fence, cand->wb_pending, vka_done(), cpu_ed)) {
                    parked_cpu_edit = 1;
                    park_del(cand); cand->refs = 1; unref_locked(cand); i--; continue;
                }
            }
            im = cand; im->refs++;
            if (im->refs == 1 && park_del(im)) g_park_revived++;   // (a parked image taken again)
            if (t->pool && im->pool != t->pool) { uint64_t fin = nvn_pool_fin(), g = nvn_pool_live(t->pool, NULL, NULL); if (g) { im->pool = t->pool; im->pfin = fin; im->pgen = g; } } }
        if (im) big_share(im, t);   // (another texture object of the same storage and shape: DM_VK_BIGIMG_MB diagnostic)
        uint32_t vmin = 0, base = sparse_sampled(t, &f) ? sparse_base(t->pool, t->mem, &t->d, &t->L, &vmin) : 0;
        int mode = 0, tf_new = 0; mip_copy_t *mcopy = NULL;
        if (!im) {
            vka_tex_prune_pressure_locked();
            churn_note_make(t, vka_frame());   // (an image the prune evicted lately, made again: vktl_churn)
            // (a shader image, NVN_TEXTURE_FLAGS_IMAGE, is written by shaders: never zero-shared, as upstream; its size limit is vkz_candidate's)
            int cw = cpuw_take(t->serial, 0) || parked_cpu_edit, tfcw = vksm_del(&g_tfcpuw, t->serial) && !parked_cpu_edit;   // (tfcw: the follow rule's flush mark put it in g_cpuw)
            mcopy = (!base && cb) ? mcopy_find_locked(t, &f) : NULL;
            mode = mcopy ? ST_FILL : first_mode(t, &f, cw, tfcw); g_zwant = mode == ST_ZERO && !(t->d.flags & NVN_TEXTURE_FLAGS_IMAGE);
            uint32_t soft = (base || mcopy) ? 0 : soft_base(t, &f, mode);   // (a soft texture's finest levels left out: "Soft textures")
            im = img_create(t, &f, soft ? soft : base); g_zwant = 0;
            if (im && soft && im->base) soft_note(im);
            tf_new = im && mode == ST_TRACK && g_tf_rule;   // (the rule alone tracks it: vka_tf_takes)
            saver_back_note(im, t, vka_frame());   // (an image the RAM saver evicted lately, made again: it stays longer, "RAM saver")
        }
        if (im && !im->inited) {
            im->vmin = vmin;
            if (g_nlive == g_livecap) { g_livecap = g_livecap ? g_livecap * 2 : 256; g_live = realloc(g_live, (size_t)g_livecap * sizeof *g_live); }
            g_live[g_nlive++] = im;
            bc_alias_note(im);
            big_note(im, t);
            // DM_VK_IMG_SUPERSEDE (live, default 0 = off; Banana Native #700): a texture of another size made over the storage of GPU-written images: their memory is the new
            // one's now (Ocarina of Time draws a square target over one storage at a size that follows the camera, each size an image that stayed as GPU-written)
            if (im->mem && VKA_ENV("DM_VK_IMG_SUPERSEDE", 0))
                for (int i = 0; i < g_nlive; i++) { vka_img *o = g_live[i];
                    if (o != im && o->mem == im->mem && o->gpu_owned && !o->superseded && !o->holds && (o->d.width != t->d.width || o->d.height != t->d.height)) { o->superseded = 1; g_sup_n++; } }
            if (tf_new) {   // texture follow: it follows its storage through the rule (the checks of the prepare's scan, vka_tf_reupload_ok)
                im->tf = 1;
                if (g_tf_first) {
                    uint64_t k = g_tf_n[VKA_TF_FIRST]++; g_tf_n[VKA_TF_FIRST_EMPTY] += (uint64_t)g_tf_empty;
                    if (k < 8) VLOG("texture follow: serial %llu %ux%ux%u format %#x flags %#x: first use a sample, storage %s: tracked from its storage (%llu so far)", (unsigned long long)t->serial,
                                    t->d.width, t->d.height, t->d.depth, t->d.format, t->d.flags, g_tf_empty ? "all zero" : "with data", (unsigned long long)k + 1);
                }
            }
            if (mcopy) {
                // Same-submission or still-in-flight tiled mip copy: initialize directly in cb from the
                // immutable linear staging buffer (never an upload batch that runs before the copy).
                vka_img_barrier(cb, im->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                VkBufferImageCopy regs[VKA_MIP_MAX_LEVELS];
                mip_fill_regions(&mcopy->plan, 0, im->aspect, regs);
                vk.vkCmdCopyBufferToImage(cb, mcopy->stage->buf, im->img, VK_IMAGE_LAYOUT_GENERAL, mcopy->plan.levels, regs);
                vka_barrier(cb);
                mcopy->stage->in_cur_sub = 1;
                im->inited = 1; im->from_mem = 1; im->gw_seen = mcopy->seq; im->mode = ST_FILL;
                if (VKA_ENV("DM_VK_TEX_TRACK", 1) && t->mem && (im->span = nvn_dirty_span(t->mem, t->L.size))) {
                    im->track = 1; im->mode = ST_TRACK; im->stamp = nvn_dirty_now(); nvn_dirty_protect(t->mem, t->L.size); img_edges_take(im);
                }
                g_mip_copy_reuse++;
            } else {
                // Its first content through the upload batch when cb is the replay's (vka_dev.c "Upload batches"): staging that retires on the batch's own completion
                // (a depth / stencil image's zero clear into cb when no pass is open there: ds_here)
                VkCommandBuffer ucb = !ds_here(im, cb) && cb && cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE;
                img_first_use(im, t, ucb ? ucb : cb, mode);
                if (ucb) { vka_up_point(vka_up_cur(ucb)); vka_up_end(); }   // (an upload of many pieces, upload_mt, checks the batch budget only here)
                throttle = ucb != VK_NULL_HANDLE;
            }
        }
    }
    img_touch(im);
    map_put(t->serial, im);
    pthread_mutex_unlock(&g_tmu);
    if (throttle) vka_up_throttle();
    return im;
}
vka_img *vka_tex_acquire(uint64_t serial) {
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); vka_img *im = e ? e->im : NULL; if (im) { im->refs++; im->holds++; } pthread_mutex_unlock(&g_tmu); return im;
}
// References to the live images (at most max), for the replayer's dumps; each dropped with vka_tex_drop. Returns how many were taken
int vka_tex_live_refs(vka_img **out, int max) {
    pthread_mutex_lock(&g_tmu); int n = 0;
    for (int i = 0; i < g_nlive && n < max; i++) { vka_img *im = g_live[i]; im->refs++; im->holds++; out[n++] = im; }
    pthread_mutex_unlock(&g_tmu); return n;
}
// (an image made by its holder, frame generation's outputs, starts with a reference and no hold: its last drop finds holds at 0)
void vka_tex_drop(vka_img *im) {
    if (!im) return;
    pthread_mutex_lock(&g_tmu);
    im_unhold_locked(im);
    unref_locked(im);
    pthread_mutex_unlock(&g_tmu);
}
vka_img *vka_tex_ref(vka_img *im) { if (im) { pthread_mutex_lock(&g_tmu); im->refs++; im->holds++; pthread_mutex_unlock(&g_tmu); } return im; }

VkImageView vka_view(vka_img *im, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t level, uint32_t nlevels, uint32_t layer, uint32_t nlayers, const VkComponentMapping *swz) {
    VkComponentMapping id = {0}; if (!swz) swz = &id;
    pthread_mutex_lock(&g_tmu);
    int listed = fmt == im->f.vk || fmt == im->alt || im->any_fmt; for (int k = 0; k < im->nx; k++) listed |= fmt == im->xfmt[k];
    if (!listed) {   // a format outside the image's format list (img_create): its own format instead; the pair is learned for the images made from now on (Learned view formats)
        int learned = 0;   // (only uncompressed colour formats of one texel size: vl_learn checks the pair)
        if (im->f.kind == 0 && !compressed(&im->f)) { pthread_mutex_lock(&g_vlmu); learned = vl_learn(im->f.vk, fmt, im->w, im->h); pthread_mutex_unlock(&g_vlmu); }
        if (learned)
            VLOG("image VkFormat %d (NVN %#x, %ux%u) asked for a view as VkFormat %d, which its format list does not have: viewed in its own format; learned (images of this format and size made from now on, and in the next runs, take it)", im->f.vk, im->d.format, im->w, im->h, fmt);
        else { static struct { VkFormat a, b; } seen[32]; static int ns; int k = 0;
            while (k < ns && !(seen[k].a == im->f.vk && seen[k].b == fmt)) k++;
            if (k == ns && ns < 32) { seen[ns].a = im->f.vk; seen[ns++].b = fmt;
                VRED("image VkFormat %d (NVN %#x, %ux%u) asked for a view as VkFormat %d, which its format list does not have: viewed in its own format%s", im->f.vk, im->d.format, im->w, im->h, fmt,
                     VKA_ENV("DM_VK_VIEW_LEARN", 1) ? " (an image made before the pair was learned, or the table is full)" : " (DM_VK_VIEW_LEARN=0)"); } }
        fmt = im->f.vk;
    }
    // Moved to the front when found: an image shared by many textures (one storage, many views) has a long list, and the draws ask for the same few views again and again
    for (view_ent **pv = &VIEWS(im), *v; (v = *pv); pv = &v->next)
        if (v->f == fmt && v->t == type && v->asp == asp && v->l0 == level && v->nl == nlevels && v->a0 == layer && v->na == nlayers && !memcmp(&v->swz, swz, sizeof *swz)) {
            if (pv != &VIEWS(im)) { *pv = v->next; v->next = VIEWS(im); VIEWS(im) = v; }
            pthread_mutex_unlock(&g_tmu); return v->v; }
    // A view of an image with storage use in a format without storage support (an sRGB view; the image's own format when its storage use comes from a learned format,
    // img_create_): the view leaves storage out. A view in a format with storage support keeps it (an R32_UINT view bound as a storage image)
    VkImageViewUsageCreateInfo vu = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, .usage = im->usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT};
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && !(feats(fmt) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ? &vu : NULL, .image = im->img, .viewType = type, .format = fmt, .components = *swz, .subresourceRange = {asp, level, nlevels, layer, nlayers}};
    VkImageView view = VK_NULL_HANDLE; VkResult r = vk.vkCreateImageView(V.dev, &ci, NULL, &view);
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("image view of serial %llu format %d type %d levels %u+%u layers %u+%u: %d", (unsigned long long)im->serial, fmt, type, level, nlevels, layer, nlayers, r); }
    else { view_ent *v = malloc(sizeof *v); *v = (view_ent){VIEWS(im), view, fmt, type, asp, level, nlevels, layer, nlayers, *swz}; VIEWS(im) = v; }
    pthread_mutex_unlock(&g_tmu);
    return view;
}

// Guest storage → image: every level and layer deswizzled (block-linear) or copied by rows (LINEAR, pitch d.stride) into scratch memory, then one copy per piece
static void upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes);
// Large block-linear uploads deswizzled on several threads (DM_VK_UPLOAD_MT, live: helper threads, default 3, 0 = on the calling thread only): a texture's pieces (each level
// and layer) are cut into runs of block rows (nvn_deswizzle_rows, at least ~64 KB each) that the helpers and the calling thread take in turn; the copies are recorded after
// all of them, in the same order as before. Only uploads of at least DM_VK_UPLOAD_MT_MIN bytes (default 256 KB): the first uploads of a level's textures came in loading
// frames, 1-93 textures a frame, all deswizzled on the replay thread one after another
typedef struct { const nvn_texdesc *d; const uint8_t *src; uint8_t *dst; size_t pitch; uint32_t lv, ly, y0, y1; _Atomic int *bad; } up_part;   // bad: its piece's flag
// A part is claimed by compare-and-swap on one cursor: the batch's part count in its high word, the next part in its low word (peanuts-native a053e2e1, MIT). With the
// count and the next part apart, a helper that read next = 2 and n = 4 in one batch and stalled could still swap next 2 -> 3 in the next batch of two parts, once that
// batch's own claims had brought next to 2: it then deswizzled part 2 of a two-part array (out of bounds, into a wild scratch span). Claimed together, a stale cursor
// fails its swap. The owner sets parts before it publishes the cursor, and replaces them only after every claimed part is done (done == n); 0 = between batches
static struct { pthread_mutex_t mu; pthread_cond_t cv, done_cv; up_part *parts; _Atomic uint64_t cursor; _Atomic uint32_t done; _Atomic int fail; uint64_t gen; int nth; } UP = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER};
static pthread_mutex_t g_up_one = PTHREAD_MUTEX_INITIALIZER;   // one parallel upload at a time (another thread's upload runs on its own thread)
static void up_run(void) {   // take parts until none is left
    for (;;) {
        uint64_t cur = atomic_load(&UP.cursor); uint32_t i = (uint32_t)cur, n = (uint32_t)(cur >> 32);
        if (i >= n) return;
        if (!atomic_compare_exchange_weak(&UP.cursor, &cur, cur + 1)) continue;
        up_part *q = &UP.parts[i];
        if (nvn_deswizzle_rows(q->d, q->lv, q->ly, q->src, q->dst, q->pitch, q->y0, q->y1)) { atomic_store(&UP.fail, 1); atomic_store(q->bad, 1); }
        if (atomic_fetch_add(&UP.done, 1) + 1 == n) { pthread_mutex_lock(&UP.mu); pthread_cond_broadcast(&UP.done_cv); pthread_mutex_unlock(&UP.mu); }
    }
}
static void *up_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk-upload"); vka_host_fp("vk-upload");
    uint64_t seen = 0;
    for (;;) {
        pthread_mutex_lock(&UP.mu); while (UP.gen == seen) pthread_cond_wait(&UP.cv, &UP.mu); seen = UP.gen; pthread_mutex_unlock(&UP.mu);
        up_run();
    }
    return NULL;
}
// 1 = done in parallel (fail: a piece could not be deswizzled); 0 = not here (the caller does it piece by piece)
static int up_parallel(up_part *p, uint32_t n, int *fail) {
    int want = VKA_ENV("DM_VK_UPLOAD_MT", 3); if (want <= 0 || n < 2) return 0;
    if (want > 6) want = 6;
    if (pthread_mutex_trylock(&g_up_one)) return 0;
    while (UP.nth < want) { pthread_t th; if (pthread_create(&th, NULL, up_main, NULL)) break; pthread_detach(th); UP.nth++; }
    if (!UP.nth) { pthread_mutex_unlock(&g_up_one); return 0; }
    pthread_mutex_lock(&UP.mu);
    atomic_store(&UP.fail, 0); atomic_store(&UP.done, 0); UP.parts = p; atomic_store(&UP.cursor, (uint64_t)n << 32); UP.gen++;
    pthread_cond_broadcast(&UP.cv);
    pthread_mutex_unlock(&UP.mu);
    up_run();   // this thread takes parts too
    pthread_mutex_lock(&UP.mu); while (atomic_load(&UP.done) < n) pthread_cond_wait(&UP.done_cv, &UP.mu); atomic_store(&UP.cursor, 0); pthread_mutex_unlock(&UP.mu);
    *fail = atomic_load(&UP.fail);
    pthread_mutex_unlock(&g_up_one);
    return 1;
}
// The block-linear pieces of a texture of at least DM_VK_UPLOAD_MT_MIN bytes, deswizzled in parallel into their scratch spans and copied; 0 = not taken (the serial path does it)
static int upload_mt(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D;
    if (vka_nan_on() || (d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) || f->kind >= 3) return 0;
    uint64_t total = 0; uint32_t npieces = im->levels * im->layers;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        total += (uint64_t)((w + f->bw - 1) / f->bw) * f->bpb * ((h + f->bh - 1) / f->bh) * z * im->layers;
    }
    int minb = VKA_ENV("DM_VK_UPLOAD_MT_MIN", 256 << 10);
    if (total < (uint64_t)(minb > 0 ? minb : 1) || npieces > 4096 || VKA_ENV("DM_VK_UPLOAD_MT", 3) <= 0) return 0;
    typedef struct { vka_span s; uint32_t lv, ly, w, h, z, bx, by; size_t pitch; _Atomic int bad; } piece_t;
    piece_t *pc = malloc(npieces * sizeof *pc); up_part *parts = NULL; uint32_t np = 0, cap = 0;
    if (!pc) return 0;
    uint32_t k = 0;
    for (uint32_t lv = 0; lv < im->levels; lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb, piece = pitch * by * z;
        int rows = nvn_deswizzle_block_rows(d, lv + im->base);   // (image level lv is texture level lv + base: a soft texture's finest levels are left out)
        if (rows < 0 || (uint32_t)rows != by) { free(pc); free(parts); return 0; }   // (a shape the serial path reports)
        for (uint32_t ly = 0; ly < im->layers; ly++, k++) {
            piece_t *q = &pc[k]; *q = (piece_t){{0}, lv, ly, w, h, z, bx, by, pitch, 0};
            if (f->dec) { q->s = (vka_span){0}; if (!(q->s.ptr = malloc(piece))) goto cut; }   // (decoded from heap memory: bc_copy)
            else if (!vka_scratch(piece, vka_t2t_scratch_align(f->bpb), &q->s)) goto cut;   // (no scratch: as the serial path, the pieces before it are uploaded)
            // Runs of block rows of at least ~64 KB (all slices of a 3D level in each)
            uint32_t per = (uint32_t)((65536 + pitch * z - 1) / (pitch * z)); if (!per) per = 1;
            for (uint32_t y = 0; y < by; y += per) {
                if (np == cap) { cap = cap ? cap * 2 : 64; up_part *n2 = realloc(parts, cap * sizeof *parts); if (!n2) { free(pc); free(parts); return 0; } parts = n2; }
                parts[np++] = (up_part){d, t->mem, q->s.ptr, pitch, lv + im->base, ly, y, y + per < by ? y + per : by, &q->bad};   // (deswizzled from texture level lv + base)
            }
        }
    }
cut:;
    int fail = 0;
    if (!up_parallel(parts, np, &fail)) { for (uint32_t i = 0; i < np; i++) if (nvn_deswizzle_rows(parts[i].d, parts[i].lv, parts[i].ly, parts[i].src, parts[i].dst, parts[i].pitch, parts[i].y0, parts[i].y1)) { fail = 1; *parts[i].bad = 1; } }
    free(parts);
    // A piece that could not be deswizzled ends the upload there, as on the serial path: the pieces before it are copied, it and those after it are not
    if (fail) VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target);
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < k; i++) {
        piece_t *q = &pc[i];
        if (atomic_load(&q->bad)) break;
        VkBufferImageCopy c = {q->s.off, q->bx * f->bw, q->by * f->bh, {im->aspect, q->lv, q->ly, 1}, {0, 0, 0}, {q->w, q->h, q->z}};
        if (f->dec) bc_copy(cb, im, q->s.ptr, q->pitch, q->bx, q->by, q->z, q->lv, q->ly, 0, 0, 0, q->w, q->h);
        else vk.vkCmdCopyBufferToImage(cb, q->s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        bytes += q->pitch * q->by * q->z;
    }
    vka_up_copies(cb, k);   // (the caller's vka_up_point checks the batch's budgets once, after the whole image)
    if (f->dec) for (uint32_t i = 0; i < k; i++) free(pc[i].s.ptr);
    free(pc);
    *nbytes = bytes;
    return 1;
}
static int img_own(vka_img *im, VkCommandBuffer cb);
static void upload(vka_img *im, const tex_t *t, VkCommandBuffer cb) {   // (callers hold g_tmu)
    // Dirty tracking can re-upload an image that no draw has used for many frames. The encoder may still have
    // its copy queued: refresh lifetime before recording, so allocation-time pruning cannot destroy its VkImage.
    img_touch(im);
    if (im->m.z) img_own(im, cb);   // a CPU write into a zero-shared image's storage (vka_tex_prepare): memory of its own before the upload
    uint64_t t0 = now_ns(), nb = 0; upload_(im, t, cb, &nb);
    atomic_fetch_add_explicit(&g_up_ns, now_ns() - t0, memory_order_relaxed); atomic_fetch_add_explicit(&g_up_bytes, nb, memory_order_relaxed);
}
static void upload_(vka_img *im, const tex_t *t, VkCommandBuffer cb, uint64_t *nbytes) {
    if (!im->vpool && upload_mt(im, t, cb, nbytes)) return;   // (a sparse pool's storage is read through its page table below, never at its address)
    const nvn_texdesc *d = &t->d; const vka_fmt *f = &im->f;
    int linear = d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET), is3d = d->target == NVN_TEXTURE_TARGET_3D;
    if (f->kind >= 3) { VRED_ONCE("depth / stencil textures are not uploaded from guest memory yet (format %#x)", d->format); return; }
    if (linear && (im->levels > 1 || im->layers > 1 || is3d)) { VRED_ONCE("linear texture with levels or layers (format %#x %ux%u): only level 0 uploaded", d->format, d->width, d->height); }
    uint64_t bytes = 0;
    // A sparse pool's texture: gathered from its page table by bands, unmapped ones as zero texels (until 2026-11-03 a copy of its whole range was made first)
    if (im->vpool) { if (!im->vbind) upload_sparse_parts(im, cb, 0, 0, 1, 0); return; }   // (a GPU-written one's content is the GPU's: sparse_bind)
    uint8_t *part = NULL; const uint8_t *src = t->mem;
    for (uint32_t lv = 0; lv < (linear ? 1 : im->levels); lv++) {
        uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, z = is3d ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
        uint32_t bx = (w + f->bw - 1) / f->bw, by = (h + f->bh - 1) / f->bh;
        size_t pitch = (size_t)bx * f->bpb, piece = pitch * by * z;
        for (uint32_t ly = 0; ly < (linear ? 1 : im->layers); ly++) {
            vka_span s = {0};
            if (f->dec) { if (!(s.ptr = malloc(piece))) { free(part); return; } }   // (decoded from heap memory: bc_copy)
            else if (!vka_scratch(piece, vka_t2t_scratch_align(f->bpb), &s)) { free(part); return; }
            if (linear) { size_t st = nvn_tex_linear_stride(d); for (uint32_t y = 0; y < by; y++) memcpy(s.ptr + y * pitch, src + y * st, pitch); }
            // (texture level lv + base into image level lv: a soft texture's finest levels are left out)
            else if (nvn_deswizzle(d, lv + im->base, ly, src, s.ptr, pitch)) { VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)t->serial, d->format, d->target); if (f->dec) free(s.ptr); free(part); return; }
            if (d->format >= 0x79 && d->format <= 0x94 && vka_nan_on()) {   // DM_VK_NANSCAN: all-zero blocks of ASTC textures (an all-zero ASTC block is an error block)
                uint64_t zb = 0, nb = piece / 16; for (uint64_t k = 0; k < nb; k++) if (!mem_any(s.ptr + 16 * k, 16)) zb++;
                const char *dm = getenv("DM_VK_NANSCAN_DUMP"); static _Atomic int nd;   // <format>x<w>: level 0 of such textures written to DM_TEMP (diagnostic, at most 64)
                if (dm && lv == 0 && ly == 0 && (int)strtol(dm, NULL, 16) == d->format && (uint32_t)atoi(strchr(dm, 'x') ? strchr(dm, 'x') + 1 : "0") == im->w && atomic_fetch_add(&nd, 1) < 64) {
                    char fn[512]; snprintf(fn, sizeof fn, "%s/nan-%llu-%#x-%ux%u.blk", getenv("DM_TEMP") ? getenv("DM_TEMP") : "/data/local/tmp", (unsigned long long)t->serial, d->format, w, h);
                    FILE *fo = fopen(fn, "wb"); if (fo) { fwrite(s.ptr, 1, piece, fo); fclose(fo); VLOG("NaN scan: level 0 of serial %llu written to %s", (unsigned long long)t->serial, fn); }
                }
                static _Atomic int nz; if (zb && atomic_fetch_add(&nz, 1) < 64) VLOG("NaN scan: upload of serial %llu format %#x level %u layer %u: %llu of %llu blocks all zero (storage %p)", (unsigned long long)t->serial, d->format, lv, ly, (unsigned long long)zb, (unsigned long long)nb, (const void *)t->mem);
            }
            VkBufferImageCopy c = {s.off, bx * f->bw, by * f->bh, {im->aspect, lv, ly, 1}, {0, 0, 0}, {w, h, z}};
            if (f->dec) { bc_copy(cb, im, s.ptr, pitch, bx, by, z, lv, ly, 0, 0, 0, w, h); free(s.ptr); }
            else vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            bytes += piece;
            if (!(cb = vka_up_point(cb))) { free(part); *nbytes = bytes; return; }
        }
    }
    free(part);
    *nbytes = bytes;
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("texture serial %llu %ux%u format %#x: %llu bytes uploaded from guest memory", (unsigned long long)t->serial, im->w, im->h, d->format, (unsigned long long)bytes);
}

// The object each serial was initialized in (vka_texown.h): a Finalize of a copy of a texture object whose original lives on ends nothing
static nvn_hmap g_tex_own;   // serial -> the texture object nvnTextureInitialize ran on (g_tmu)
static int tex_obj_holds(uintptr_t obj, uint64_t serial) {   // read through the guest's mappings: the game may have freed and unmapped the object
    tex_t seen; dm_guest_read_mapped(&seen, obj, sizeof seen);
    return seen.magic == MAGIC('T', 'E', 'X', 0) && seen.serial == serial;
}
void mtl_tex_init(const tex_t *t) { if (!t || !t->serial) return; pthread_mutex_lock(&g_tmu); vto_own(&g_tex_own, t->serial, t); pthread_mutex_unlock(&g_tmu); }
int mtl_tex_release(tex_t *t) {   // → 0 when the texture lives on (a copy's Finalize), else 1: nvnTextureFinalize drops its CPU-write registration only then
    pthread_mutex_lock(&g_tmu);
    if (!vto_release(&g_tex_own, t->serial, t, tex_obj_holds)) {
        static _Atomic uint64_t n; uint64_t k = atomic_fetch_add(&n, 1) + 1;
        if (k <= 4 || !(k & (k - 1))) VLOG("texture serial %llu: Finalize of a copy of its texture object, the original still holds it: its image stays (%llu so far)", (unsigned long long)t->serial, (unsigned long long)k);
        pthread_mutex_unlock(&g_tmu); return 0;
    }
    smap_ent *e = map_get(t->serial); vka_img *im = e ? e->im : NULL;
    if (e) map_del(t->serial);
    cpuw_take(t->serial, 0); vksm_del(&g_tfcpuw, t->serial);
    if (im) { g_park_ok = 1; unref_locked(im); g_park_ok = 0; }   // (DM_VK_IMG_PARK: the image may wait for a texture object of the same storage and shape)
    pthread_mutex_unlock(&g_tmu);
    return 1;
}
// Linear textures the GPU wrote in this submission. Metal makes a linear texture on the pool buffer, so what the GPU renders there is in guest memory for the CPU to read
// (agl reads small linear render targets back on the CPU, such as a 1x1 R16F one in Donkey Kong Bananza's level); here the image is copied back into the storage
static vka_img **g_wb; static int g_nwb, g_wbcap;
static _Atomic int g_lvo_start;   // an image filled level by level waits to be followed (lvo_scan)
// A linear texture whose GPU writes are copied back into its storage (vka_tex_writeback): one level-free, single-sample colour texture of plain texels
static int img_wb_kind(const vka_img *im) { return (im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) && im->mem && im->samples == 1 && im->f.kind < 3 && im->f.bw == 1; }
static int lin_room(void); static int is_linear(const vka_img *im);   // (Linear textures' diagnostics, below)
void vka_img_written_at(vka_img *im, int lv, const char *file, int line) {
    if (!im) return;
    pthread_mutex_lock(&g_tmu);
    // A zero-shared image must have memory of its own before any write (vka_tex_own at the write's site): this one did not, so every image sharing its memory sees the write
    if (im->m.z) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("zero-shared image serial %llu %ux%u format %#x written at %s:%d without memory of its own (a write path without vka_tex_own): the images that share its memory see the write",
                                                                            (unsigned long long)im->serial, im->w, im->h, im->d.format, file, line); }
    // Written again after a texture of another size was made over its storage (DM_VK_IMG_SUPERSEDE): its content is live again and the only copy, so it is no longer
    // evictable as if it could be uploaded (the mark was never cleared, and an image the game went back to drawing into could be dropped and made again from stale
    // guest storage; idea from Asterwake 58c5fad0 / d75e302c, which retire an image only after a real write over it)
    if (im->superseded) im->superseded = 0;
    if (!im->gpu_owned && im->m.size >= big_min()) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64)   // large images: the first GPU write (DM_VK_BIGIMG_MB)
        VLOG("large image serial %llu %ux%u layers %u format %#x (%.1f MiB): first GPU write at frame %llu (%s:%d), sampled by %u draws before, %u other textures over its storage", (unsigned long long)im->serial,
             im->w, im->h, im->layers, im->d.format, im->m.size / 1048576.0, (unsigned long long)vka_frame(), file, line, im->nsamp, im->novl); }
    if (!im->gpu_owned && is_linear(im) && !(im->lin_seen & 4)) {   // (a linear texture's first GPU write ends the following of its storage: where it came from, once; vka_tex.c lin_note_sample)
        im->lin_seen |= 4;
        if (lin_room()) VLOG("linear texture serial %llu %ux%u format %#x flags %#x: first GPU write at frame %llu (%s:%d), %s: from now on its image is the GPU's content and the CPU's writes into its storage are not uploaded",
                             (unsigned long long)im->serial, im->w, im->h, im->d.format, im->d.flags, (unsigned long long)vka_frame(), file, line, im->track ? "it was tracked" : "it was not tracked");
    }
    if (!im->gpu_owned && !im->lvo && lv >= 0 && (im->lvo = calloc(1, sizeof *im->lvo))) { im->lvo->start = !im->track; if (im->lvo->start) atomic_store(&g_lvo_start, 1); }   // ("Images filled level by level")
    if (im->lvo) vlo_wrote(im->lvo, lv, g_gwseq);
    im->gpu_owned = 1;
    im->gpu_wseq = g_gwseq;
    im->wb_tiled = 0;
    tf_gpu_wrote_locked(im);   // (texture follow: the GPU-written ranges)
    img_touch(im);
    if (im->bc_src) bc_sync_queue_locked(im);
    if ((img_wb_kind(im) || img_tiled_mip_wb_kind(im)) && !im->wb_pending) {
        if (g_nwb == g_wbcap) { g_wbcap = g_wbcap ? 2 * g_wbcap : 32; g_wb = realloc(g_wb, (size_t)g_wbcap * sizeof *g_wb); }
        im->wb_pending = 1; im->refs++; g_wb[g_nwb++] = im;
    }
    pthread_mutex_unlock(&g_tmu);
}
void vka_tex_writeback(VkCommandBuffer cb) {
    struct { uint64_t dst, n; } tb_note[64]; int n_tb = 0;
    pthread_mutex_lock(&g_tmu);
    int any = 0;
    for (int i = 0; i < g_nwb; i++) {
        vka_img *im = g_wb[i]; im->wb_pending = 0;
        if (img_pool_dead(im)) { unref_locked(im); continue; }
        if (img_wb_kind(im)) {
            uint32_t bpb = im->f.bpb, h = im->h; size_t row = nvn_tex_linear_stride(&im->d);
            VkBuffer b; VkDeviceSize o;
            if (row % bpb || !vka_addr((uint64_t)(uintptr_t)im->mem, (uint64_t)row * (h - 1) + (uint64_t)im->w * bpb, &b, &o, NULL) || o % (bpb % 4 ? 4 * bpb : bpb)) {
                VRED_ONCE("linear texture serial %llu (format %#x, row %zu) cannot be copied back into its storage: the CPU reads what it held", (unsigned long long)im->serial, im->d.format, row); unref_locked(im); continue; }
            if (!any) { vka_barrier(cb); any = 1; }
            VkBufferImageCopy c = {o, (uint32_t)(row / bpb), h, {im->aspect, 0, 0, 1}, {0, 0, 0}, {im->w, h, 1}};
            vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &c);
            im->wb_fence = vka_fence_last();   // (the submission this copy is recorded in, as vka_img_written's last_fence: vka_wbfollow.h)
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("linear texture serial %llu %ux%u format %#x: the GPU's content copied back into its storage", (unsigned long long)im->serial, im->w, h, im->d.format);
            unref_locked(im);
            continue;
        }
        // Tracked CPU publication of a GPU-written tiled 2D color mip chain.
        vka_mip_plan plan;
        uint64_t start = (uint64_t)(uintptr_t)im->mem;
        if (!img_tiled_mip_wb_kind(im) || !vka_mip_build_plan(&im->d, &im->L, im->f.bpb, im->f.bw, im->f.bh, im->f.kind, im->f.dec, &plan)) { unref_locked(im); continue; }
        if (img_competing_gpu_writer_locked(im, start, im->L.size) || gw_newer_over_locked(start, im->L.size, im->gpu_wseq)) { unref_locked(im); continue; }
        VkBuffer db; VkDeviceSize dof;
        if (!vka_addr(start, im->L.size, &db, &dof, NULL) || (dof & 3u)) { unref_locked(im); continue; }
        VkDeviceSize salign = V.sb_align > 16 ? V.sb_align : 16;
        vka_span st;
        if (!vka_scratch(plan.staging_size, salign, &st)) { unref_locked(im); continue; }
        if (!any) { vka_barrier(cb); any = 1; }
        img_touch(im);
        VkBufferImageCopy regs[VKA_MIP_MAX_LEVELS];
        mip_fill_regions(&plan, st.off, im->aspect, regs);
        vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, st.buf, plan.levels, regs);
        vka_barrier(cb);
        if (!gobpack_dispatch(cb, &plan, st.buf, st.off, db, dof)) { unref_locked(im); continue; }
        vka_barrier(cb);
        im->wb_fence = vka_fence_last();
        im->wb_tiled = 1;
        if (VKA_ENV("DM_VK_TEX_TRACK", 1)) {
            if (!im->span) im->span = nvn_dirty_span(im->mem, im->L.size);
            if (im->span) { im->track = 1; im->stamp = nvn_dirty_now(); nvn_dirty_protect(im->mem, im->L.size); img_edges_take(im); }
        }
        uint64_t seq = gw_add_locked(GW_OPAQUE, start, im->L.size, 0, 0, NULL, 0);
        im->gw_seen = seq;
        for (int j = 0; j < g_nlive; j++) {
            vka_img *o = g_live[j];
            if (o != im && !o->gpu_owned && o->mem && !o->vpool && !img_pool_dead(o) &&
                vka_mip_range_overlaps((uint64_t)(uintptr_t)o->mem, o->L.size, start, im->L.size))
                o->from_mem = 1;
        }
        if (n_tb < 64) { tb_note[n_tb].dst = start; tb_note[n_tb].n = im->L.size; n_tb++; }
        uint64_t k = ++g_mip_wb_n;
        if (k <= 8 || !(k & (k - 1)))
            VLOG("tiled mip writeback: serial %llu %ux%u format %#x levels %u (%#llx + %#llx): published to guest storage (%llu so far)",
                 (unsigned long long)im->serial, im->w, im->h, im->d.format, im->levels,
                 (unsigned long long)start, (unsigned long long)im->L.size, (unsigned long long)k);
        unref_locked(im);
    }
    g_nwb = 0;
    pthread_mutex_unlock(&g_tmu);
    for (int i = 0; i < n_tb; i++) vka_tbuf_wrote(tb_note[i].dst, tb_note[i].n);
}
int mtl_tex_gpu_owned(uint64_t serial) {   // hle_nvn.c nvn_ft_poll: the GPU has written the image (render target, copy or clear destination)
    pthread_mutex_lock(&g_tmu); smap_ent *e = map_get(serial); int r = e && e->im && e->im->gpu_owned; pthread_mutex_unlock(&g_tmu); return r;
}
unsigned mtl_cpu_tex_count(void) {   // live images whose content follows their storage
    pthread_mutex_lock(&g_tmu); unsigned n = 0; for (int i = 0; i < g_nlive; i++) n += g_live[i]->track && !g_live[i]->gpu_owned; pthread_mutex_unlock(&g_tmu); return n;
}
void mtl_pkg_stats(uint64_t *uploads, uint64_t *reuploads) { if (uploads) *uploads = g_st_up[ST_TRACK] + g_st_up[ST_FILL] + g_st_up[ST_SPARSE]; if (reuploads) *reuploads = g_reup; }
// The CPU wrote the texture's storage: uploaded at its first use, or again at the next submission unless the GPU has written it since (then the GPU's content wins)
static uint64_t *g_redo; static int g_nredo, g_redocap;
static void redo_locked(vka_img *im, uint64_t serial) {   // caller holds g_tmu: im uploaded again at the next prepare, then followed (unless the GPU wrote it)
    int wb_ok = (img_wb_kind(im) || im->wb_tiled) && VKA_ENV("DM_VK_WB_FOLLOW", 1) != 0;
    if (!wbf_follows(im->gpu_owned, wb_ok, im->wb_pending, im->wb_fence, vka_done()) || im->cpu_dirty) return;
    im->cpu_dirty = 1;
    if (g_nredo == g_redocap) { g_redocap = g_redocap ? g_redocap * 2 : 64; g_redo = realloc(g_redo, (size_t)g_redocap * sizeof *g_redo); }
    g_redo[g_nredo++] = serial;
}
void mtl_tex_cpu_written(const tex_t *t) {
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial);
    if (!e) { cpuw_take(t->serial, 1); tf_mark_mode0(t->serial); }   // (texture follow: a mark of mode 0's own, no longer the rule's alone)
    else if (e->im) { tf_img_mode0(e->im); redo_locked(e->im, t->serial); }
    pthread_mutex_unlock(&g_tmu);
}
// ---------- WriteTexels region copies (Banana Native 818f6317 / 3ea0031f / 65b10898 / 62b528df, 2026-11-09; dd29c702 / 0455ee9d, #922, 2026-12-10; MIT) ----------
// write_texels (hle_nvn.c) writes a 2D region into the storage by block-linear address and hands the region's texels here (mtl_tex_write_region). Before, it marked the
// whole texture CPU-written: the next prepare deswizzled and uploaded all of it, and a game that updates a large atlas a tile at a time paid for the atlas at every update
// (Splatoon Raiders' 8192x8192 atlas, 85.3 MiB with its levels: texture prepare 80-165 ms a frame, 5-11 fps, in Banana Native's measurement; 0.6 ms with region copies).
// Now the region is queued as it was written (its rows packed, one entry per layer) and copied straight into the image at the next prepare (reg_drain), right after the
// whole-image uploads of g_redo: vkCmdCopyBufferToImage of the raw blocks, or through bc_copy for a BC image decoded on the CPU. A GPU-written image takes the region too
// (dd29c702: an explicit write names its texels; the GPU's content around them stays), where the whole-image path dropped the write. The first region write into a texture
// whose pages were tracked uploads it whole once more (the storage holds this write and any store not uploaded yet) and stops tracking it (wt, 62b528df: tracking an atlas the
// game updates through WriteTexels write-protected the pool memory around it, 57,045 faults and 65-79 ms against 6,450 and 1.2 ms untracked, Banana's numbers); from then on
// its content follows WriteTexels, and a plain CPU store into it is not followed unless flushed through a registered range (hle_nvn.c ft_flush). Where the image does not hold
// the region as the storage does (vktr_plan): a soft texture's left-out level is skipped (the storage holds it; soft_whole reads it when a copy names that level), and anything
// else falls back to the whole-image re-upload. Images moved by the drain of memory blocks (img_move) or made whole (soft_whole) are the same vka_img, swapped in place: an
// entry keeps its texture level and maps it to the image's at the copy. DM_VK_TEX_REGION=0 (live) marks the whole texture again
typedef struct { vka_img *im; vktr_reg r; uint8_t *data; size_t size, row; uint32_t tries; uint8_t gone, copied, kept; } reg_write;   // r: one layer (nlayers 1)
static reg_write *g_rw; static int g_nrw, g_rwcap;
enum { RWQ_QUEUED, RWQ_COPIED, RWQ_SKIPPED, RWQ_WHOLE, RWQ_GONE, RWQ_RETRY, RWQ_N };
static uint64_t g_rw_n[RWQ_N], g_rw_bytes;   // (under g_tmu) region writes: queued, copied, skipped (a soft texture's left-out level), whole re-uploads instead, dropped behind a
                                            // whole upload, staging retries; bytes copied
static int rw_direct(const vka_img *im) {   // the image takes the storage's raw blocks: not sparse, zero-shared, depth / stencil, multisample, 3D or linear
    const nvn_texdesc *d = &im->d;
    return im->img && !im->vpool && !im->vtrack && !im->vbind && !im->rs && !(im->base && !im->soft) && !im->m.z && im->f.kind < 3 && im->samples <= 1 && im->depth <= 1 &&
           d->target != NVN_TEXTURE_TARGET_3D && !(d->flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET));
}
static int rw_plan(const vka_img *im, const vktr_reg *r, uint32_t *il) {
    if (!rw_direct(im)) return VKTR_WHOLE;
    vktr_img m = {im->base, im->levels, im->layers, im->w, im->h, im->f.bw, im->f.bh, im->soft};
    return vktr_plan(&m, r, il);
}
static void rw_line(const char *what) {   // (caller holds g_tmu)
    VLOG("WriteTexels region copies: %llu queued, %llu copied (%.1f MiB), %llu skipped (a soft texture's left-out level), %llu whole re-uploads instead, %llu dropped behind a whole upload, %llu staging retries (%s; DM_VK_TEX_REGION=0 re-uploads whole)",
         (unsigned long long)g_rw_n[RWQ_QUEUED], (unsigned long long)g_rw_n[RWQ_COPIED], g_rw_bytes / 1048576.0, (unsigned long long)g_rw_n[RWQ_SKIPPED], (unsigned long long)g_rw_n[RWQ_WHOLE],
         (unsigned long long)g_rw_n[RWQ_GONE], (unsigned long long)g_rw_n[RWQ_RETRY], what);
}
static void rw_whole(vka_img *im, const char *why) {   // (caller holds g_tmu) the storage holds the write: the whole image again at the next prepare, or lost on GPU content
    g_rw_n[RWQ_WHOLE]++;
    if (!im->gpu_owned) { redo_locked(im, im->serial); return; }
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8)
        VRED("WriteTexels into GPU-written texture serial %llu %ux%u format %#x: %s, the write is not in its image", (unsigned long long)im->serial, im->w, im->h, im->d.format, why);
}
void mtl_tex_write_region(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img) {
    if (!t || !r || !src) return;
    if (!VKA_ENV("DM_VK_TEX_REGION", 1)) { mtl_tex_cpu_written(t); return; }
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial); vka_img *im = e ? e->im : NULL;
    if (!e) { cpuw_take(t->serial, 1); tf_mark_mode0(t->serial); pthread_mutex_unlock(&g_tmu); return; }   // no image yet: its first use uploads the storage (mtl_tex_cpu_written)
    if (!im || im->pdead) { pthread_mutex_unlock(&g_tmu); return; }   // (pdead alone on the game's thread, as mtl_tex_cpu_written: reg_drain checks the pool again)
    tf_img_mode0(im);   // (a write of mode 0's own, as mtl_tex_cpu_written)
    int nz = r->depth ? r->depth : 1;
    vktr_reg g = {level, layer0 + (uint32_t)r->zoffset, (uint32_t)nz, r->xoffset, r->yoffset, (uint32_t)r->width, (uint32_t)r->height};
    uint32_t il; int plan = rw_plan(im, &g, &il);
    if (plan == VKTR_SKIP) { g_rw_n[RWQ_SKIPPED]++; pthread_mutex_unlock(&g_tmu); return; }
    if (plan == VKTR_WHOLE) { rw_whole(im, "a region its image cannot take as raw blocks"); pthread_mutex_unlock(&g_tmu); return; }
    if (!im->gpu_owned && !im->wt) {
        im->wt = 1;
        if (im->track || im->mode == ST_TRACK) {   // tracked until now: whole once more (this write and any store not uploaded yet), then followed through WriteTexels alone
            im->track = 0; im->mode = ST_FILL;
            redo_locked(im, im->serial); g_rw_n[RWQ_WHOLE]++;
            pthread_mutex_unlock(&g_tmu); return;
        }
    }
    const vka_fmt *f = &im->f;
    size_t rb = (size_t)((g.w + f->bw - 1) / f->bw) * f->bpb, rows = (g.h + f->bh - 1) / f->bh, slice = rb * rows, srow = row ? row : rb, simg = img ? img : srow * rows;
    for (int z = 0; z < nz; z++) {
        uint8_t *data = malloc(slice);
        if (!data) { rw_whole(im, "no memory for the region"); break; }   // (the slices queued before it are copied first, then the whole upload follows)
        for (size_t y = 0; y < rows; y++) memcpy(data + y * rb, src + (size_t)z * simg + y * srow, rb);
        if (g_nrw == g_rwcap) { int c = g_rwcap ? g_rwcap * 2 : 32; reg_write *n = realloc(g_rw, (size_t)c * sizeof *n); if (!n) { free(data); rw_whole(im, "no memory for the queue"); break; } g_rw = n; g_rwcap = c; }
        reg_write *w = &g_rw[g_nrw++];
        *w = (reg_write){im, g, data, slice, rb, 0, 0, 0, 0};
        w->r.layer = g.layer + (uint32_t)z; w->r.nlayers = 1;
        im->refs++;   // (dropped once copied or dropped: reg_drain)
        g_rw_n[RWQ_QUEUED]++;
    }
    pthread_mutex_unlock(&g_tmu);
}
static void reg_gone_locked(vka_img *im) {   // im was uploaded whole from its storage in this prepare, after every queued write: its entries are done
    for (int i = 0; i < g_nrw; i++) if (g_rw[i].im == im && !g_rw[i].gone && !g_rw[i].copied) { g_rw[i].gone = 1; g_rw[i].kept = 0; g_rw_n[RWQ_GONE]++; }
}
// The queued region writes into their images (vka_tex_prepare, after the whole-image uploads of g_redo; n_up of those were recorded). Caller holds g_tmu and nvn_pool_use; no
// render pass open in cb. Two copies over the same texels of one image are separated by a barrier (3ea0031f). A copy that finds no staging: a texture uploaded from its
// storage is re-uploaded whole at the next prepare instead (its later entries dropped); a GPU-written image keeps it and its later entries queued, in order, for the next
// prepare (0455ee9d), and drops them after 120 tries
static void reg_drain(VkCommandBuffer cb, int n_up) {
    if (!g_nrw) return;
    if (n_up) vka_barrier(cb);   // (the whole-image uploads above before the region copies, which may write the same texels)
    int any = 0;
    for (int i = 0; i < g_nrw; i++) {
        reg_write *w = &g_rw[i]; vka_img *im = w->im;
        int hold = 0; for (int j = 0; j < i && !hold; j++) hold = g_rw[j].kept && g_rw[j].im == im;   // (an earlier write of its image waits: this one waits behind it)
        if (hold) { w->kept = 1; continue; }
        if (w->gone || img_pool_dead(im)) continue;
        uint32_t il; int plan = rw_plan(im, &w->r, &il);   // (again: the image may have been made whole, or moved, since)
        if (plan == VKTR_SKIP) { g_rw_n[RWQ_SKIPPED]++; continue; }
        if (plan == VKTR_WHOLE) { rw_whole(im, "its image changed since the write"); if (!im->gpu_owned) reg_gone_locked(im); continue; }
        for (int j = 0; j < i; j++) if (g_rw[j].copied && g_rw[j].im == im && vktr_overlap(&g_rw[j].r, &w->r)) { vka_barrier(cb); break; }
        const vka_fmt *f = &im->f; uint32_t bx = (w->r.w + f->bw - 1) / f->bw, by = (w->r.h + f->bh - 1) / f->bh; int ok;
        if (f->dec) ok = bc_copy(cb, im, w->data, w->row, bx, by, 1, il, w->r.layer, w->r.x, w->r.y, 0, w->r.w, w->r.h);   // (decoded from heap memory)
        else {
            vka_span s; ok = vka_scratch(w->size, vka_t2t_scratch_align(f->bpb), &s);
            if (ok) {
                memcpy(s.ptr, w->data, w->size);
                VkBufferImageCopy c = {s.off, 0, 0, {im->aspect, il, w->r.layer, 1}, {w->r.x, w->r.y, 0}, {w->r.w, w->r.h, 1}};
                vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            }
        }
        if (ok) {
            w->copied = 1; any = 1; g_rw_n[RWQ_COPIED]++; g_rw_bytes += w->size; img_touch(im);
            atomic_fetch_add_explicit(&g_up_bytes, w->size, memory_order_relaxed); g_reup++;
            uint64_t k = g_rw_n[RWQ_COPIED];
            if (k <= 8) VLOG("WriteTexels region copied: texture serial %llu %ux%u format %#x, %ux%u at (%d, %d), texture level %u layer %u (%zu bytes)", (unsigned long long)im->serial,
                             im->w, im->h, im->d.format, w->r.w, w->r.h, w->r.x, w->r.y, w->r.level, w->r.layer, w->size);
            if (k >= 64 && !(k & (k - 1))) rw_line("at a power of two of the copies");
            continue;
        }
        g_rw_n[RWQ_RETRY]++;
        if (!im->gpu_owned) { rw_whole(im, "no staging"); reg_gone_locked(im); continue; }
        if (++w->tries <= 120) { w->kept = 1; VRED_ONCE("WriteTexels: no staging memory for a region copy into a GPU-written image: kept for the next submission, in order"); continue; }
        static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("WriteTexels into GPU-written texture serial %llu: no staging for 120 submissions, the write is dropped", (unsigned long long)im->serial);
    }
    if (any) vka_barrier(cb);   // (the copies before anything that reads the images)
    int k = 0;
    for (int i = 0; i < g_nrw; i++) {
        reg_write *w = &g_rw[i];
        if (w->kept) { w->kept = 0; w->copied = 0; g_rw[k++] = *w; continue; }
        free(w->data); unref_locked(w->im);
    }
    g_nrw = k;
}
// Texture follow (vka_texfollow.h; Peanuts Native 513d1579 / 3476a783, MIT): a flush over a registered texture (hle_nvn.c ft_flush, with no tex_flush_upload in force). As
// mtl_tex_cpu_written, except that a texture whose image is GPU content, or over whose storage a GPU-written image lies, is left as it is: the flush published CPU bytes beside
// it, not its content. An image mode 0 tracks already stays mode 0's (vka_tf_flush_takes)
void mtl_tex_flushed(const tex_t *t) {
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = map_get(t->serial); vka_img *im = e ? e->im : NULL;
    const char *why = NULL;
    if (im && im->gpu_owned) why = "its image is GPU content";
    else if (gpu_image_over(t->mem)) why = "a GPU-written image starts at its storage";   // (another image: its own is not GPU content here)
    else if (tf_gpu_over(t->mem, t->L.size, im)) why = "a GPU-written image lies over its storage";
    if (why) {
        uint64_t k = g_tf_n[VKA_TF_FLUSH_GPU]++;
        if (k < 8) VLOG("texture follow: serial %llu %ux%u format %#x flushed by the CPU, not uploaded: %s (%llu so far)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, why, (unsigned long long)k + 1);
    } else if (!e) {   // (a mark mode 0 already made stays mode 0's: not the rule's alone)
        if (!vksm_get(&g_cpuw, t->serial)) { cpuw_take(t->serial, 1); vksm_put(&g_tfcpuw, t->serial, NULL); }
        g_tf_n[VKA_TF_FLUSH_NEW]++;
    } else if (im) {
        if (vka_tf_flush_takes(im->track) && !im->cpu_dirty) im->tf = 1;   // (a re-upload mode 0 already asked for stays mode 0's)
        redo_locked(im, t->serial);
        uint64_t k = g_tf_n[VKA_TF_FLUSH_REDO]++;
        if (k < 8) VLOG("texture follow: serial %llu %ux%u format %#x flushed by the CPU after its first use: uploaded again, then follows its storage (%llu so far)", (unsigned long long)t->serial, t->d.width, t->d.height, t->d.format, (unsigned long long)k + 1);
    }
    pthread_mutex_unlock(&g_tmu);
}
// Texture follow's counters (vka_texfollow.h VKA_TF_*), cumulative: the frame table's @tf_* columns (hle_nvn.c) and the line below
_Static_assert(VKA_TF_N == NVN_TF_N, "nvn_obj.h NVN_TF_N counts the VKA_TF_* decisions");
void nvn_tex_follow_counts(uint64_t *c) { pthread_mutex_lock(&g_tmu); memcpy(c, g_tf_n, sizeof g_tf_n); pthread_mutex_unlock(&g_tmu); }
// One line per summary window (hle_nvn.c tsummary) while the rule is on or a profile key is: the decisions per frame, with the costs they bring (the dirty tracker's write
// faults and mprotect work, upload bytes), so the A/B arms (a key in force, DM_VK_TEX_FOLLOW=2 with the key ignored, 0 the keys alone) compare line by line
void vka_tex_follow_line(unsigned long long frame) {
    int m = nvn_tex_follow(), kf = DM_GAME_TEX_FLUSH_UPLOAD != 0, kd = DM_GAME_TEX_DIRTY_UPLOAD != 0;
    if (!m && !kf && !kd) return;
    static uint64_t pc[VKA_TF_N], pfa, pmc, pmp, pmn, pub, pfm; static unsigned long long pf;
    uint64_t c[VKA_TF_N], fa, pr, mc, mp, mn, ub = mtl_upload_bytes(), fl = 0, fm = 0; int ngw, ntrk = 0, ntf = 0;
    nvn_dirty_stats(&fa, &pr); nvn_dirty_mp_stats(&mc, &mp, &mn); nvn_ft_stats(&fl, &fm);
    pthread_mutex_lock(&g_tmu);
    memcpy(c, g_tf_n, sizeof c); ngw = g_tfgw.n;
    for (int i = 0; i < g_nlive; i++) if (g_live[i]->track && !g_live[i]->gpu_owned) { ntrk++; ntf += g_live[i]->tf; }
    pthread_mutex_unlock(&g_tmu);
    if (pf && frame > pf) {
        double nf = (double)(frame - pf);
        #define D(i) ((c[i] - pc[i]) / nf)
        VLOG("texture follow up to frame %llu: mode %d (profile keys flush %d dirty %d, in force %d / %d); per frame: first uses tracked %.2f by a key, %.2f by the rule (%.2f empty), declined over GPU content %.2f; "
            "flushes marked %.2f (registered %llu; rule: before first use %.2f, after %.2f, declined %.2f); rule re-uploads %.2f, declined after a GPU write %.2f; write faults %.1f, mprotect calls %.1f pages %.1f ms %.3f; uploads %.2f MB; "
            "tracked images %d (%d by the rule), GPU-written ranges %d",
            frame, m, kf, kd, vka_tf_key(m, kf), vka_tf_key(m, kd), D(VKA_TF_FIRST_KEY), D(VKA_TF_FIRST), D(VKA_TF_FIRST_EMPTY), D(VKA_TF_FIRST_GPU),
            (fm - pfm) / nf, (unsigned long long)fl, D(VKA_TF_FLUSH_NEW), D(VKA_TF_FLUSH_REDO), D(VKA_TF_FLUSH_GPU), D(VKA_TF_REUP), D(VKA_TF_SKIP_GPU),
            (fa - pfa) / nf, (mc - pmc) / nf, (mp - pmp) / nf, (mn - pmn) / 1e6 / nf, (ub - pub) / 1048576.0 / nf, ntrk, ntf, ngw);
        #undef D
    }
    memcpy(pc, c, sizeof pc); pfa = fa; pmc = mc; pmp = mp; pmn = mn; pub = ub; pfm = fm; pf = frame;
}

// ---------- Descriptor tables ----------
// One update-after-bind set: binding 0 the texture pool (sampled images, up to 2^20), 1 the sampler pool (up to 4096), 2 images (storage). A registration writes its slot at the next
// submission. Nothing draws yet, so no command buffer holds the set while it is written
static samp_par *g_sreg; static int g_nsreg;
// NVN's reserved sampler of pool slot 0 (vka.h VKA_SAMP_ZERO): linear min / mag, no mipmaps, clamp to edge on all axes, LOD 0..15
static const samp_par g_samp_zero = {.minf = NVN_MIN_FILTER_LINEAR, .magf = NVN_MAG_FILTER_LINEAR, .ws = NVN_WRAP_MODE_CLAMP_TO_EDGE, .wt = NVN_WRAP_MODE_CLAMP_TO_EDGE,
                                     .wr = NVN_WRAP_MODE_CLAMP_TO_EDGE, .lod_max = 15.0f};
static int *g_sdirty; static int g_nsd, g_sdcap;
static uint8_t *g_sdflag;
static VkDescriptorSetLayout g_dsl; static VkDescriptorPool g_dpool; static VkDescriptorSet g_set;
static uint32_t g_ntex_slots, g_nsamp_slots, g_nimg_slots;
typedef struct { samp_par p; int iv; VkSampler s; } samp_ent; static samp_ent *g_samp; static int g_nsamp;
static VkSampler (*g_sres)[3]; static int g_nsres;   // the sampler of each registered ID ([1]: its integer view twin, [2]: its twin for unfilterable float views), found once per registration (sampler_of searches every distinct sampler)
// The view a slot with no image gets: VK_NULL_HANDLE, the null descriptor (robustness2 nullDescriptor, vka_dev.c V.null_desc; a read returns zero). vka_tex_prepare writes
// it only with the pool reads reported (slot_write_keep); otherwise such a write is dropped, as before (the slot keeps what it held)
static VkImageView g_null_view;

// ---------- Texture pool reads (DM_VK_POOL_FB) ----------
// Ported from Banana Native v0.2.9 / v0.3.11 (eden/v0.3.11 vka_tex.c "Texture pool reads"; docs/reference/rendering.md there: "Textures read only through the pool were
// never made" and "Texture pool reads report nothing on Qualcomm's driver"). A shader whose texture handle the translator could not trace to a slot reads the pool (set 1
// binding 0) at an ID the host never sees: agl / gsys lit materials read their lightmaps from handles in material records in a storage buffer (Ocarina of Time's walls in
// Link's house). Until this port write_tex made an image for every registered texture and the prune kept every image a live slot names: at Link's house door 6,022 images,
// 3,436 MiB (POCO F7 Ultra, Qualcomm 891.14), the state upstream measured at 3.0-3.7 GiB against about 1.6 GiB with this feedback, and lmkd kills on 12-16 GB phones.
// Here the GPU reports the IDs it reads: every library module made carries vka_spv_pool_fb's code (vka_shader.c hook), which sets bit id of a 2^20-bit bitmap (set
// VKA_POOL_FB_SET binding VKA_POOL_FB_BINDING, a set of its own) before each pool read. Each submission with a draw or dispatch that reads the pool (vka_draw.c bind_sets:
// draws, dispatches and the task / mesh fallback's compute stages and pulling draws alike) ends with the bitmap's first ceil(registered IDs / 8) bytes copied into a
// host-visible ring slot and then, behind a barrier, the bitmap cleared (vka_tex_pfb_commit); the next vka_tex_prepare after that submission's fence takes the slot
// (pfb_consume_locked). An ID read whose slot holds the null view is written again at this submission with its image made (PFB_WANT: write_tex makes it, as a draw's first
// use would); an ID read whose slot names its image stamps that image used (last_frame, last_fence), so the image cache's LRU prune treats pool reads as uses. An image no
// longer read goes as any other (its slot gets the null view; a later read makes it again, one frame of the null view). Such an eviction waits for every submission
// recorded so far (the slot may be read by one in flight, which no stamp shows), not only for the image's own last use. Memory: the bitmap 128 KiB and the ring
// 8 x 128 KiB of host-visible memory, a byte per ID.
// DM_VK_POOL_FB (restart): 1 (default) on, 0 off: the eager slots of before (every registered texture made, every image a live slot names kept), two descriptor sets a
// pipeline, no module rewritten. DM_VK_EAGER_TEX (restart): unset = eager exactly when the feedback is off; 1 = eager with the feedback on too (upstream's 0.2.8), 0 = never.
// DM_VK_POOL_FB_EARLY=0 (restart): no pixel module gets early depth tests. DM_VK_POOL_FB_BLIND_EAGER (default 1; 0 with placeholders, vka_tex_pfb_blind): a library module whose pool reads the rewrite refuses
// (vka_tex_pfb_blind) puts every slot back to eager for the rest of the run, so a texture only that module reads is still made (memory as before the port, logged red);
// 0: upstream's behaviour (that texture reads 0). DM_VK_POOL_FB_DEAD (default 600): that many readbacks with not one bit set do the same (pfb_dead_check_locked: a
// driver that drops the bitmap's stores). Needs null descriptors (the slot of an evicted or unmade image gets one: slot_write_keep) or, without them, placeholders
// (pool_ph: Arm's Mali driver), fragmentStoresAndAtomics and update-after-bind storage buffers beyond set 0's (a vertex-pipeline module also
// vertexPipelineStoresAndAtomics, else it is refused). Idea and bitmap layout after Anka Native's texture-use feedback (MIT, copyright 2026 seedds and 2026 EddizEge)
enum { PFB_BYTES = 1 << 17, PFB_RING = 8, PFB_WANT = 1, PFB_NULL = 2, PFB_MADE = 4 };
static _Atomic int g_pfb = -1;   // -1 not decided; 0 off; 1 on (the bitmap and the ring made)
static _Atomic int g_pfb_eager = -1;   // write_tex makes every slot's image and the prune keeps what live slots name (decided with g_pfb)
static _Atomic int g_pfb_blind_eager, g_pfb_blind_new;   // a module's pool reads report nothing: eager from then on; new: every slot to be written again
static _Atomic int g_pfb_blind_mod;   // the eager state came from a refused module (vka_tex_pfb_blind), not only from the empty-bitmap verdict: it stays for the run
static int g_ph_use;   // (decided with g_pfb) no null descriptors: a slot with no image holds a placeholder (pool_ph)
static _Atomic uint64_t g_ph_n, g_ph_own;   // slot writes of a placeholder; slots whose shape has none (their own image made)
static vka_span g_pfb_map, g_pfb_ring;
static VkDescriptorSetLayout g_pfb_dsl; static VkDescriptorPool g_pfb_dpool; static VkDescriptorSet g_pfb_set;   // the bitmap's set (made in pfb_avail)
static struct { uint64_t fence; uint32_t n; int busy; } g_pfb_r[PFB_RING];   // (under g_tmu)
static _Atomic int g_pfb_any;   // the submission being recorded has a draw or dispatch that reads the pool
static uint64_t g_ahead_b, g_ahead_budget, g_ahead_n, g_ahead_gone, g_ahead_read; static int g_naq;   // ("Pool images ahead of their first read", below)
static uint8_t *g_pfb_st;   // (under g_tmu) per texture ID: PFB_WANT, PFB_NULL (its slot was last written with the null view), PFB_MADE
static uint64_t g_pfb_nrb, g_pfb_skip, g_pfb_hits, g_pfb_wants, g_pfb_made, g_pfb_made_b, g_pfb_again, g_pfb_logged;   // (under g_tmu)
static int pfb_avail(void) {
    int v = atomic_load(&g_pfb);
    if (v >= 0) return v;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if ((v = atomic_load(&g_pfb)) >= 0) { pthread_mutex_unlock(&mu); return v; }
    int want = VKA_ENV("DM_VK_POOL_FB", 1) != 0;
    v = want && V.dev && V.uab;
    if (v && !V.fstores) { VRED("texture pool reads: the device has no fragmentStoresAndAtomics: pool reads are not reported (every registered texture is made, as before)"); v = 0; }
    // An evicted image's slot must stop naming it before the image goes (vka_tex_prune_pressure_locked), and a slot whose image is not made must hold a valid descriptor
    // for a pool read: both take a write of the null descriptor (slot_write_keep), which needs robustness2's nullDescriptor
    // Without them (Arm's Mali driver) such a slot holds a placeholder of its shape instead (pool_ph, "Pool placeholders"); DM_VK_POOL_PH=0: not reported there, as before
    int ph = 0;
    if (v && !V.null_desc) {
        if (VKA_ENV("DM_VK_POOL_PH", 1)) ph = 1;
        else { VRED("texture pool reads: the device has no null descriptors (robustness2 nullDescriptor) and DM_VK_POOL_PH=0: pool reads are not reported (every registered texture is made, as before)"); v = 0; }
    }
    if (v) {
        VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12}; vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
        if (p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers <= DMSH_VK_STAGE_BINDINGS || p12.maxDescriptorSetUpdateAfterBindStorageBuffers <= DMSH_VK_STAGE_BINDINGS) {
            VRED("texture pool reads: %u / %u update-after-bind storage buffers a stage / a layout leave no room beside set 0's: pool reads are not reported",
                 p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers, p12.maxDescriptorSetUpdateAfterBindStorageBuffers); v = 0; }
        else if (V.props.limits.maxBoundDescriptorSets <= VKA_POOL_FB_SET) { VRED("texture pool reads: %u descriptor sets a pipeline: no room for the bitmap's set; pool reads are not reported", V.props.limits.maxBoundDescriptorSets); v = 0; }
    }
    if (v) {
        VkDeviceSize al = V.sb_align > 256 ? V.sb_align : 256;
        uint8_t *st = calloc(1u << 20, 1);
        if (!st || !vka_static(PFB_BYTES, al, &g_pfb_map) || !vka_static((VkDeviceSize)PFB_BYTES * PFB_RING, al, &g_pfb_ring)) { free(st); VRED("texture pool reads: no memory for the bitmap: not reported"); v = 0; }
        else {
            memset(g_pfb_map.ptr, 0, PFB_BYTES); memset(g_pfb_ring.ptr, 0, (size_t)PFB_BYTES * PFB_RING); g_pfb_st = st;
            // The bitmap's set (set VKA_POOL_FB_SET of every pipeline layout), written once: made here, at device init, before any module or pipeline layout
            VkDescriptorSetLayoutBinding fb = {VKA_POOL_FB_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, NULL};
            VkDescriptorSetLayoutCreateInfo fli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &fb};
            VkDescriptorPoolSize fps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
            VkDescriptorPoolCreateInfo fpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &fps};
            VkDescriptorSetAllocateInfo fai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &g_pfb_dsl};
            VkResult r;
            if ((r = vk.vkCreateDescriptorSetLayout(V.dev, &fli, NULL, &g_pfb_dsl)) || (r = vk.vkCreateDescriptorPool(V.dev, &fpi, NULL, &g_pfb_dpool)) ||
                ((fai.descriptorPool = g_pfb_dpool), (r = vk.vkAllocateDescriptorSets(V.dev, &fai, &g_pfb_set)))) {
                VRED("texture pool reads: the bitmap's descriptor set: %d; pool reads are not reported", r); g_pfb_set = VK_NULL_HANDLE; v = 0;
            } else {
                VkDescriptorBufferInfo bi = {g_pfb_map.buf, g_pfb_map.off, PFB_BYTES};
                VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_pfb_set, .dstBinding = VKA_POOL_FB_BINDING, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi};
                vk.vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
            }
        }
    }
    g_ph_use = v && ph;   // (before g_pfb_eager's store: write_tex reads it after tex_eager)
    if (g_ph_use) VLOG("texture pool reads: the device has no null descriptors (robustness2 nullDescriptor): a pool slot with no image holds a 1x1 zero placeholder of its view type "
                       "and class instead (DM_VK_POOL_PH=0: pool reads not reported, every registered texture made, as before)");
    int e = VKA_ENV("DM_VK_EAGER_TEX", -1);
    atomic_store(&g_pfb_eager, e >= 0 ? e != 0 : !v);
    if (v) VLOG("texture pool reads: the GPU reports the texture IDs shaders read through the pool (a bitmap in descriptor set %d); their images are made when read and kept while read%s (DM_VK_POOL_FB=0 off)",
                VKA_POOL_FB_SET, atomic_load(&g_pfb_eager) ? "; every registered texture is made too (DM_VK_EAGER_TEX=1)" : "");
    else VLOG("texture pool reads: not reported (%s): every registered texture's image is made and kept while its pool lives, as before", want ? "the device cannot" : "DM_VK_POOL_FB=0");
    atomic_store(&g_pfb, v);
    pthread_mutex_unlock(&mu);
    return v;
}
static int tex_eager(void) {   // write_tex makes every registered slot's image, and the prune keeps every image a live slot names (the state before the pool reads)
    if (atomic_load_explicit(&g_pfb_eager, memory_order_acquire) < 0) (void)pfb_avail();
    return atomic_load_explicit(&g_pfb_eager, memory_order_relaxed) > 0 || atomic_load_explicit(&g_pfb_blind_eager, memory_order_relaxed);
}
unsigned vka_tex_pfb_flags(void) {
    if (!pfb_avail()) return 0;
    return (V.vstores ? VKA_PFB_VTX_STORES : 0u) | (VKA_ENV("DM_VK_POOL_FB_EARLY", 1) ? VKA_PFB_EARLY : 0u);
}
void vka_tex_pfb_blind(void) {
    // With placeholders (no null descriptors: Arm's Mali driver, which has no vertexPipelineStoresAndAtomics either) the default is to stay off eager: Ocarina of Time has 58
    // vertex modules that read the pool, so its first one would make every registered texture again (the 4.1 GiB of issue #17), and at once. A texture only such a module
    // reads through the pool reads the placeholder's zero unless a reported read made it (open: DroidPlay Core's fragment form for vertex stores is not ported)
    int def = g_ph_use ? 0 : 1;
    if (atomic_load(&g_pfb) > 0 && !VKA_ENV("DM_VK_POOL_FB_BLIND_EAGER", def)) {
        static _Atomic int once;
        if (g_ph_use && !atomic_exchange(&once, 1))
            VRED("texture pool reads: a library module's pool reads cannot be reported (a vertex stage on a device without vertexPipelineStoresAndAtomics); without null descriptors "
                 "the slots stay off eager: a texture only such modules read through the pool reads zero unless another read made it (DM_VK_POOL_FB_BLIND_EAGER=1: eager, as before)");
        return;
    }
    if (atomic_load(&g_pfb) <= 0) return;
    atomic_store(&g_pfb_blind_mod, 1);   // (before the exchange: pfb_live_again_locked never undoes an eager state a refused module asked for)
    if (atomic_exchange(&g_pfb_blind_eager, 1)) return;
    atomic_store(&g_pfb_blind_new, 1);
    VRED("texture pool reads: a library module's pool reads cannot be reported: every registered texture's image is made and kept again from now on (as before the feedback; "
         "memory as then). DM_VK_POOL_FB_BLIND_EAGER=0 keeps the feedback alone (a texture only that module reads through the pool then reads 0)");
}
void vka_tex_pfb_draw(void) { if (atomic_load_explicit(&g_pfb, memory_order_relaxed) > 0) atomic_store_explicit(&g_pfb_any, 1, memory_order_relaxed); }
void vka_tex_pfb_commit(VkCommandBuffer cb, uint64_t fence) {
    if (!cb || atomic_load(&g_pfb) <= 0 || !atomic_exchange(&g_pfb_any, 0)) return;
    pthread_mutex_lock(&g_tmu);
    uint32_t n = (uint32_t)(((uint64_t)g_ntreg + 31) / 32 * 4), k = PFB_RING; if (n > PFB_BYTES) n = PFB_BYTES;
    for (uint32_t i = 0; i < PFB_RING && k == PFB_RING; i++) if (!g_pfb_r[i].busy) k = i;
    if (!n || k == PFB_RING) { g_pfb_skip++; atomic_store(&g_pfb_any, 1); pthread_mutex_unlock(&g_tmu); return; }   // (every slot waiting: the bits stay for the next submission's copy)
    g_pfb_r[k].fence = fence; g_pfb_r[k].n = n; g_pfb_r[k].busy = 1;
    pthread_mutex_unlock(&g_tmu);
    VkMemoryBarrier b0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b0, 0, NULL, 0, NULL);
    VkBufferCopy c = {g_pfb_map.off, g_pfb_ring.off + (VkDeviceSize)k * PFB_BYTES, n}; vk.vkCmdCopyBuffer(cb, g_pfb_map.buf, g_pfb_ring.buf, 1, &c);
    // The fill writes what the copy reads (a write-after-read hazard): without this barrier Vulkan lets the two transfers run in any order
    VkMemoryBarrier bm = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &bm, 0, NULL, 0, NULL);
    vk.vkCmdFillBuffer(cb, g_pfb_map.buf, g_pfb_map.off, PFB_BYTES, 0);
    VkMemoryBarrier b1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b1, 0, NULL, 0, NULL);
}
// Texture ID id was read through the pool (caller holds g_tmu)
static void pfb_hit(int id, uint64_t frame, uint64_t fence) {
    if (id <= 0 || id >= g_ntreg || (uint32_t)id >= g_ntex_slots) return;
    const treg_ent *e = &g_treg[id];
    if (!e->t.serial || e->img || (e->t.pool && e->pgen && nvn_pool_live(e->t.pool, NULL, NULL) != e->pgen)) return;   // (a storage image's ID is another table; a finalized pool's: null)
    g_pfb_hits++;
    if (g_letgo_id && g_letgo_id[id]) {   // (slots_let_go: a read of a slot whose image went; before 2026-12-04 it read a destroyed view)
        g_letgo_id[id] = 0; uint64_t k = ++g_letgo_reads;
        if (k <= 8 || !(k & (k - 1))) VLOG("texture ID %d (serial %llu): a pool read of its slot reported after its image went (%llu so far; DM_VK_SLOT_LETGO: the slot was written again before the image was destroyed, it kept the destroyed view before)",
                                          id, (unsigned long long)e->t.serial, (unsigned long long)k);
    }
    smap_ent *se = map_get(e->t.serial); vka_img *im = se ? se->im : NULL;
    if (se && !im) return;   // (a texture whose format has no image: vka_tex_get gives none again)
    if (im) { if (atomic_load(&im->last_frame) < frame) atomic_store(&im->last_frame, frame); if (atomic_load(&im->last_fence) < fence) atomic_store(&im->last_fence, fence); }
    if (im && !(g_pfb_st[id] & PFB_NULL)) return;   // (its slot names its image)
    if (!(g_pfb_st[id] & PFB_WANT)) { g_pfb_st[id] |= PFB_WANT; g_pfb_wants++; }
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
}
// The bitmap stays empty (pfb_consume_locked): DM_VK_POOL_FB_DEAD (live, default 600: some 10 s of submissions) readbacks of submissions whose shaders read the pool, and not one bit in any of
// them (counted before pfb_hit's filters: an ID of no live registration counts too). Upstream's earlier Qualcomm symptom was exactly this (every readback 0 IDs, every
// module rewritten with none refused: the stores of the bitmap in set 1 were dropped, "Texture pool reads report nothing on Qualcomm's driver" at eden/v0.3.11), and its
// set-2 fix is not confirmed on a phone there. Without a bit nothing makes a texture only the pool reads (walls drawn black), so every slot goes back to eager, as
// vka_tex_pfb_blind does: the memory of before the feedback, never less than it lit. 0: never (the feedback alone, whatever it reports). Caller holds g_tmu
// The verdict can be wrong: a game whose first 600 readbacks come before any draw reads the pool through a reporting module (Resident Evil Requiem on Turnip, 2026-12-28:
// its opening and menus make some 20 submissions a frame, so 600 readbacks are 30 s of them, and the bitmap then filled by the thousands in the first scene). So the
// verdict is undone at the first bit that comes after it (pfb_live_again_locked), unless a refused module asked for the eager state too: the feedback decides again, and
// the images the eager state made are pruned as any image no read uses. No switch: a bit is proof that the GPU writes the bitmap
static uint64_t g_pfb_bits;   // (under g_tmu) bits seen in the readbacks, raw
static int g_pfb_dead;   // (under g_tmu) the empty-bitmap verdict is in force
// The start-up check (vka_tex_pfb_selftest, at device init): instead of guessing from DM_VK_POOL_FB_DEAD empty readbacks, the device is asked once. A pixel shader that does
// what vka_spv_pool_fb's code does before a pool read (selftest/pfb.frag: a load of the bitmap's word and, the bit clear, an atomic OR) is drawn over a 1x1 render area
// with no attachments, once for ID 777 and once for the bitmap's last ID, through a pipeline layout with the replay's sets (set 1 the bindless tables, the bitmap in set
// VKA_POOL_FB_SET); the two words are read back from the bitmap's host-visible memory and cleared. Both bits there: the GPU writes the bitmap, the empty-bitmap verdict is
// never given (a game whose first draws read no pool through a reporting module, Resident Evil Requiem's opening on Turnip, keeps the feedback and its memory). A bit
// missing: the verdict is given at once, before any texture is registered (logged red), and is undone, as before, by the first bit a game's readback brings. The check
// cannot run (a pipeline or a submission refused): the readbacks decide, as before. DM_VK_POOL_FB_SELFTEST=0 (restart): not run
static int g_pfb_proven;   // (set at device init, read under g_tmu) 1 the check saw both bits, -1 it saw a bit missing, 0 not run
static int pfb_selftest_run(char *why, size_t whyn) {   // 1 both bits, 0 a bit missing, -1 not run (why says what failed)
    enum { ID_A = 777, ID_B = (1 << 20) - 1 };
    VkDescriptorSetLayout e = VK_NULL_HANDLE, sets[3]; VkPipelineLayout pl = VK_NULL_HANDLE; VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkPipeline p = VK_NULL_HANDLE; VkCommandPool cp = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence f = VK_NULL_HANDLE; int res = -1, keep = 0; VkResult r;
    uint32_t *w = (uint32_t *)g_pfb_map.ptr;
    w[ID_A >> 5] = 0; w[ID_B >> 5] = 0;
    VkDescriptorSetLayoutCreateInfo eli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    if ((r = vk.vkCreateDescriptorSetLayout(V.dev, &eli, NULL, &e))) { snprintf(why, whyn, "an empty set layout: %d", r); goto out; }
    sets[0] = e; sets[1] = vka_bindless_layout() ? vka_bindless_layout() : e; sets[2] = g_pfb_dsl;
    VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 3, .pSetLayouts = sets, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if ((r = vk.vkCreatePipelineLayout(V.dev, &pli, NULL, &pl))) { snprintf(why, whyn, "the pipeline layout: %d", r); goto out; }
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof SPV_PFB_VERT, .pCode = SPV_PFB_VERT};
    if ((r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &vs))) { snprintf(why, whyn, "the vertex module: %d", r); goto out; }
    mi.codeSize = sizeof SPV_PFB_FRAG; mi.pCode = SPV_PFB_FRAG;
    if ((r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &fs))) { snprintf(why, whyn, "the pixel module: %d", r); goto out; }
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, 1, 1, 0, 1}; VkRect2D sc = {{0, 0}, {1, 1}};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                       .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cbs, .layout = pl};
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { snprintf(why, whyn, "the pipeline: %d", r); goto out; }
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = V.qf};
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if ((r = vk.vkCreateCommandPool(V.dev, &cpi, NULL, &cp)) || ((cai.commandPool = cp), (r = vk.vkAllocateCommandBuffers(V.dev, &cai, &cb)))) { snprintf(why, whyn, "a command buffer: %d", r); cb = VK_NULL_HANDLE; goto out; }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    VkMemoryBarrier b0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &b0, 0, NULL, 0, NULL);
    VkRenderingInfo rdi = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {1, 1}}, .layerCount = 1};
    vk.vkCmdBeginRendering(cb, &rdi);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vk.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, VKA_POOL_FB_SET, 1, &g_pfb_set, 0, NULL);
    uint32_t id = ID_A; vk.vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &id); vk.vkCmdDraw(cb, 3, 1, 0, 0);
    id = ID_B; vk.vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &id); vk.vkCmdDraw(cb, 3, 1, 0, 0);
    vk.vkCmdEndRendering(cb);
    VkMemoryBarrier b1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b1, 0, NULL, 0, NULL);
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if ((r = vk.vkEndCommandBuffer(cb)) || (r = vk.vkCreateFence(V.dev, &fci, NULL, &f))) { snprintf(why, whyn, "the command buffer's end or its fence: %d", r); f = VK_NULL_HANDLE; goto out; }
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    pthread_mutex_lock(&V.qmu); r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, f); pthread_mutex_unlock(&V.qmu);
    if (r) { snprintf(why, whyn, "the submission: %d", r); goto out; }
    if ((r = vk.vkWaitForFences(V.dev, 1, &f, VK_TRUE, 5000000000ull))) { snprintf(why, whyn, "the fence, not reached in 5 s: %d", r); keep = 1; goto out; }   // (the GPU may still use what it names)
    res = (w[ID_A >> 5] >> (ID_A & 31) & 1) && (w[ID_B >> 5] >> (ID_B & 31) & 1);
    if (!res) snprintf(why, whyn, "words %08x and %08x (want bits %d and %d)", w[ID_A >> 5], w[ID_B >> 5], ID_A & 31, ID_B & 31);
    w[ID_A >> 5] = 0; w[ID_B >> 5] = 0;
out:
    if (keep) return res;
    if (f) vk.vkDestroyFence(V.dev, f, NULL);
    if (cp) vk.vkDestroyCommandPool(V.dev, cp, NULL);
    if (p) vk.vkDestroyPipeline(V.dev, p, NULL);
    if (fs) vk.vkDestroyShaderModule(V.dev, fs, NULL);
    if (vs) vk.vkDestroyShaderModule(V.dev, vs, NULL);
    if (pl) vk.vkDestroyPipelineLayout(V.dev, pl, NULL);
    if (e) vk.vkDestroyDescriptorSetLayout(V.dev, e, NULL);
    return res;
}
void vka_tex_pfb_selftest(void) {
    if (atomic_load(&g_pfb) <= 0 || !g_pfb_set || !VKA_ENV("DM_VK_POOL_FB_SELFTEST", 1)) return;
    char why[160] = ""; uint64_t t0 = now_ns();
    int res = pfb_selftest_run(why, sizeof why);
    double ms = (now_ns() - t0) / 1e6;
    if (res < 0) { VRED("texture pool reads: the start-up check of the bitmap could not run (%s): the readbacks decide (DM_VK_POOL_FB_DEAD)", why); return; }
    pthread_mutex_lock(&g_tmu);
    g_pfb_proven = res ? 1 : -1;
    if (!res && !atomic_exchange(&g_pfb_blind_eager, 1)) { g_pfb_dead = 1; atomic_store(&g_pfb_blind_new, 1); }
    pthread_mutex_unlock(&g_tmu);
    if (res) VLOG("texture pool reads: the start-up check saw the GPU write the bitmap (a pixel shader's atomic OR in set %d, %.1f ms): the empty-bitmap verdict is not given on this device "
                  "(DM_VK_POOL_FB_SELFTEST=0: the readbacks decide)", VKA_POOL_FB_SET, ms);
    else VRED("texture pool reads: the start-up check's pixel shader did not write the bitmap (set %d; %s) on this driver (%s, driver version %#x): every registered texture's "
              "image is made and kept (as before the feedback; memory as then) until a bit comes. DM_VK_POOL_FB=0 turns the feedback off", VKA_POOL_FB_SET, why, V.props.deviceName, V.props.driverVersion);
}
static void pfb_dead_check_locked(void) {
    if (g_pfb_proven > 0 || g_pfb_bits || !g_pfb_nrb || atomic_load_explicit(&g_pfb_blind_eager, memory_order_relaxed)) return;   // (proven: the start-up check saw the GPU write it)
    int lim = VKA_ENV("DM_VK_POOL_FB_DEAD", 600);
    if (lim <= 0 || g_pfb_nrb < (uint64_t)lim || atomic_exchange(&g_pfb_blind_eager, 1)) return;
    g_pfb_dead = 1;
    atomic_store(&g_pfb_blind_new, 1);
    VRED("texture pool reads: %llu readbacks of submissions whose shaders read the texture pool, and not one texture ID in them: the GPU does not write the bitmap (descriptor set %d) "
         "on this driver (%s, driver version %#x): every registered texture's image is made and kept again (as before the feedback; memory as then) until a bit comes. "
         "DM_VK_POOL_FB=0 turns the feedback off; DM_VK_POOL_FB_DEAD=0 keeps it alone", (unsigned long long)g_pfb_nrb, VKA_POOL_FB_SET, V.props.deviceName, V.props.driverVersion);
}
// A bit after the empty-bitmap verdict: the GPU writes the bitmap, so the feedback decides again (see above). Caller holds g_tmu
static void pfb_live_again_locked(void) {
    if (!g_pfb_dead || !g_pfb_bits) return;
    g_pfb_dead = 0;
    if (atomic_load(&g_pfb_blind_mod)) return;
    atomic_store(&g_pfb_blind_new, 0); atomic_store(&g_pfb_blind_eager, 0);
    if (atomic_load(&g_pfb_blind_mod)) { atomic_store(&g_pfb_blind_eager, 1); atomic_store(&g_pfb_blind_new, 1); return; }   // (a module refused meanwhile: its eager state stays)
    VLOG("texture pool reads: %llu bits came after the empty-bitmap verdict (readback %llu): the GPU writes the bitmap on this driver; the feedback decides again, and the images "
         "the eager state made go as any image no read uses", (unsigned long long)g_pfb_bits, (unsigned long long)g_pfb_nrb);
}
static void pfb_consume_locked(void) {
    if (atomic_load(&g_pfb) <= 0) return;
    uint64_t done = vka_done(), frame = vka_frame(), fence = vka_fence_last();
    for (int k = 0; k < PFB_RING; k++) {
        if (!g_pfb_r[k].busy || g_pfb_r[k].fence > done) continue;
        const uint32_t *wd = (const uint32_t *)(g_pfb_ring.ptr + (size_t)k * PFB_BYTES);
        // The readback copied out in one memcpy before the scan (after DroidPlay Core c1abc57d, MIT idea): Arm's Mali has no memory type both cached and coherent, so the
        // ring can be uncached host memory, where the scan's 4-byte loads cost ~70 ns each (DroidPlay: 2.3 ms for 33,792 words against 0.33 ms on an Adreno). The slot
        // is not written again until it is reused (its fence is done), so the copy is the readback. DM_VK_POOL_SNAP=0 (live) scans in place, as before
        static uint32_t snap[PFB_BYTES / 4];
        if (g_pfb_r[k].n <= PFB_BYTES && VKA_ENV("DM_VK_POOL_SNAP", 1)) { memcpy(snap, wd, g_pfb_r[k].n & ~3u); wd = snap; }
        for (uint32_t i = 0, nw = g_pfb_r[k].n / 4; i < nw; i++)
            for (uint32_t x = wd[i]; x; x &= x - 1) { g_pfb_bits++; pfb_hit((int)(i * 32 + (uint32_t)__builtin_ctz(x)), frame, fence); }
        g_pfb_r[k].busy = 0; g_pfb_nrb++;
    }
    pfb_live_again_locked();
    pfb_dead_check_locked();
    if (g_pfb_nrb >= g_pfb_logged + 1800 || (g_pfb_nrb && !g_pfb_logged)) {
        g_pfb_logged = g_pfb_nrb;
        char phs[128] = "";
        if (g_ph_use) snprintf(phs, sizeof phs, "; placeholders written to %llu slots, %llu slots of shapes without one made", (unsigned long long)atomic_load(&g_ph_n), (unsigned long long)atomic_load(&g_ph_own));
        VLOG("texture pool reads: %llu readbacks (%llu put off, every slot waiting), %llu bits set in them, %llu IDs read of live registrations, %llu slots made for a read (%llu images made, %.1f MiB, %llu of them for an ID made before: evicted and read again); %llu made ahead of a read (%llu read since, %llu let go unread, %.0f MiB unread now, budget %.0f, %d wait for room or content)%s%s",
             (unsigned long long)g_pfb_nrb, (unsigned long long)g_pfb_skip, (unsigned long long)g_pfb_bits, (unsigned long long)g_pfb_hits, (unsigned long long)g_pfb_wants, (unsigned long long)g_pfb_made, g_pfb_made_b / 1048576.0, (unsigned long long)g_pfb_again,
             (unsigned long long)g_ahead_n, (unsigned long long)g_ahead_read, (unsigned long long)g_ahead_gone, g_ahead_b / 1048576.0, g_ahead_budget / 1048576.0, g_naq,
             tex_eager() ? "; slots eager too" : "", phs);
    }
    if (atomic_exchange(&g_pfb_blind_new, 0))   // (vka_tex_pfb_blind: eager from now on) every registered slot written again, its image made
        for (int id = 1; id < g_ntreg; id++) if (g_treg[id].t.serial) dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
}

static void bindless_init_once(void) {
    static int done; if (done) return; done = 1;
    if (!V.uab) { VRED("no update-after-bind descriptor indexing: the texture and sampler pools have no tables"); return; }
    VkPhysicalDeviceVulkan12Properties p12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12}; vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
#define MIN(a, b) ((a) < (b) ? (a) : (b))
    // Every pipeline layout holds this set beside set 0, whose combined image samplers and storage images count against the same limits: RESERVE of each is left to set 0
    // (a stage's set-0 range is DMSH_VK_STAGE_BINDINGS bindings; 5 graphics stages)
    enum { RESERVE = 5 * DMSH_VK_STAGE_BINDINGS };
#define HEAD(lim) ((lim) > 2 * RESERVE ? (lim) - RESERVE : (lim) / 2)
    g_ntex_slots = MIN(1u << 20, HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxPerStageDescriptorUpdateAfterBindSampledImages)));
    g_nsamp_slots = MIN(4096u, HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindSamplers, p12.maxPerStageDescriptorUpdateAfterBindSamplers)));
    g_nimg_slots = MIN(1u << 16, HEAD(MIN(p12.maxDescriptorSetUpdateAfterBindStorageImages, p12.maxPerStageDescriptorUpdateAfterBindStorageImages)));
#undef HEAD
#undef MIN
    // DM_VK_POOL_SLOTS=<n> (restart only, a diagnostic): the texture table no longer than n, as on a device with lower update-after-bind limits (a Mali-G720: 499,680)
    { uint32_t cap = (uint32_t)VKA_ENV("DM_VK_POOL_SLOTS", 0); if (cap >= 1024 && cap < g_ntex_slots) { g_ntex_slots = cap; VLOG("DM_VK_POOL_SLOTS=%u: the texture table is cut to it", cap); } }
    VkDescriptorSetLayoutBinding b[3] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_ntex_slots, VK_SHADER_STAGE_ALL, NULL}, {1, VK_DESCRIPTOR_TYPE_SAMPLER, g_nsamp_slots, VK_SHADER_STAGE_ALL, NULL},
                                         {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, g_nimg_slots, VK_SHADER_STAGE_ALL, NULL}};
    VkDescriptorBindingFlags bf = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT, bfs[3] = {bf, bf, bf};
    uint32_t nb = g_nimg_slots ? 3 : 2;
    int pfb = pfb_avail();   // (the pool reads' bitmap has a set of its own, made with it: "Texture pool reads")
    VkDescriptorSetLayoutBindingFlagsCreateInfo bfi = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = nb, .pBindingFlags = bfs};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &bfi, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, .bindingCount = nb, .pBindings = b};
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_ntex_slots}, {VK_DESCRIPTOR_TYPE_SAMPLER, g_nsamp_slots}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, g_nimg_slots}};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT, .maxSets = 1, .poolSizeCount = nb, .pPoolSizes = ps};
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1, .pSetLayouts = &g_dsl};
    VkResult r;
    if ((r = vk.vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_dsl)) || (r = vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dpool)) || ((ai.descriptorPool = g_dpool), (r = vk.vkAllocateDescriptorSets(V.dev, &ai, &g_set)))) {
        VRED("bindless set (%u textures, %u samplers, %u images): %d", g_ntex_slots, g_nsamp_slots, g_nimg_slots, r); g_set = VK_NULL_HANDLE; return; }
    VLOG("bindless tables: %u textures, %u samplers, %u images (update after bind)%s", g_ntex_slots, g_nsamp_slots, g_nimg_slots, pfb ? "; the pool reads' bitmap in a set of its own" : "");
}
// Two threads may come here first (the replay's first pool slot, a prewarm thread's first module asking for the tables' sizes): one makes the tables, the other waits
static void bindless_init(void) { static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; pthread_mutex_lock(&mu); bindless_init_once(); pthread_mutex_unlock(&mu); }
void vka_bindless_init(void) { bindless_init(); }   // in device init: the tables are there before any pipeline layout, so a prewarm that starts at the first memory pool never caches a layout without them (Banana 45b44df2)
// The tables' sizes (0s without tables), for the modules' pool arrays (vka_shader.c csm_fit)
void vka_bindless_counts(uint32_t *tex, uint32_t *samp, uint32_t *img) { bindless_init(); *tex = g_ntex_slots; *samp = g_nsamp_slots; *img = g_nimg_slots; }
VkDescriptorSet vka_bindless_set(void) { return g_set; }
VkDescriptorSetLayout vka_bindless_layout(void) { return g_dsl; }
VkDescriptorSetLayout vka_pfb_layout(void) { return atomic_load(&g_pfb) > 0 ? g_pfb_dsl : VK_NULL_HANDLE; }
VkDescriptorSet vka_pfb_set(void) { return atomic_load(&g_pfb) > 0 ? g_pfb_set : VK_NULL_HANDLE; }

static void dirty(int **list, int *n, int *cap, uint8_t **flag, int nslots, int id) {
    if (!*flag) *flag = calloc((size_t)nslots, 1);
    if ((*flag)[id]) return;
    (*flag)[id] = 1;
    if (*n == *cap) { *cap = *cap ? *cap * 2 : 256; *list = realloc(*list, (size_t)*cap * sizeof **list); }
    (*list)[(*n)++] = id;
}
static void treg(int id, const tex_t *t, const view_t *v, int img) {
    if (id < 0 || id >= (1 << 20)) return;
    pthread_mutex_lock(&g_tmu);
    if (id >= g_ntreg) { int n = g_ntreg ? g_ntreg : 1024; while (n <= id) n *= 2; g_treg = realloc(g_treg, (size_t)n * sizeof *g_treg); memset(g_treg + g_ntreg, 0, (size_t)(n - g_ntreg) * sizeof *g_treg); g_ntreg = n; }
    if (g_pool_written_cap < g_ntreg) {   // (the pool slot memo: a new ID's slots hold nothing known, so their first write is sent)
        pool_written *p = realloc(g_pool_written, (size_t)g_ntreg * sizeof *p);
        if (p) { memset(p + g_pool_written_cap, 0, (size_t)(g_ntreg - g_pool_written_cap) * sizeof *p); g_pool_written = p; g_pool_written_cap = g_ntreg; }
        else { free(g_pool_written); g_pool_written = NULL; g_pool_written_cap = 0; }   // (every slot written, as before)
    }
    tbuf_bit(id, t->d.target == NVN_TEXTURE_TARGET_BUFFER);
    treg_ent *e = &g_treg[id]; e->t = *t; e->has_v = v != NULL; if (v) e->v = *v; e->img = (uint8_t)img; e->pgen = nvn_pool_live(t->pool, NULL, NULL);
    if (g_letgo_id) g_letgo_id[id] = 0;   // (registered again: no longer a let-go slot)
    dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
    if (!g_tver) g_tver = calloc(1 << 20, sizeof *g_tver);
    if (g_tver) atomic_fetch_add_explicit(&g_tver[id], 1, memory_order_release);
    pthread_mutex_unlock(&g_tmu);
}
void mtl_reg_tex(int id, const tex_t *t, const view_t *v) { treg(id, t, v, 0); }
void mtl_reg_image(int id, const tex_t *t, const view_t *v) { treg(id, t, v, 1); }
void mtl_reg_samp(int id, const samp_par *p) {
    if (id < 0 || id >= 4096 * 4) return;
    pthread_mutex_lock(&g_tmu);
    if (id >= g_nsreg) { int n = g_nsreg ? g_nsreg : 256; while (n <= id) n *= 2; g_sreg = realloc(g_sreg, (size_t)n * sizeof *g_sreg); memset(g_sreg + g_nsreg, 0, (size_t)(n - g_nsreg) * sizeof *g_sreg); g_nsreg = n; }
    if (id < g_nsres) g_sres[id][0] = g_sres[id][1] = g_sres[id][2] = VK_NULL_HANDLE;
    g_sreg[id] = *p; dirty(&g_sdirty, &g_nsd, &g_sdcap, &g_sdflag, 4096 * 4, id);
    if (!g_sver) g_sver = calloc(4096 * 4, sizeof *g_sver);
    if (g_sver) atomic_fetch_add_explicit(&g_sver[id], 1, memory_order_release);
    pthread_mutex_unlock(&g_tmu);
}
void vka_samp_pool_seed(int base) {
    static uint8_t seeded[4096 * 4];
    if (base < 0 || base >= 4096 * 4 || seeded[base]) return;
    seeded[base] = 1;
    static const samp_par none;
    pthread_mutex_lock(&g_tmu);
    int taken = base < g_nsreg && memcmp(&g_sreg[base], &none, sizeof none);
    pthread_mutex_unlock(&g_tmu);
    if (!taken) mtl_reg_samp(base, &g_samp_zero);   // (a registration of the game's own at that ID replaces it, as on the GPU)
}
void mtl_set_tex_pool_n(int n) { (void)n; }

static VkSamplerAddressMode wrap(int w) {
    switch (w) {
    case NVN_WRAP_MODE_REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case NVN_WRAP_MODE_MIRRORED_REPEAT: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case NVN_WRAP_MODE_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case NVN_WRAP_MODE_MIRROR_CLAMP: case NVN_WRAP_MODE_MIRROR_CLAMP_TO_EDGE: case NVN_WRAP_MODE_MIRROR_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}
// iv: the sampler for an integer view (a uint or sint sampled binding, vka_draw.c stage_writes). Integer formats have no SAMPLED_IMAGE_FILTER_LINEAR_BIT: a linear filter or
// mipmap mode over one is invalid (VUID-vkCmdDispatch-magFilter-04553, mipmapMode-04770; the same for draws) and a float border colour reads undefined. Its twin filters
// nearest in both, without anisotropy, with the INT border of the same choice. Maxwell and Ampere filter no integer texture (a TEX of one reads the nearest texel), so the
// twin is the guest's sampling. The border: Vulkan's INT colours hold 0 and 1 where the guest's are raw words (a float 1.0 border reads 0x3f800000 there); the nearest of
// the three (open, no game seen depending on it).
// iv 2: the sampler for a float view whose format this device does not filter (R32_SFLOAT, and depth formats, on many phones; the same two rules): nearest in both, without
// anisotropy, its float border kept. The Switch's GPU filters every float format, so such a sample can look blockier than there: a limit of the device, where a linear filter
// was undefined. A comparison sampler and a min / max reduction keep their filter (from Banana Native 39e9924a, MIT). DM_VK_NEAREST_UNFILTERED=0 (live): the linear one, as before
static VkSampler sampler_of(const samp_par *p, int iv) {
    for (int i = 0; i < g_nsamp; i++) if (g_samp[i].iv == iv && !memcmp(&g_samp[i].p, p, sizeof *p)) return g_samp[i].s;
    if (g_nsamp >= (int)g_nsamp_slots) { VRED_ONCE("more than %u distinct samplers", g_nsamp_slots); return VK_NULL_HANDLE; }
    int mip = p->minf >= NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST;
    float aniso = p->aniso > 1 ? (p->aniso < V.props.limits.maxSamplerAnisotropy ? p->aniso : V.props.limits.maxSamplerAnisotropy) : 1;
    float bias = p->lod_bias, bl = V.props.limits.maxSamplerLodBias; if (bias > bl) bias = bl; if (bias < -bl) bias = -bl;
    int white = p->border[0] > 0.5f && p->border[3] > 0.5f, opaque = p->border[3] > 0.5f;
    if (iv == 1) aniso = 1;
    // The LOD clamps as Maxwell applies them, max(lod_min, min(lod_max, lod)): lod_min wins when the two cross (Super Mario Odyssey's lava samplers set 2.3 and 0.0;
    // nxnative d1ef5d7b83, MIT). Vulkan's clamp gives maxLod the last word and asks maxLod >= minLod (VUID-VkSamplerCreateInfo-maxLod-01973), so maxLod is raised to
    // minLod. Maxwell's clamps are unsigned: a negative or NaN lod_min is 0, a NaN lod_max is lod_min
    float lod_lo = p->lod_min > 0.0f ? p->lod_min : 0.0f, lod_hi = p->lod_max >= lod_lo ? p->lod_max : lod_lo;
    VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = p->magf == NVN_MAG_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = p->minf == NVN_MIN_FILTER_LINEAR || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_NEAREST || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = p->minf == NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR || p->minf == NVN_MIN_FILTER_LINEAR_MIPMAP_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = wrap(p->ws), .addressModeV = wrap(p->wt), .addressModeW = wrap(p->wr), .mipLodBias = bias,
        .anisotropyEnable = aniso > 1, .maxAnisotropy = aniso, .compareEnable = p->cmp_mode == NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE,
        .compareOp = p->cmp_func >= 1 && p->cmp_func <= 8 ? (VkCompareOp)(p->cmp_func - 1) : VK_COMPARE_OP_NEVER,
        .minLod = lod_lo, .maxLod = mip ? lod_hi : (lod_lo < 0.25f ? 0.25f : lod_lo),
        .borderColor = white ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : opaque ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK};
    if (iv == 1) {
        if (ci.magFilter || ci.minFilter || ci.mipmapMode) { static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 4)
            VLOG("an integer view sampled with a filtering sampler (mag %d min %d): its nearest twin", p->magf, p->minf); }
        ci.magFilter = ci.minFilter = VK_FILTER_NEAREST; ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.borderColor = white ? VK_BORDER_COLOR_INT_OPAQUE_WHITE : opaque ? VK_BORDER_COLOR_INT_OPAQUE_BLACK : VK_BORDER_COLOR_INT_TRANSPARENT_BLACK;
    }
    // Reduction (from Banana Native 02d081a2, MIT): a filtered sample takes the min or max of the texels it covers instead of their weighted average (NVN 1 min, 2 max:
    // Vulkan's own numbers), what a depth pyramid or a max-depth target is built with. samplerFilterMinmax guarantees it for the depth formats and R32_SFLOAT among others
    // (Vulkan 1.2 "Required Format Support"). A comparison sampler must keep the weighted average (VUID-VkSamplerCreateInfo-compareEnable-01423): there the comparison
    // wins and the reduction is logged. An integer view's twin filters nearest, where the reduction changes nothing; it is chained all the same
    VkSamplerReductionModeCreateInfo red = {VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, .reductionMode = (VkSamplerReductionMode)p->reduction};
    if (p->reduction == 1 || p->reduction == 2) {
        if (!V.minmax) VRED_ONCE("sampler reduction mode %d not applied: the device has no samplerFilterMinmax", p->reduction);
        else if (ci.compareEnable) VRED_ONCE("sampler reduction mode %d with a depth comparison: Vulkan allows no reduction there, the comparison is kept", p->reduction);
        else ci.pNext = &red;
    } else if (p->reduction) VRED_ONCE("sampler reduction mode %d not applied: not an NVN reduction mode", p->reduction);
    if (iv == 2 && !ci.compareEnable && !ci.pNext) { ci.magFilter = ci.minFilter = VK_FILTER_NEAREST; ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; ci.anisotropyEnable = VK_FALSE; ci.maxAnisotropy = 1; }
    VkSampler s = VK_NULL_HANDLE;
    if (vk.vkCreateSampler(V.dev, &ci, NULL, &s)) return VK_NULL_HANDLE;
    g_samp = realloc(g_samp, (size_t)(g_nsamp + 1) * sizeof *g_samp); g_samp[g_nsamp++] = (samp_ent){*p, iv, s};
    return s;
}
static VkComponentSwizzle swz1(int n) { return n >= 0 && n <= 5 ? (VkComponentSwizzle)(n + 1) : VK_COMPONENT_SWIZZLE_IDENTITY; }   // NVN ZERO ONE R G B A = Vulkan's minus 1

// The view a registered texture ID stands for: its view_t (levels, layers, format, target, swizzle, depth-stencil mode) over the texture's image. vt: the view type, or -1 for
// the registration's own target; storage: a storage image view (no sRGB decode, no swizzle)
// The attachments of the open render pass (vka_draw.c rp_begin): a sampled view of the same image whose levels start below an attached level and include it is cut to the
// levels below (nvn_mtl.m fb_prepare, "Mip-chain pass sampling the level it renders" in docs/reference/rendering.md). DKB fills its environment cube's mip chain level by level,
// each drawn from the one above through a view of the whole chain; sampling the attached level is a feedback loop Vulkan leaves undefined (on Adreno: NaN texels, which bloom
// spread into white blotches and black speckles over the whole level)
// g_rp_open: a pass is open in the recording command buffer (rp_begin passes its attachments, vka_rp_end NULL; a pass of no attachments is open too), which
// img_storage_upgrade's copy may not run inside
static vka_img *g_fb_im[9]; static uint32_t g_fb_lv[9]; static int g_nfb;   // (g_rp_open: declared at img_relist)
void vka_tex_feedback(vka_img *const *ims, const uint32_t *levels, int n) { g_rp_open = ims != NULL; g_nfb = n > 9 ? 9 : n; for (int i = 0; i < g_nfb; i++) { g_fb_im[i] = ims[i]; g_fb_lv[i] = levels[i]; } }
// A mip-chain pass whose sampler pins one level samples that level alone (nxnative's fb_pinned_level, nvn_mtl.m; "Upsample pass reading the level above the one it renders" in
// docs/reference/rendering.md). The cut above assumes the pass downsamples. An upsample pass renders level n and reads level n + 1, chosen by its sampler's LOD clamp
// (n + 1..n + 1); in the view of the levels below n Vulkan clamps that read to level n - 1, a sharper level, and the chain adds it back up: Breath of the Wild's Sheikah glow came
// out blocky. The level a sampler lets a draw read, counted from the view's base, or -1: with a mip filter, a minimum and maximum LOD that are the same whole number pin every
// fetch to that level, whatever LOD the shader asks for (bias and anisotropy too: Vulkan clamps after them)
static int fb_samp_pin(const samp_par *p) {
    if (p->minf < NVN_MIN_FILTER_NEAREST_MIPMAP_NEAREST || p->lod_min != p->lod_max || !(p->lod_min >= 0.0f && p->lod_min <= 15.0f) || p->lod_min != (float)(int)p->lod_min) return -1;
    return (int)p->lod_min;
}
// The levels *l0, *nl (image levels) of a sampled view of a pass's own target, against its attached level att. pin: fb_samp_pin of the draw's sampler, or -1.
// A pinned level other than att (a view's last one when pin is past it, where the sampler's clamp ends): that level alone, on either side of att. Otherwise, a view
// starting below att: the levels below it. A view leaving att out, a single-level view and a view starting at att itself are left as they are (0); 1 = pinned, 2 = cut below
static int fb_view_levels(uint32_t *l0, uint32_t *nl, uint32_t att, int pin) {
    if (att < *l0 || att - *l0 >= *nl || *nl < 2) return 0;
    if (pin >= 0) { uint32_t lv = *l0 + ((uint32_t)pin < *nl ? (uint32_t)pin : *nl - 1); if (lv != att) { *l0 = lv; *nl = 1; return 1; } }
    if (att > *l0) { *nl = att - *l0; return 2; }
    return 0;
}
static _Thread_local int t_view_sid;   // the sampler a sampled view is read through (vka_tex_id_view_samp_rec; 0 = not known)
// fb_samp_pin of sampler ID sid, or -1
static int fb_pin_of(int sid) {
    if (sid <= 0 || !VKA_ENV("DM_VK_FB_PIN", 1)) return -1;
    pthread_mutex_lock(&g_tmu); int pin = sid < g_nsreg ? fb_samp_pin(&g_sreg[sid]) : -1; pthread_mutex_unlock(&g_tmu);
    return pin;
}
// The image was made cube-compatible (img_create_: VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT for a dense, square 2D image of whole cubes of layers, one sample; not a sparse
// residency one, nor a 3D or 1D one)
static int img_cube_compat(const vka_img *im) {
    int is3d = im->d.target == NVN_TEXTURE_TARGET_3D, is1d = im->d.target == NVN_TEXTURE_TARGET_1D || im->d.target == NVN_TEXTURE_TARGET_1D_ARRAY;
    return !im->rs && !is3d && !is1d && im->w == im->h && im->layers >= 6 && im->layers % 6 == 0 && im->samples == 1;
}
// A cube view's layer range as Vulkan counts it, faces (vka_cubeview.h cube_view_range: NVN counts a cube view's layers in cubes, as the hardware's texture header does;
// Peanuts Native 52ccf40b, MIT). v: the registration's view; tgt: its NVN target; shader_cube: the shader declares a cube or cube array. Returns 0 (unchanged), 1 (counted in
// cubes) or 2 (sampled as a cube). Before, a cube view of one layer (or a later cube, a partial cube array) had no view and read as unbound, and a pool slot of a cube target
// of one layer held a one-layer 2D array view. DM_VK_CUBE_VIEW_FIX=0 (diagnostic, live): the counts are taken as faces, as before
static int cube_view_layers(const view_t *v, const vka_img *im, int tgt, int shader_cube, uint32_t *a0, uint32_t *na) {
    if (!v) return 0;
    uint32_t b0 = *a0, bn = *na;
    int how = cube_view_range(v->set_layers, v->min_layer, v->nlayers, tgt == NVN_TEXTURE_TARGET_CUBEMAP || tgt == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY, shader_cube,
                              img_cube_compat(im), im->layers, &b0, &bn);
    if (!how || !VKA_ENV("DM_VK_CUBE_VIEW_FIX", 1)) return 0;
    *a0 = b0; *na = bn;
    static _Atomic int k; int c = atomic_fetch_add_explicit(&k, 1, memory_order_relaxed) + 1;
    if (c <= 4) VLOG("cube view fix: texture serial %llu (%ux%u, %u faces), NVN target %d, layers %u + %u%s: widened to its faces (layers %u + %u)", (unsigned long long)im->serial, im->w, im->h,
                     im->layers, tgt, (unsigned)v->min_layer, (unsigned)v->nlayers, how == 1 ? " counted in cubes" : " sampled as a cube", b0, bn);
    else if (!(c & (c - 1))) VLOG("cube view fix: %d cube view requests widened to their faces so far", c);
    return how;
}
// The format view_of asks for a registration's view of its image (*fo: its texture format's record). over: a storage view's format in place of the texture's (id_view)
static VkFormat view_fmt(const treg_ent *e, const vka_img *im, int storage, VkFormat over, vka_fmt *fo) {
    vka_fmt f; const view_t *v = e->has_v ? &e->v : NULL;
    if (!vka_fmt_of(v && v->set_format ? v->format : e->t.d.format, &f)) f = im->f;
    if (im->f.dec && !im->f.dec_blk && f.dec_blk) { f.vk = im->f.vk; f.view = f.srgb ? srgb_twin(im->f.vk) : im->f.vk; f.dec = im->f.dec; f.tb = im->f.tb; f.dec_blk = 0; }   // (3D BC fallback image is uncompressed)
    if (fo) *fo = f;
    return over ? over : e->img || storage ? f.vk : f.view;
}
static VkImageView view_of(const treg_ent *e, vka_img *im, int vt_want, int storage, VkFormat over) {
    vka_fmt f; const view_t *v = e->has_v ? &e->v : NULL; VkFormat vf = view_fmt(e, im, storage, over, &f);
    uint32_t tl = im->base + im->levels, l0 = v && v->set_levels ? v->base_level : 0, nl = v && v->set_levels && v->nlevels ? v->nlevels : tl > l0 ? tl - l0 : 1;
    if (im->vtrack && !storage && l0 < im->vmin) { uint32_t cut = im->vmin - l0; nl = nl > cut ? nl - cut : 1; l0 = im->vmin; }   // a sparse texture: from its wholly mapped levels
    vkst_view(im->base, &l0, &nl);   // texture levels → the image's (a sparse or soft texture's left-out levels: from image level 0)
    uint32_t a0 = v && v->set_layers ? v->min_layer : 0, na = v && v->set_layers && v->nlayers ? v->nlayers : im->layers - a0;
    int tgt = v && v->set_target ? v->target : e->t.d.target;
    cube_view_layers(v, im, tgt, vt_want == VK_IMAGE_VIEW_TYPE_CUBE || vt_want == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY, &a0, &na);   // (cubes → faces, before the view type is chosen)
    if (im->d.target == NVN_TEXTURE_TARGET_3D) { a0 = 0; na = 1; }   // a 3D texture's view range names slices (a render target view's), which a 3D view does not take
    if (l0 >= im->levels || a0 >= im->layers) return VK_NULL_HANDLE;
    if (l0 + nl > im->levels) nl = im->levels - l0;
    if (a0 + na > im->layers) na = im->layers - a0;
    // the pinned level alone, else the levels below (fb_view_levels)
    if (vt_want >= 0 && !storage) for (int i = 0, pin = -2; i < g_nfb; i++) if (g_fb_im[i] == im) {
        uint32_t ol0 = l0, onl = nl;
        if (pin == -2) pin = fb_pin_of(t_view_sid);   // (once a view, and only for a pass's own target)
        int how = fb_view_levels(&l0, &nl, g_fb_lv[i], pin);
        if (how == 1) { static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOG("a pass samples the texture it renders (serial %llu level %u) through levels %u+%u, its sampler pinned to level %u: sampled through that level alone", (unsigned long long)im->serial, g_fb_lv[i], ol0, onl, l0); }
        if (how == 2) { static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOG("a pass samples the texture it renders (serial %llu level %u) through levels %u+%u: sampled through the levels below it", (unsigned long long)im->serial, g_fb_lv[i], ol0, onl); }
    }
    VkComponentMapping m = {0};
    if (storage) nl = 1;
    else if (v && v->set_swizzle) m = (VkComponentMapping){swz1(v->swz[0]), swz1(v->swz[1]), swz1(v->swz[2]), swz1(v->swz[3])};
    else if (e->t.set_swz) m = (VkComponentMapping){swz1(e->t.swz & 7), swz1(e->t.swz >> 3 & 7), swz1(e->t.swz >> 6 & 7), swz1(e->t.swz >> 9 & 7)};
    else { int fmt = v && v->set_format ? v->format : e->t.d.format; if (fmt == 0x37 || fmt == 0x6D || fmt == 0x6E || fmt == 0x6F || fmt == 0x70 || (fmt >= 0x71 && fmt <= 0x78) || fmt == 0x99 || fmt == 0x9B) m.a = VK_COMPONENT_SWIZZLE_ONE; }
    if (f.rb && !storage) m = vka_rb_swizzle(m);
    VkImageViewType vt = vt_want >= 0 ? (VkImageViewType)vt_want : view_type(tgt, na);
    // What the image's type lets the view be (img_create: 3D for a 3D target, 1D for the 1D targets, cube-compatible for square 2D images of whole cubes)
    int img3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    if ((vt == VK_IMAGE_VIEW_TYPE_3D) != img3d || vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY) return VK_NULL_HANDLE;   // no 1D images (img_create)
    if (vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) {
        // (a cube view needs a cube-compatible image, img_create_: not a sparse residency one, nor a 3D or 1D one; Peanuts Native 52ccf40b)
        if (!img_cube_compat(im) || na < 6) return VK_NULL_HANDLE;
        if (vt == VK_IMAGE_VIEW_TYPE_CUBE) na = 6; else na -= na % 6;
    } else if (vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_2D) na = 1;
    else if (vt == VK_IMAGE_VIEW_TYPE_3D) { a0 = 0; na = 1; }
    VkImageAspectFlags asp = im->aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : e->t.stencil || (v && v->set_dsmode && v->dsmode) ? VK_IMAGE_ASPECT_STENCIL_BIT : im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
    // A storage binding needs a view with storage use (VUID-VkWriteDescriptorSet-descriptorType-00339), which vka_view leaves out in a format without storage support.
    // An image can have storage use that its own format lacks (B10G11R11_UFLOAT on Adreno, through a learned R32_UINT view: img_create_), and a float storage binding of
    // it views it in that format: the binding reads as unbound, as it did while such an image had no storage use, instead of a view without it. The format checked is the
    // one vka_view makes the view in (the image's own when its list lacks the asked one)
    if (storage) {
        pthread_mutex_lock(&g_tmu); VkFormat sf = img_lists(im, vf) ? vf : im->f.vk; pthread_mutex_unlock(&g_tmu);
        if (!(feats(sf) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
            static struct { VkFormat a, b; } seen[16]; static int ns; int k = 0;   // (once a pair; the recording thread)
            while (k < ns && !(seen[k].a == im->f.vk && seen[k].b == sf)) k++;
            if (k == ns && ns < 16) { seen[ns].a = im->f.vk; seen[ns++].b = sf;
                VRED("texture serial %llu (VkFormat %d, %ux%u) bound as a shader image in VkFormat %d, which has no storage support: unbound (its writes go nowhere, its reads are zero)", (unsigned long long)im->serial, im->f.vk, im->w, im->h, sf); }
            return VK_NULL_HANDLE;
        }
    }
    return vka_view(im, vf, vt, asp, l0, nl, a0, na, storage ? NULL : &m);
}

// Whether an image remade now would take storage use through a learned view format: its own format has none (B10G11R11_UFLOAT on Adreno), but a format learned for its
// format and size has (R32_UINT, id_view), which img_create_ puts in the remade image's list with storage use. Caller holds g_tmu (g_vlmu after it, as vka_view takes them)
static int vl_storage(const vka_img *im) {
    if (im->f.kind != 0 || compressed(&im->f) || !VKA_ENV("DM_VK_UBWC", 1)) return 0;   // (img_create_ takes learned formats under these only)
    VkFormat x[VL_PER_IMAGE]; pthread_mutex_lock(&g_vlmu); int n = vl_formats(im->f.vk, im->w, im->h, x, VL_PER_IMAGE); pthread_mutex_unlock(&g_vlmu);
    for (int k = 0; k < n; k++) if (feats(x[k]) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) return 1;
    return 0;
}
// DM_VK_IMG_UPGRADE=0: no image intent from a binding: made and kept without storage use, the binding reads as unbound (as before); live
static int storage_able(const vka_img *im) { return !im->no_storage && !im->rs && VKA_ENV("DM_VK_IMG_UPGRADE", 1) && im->aspect == VK_IMAGE_ASPECT_COLOR_BIT && ((feats(im->f.vk) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) || vl_storage(im)); }
// A texture made without NVN's IMAGE flag and then bound to a shader image slot (nvn_mtl.m image_prepare: the binding is the image intent; some engines register a texture with
// RegisterTexture and use its handle in an image slot). Its image was made without storage use (img_create), so the shader's writes went nowhere and what read the texture
// afterwards saw what was there before: DKB's opening area drew purple (a compute pass writing a 1536x864 R11G11B10 target). The image is remade with storage use, its content
// copied, and swapped in place, so every serial and view that shares it follows; the old image goes once the submissions that may use it complete. Not while a thread outside
// recording holds it (the present reads img unlocked): that binding stays unbound and the next one tries again. Caller holds g_tmu. Not inside a render pass either (a copy
// there is invalid, VUID-vkCmdCopyImage-renderpass): vka_tex_id_storage_pending ends the pass first for an image storage_able takes, but an image can become able after
// that answer, when a binding of the same draw learns its integer view format (id_view: a second binding of the image, or of another image of its format and size, in the
// same descriptor writes); that binding stays unbound too, and the next draw's pending check ends the pass and remakes it
// Every level and layer of im's image src copied into dst, an image of the same shape and format (img_storage_upgrade, img_move): a region a level, the depth and stencil
// aspects of a depth / stencil image in regions of their own. Both images in GENERAL; the caller orders it with barriers
static void img_copy_all(VkCommandBuffer cb, const vka_img *im, VkImage src, VkImage dst) {
    VkImageAspectFlags asp[2] = {im->aspect, 0}; int na = 1;
    if (im->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) { asp[0] = VK_IMAGE_ASPECT_DEPTH_BIT; asp[1] = VK_IMAGE_ASPECT_STENCIL_BIT; na = 2; }
    VkImageCopy c[32]; uint32_t nc = 0;
    for (int a = 0; a < na; a++)
        for (uint32_t lv = 0; lv < im->levels && lv < 16; lv++) {
            VkImageSubresourceLayers sr = {asp[a], lv, 0, im->layers};
            c[nc++] = (VkImageCopy){sr, {0, 0, 0}, sr, {0, 0, 0}, {im->w >> lv ? im->w >> lv : 1, im->h >> lv ? im->h >> lv : 1, im->depth >> lv ? im->depth >> lv : 1}};
        }
    vk.vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, nc, c);
}
// im takes n's image, memory and views (none yet), its use and format list; n takes im's old ones, for img_destroy once the submissions that may use them are done.
// The old bytes leave the image total (caller holds g_tmu)
static void img_swap_in(vka_img *im, vka_img *n) {
    VkImage oi = im->img; vka_imem od = im->m; void *ov = im->views; uint64_t ob = im->bytes;
    im->img = n->img; im->m = n->m; im->views = NULL; im->usage = n->usage; im->bytes = n->bytes; im->alt = n->alt; im->any_fmt = n->any_fmt;
    // (and the new image's format list: it takes the formats learned since the old one was made, and vka_view / img_lists read them from im; with the old list a learned
    // R32_UINT storage view fell back to the image's own format, which has no storage use)
    memcpy(im->xfmt, n->xfmt, sizeof im->xfmt); im->nx = n->nx;
    n->img = oi; n->m = od; n->views = ov; n->bytes = ob; g_img_bytes -= ob;
    im->slot_ready = 0;   // (the old views go with this submission: no pool slot keeps one)
}
static int img_storage_upgrade(vka_img *im, VkCommandBuffer cb) {
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) return 1;
    if (!cb || g_rp_open || !storage_able(im) || im->holds) return 0;
    tex_t t = {0}; t.serial = im->serial; t.mem = im->mem; t.d = im->d; t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE; t.L = im->L;
    vka_img *n = img_create(&t, &im->f, im->base);
    if (!n) return 0;
    if (!(n->usage & VK_IMAGE_USAGE_STORAGE_BIT)) {   // the format's image limits refuse storage at this shape
        VRED("texture serial %llu %ux%u VkFormat %d: bound as a shader image, but the driver has no storage use for it at this shape: its writes go nowhere", (unsigned long long)im->serial, im->w, im->h, im->f.vk);
        g_img_bytes -= n->bytes; img_destroy(n); im->no_storage = 1; return 0; }
    vka_img_barrier(cb, n->img, im->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    img_copy_all(cb, im, im->img, n->img);
    vka_barrier(cb);
    img_swap_in(im, n);
    if (im->holds) { n->zold = im->zold; im->zold = n; }
    else vka_after(vka_fence_last() + 1, img_destroy, n);
    // Views made of the old image are gone with it: the recording memo (g_tgen) and the registered pool slots that name the image are made again
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release);
    int named = 0;
    for (int id = 1; id < g_ntreg; id++) { smap_ent *e = g_treg[id].t.serial ? map_get(g_treg[id].t.serial) : NULL; if (e && e->im == im) { dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); named++; } }
    static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16)
        VLOG("texture serial %llu %ux%u format %#x (VkFormat %d) flags %#x: bound as a shader image without the image flag, remade with storage use (content copied, %d texture IDs rewritten)",
             (unsigned long long)im->serial, im->w, im->h, im->d.format, im->f.vk, im->d.flags, named);
    return 1;
}
// A soft texture made whole again ("Soft textures"): a whole image of its texture from level 0, every level uploaded from its storage (as upload_fill reads it: the GPU's
// writes into the storage that are still pending applied, unmapped pages as zeros) through the upload batch when cb is the replay's, then, when the GPU wrote the soft image,
// its levels copied over the same texture levels of the new one in cb; swapped in place as img_storage_upgrade does (every serial and view that shares the image follows;
// the recording memo and its texture IDs made again), the old image destroyed after the submission or once its holders let it go. Its storage goes into g_soft_whole.
// Caller holds nvn_pool_use and g_tmu; no render pass open in cb. 1 = whole now
static int soft_whole(vka_img *im, VkCommandBuffer cb, uint32_t lv, const char *why) {
    if (!im->soft || !im->base) return 1;
    if (!cb || g_rp_open || !im->mem || img_pool_dead(im)) return 0;
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    VkCommandBuffer ucb = cb == vka_rp_cb() && vka_up_on() ? vka_up_begin() : VK_NULL_HANDLE, rc = ucb ? ucb : cb;
    vka_img *n = img_create(&t, &im->f, 0);   // (g_zwant is 0: memory of its own)
    if (!n || n->base || n->levels != im->levels + im->base || n->layers != im->layers) {
        if (n) { g_img_bytes -= n->bytes; img_destroy(n); }
        if (ucb) vka_up_end();
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("soft texture serial %llu %ux%u format %#x: not made whole again for a %s of level %u (no image): the copy is not done",
                                                                     (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, why, lv);
        return 0;
    }
    vka_img_barrier(rc, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    uint64_t seen = 0, nb = 0; uint8_t *c = gw_content(t.mem, t.L.size, &seen);
    if (!c) c = unmapped_content(&t);
    tex_t tc = t; if (c) tc.mem = c;
    upload_(n, &tc, rc, &nb);
    free(c);
    if ((rc = vka_up_cur(rc))) vka_barrier(rc);
    if (ucb) vka_up_end();
    if (im->gpu_owned) {   // what the GPU wrote into the levels the soft image holds (a copy into them): over the storage's
        VkImageCopy r[16]; uint32_t nr = 0;
        for (uint32_t l = 0; l < im->levels && nr < 16; l++)
            r[nr++] = (VkImageCopy){{im->aspect, l, 0, im->layers}, {0, 0, 0}, {im->aspect, l + im->base, 0, im->layers}, {0, 0, 0}, {im->w >> l ? im->w >> l : 1, im->h >> l ? im->h >> l : 1, 1}};
        vka_barrier(cb);
        vk.vkCmdCopyImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, n->img, VK_IMAGE_LAYOUT_GENERAL, nr, r);
        vka_barrier(cb);
    }
    uint32_t ob = im->base; uint64_t obytes = im->bytes;
    img_swap_in(im, n);
    im->w = n->w; im->h = n->h; im->levels = n->levels; im->base = 0; im->soft = 0;
    n->retired_bytes = n->bytes; atomic_fetch_add(&g_retired_bytes, n->retired_bytes);   // (counted until img_destroy runs)
    if (im->holds) { n->zold = im->zold; im->zold = n; }   // (a holder may read im->img unlocked: the old image stays until it lets go, vka_tex_drop)
    else vka_after(vka_fence_last() + 1, img_destroy, n);   // (after the submission being recorded, which may hold commands that read it)
    atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release);
    unsigned nid = redirty_ids(im);
    vkst_add(&g_soft_whole, (uint64_t)(uintptr_t)im->mem);
    uint64_t k = ++g_soft_whole_n;
    if (k <= 16 || !(k & (k - 1)))
        VLOG("soft texture serial %llu %ux%u format %#x: made whole again for a %s of level %u (levels %u+%u -> 0+%u, %.1f -> %.1f MiB, %s, %u texture IDs written again); its storage stays whole from now on",
             (unsigned long long)im->serial, im->d.width, im->d.height, im->d.format, why, lv, ob, im->levels - ob, im->levels, obytes / 1048576.0, im->bytes / 1048576.0,
             im->gpu_owned ? "GPU-written levels copied over" : "from its storage", nid);
    if (!(k & (k - 1))) soft_line("at a power of two of those made whole");
    return 1;
}
void vka_tex_soft_copy(vka_img *im, uint32_t lv, VkCommandBuffer cb) {
    if (!im) return;
    nvn_pool_use(1);   // (the upload reads guest storage: no pool is finalized under it; taken before g_tmu, as write_tex does)
    pthread_mutex_lock(&g_tmu);
    if (im->soft && lv < im->base) soft_whole(im, cb, lv, "copy");
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(0);
}

// A texture whose pool was finalized since it was registered (or is another pool now, initialized at the same address) is not made or read: the game may have unmapped its
// storage and the pool object (Mario Kart World on the phone, m22 / m23). Its ID gets the null view: sampling a texture of a finalized pool is undefined in NVN, and an ID
// registered again is dirty again. pgen 0: its pool was not live at the registration (registered before the pool's Initialize, or after its Finalize): not dead by this
// test, but storage_mode makes it zero texels while the pool is not live. The caller holds nvn_pool_use from this check until the image is made and uploaded
static int treg_dead(int id, const treg_ent *e) {
    int dead = e->t.pool && e->pgen && nvn_pool_live(e->t.pool, NULL, NULL) != e->pgen;
    if (dead) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("texture ID %d (serial %llu, storage %p): its pool %p was finalized after the registration: null view", id, (unsigned long long)e->t.serial, (void *)e->t.mem, (const void *)e->t.pool); }
    return dead;
}
// ---------- Pool placeholders (no null descriptors) ----------
// Arm's Mali driver (r49p1, issue #17: Mali-G720) has no robustness2 nullDescriptor, so a sampled pool slot whose image is not made, was evicted or whose pool was finalized had
// nothing valid to hold: the texture pool reads (pfb_avail) were off there, every registered texture was made and every image a live slot names kept (eager slots), and
// Ocarina of Time reached 2,205 images, 4.1 GiB against a 1,280 MiB limit, until lmkd killed it. Such a slot holds a placeholder instead: a view of a 1x1 zero image of our
// own of the view type the texture's view would have (view_type over its target and layers) and of its class (RGBA8 float, RGBA8UI for unsigned and stencil, RGBA8I for
// signed, DEPTH16 for depth, so a compare read meets a depth format). A pool read of it reads zero, as of the null descriptor, and is reported as a read of a slot without
// its image (PFB_NULL), which makes the image at the next submission. The images (a cube-compatible 1x1 of 6 layers for the 2D, array and cube types, a 1x1x1 3D one) are
// made through vka_tex_get as any texture (zero at first use) and pinned (vka_tex_ref: never evicted), so their views live as long as the device. A shape with no placeholder
// (multisample and buffer targets, a 3D depth one) or an image registration's storage slot gets its texture's own image instead, as the eager slots did (pool_ph_own counts
// them). Caller does not hold g_tmu. DM_VK_POOL_PH=0 (restart): no placeholders, the pool reads not reported on such a device, as before
static pthread_mutex_t g_phmu = PTHREAD_MUTEX_INITIALIZER;
static vka_img *g_ph_im[4][2]; static uint8_t g_ph_bad[4][2], g_ph_vbad[4][8]; static VkImageView g_ph_v[4][8];   // [class][0 the 2D family, 1 3D]; views [class][VkImageViewType]
static VkImageView pool_ph(const treg_ent *e, VkCommandBuffer cb) {
    const view_t *v = e->has_v ? &e->v : NULL;
    int tgt = v && v->set_target ? v->target : e->t.d.target;
    if (tgt == NVN_TEXTURE_TARGET_2D_MULTISAMPLE || tgt == NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY || tgt == NVN_TEXTURE_TARGET_BUFFER) return VK_NULL_HANDLE;
    vka_fmt f; if (!vka_fmt_of(v && v->set_format ? v->format : e->t.d.format, &f) && !vka_fmt_of(e->t.d.format, &f)) return VK_NULL_HANDLE;
    int stencil = e->t.stencil || (v && v->set_dsmode && v->dsmode);
    int cls = f.kind == 1 || f.kind == 4 || (f.kind == 5 && stencil) ? 1 : f.kind == 2 ? 2 : f.kind == 3 || f.kind == 5 ? 3 : 0;
    // (the layers view_type sees, in faces: a cube view's count is in cubes when it is no whole number of faces, as cube_view_layers takes it)
    uint32_t na = e->t.d.depth ? e->t.d.depth : 1;
    if (v && v->set_layers && v->nlayers) na = (tgt == NVN_TEXTURE_TARGET_CUBEMAP || tgt == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY) && v->nlayers % 6 ? v->nlayers * 6u : v->nlayers;
    VkImageViewType vt = view_type(tgt, na);
    int fam = vt == VK_IMAGE_VIEW_TYPE_3D;
    if ((fam && cls == 3) || (unsigned)vt >= 8) return VK_NULL_HANDLE;   // (no 3D depth images)
    pthread_mutex_lock(&g_phmu);
    VkImageView r = g_ph_v[cls][vt];
    if (!r && !g_ph_vbad[cls][vt] && !g_ph_bad[cls][fam]) {
        vka_img *im = g_ph_im[cls][fam];
        if (!im) {
            static tex_t t[4][2]; static const int fmt[4] = {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8UI, NVN_FORMAT_RGBA8I, NVN_FORMAT_DEPTH16};
            tex_t *tt = &t[cls][fam]; memset(tt, 0, sizeof *tt);
            tt->d.target = fam ? NVN_TEXTURE_TARGET_3D : NVN_TEXTURE_TARGET_CUBEMAP_ARRAY; tt->d.format = fmt[cls];
            tt->d.width = 1; tt->d.height = 1; tt->d.depth = fam ? 1 : 6; tt->d.levels = 1;
            nvn_tex_layout(&tt->d, &tt->L); tt->serial = nvn_new_serial();
            im = vka_tex_ref(vka_tex_get(tt, cb));
            if (!im) { g_ph_bad[cls][fam] = 1; VRED("pool placeholders: no %s %s image (NVN format %#x): such slots get their texture's own image", cls == 3 ? "depth" : cls ? "integer" : "float", fam ? "3D" : "2D", fmt[cls]); }
            g_ph_im[cls][fam] = im;
        }
        if (im) {
            uint32_t n = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 6 : vt == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? im->layers : 1;
            if ((vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) && !img_cube_compat(im)) r = VK_NULL_HANDLE;
            else r = vka_view(im, im->f.vk, vt, cls == 3 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, n, NULL);
            if (r) g_ph_v[cls][vt] = r;
            else { g_ph_vbad[cls][vt] = 1; VRED("pool placeholders: no view of type %d for class %d: such slots get their texture's own image", vt, cls); }
        }
    }
    pthread_mutex_unlock(&g_phmu);
    return r;
}
// ---------- Pool images ahead of their first read (DM_VK_POOL_AHEAD_MB) ----------
// With the pool reads reported ("Texture pool reads") a texture only the pool reads has no image until a submission's read of it comes back, and every submission until then
// reads the null view: 0. A material's base colour is then black and its alpha 0, which the alpha test discards: in Resident Evil Requiem's street faces went black and parts
// of people vanished for a frame or two, some 3,400 textures a run. So a registered texture whose content is already in its storage (block-compressed, sampled only: what a
// game loads or streams in) is made when its slot is written, before anything can read it, as the eager slots do, within a budget (vka_poolahead.h): the images nobody read
// yet hold at most a 16th of the RAM and half the cache's room, none while memory is short, under pressure or the RAM saver is on. The sweep counts them again near the
// budget; the oldest unread ones go first, and a registration gets one turn (g_ahead_ser), so one let go is made again only by a read, as before. A registration without
// room or without content yet (its storage is still zero: the game fills it later) waits in a ring looked at each submission (ahead_waiting) and keeps its turn. A read, or
// a draw's use, makes it an image like any other (its last_frame moves). DM_VK_POOL_AHEAD_MB (live): unset by itself, 0 off, else the budget in MiB
static uint64_t g_ahead_b, g_ahead_sub, g_ahead_budget, g_ahead_swept, *g_ahead_ser;   // (under g_tmu) bytes unread; of this submission; the budget; the last sweep's frame; per ID: the serial that had its turn
static uint64_t g_ahead_n, g_ahead_gone, g_ahead_read;   // made, let go unread, read since (at sweeps)
enum { AHEAD_Q = 8192 }; static int g_aq[AHEAD_Q], g_naq, g_aqi;   // (under g_tmu) the registrations waiting for room or content, g_ahead_ser their serial | AHEAD_WAITS
#define AHEAD_WAITS (1ull << 63)
static void ahead_wait(int id, uint64_t serial) {   // caller holds g_tmu
    if (g_ahead_ser[id] == (serial | AHEAD_WAITS)) return;
    if (g_naq == AHEAD_Q) { g_ahead_ser[id] = 0; return; }   // (tried again when the game writes the slot)
    g_ahead_ser[id] = serial | AHEAD_WAITS; g_aq[g_naq++] = id;
}
static int ahead_can(int id, const treg_ent *e) {   // caller holds g_tmu
    if (!g_ahead_budget || !g_ahead_ser || e->img || !e->t.serial || g_ahead_ser[id] == e->t.serial || (e->t.d.flags & (NVN_TEXTURE_FLAGS_IMAGE | NVN_TEXTURE_FLAGS_COMPRESSIBLE))) return 0;
    vka_fmt f; if (!e->t.mem || e->t.d.samples > 1 || !vka_fmt_of(e->t.d.format, &f) || !compressed(&f) || map_get(e->t.serial)) return 0;
    if (!vkpa_take(g_ahead_budget, g_ahead_b, g_ahead_sub, e->t.L.size)) { ahead_wait(id, e->t.serial); return 0; }
    g_ahead_ser[id] = e->t.serial;
    return 1;
}
static int ahead_filled(const tex_t *t) {   // its content is in its storage now (caller has the pools in use: nvn_pool_use): an empty one waits for its read, whose first use decides what it holds
    vka_fmt f; int sp = 0; unsigned pf = 0;
    if (!t->pool || !nvn_pool_live(t->pool, &pf, &sp) || !vka_fmt_of(t->d.format, &f)) return 0;
    return sp ? sparse_sampled(t, &f) : mem_any_mapped(t->mem, t);
}
static void ahead_waiting(void) {   // caller holds g_tmu and the pools in use: the waiting registrations whose turn it is now have their slots written again
    uint64_t sub = 0, seen = 0;
    for (int k = 0; k < 256 && g_naq && seen < VKPA_MIB; k++) {   // (seen: storage looked through for content)
        if (g_aqi >= g_naq) g_aqi = 0;
        int id = g_aq[g_aqi]; const treg_ent *e = id < g_ntreg ? &g_treg[id] : NULL;
        int waits = e && e->t.serial && !e->img && g_ahead_ser[id] == (e->t.serial | AHEAD_WAITS) && !map_get(e->t.serial) && !treg_dead(id, e);
        if (waits) {
            if (!vkpa_take(g_ahead_budget, g_ahead_b + sub, sub, e->t.L.size)) return;
            if (!ahead_filled(&e->t)) { seen += e->t.L.size; g_aqi++; if (k + 1 >= g_naq) return; continue; }
            g_ahead_ser[id] = 0; sub += e->t.L.size;
            dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
        } else if (e && (g_ahead_ser[id] & AHEAD_WAITS)) g_ahead_ser[id] = 0;
        g_aq[g_aqi] = g_aq[--g_naq];
    }
}
static void ahead_begin(void) {   // caller holds g_tmu and the pools in use: before a submission's slot writes
    g_ahead_sub = 0;
    if (atomic_load(&g_pfb) <= 0 || tex_eager()) { g_ahead_budget = 0; return; }
    uint64_t frame = vka_frame();
    if (!g_ahead_ser && !(g_ahead_ser = calloc(1u << 20, sizeof *g_ahead_ser))) return;
    int tight = g_img_short || g_psi_pressed || g_saver || g_img_gpu_gate;
    g_ahead_budget = vkpa_budget(VKA_ENV("DM_VK_POOL_AHEAD_MB", -1), g_mem_total, g_img_lim, g_img_bytes + vka_imem_zbytes() + atomic_load(&g_retired_bytes), g_ahead_b, tight);
    if (!vkpa_sweep(g_ahead_budget, g_ahead_b, g_naq != 0, frame - g_ahead_swept)) { if (g_ahead_budget) ahead_waiting(); return; }
    g_ahead_swept = frame;
    static vka_img **c; static int cap; int n = 0; uint64_t b = 0;
    if (cap < g_nlive) { vka_img **p = realloc(c, (size_t)(g_nlive + 256) * sizeof *c); if (!p) return; c = p; cap = g_nlive + 256; }
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        if (!im->ahead) continue;
        if (atomic_load(&im->last_frame) != im->ahead || im->gpu_owned) { im->ahead = 0; g_ahead_read++; continue; }
        c[n++] = im; b += im->bytes;
    }
    uint64_t want = b > g_ahead_budget - g_ahead_budget / 8 || !g_ahead_budget ? vkpa_target(g_ahead_budget) : b, done = vka_done();
    while (b > want) {   // the oldest first (few go in a sweep)
        int k = -1; for (int i = 0; i < n; i++) if (c[i] && !c[i]->holds && atomic_load(&c[i]->last_fence) <= done && (k < 0 || c[i]->ahead < c[k]->ahead)) k = i;
        if (k < 0) break;
        uint64_t sz = c[k]->bytes; vka_img *im = c[k]; c[k] = NULL;
        // (a submission in flight may have read it through its slot, not reported yet: it goes once every submission so far is done, as the prune's do)
        if (img_detach_locked_at(im, vka_fence_last() + 1)) { b -= sz; g_ahead_gone++; }
    }
    g_ahead_b = b;
    if (g_ahead_budget) ahead_waiting();
}
static void write_tex(int id, VkCommandBuffer cb, VkWriteDescriptorSet *w, VkDescriptorImageInfo *ii, uint64_t *ready) {   // caller holds g_tmu; it is let go while the image is made
    treg_ent ent = g_treg[id], *e = &ent;
    if (e->img && VKA_ENV("DM_VK_IMG_UPGRADE", 1)) e->t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // an image registration is image intent (nvn_mtl.m image_prepare), with or without the texture's IMAGE flag
    // Eager (tex_eager: the pool reads not reported, DM_VK_POOL_FB=0, or DM_VK_EAGER_TEX=1): the slot's image is made here (and uploaded) when it is not made yet, as
    // before the port. Otherwise only an image already made is named, and a slot the GPU read through the pool while it held the null view (PFB_WANT, "Texture pool reads")
    // is made here as a first use: the image the read asked for
    int want = g_pfb_st && (g_pfb_st[id] & PFB_WANT), ahead = !want && ahead_can(id, e), eager = want || ahead || tex_eager();   // (ahead: "Pool images ahead of their first read")
    if (want) g_pfb_st[id] &= (uint8_t)~PFB_WANT;
    vka_img *im = NULL;
    if (eager) {
        int filled = 1;
        pthread_mutex_unlock(&g_tmu);
        nvn_pool_use(1);
        g_first_sampled = !e->img;   // (a texture ID in the sampled table: a first use here is a sample, nvn2_sampled_content)
        im = treg_dead(id, e) || (ahead && !(filled = ahead_filled(&e->t))) ? NULL : vka_tex_get(&e->t, cb);
        g_first_sampled = 0;
        nvn_pool_use(0);
        if (im || !filled) {
            pthread_mutex_lock(&g_tmu);
            if (im) im->holds++; else if (g_treg[id].t.serial == e->t.serial) ahead_wait(id, e->t.serial);
            if (im && ahead && !im->ahead && !im->gpu_owned) { im->ahead = atomic_load(&im->last_frame); g_ahead_b += im->bytes; g_ahead_sub += im->bytes; g_ahead_n++; }
            pthread_mutex_unlock(&g_tmu);
        }
    } else {
        smap_ent *se = e->t.serial ? map_get(e->t.serial) : NULL;
        im = se ? se->im : NULL;
        if (im) im->holds++;
        pthread_mutex_unlock(&g_tmu);
    }
    // No null descriptors (g_ph_use, "Pool placeholders"): a sampled slot with no image takes a placeholder of its shape; a shape with none, or an image registration's
    // storage slot, takes its texture's own image, as the eager slots did
    VkImageView ph = VK_NULL_HANDLE;
    if (!im && g_ph_use) {
        if (!e->img) ph = pool_ph(e, cb);
        if (!ph) {
            nvn_pool_use(1);
            g_first_sampled = !e->img;
            im = treg_dead(id, e) ? NULL : vka_tex_get(&e->t, cb);
            g_first_sampled = 0;
            nvn_pool_use(0);
            if (im) { pthread_mutex_lock(&g_tmu); im->holds++; pthread_mutex_unlock(&g_tmu); atomic_fetch_add_explicit(&g_ph_own, 1, memory_order_relaxed); }
        }
    }
    // (img_storage_upgrade runs without nvn_pool_use: it copies image to image and never reads the storage)
    if (im && e->img && im->m.z) { pthread_mutex_lock(&g_tmu); img_own(im, cb); pthread_mutex_unlock(&g_tmu); }   // (shaders write it: memory of its own first)
    if (im) { pthread_mutex_lock(&g_tmu); img_relist(im, view_fmt(e, im, 0, VK_FORMAT_UNDEFINED, NULL), e->img && VKA_ENV("DM_VK_IMG_UPGRADE", 1), cb, 1); pthread_mutex_unlock(&g_tmu); }   // (1: the hold taken above)
    if (im && e->img && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { pthread_mutex_lock(&g_tmu); img_storage_upgrade(im, cb); pthread_mutex_unlock(&g_tmu); }
    VkImageView view = im ? view_of(e, im, -1, 0, VK_FORMAT_UNDEFINED) : VK_NULL_HANDLE;
    if (!view || treg_dead(id, e)) view = g_null_view;
    int none = view == g_null_view;   // (the slot names no image of its own: the null view or a placeholder)
    if (none && g_ph_use && !e->img) {   // (an image whose view failed, a finalized pool's slot: a placeholder too)
        if (!ph) ph = pool_ph(e, cb);
        if (ph) { view = ph; atomic_fetch_add_explicit(&g_ph_n, 1, memory_order_relaxed); }
    }
    pthread_mutex_lock(&g_tmu);
    if (g_pfb_st && !e->img) {   // (whether the slot holds the null view or a placeholder: a pool read of it asks for its image, pfb_hit)
        if (none) g_pfb_st[id] |= PFB_NULL; else g_pfb_st[id] &= (uint8_t)~PFB_NULL;
        if (want && im) { g_pfb_made++; g_pfb_made_b += im->bytes; if (g_pfb_st[id] & PFB_MADE) g_pfb_again++; g_pfb_st[id] |= PFB_MADE; }   // (again: an ID whose image a read made before, evicted since)
    }
    *ready = im && !none ? im->slot_ready : 0;
    if (im && !none) im->pooled = 1;   // (slots_let_go: its slots are written again before it goes)
    im_unhold_locked(im);
    if (im && e->img) { pthread_mutex_unlock(&g_tmu); vka_img_written(im); pthread_mutex_lock(&g_tmu); }   // an image registration: shaders write it (vka_tex_id_view)
    *ii = (VkDescriptorImageInfo){VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = e->img ? 2 : 0, .dstArrayElement = (uint32_t)id, .descriptorCount = 1,
                                .descriptorType = e->img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = ii};
}
// Whether vka_tex_prepare sends write_tex's slot write. One with a view, always. One with the null view (no image made, an evicted one, a finalized pool's) only with the
// pool reads reported (pfb_avail requires null descriptors for them): the prune evicts images that slots name, which are destroyed once every submission recorded before
// this write is done (vka_tex_prune_pressure_locked), so the slot must stop naming the view first; and a slot whose image is not made yet must hold a valid descriptor
// for the pool read that asks for it. Before 2026-11-12 the port dropped this write as the eager path does: the slot kept naming a destroyed view. Eager (DM_VK_POOL_FB=0)
// drops it as before (there an image a live slot names is never evicted; a finalized pool's slot keeps what it named, as before the port)
// Without null descriptors (placeholders, pool_ph) a null write is invalid: one left (a finalized pool's slot of a shape with no placeholder) is dropped, as the eager path does
static int slot_write_keep(const VkDescriptorImageInfo *ii) { return ii->imageView != VK_NULL_HANDLE || (atomic_load_explicit(&g_pfb, memory_order_relaxed) > 0 && V.null_desc); }

// ---------- Linear textures' diagnostics ----------
// A linear texture (NVN_TEXTURE_FLAGS_LINEAR / LINEAR_RENDER_TARGET), once each: at its first sample, what the sample reads and whether the CPU's writes into its storage can
// reach it; at its first re-upload, that a CPU write was seen. The replay samples every texture from an image of its own, never from its pool memory (placed or not), so the
// CPU's later writes into a linear texture's storage reach the GPU only through the dirty tracker (nvn_dirty.c: tracked range, write protection, re-upload in
// vka_tex_prepare). Zelda: Ocarina of Time rasterizes its text lines with FreeType into R8 linear textures (256x46 / 640x46, flags 0x44) whose storage holds the glyphs
// while its text boxes come out empty on the phone (2026-11-07, open): these lines say which link fails. DM_VK_LINLOG (live): at most that many lines (default 64, 0 = none)
static _Atomic int g_linlog;
static int lin_room(void) { int m = VKA_ENV("DM_VK_LINLOG", 64); return m > 0 && atomic_fetch_add(&g_linlog, 1) < m; }
static int is_linear(const vka_img *im) { return (im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) != 0; }
static const char *mode_name(int m) { return m == ST_TRACK ? "uploaded from its storage and again when the CPU writes it (tracked)" : m == ST_FILL ? "uploaded once from its storage (later CPU writes are not followed)"
                                            : m == ST_SPARSE ? "read through its sparse pool's page table" : "cleared (GPU content, its storage not read)"; }
static void lin_note_sample(vka_img *im, int id) {   // (caller does not hold g_tmu)
    if (!is_linear(im)) return;
    pthread_mutex_lock(&g_tmu);
    int first = !(im->lin_seen & 1); im->lin_seen |= 1;
    vka_img c = *im;   // (the fields read below, as they are now)
    pthread_mutex_unlock(&g_tmu);
    if (!first || !lin_room()) return;
    uint64_t size = c.L.size ? c.L.size : 1; VkBuffer b; VkDeviceSize o; VkDeviceAddress bda = 0;
    int placed = c.mem && vka_addr((uint64_t)(uintptr_t)c.mem, size, &b, &o, &bda), tracked = c.mem && nvn_dirty_span(c.mem, size) != NULL;
    char why[640] = "no dirty-tracking state (not tracked)"; if (c.mem && tracked) nvn_dirty_debug(c.span, c.mem, size, c.stamp, why, sizeof why);
    uint64_t nz = 0; if (c.mem && c.L.size) for (uint64_t i = 0; i < c.L.size; i++) nz += c.mem[i] != 0;   // (what the upload just read, as the storage holds it now)
    VLOG("linear texture serial %llu %ux%u format %#x flags %#x stride %u: first sample (texture ID %d) reads an image of its own, never the pool memory; its content: %s%s%s; "
         "its storage holds %llu nonzero bytes now; storage %p+%#llx %s (device address %#llx); in a tracked pool range: %s, follows the CPU's writes: %s; %s",
         (unsigned long long)c.serial, c.w, c.h, c.d.format, c.d.flags, c.d.stride, id, mode_name(c.mode), c.gpu_owned ? "; the GPU has written it (render target, clear, copy or shader image): its storage is no longer followed" : "",
         c.cpu_dirty ? "; a CPU write is pending" : "", (unsigned long long)nz, (const void *)c.mem, (unsigned long long)c.L.size, placed ? "in placed memory" : "not in placed memory (anonymous guest memory)",
         (unsigned long long)bda, tracked ? "yes" : "no", c.track && !c.gpu_owned ? "yes" : "no", why);
}
static void lin_note_reup(vka_img *im, size_t lo, size_t hi, int rows) {   // caller holds g_tmu
    if (!is_linear(im) || (im->lin_seen & 2)) return;
    im->lin_seen |= 2;
    if (!lin_room()) return;
    VLOG("linear texture serial %llu %ux%u format %#x: the dirty tracker saw a CPU write into its storage (bytes %#zx-%#zx of %#llx): uploaded again (%s; its first re-upload; %llu re-uploads of tracked textures in all)",
         (unsigned long long)im->serial, im->w, im->h, im->d.format, lo, hi, (unsigned long long)im->L.size, rows ? "the rows written" : "all of it", (unsigned long long)g_reup);
}

// ---------- Per-draw lookups (vka_draw.c) ----------
// A shader's binding names the shape it samples (dim: SPIR-V Dim, array, multisample, sampled type): the view is made in that shape when the image allows it, else none
static int dim_view_type(uint8_t dim) {
    int a = (dim & DMSH_VK_DIM_ARRAY) != 0;
    switch (dim & DMSH_VK_DIM_MASK) {
    case 0: return a ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
    case 1: return a ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    case 2: return VK_IMAGE_VIEW_TYPE_3D;
    case 3: return a ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    default: return -1;
    }
}
static VkImageView id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, vka_img **imo);
VkImageView vka_tex_id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    return id_view(id, cb, dim, storage, NULL);
}
static int in_fb(const vka_img *im) { for (int i = 0; i < g_nfb; i++) if (g_fb_im[i] == im) return 1; return 0; }   // (a view of a pass's own target is cut to its other levels: view_of)
// Texture ID id's storage overlaps an inline update deferred in the open pass (vka_exec.c "Inline uniform updates"; Erick's 6e47905): a draw sampling it ends the pass first
// (vka_draw.c ub_hazard), since with upload batches its first use can upload it inside the pass (gw_content would miss a write not in the GPU write list yet). 1 when it
// cannot tell: an unregistered ID, no storage, a sparse texture
int vka_tex_id_overlaps_pending_ub(int id) {
    if (id <= 0) return 1;
    pthread_mutex_lock(&g_tmu);
    int r = 1;
    if (id < g_ntreg && g_treg[id].t.serial) {
        const tex_t *t = &g_treg[id].t;
        if (t->mem && t->L.size && !(t->d.flags & NVN_TEXTURE_FLAGS_SPARSE)) r = vka_ub_pending_overlap((uint64_t)(uintptr_t)t->mem, t->L.size);
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// The image is one of the open pass's attachments, or may share memory with one (bar_hazard only; view_of and the view memo keep in_fb). Two vka_img can name the same
// bytes: sparse- or virtual-pool-bound images (im->vbind / vpool, vka_sparse.c) bind the same physical pages, and textures of other serials can lie over a target's guest
// storage. Guest ranges are compared half-open (adjacent ones do not overlap); storage not known on either side counts as an overlap, so the pass ends. Erick's b6a3bfb
static int in_fb_or_alias(const vka_img *im) {
    if (in_fb(im)) return 1;
    if (!im->mem || !im->L.size) return 1;
    uint64_t a = (uint64_t)(uintptr_t)im->mem;
    for (int i = 0; i < g_nfb; i++) {
        const vka_img *f = g_fb_im[i];
        if (!f || !f->mem || !f->L.size) return 1;
        // Two residency images (vbind: tiles bound to the physical pages behind their mappings, sparse_bind) may share Vulkan memory at different guest addresses, which
        // the guest ranges cannot show: counted as an overlap. (vtrack images hold an uploaded copy of their own, so their guest range is what matters)
        if (im->vbind && f->vbind) return 1;
        uint64_t b = (uint64_t)(uintptr_t)f->mem;
        if (a <= b ? b - a < im->L.size : a - b < f->L.size) return 1;
    }
    return 0;
}
// Texture ID id stands for an image the open pass draws into (any level), or one that may share memory with it (in_fb_or_alias): a draw sampling it after a game barrier
// inside the pass needs the pass ended first (vka_draw.c bar_hazard). A registered ID with no image mapped counts as one too, since what it samples is not known
// (make_images has ended the pass for a new image before bar_hazard looks, so it is rare)
int vka_tex_id_in_pass(int id) {
    if (!g_nfb || id <= 0) return 0;
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    if (id < g_ntreg && g_treg[id].t.serial) { smap_ent *e = map_get(g_treg[id].t.serial); r = !e || !e->im || in_fb_or_alias(e->im); }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
typedef struct { int id; uint8_t dim, nearest; uint32_t ver, gen; vka_img *im; VkImageView v; } vmemo;   // nearest: view_unfiltered of v
static vmemo g_vm[2048]; static struct { int id; uint32_t ver; VkSampler s[3]; } g_sm[512];
static inline vmemo *vm_slot(int id, uint8_t dim) { return &g_vm[((unsigned)id * 7u + dim) & 2047]; }
static inline int vm_hit(const vmemo *m, int id, uint8_t dim) {
    return m->id == id && m->dim == dim && g_tver && m->ver == atomic_load_explicit(&g_tver[id], memory_order_acquire) && m->gen == atomic_load_explicit(&g_tgen, memory_order_acquire) && !in_fb(m->im);
}
// The format of the image's view v is a float or depth one that this device samples but cannot filter linearly (sampler_of's iv 2). Said once a format
static int view_unfiltered(vka_img *im, VkImageView v) {
    VkFormat f = VK_FORMAT_UNDEFINED;
    if (im->f.kind == 1 || im->f.kind == 2) return 0;   // (integer views have their own twin)
    pthread_mutex_lock(&g_tmu); for (view_ent *e = VIEWS(im); e; e = e->next) if (e->v == v) { f = e->f; break; } pthread_mutex_unlock(&g_tmu);
    if (!f || (feats(f) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) return 0;
    static VkFormat seen[16]; static int ns; int k = 0; while (k < ns && seen[k] != f) k++;   // (the recording thread)
    if (k == ns && ns < 16) { seen[ns++] = f; VLOG("views of VkFormat %d cannot be filtered on this device: sampled with the nearest texel (DM_VK_NEAREST_UNFILTERED=0: with the game's filter, undefined)", f); }
    return 1;
}
static _Thread_local int t_view_near;   // vka_tex_id_view_rec's view_unfiltered, for vka_tex_id_view_samp_rec
// vka_tex_id_view for the recording thread (one thread at a time: the replay worker, or the submitting thread inline), with the memo; storage images take the full path
VkImageView vka_tex_id_view_rec(int id, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout) {
    if (layout) *layout = VK_IMAGE_LAYOUT_GENERAL;
    if (storage || id <= 0 || id >= (1 << 20) || !VKA_ENV("DM_VK_TEX_MEMO", 1)) {
        vka_img *im = NULL; VkImageView v = id_view(id, cb, dim, storage, &im);
        if (v && im && !storage) t_view_near = view_unfiltered(im, v);
        return v;
    }
    vmemo *m = vm_slot(id, dim);
    if (vm_hit(m, id, dim)) { img_touch(m->im); t_view_near = m->nearest; return m->v; }
    uint32_t gen = atomic_load_explicit(&g_tgen, memory_order_acquire), ver = g_tver ? atomic_load_explicit(&g_tver[id], memory_order_acquire) : 0;
    vka_img *im = NULL; VkImageView v = id_view(id, cb, dim, 0, &im);
    if (v && im) t_view_near = view_unfiltered(im, v);
    // (not a view that fell back to the image's own format while the image could not be made again: asked for again at the next draw)
    if (v && im && g_tver && !in_fb(im) && !vka_tex_id_relist_pending(id, dim, 0)) *m = (vmemo){id, dim, (uint8_t)t_view_near, ver, gen, im, v};
    return v;
}
// The same read through sampler ID sid (0: not known), whose pinned level a view of the open pass's own target follows (fb_view_levels). Such a view is never memoized
// (above), so the memo needs no sampler
VkImageView vka_tex_id_view_samp_rec(int id, int sid, VkCommandBuffer cb, uint8_t dim, int storage, VkImageLayout *layout, int *nearest) {
    t_view_sid = sid; t_view_near = 0; VkImageView v = vka_tex_id_view_rec(id, cb, dim, storage, layout); t_view_sid = 0;
    if (nearest) *nearest = t_view_near && VKA_ENV("DM_VK_NEAREST_UNFILTERED", 1);
    return v;
}
int vka_tex_id_pending_rec(int id, uint8_t dim) {   // 0 at once when the memo holds the ID (its image was made, with its view's format)
    if (id > 0 && id < (1 << 20) && VKA_ENV("DM_VK_TEX_MEMO", 1) && vm_hit(vm_slot(id, dim), id, dim)) return 0;
    return vka_tex_id_pending(id) || vka_tex_id_relist_pending(id, dim, 0);
}
VkSampler vka_samp_id_rec(int id, int iv) {
    if (iv < 0 || iv > 2) iv = 0;
    if (id <= 0 || id >= 4096 * 4 || !g_sver || !VKA_ENV("DM_VK_TEX_MEMO", 1)) return vka_samp_id(id, iv);
    uint32_t ver = atomic_load_explicit(&g_sver[id], memory_order_acquire);
    typeof(g_sm[0]) *m = &g_sm[id & 511];
    if (m->id == id && m->ver == ver && m->s[iv]) return m->s[iv];
    if (m->id != id || m->ver != ver) { m->id = id; m->ver = ver; m->s[0] = m->s[1] = m->s[2] = VK_NULL_HANDLE; }
    return m->s[iv] = vka_samp_id(id, iv);
}
static VkImageView id_view(int id, VkCommandBuffer cb, uint8_t dim, int storage, vka_img **imo) {
    int writes = wbf_view_writes(storage), atomic = (storage & VKA_VIEW_ATOMIC) != 0; storage &= VKA_VIEW_STORAGE;   // (VKA_VIEW_RO: a shader image the shader only reads; Banana Native #276)
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { pthread_mutex_unlock(&g_tmu); return VK_NULL_HANDLE; }
    treg_ent e = g_treg[id];
    if (storage && VKA_ENV("DM_VK_IMG_UPGRADE", 1)) e.t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // bound to an image slot: image intent (img_storage_upgrade)
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(1); g_first_sampled = !storage; vka_img *im = treg_dead(id, &e) ? NULL : vka_tex_get(&e.t, cb); g_first_sampled = 0; nvn_pool_use(0);
    if (!im) return VK_NULL_HANDLE;
    int vt = dim_view_type(dim);
    if (vt < 0) return VK_NULL_HANDLE;
    if (((dim & DMSH_VK_DIM_MS) != 0) != (im->samples > 1)) return VK_NULL_HANDLE;
    if (storage && im->m.z) { pthread_mutex_lock(&g_tmu); img_own(im, cb); pthread_mutex_unlock(&g_tmu); }   // (a shader image: memory of its own before the draw writes it; vka_tex_id_storage_pending ended the pass)
    if (!storage && im->m.size >= big_min()) { pthread_mutex_lock(&g_tmu); im->nsamp++; pthread_mutex_unlock(&g_tmu); }   // (DM_VK_BIGIMG_MB: bound for sampling)
    // The sampled type must be the image format's class (float / sint / uint): another class is undefined in Vulkan
    int want = dim & DMSH_VK_DIM_SINT ? 2 : dim & DMSH_VK_DIM_UINT ? 1 : 0, have = im->f.kind == 1 ? 1 : im->f.kind == 2 ? 2 : 0;
    // An integer shader image over a float texture of 4-byte texels (agl's upscaler stores its RGBA8 and R11G11B10F output as packed R32_UINT words): an R32_UINT /
    // R32_SINT view, the same bits. The image takes that view once its format list has the format (Learned view formats): the pair is learned at the first such binding,
    // and images made from then on, in this run and the next ones, take it; until then the binding reads as unbound, as before. Learned before the storage upgrade below:
    // when the image's own format has no storage support (B10G11R11_UFLOAT on Adreno) its storage use can only come through this view (storage_able, vl_storage), so the
    // upgrade refused it and returned before the pair was ever learned, and only a hand-written vk_view_formats.txt had it. An image without storage use that learns the
    // pair is remade with the view at once when no pass is open (make_images: the draw's images made before its pass); inside the draw's pass (its descriptor writes, the
    // pass not ended for a remake since vka_tex_id_storage_pending asked storage_able before the pair existed) img_storage_upgrade refuses, the binding stays unbound this
    // time, and the next draw's pending check ends the pass and remakes it
    VkFormat over = VK_FORMAT_UNDEFINED;
    if (storage && atomic && V.img_atomic64 && (im->f.vk == VK_FORMAT_R32G32_UINT || im->f.vk == VK_FORMAT_R32G32_SINT) && (want == 1 || want == 2))
        over = want == 2 ? VK_FORMAT_R64_SINT : VK_FORMAT_R64_UINT;
    if (!over && storage && want && !have && im->f.kind == 0 && !compressed(&im->f) && vl_bytes(im->f.vk) == 4) {
        over = want == 1 ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SINT;
        pthread_mutex_lock(&g_tmu); int listed = img_lists(im, over); pthread_mutex_unlock(&g_tmu);
        if (!listed) {   // learns the pair (once)
            pthread_mutex_lock(&g_vlmu); int learned = vl_learn(im->f.vk, over, im->w, im->h); pthread_mutex_unlock(&g_vlmu);
            if (learned) VLOG("texture serial %llu (VkFormat %d, %ux%u) bound as an integer shader image: its image has no VkFormat %d view; learned (images of this format and size made from now on, and in the next runs, take it)%s",
                              (unsigned long long)im->serial, im->f.vk, im->w, im->h, over, g_rp_open ? "; unbound this time (a render pass is open), made again with it at its next binding"
                              : (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && !VKA_ENV("DM_VK_VIEW_REMAKE", 1) ? "; unbound for the life of this image (it has storage use: not remade)" : "; made again with it now");
        }
    }
    // The view's format in the image's list, before its storage use is asked for (one step when both are missing)
    if (storage) { pthread_mutex_lock(&g_tmu); img_relist(im, view_fmt(&e, im, 1, over, NULL), VKA_ENV("DM_VK_IMG_UPGRADE", 1), cb, 0); pthread_mutex_unlock(&g_tmu); }
    if (storage && !(im->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { pthread_mutex_lock(&g_tmu); int ok = img_storage_upgrade(im, cb); pthread_mutex_unlock(&g_tmu); if (!ok) return VK_NULL_HANDLE; }
    // Bound as a shader image: the GPU writes it (nvn_mtl.m mtl_tex_gpu_owned: ShaderWrite usage), so its storage is no longer its content. Without this a CPU write near a
    // tracked image's pages re-uploaded stale storage over what a compute pass wrote (DKB's 1x1 R16F texture, re-uploaded in the level). Only a binding the shader writes
    // (DMSH_VK_BF_RW, or a host pass's output): a shader image only read is not a write (vka_wbfollow.h wbf_view_writes: Mario Tennis Fever's glyph cache)
    if (writes) vka_img_written(im);
    if (!storage && !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return VK_NULL_HANDLE;
    if (over) {   // (the image as it is now: remade above when it had no storage use, with the formats learned by then)
        pthread_mutex_lock(&g_tmu); int listed = img_lists(im, over); pthread_mutex_unlock(&g_tmu);
        if (!listed) return VK_NULL_HANDLE;
        have = want;
    }
    if (want != have && !(im->f.kind >= 3 && want == 0)) return VK_NULL_HANDLE;
    if (!storage) { pthread_mutex_lock(&g_tmu); img_relist(im, view_fmt(&e, im, 0, over, NULL), 0, cb, 0); pthread_mutex_unlock(&g_tmu); }
    if (!storage) lin_note_sample(im, id);   // (a linear texture's first sample: what it reads, once)
    // Without eager slots a texture a draw binds is made here while its pool slot may still hold the null view (written before the image existed): the slot is written
    // again at the next submission (vka_tex_prepare), so a shader reading the same ID through the pool sees the image without waiting for its read to be reported
    // (upstream eden/v0.3.11 writes the slot here at once, "What each slot of the pool tables holds"; a write at prepare keeps every slot write where it was)
    if (!storage && !e.img && g_pfb_st) { pthread_mutex_lock(&g_tmu); if (g_pfb_st[id] & PFB_NULL) dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); pthread_mutex_unlock(&g_tmu); }
    if (imo) *imo = im;
    return view_of(&e, im, vt, storage, over);
}
// The SPIR-V Image Format of an integer VkFormat a storage view can have (0: none, Unknown is declared): vka_spv_img_retype writes it in the retyped module, so a read needs no
// STORAGE_READ_WITHOUT_FORMAT support for the format. R64 formats are left out (Int64ImageEXT)
static uint8_t spv_int_format(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R32G32B32A32_UINT: return 30; case VK_FORMAT_R16G16B16A16_UINT: return 31; case VK_FORMAT_R8G8B8A8_UINT: return 32; case VK_FORMAT_R32_UINT: return 33;
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: return 34; case VK_FORMAT_R32G32_UINT: return 35; case VK_FORMAT_R16G16_UINT: return 36; case VK_FORMAT_R8G8_UINT: return 37;
    case VK_FORMAT_R16_UINT: return 38; case VK_FORMAT_R8_UINT: return 39;
    case VK_FORMAT_R32G32B32A32_SINT: return 21; case VK_FORMAT_R16G16B16A16_SINT: return 22; case VK_FORMAT_R8G8B8A8_SINT: return 23; case VK_FORMAT_R32_SINT: return 24;
    case VK_FORMAT_R32G32_SINT: return 25; case VK_FORMAT_R16G16_SINT: return 26; case VK_FORMAT_R8G8_SINT: return 27; case VK_FORMAT_R16_SINT: return 28; case VK_FORMAT_R8_SINT: return 29;
    default: return 0;
    }
}
// Texture ID id's integer class as id_view checks a storage or sampled binding against it (the image's format: 1 unsigned, 2 signed; 0 a float, normalized or depth format, or no
// texture), and *spv_fmt the SPIR-V Image Format of the view a storage binding of it gets (0: none). That view is in the image's own format, the texture's (vka_tex_get
// makes it from that format; same_shape shares an integer image only at the same VkFormat), whatever format the texture view names: img_create gives an integer image no
// other view format, so vka_view falls back to its own. A registration whose view format is of another class than its texture's is not answered (0). For vka_draw.c
// img_retype_of (storage and sampled images bound to integer textures; a sampled one keeps format Unknown, *spv_fmt unused)
int vka_tex_id_int_class(int id, uint8_t *spv_fmt) {
    *spv_fmt = 0;
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { pthread_mutex_unlock(&g_tmu); return 0; }
    treg_ent e = g_treg[id];
    pthread_mutex_unlock(&g_tmu);
    vka_fmt tf, vf;
    if (!vka_fmt_of(e.t.d.format, &tf) || (tf.kind != 1 && tf.kind != 2)) return 0;
    if (!vka_fmt_of(e.has_v && e.v.set_format ? e.v.format : e.t.d.format, &vf)) vf = tf;
    if (vf.kind != tf.kind) return 0;
    uint8_t f = spv_int_format(tf.vk);   // (not the view format's: a declared format must be the bound view's, and that view is in tf.vk)
    if ((f >= 30) != (tf.kind == 1)) f = 0;   // (a format table that names another class: Unknown rather than a wrong format)
    *spv_fmt = f;
    return tf.kind;
}
// The same question for a draw's sampled or storage binding of shape dim (vka_draw.c img_retype_of, graphics stages), on the recording thread, without its storage view's
// format (graphics modules keep format Unknown). A draw asks it for every float texture binding, so the view memo answers first: an entry for (id, dim) is a view that
// id_view gave that shape, which it gives an integer image only for an integer dim, so a float dim's hit is a float texture (0). Otherwise the two formats are read
// under the lock (not the whole registration, as vka_tex_id_int_class copies it)
int vka_tex_id_int_class_rec(int id, uint8_t dim) {
    if (id > 0 && id < (1 << 20) && !(dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT)) && VKA_ENV("DM_VK_TEX_MEMO", 1) && vm_hit(vm_slot(id, dim), id, dim)) return 0;
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { pthread_mutex_unlock(&g_tmu); return 0; }
    int tfmt = (int)g_treg[id].t.d.format, vfmt = g_treg[id].has_v && g_treg[id].v.set_format ? (int)g_treg[id].v.format : tfmt;
    pthread_mutex_unlock(&g_tmu);
    vka_fmt tf, vf;
    if (!vka_fmt_of(tfmt, &tf) || (tf.kind != 1 && tf.kind != 2)) return 0;
    if (!vka_fmt_of(vfmt, &vf)) vf = tf;
    return vf.kind == tf.kind ? tf.kind : 0;
}
vka_img *vka_tex_id_img(int id, VkCommandBuffer cb) {   // the image of texture ID id (DM_VK_NANSCAN), NULL = none
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { pthread_mutex_unlock(&g_tmu); return NULL; }
    treg_ent e = g_treg[id];
    pthread_mutex_unlock(&g_tmu);
    nvn_pool_use(1); vka_img *im = treg_dead(id, &e) ? NULL : vka_tex_get(&e.t, cb); nvn_pool_use(0);
    return im;
}
// DM_VK_NANSCAN_DUMP: level 0 of texture ID id as its storage holds it now (deswizzled), written to DM_TEMP as nan-now-<serial>.blk
void vka_tex_id_dump(int id) {
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = g_treg[id];
    pthread_mutex_unlock(&g_tmu);
    vka_fmt f; if (!e.t.mem || !vka_fmt_of(e.t.d.format, &f)) return;
    uint32_t bx = (e.t.d.width + f.bw - 1) / f.bw, by = (e.t.d.height + f.bh - 1) / f.bh; size_t pitch = (size_t)bx * f.bpb, n = pitch * by;
    uint8_t *buf = malloc(n); if (!buf) return;
    nvn_pool_use(1); int bad = treg_dead(id, &e) || (e.t.pool && !nvn_pool_live(e.t.pool, NULL, NULL)) || nvn_deswizzle(&e.t.d, 0, 0, e.t.mem, buf, pitch); nvn_pool_use(0);   // (a finalized pool's storage is not read)
    if (!bad) {
        char fn[512]; snprintf(fn, sizeof fn, "%s/nan-now-%llu.blk", getenv("DM_TEMP") ? getenv("DM_TEMP") : "/data/local/tmp", (unsigned long long)e.t.serial);
        FILE *fo = fopen(fn, "wb"); if (fo) { fwrite(buf, 1, n, fo); fclose(fo); VLOG("NaN scan: texture ID %d serial %llu storage %p (pool flags %#x, layout %d): level 0 as it is now written to %s", id, (unsigned long long)e.t.serial, (void *)e.t.mem, pool_flags(e.t.pool), e.t.has_layout, fn); }
    }
    free(buf);
}
// DM_VK_NANSCAN: texture ID id's storage now against its last upload: changed with the tracker's knowledge (re-uploaded at the next submission) or without it (a missed write)
void vka_tex_id_check(int id) {
    nvn_pool_use(1); pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { pthread_mutex_unlock(&g_tmu); nvn_pool_use(0); return; }
    smap_ent *e = map_get(g_treg[id].t.serial); vka_img *im = e ? e->im : NULL;
    if (im && im->track && !im->gpu_owned && im->mem && im->hash && !img_pool_dead(im)) {
        uint64_t h = mem_hash(im->mem, im->L.size); int dirty = nvn_dirty_since_span(im->span, im->mem, im->L.size, im->stamp);
        static _Atomic int n; if (h != im->hash && atomic_fetch_add(&n, 1) < 32) { char why[600]; nvn_dirty_debug(im->span, im->mem, im->L.size, im->stamp, why, sizeof why);
            {   // the mapping's protection as the kernel has it (diagnostic)
                FILE *f = fopen("/proc/self/maps", "re"); char ln[512]; uintptr_t a = (uintptr_t)im->mem;
                while (f && fgets(ln, sizeof ln, f)) { unsigned long lo, hi; if (sscanf(ln, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) { size_t k = strlen(why); ln[strcspn(ln, "\n")] = 0; snprintf(why + k, sizeof why - k, "; maps: %s", ln); break; } }
                if (f) fclose(f);
            }
            VLOG("NaN scan: texture ID %d serial %llu storage %p+%#llx changed since its upload; the dirty tracker %s: %s", id, (unsigned long long)im->serial, (const void *)im->mem, (unsigned long long)im->L.size, dirty ? "knows (re-upload pending)" : "MISSED it", why); }
    }
    pthread_mutex_unlock(&g_tmu); nvn_pool_use(0);
}
// What texture ID id is, for a report: its texture, the registration's view and the image (or why there is none)
void vka_tex_id_desc(int id, char *b, size_t n) {
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { snprintf(b, n, "not registered"); pthread_mutex_unlock(&g_tmu); return; }
    treg_ent e = g_treg[id]; smap_ent *m = map_get(e.t.serial); vka_img *im = m ? m->im : NULL;
    pthread_mutex_unlock(&g_tmu);
    const view_t *v = e.has_v ? &e.v : NULL;
    int sw = v && v->set_swizzle ? v->swz[0] | v->swz[1] << 3 | v->swz[2] << 6 | v->swz[3] << 9 : e.t.set_swz ? e.t.swz : -1;   // (NVN channels: 0 zero 1 one 2 R 3 G 4 B 5 A)
    snprintf(b, n, "serial %llu target %d format %#x %ux%ux%u levels %u flags %#x%s; view target %d layers %u+%u format %#x swizzle %d%d%d%d%s; image %s %ux%ux%u layers %u usage %#x [storage %p, image of serial %llu %p]",
             (unsigned long long)e.t.serial, e.t.d.target, e.t.d.format, e.t.d.width, e.t.d.height, e.t.d.depth, e.t.d.levels, e.t.d.flags, e.img ? " (image slot)" : "",
             v && v->set_target ? v->target : -1, v && v->set_layers ? v->min_layer : 0, v && v->set_layers ? v->nlayers : 0, v && v->set_format ? v->format : 0,
             sw < 0 ? 2 : sw & 7, sw < 0 ? 3 : sw >> 3 & 7, sw < 0 ? 4 : sw >> 6 & 7, sw < 0 ? 5 : sw >> 9 & 7, sw < 0 ? " (none set)" : v && v->set_swizzle ? " (view)" : " (texture)",
             im ? "made" : m ? "refused" : "not made", im ? im->w : 0, im ? im->h : 0, im ? im->depth : 0, im ? im->layers : 0, im ? im->usage : 0,
             (const void *)e.t.mem, im ? (unsigned long long)im->serial : 0ull, (void *)im);
}
// Diagnostic (DM_VK_TEXSTAT_FS, vka_draw.c): the image texture ID id names now (a reference, dropped with vka_tex_drop), and whether view v is one of that image's views
vka_img *vka_tex_id_acquire(int id, VkImageView v, int *own_view) {
    pthread_mutex_lock(&g_tmu);
    vka_img *im = NULL; *own_view = 0;
    if (id > 0 && id < g_ntreg && g_treg[id].t.serial) { smap_ent *m = map_get(g_treg[id].t.serial); im = m ? m->im : NULL; }
    if (im) { im->refs++; im->holds++; for (view_ent *e = im->views; e; e = e->next) if (e->v == v) *own_view = 1; }
    pthread_mutex_unlock(&g_tmu);
    return im;
}
void vka_samp_id_desc(int id, char *b, size_t n) {
    pthread_mutex_lock(&g_tmu);
    if (id == VKA_SAMP_ZERO) snprintf(b, n, "pool slot 0, NVN's reserved sampler (linear, no mipmaps, clamp to edge)");
    else if (id <= 0 || id >= g_nsreg) snprintf(b, n, "sampler ID %d not registered", id);
    else { samp_par p = g_sreg[id]; snprintf(b, n, "sampler ID %d: filter %d/%d wrap %d/%d/%d compare mode %d func %d reduction %d lod %g..%g bias %g", id, p.minf, p.magf, p.ws, p.wt, p.wr,
                                             p.cmp_mode, p.cmp_func, p.reduction, p.lod_min, p.lod_max, p.lod_bias); }
    pthread_mutex_unlock(&g_tmu);
}
// 1 when texture ID id's image (or registration) can form a Vulkan cube / cube-array view (square, 6+ layers a multiple of 6, 1 sample, view layers >= 6); 0 otherwise
int vka_tex_id_can_cube(int id) {
    pthread_mutex_lock(&g_tmu);
    int ok = 1;
    if (id > 0 && id < g_ntreg && g_treg[id].t.serial) {
        const treg_ent *e = &g_treg[id]; smap_ent *m = map_get(e->t.serial); const vka_img *im = m ? m->im : NULL;
        uint32_t w = im ? im->w : e->t.d.width, h = im ? im->h : e->t.d.height;
        uint32_t layers = im ? im->layers : (e->t.d.target == NVN_TEXTURE_TARGET_CUBEMAP ? 6 : e->t.d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY || e->t.d.target == NVN_TEXTURE_TARGET_2D_ARRAY ? e->t.d.depth : 1);
        uint32_t samples = im ? im->samples : e->t.d.samples;
        uint32_t a0 = e->has_v && e->v.set_layers ? e->v.min_layer : 0;
        uint32_t na = e->has_v && e->v.set_layers && e->v.nlayers ? e->v.nlayers : (layers > a0 ? layers - a0 : 0);
        if (im && im->d.target == NVN_TEXTURE_TARGET_3D) na = 1;
        int compat = im ? img_cube_compat(im) : w == h && layers >= 6 && !(layers % 6) && samples <= 1;
        // (a view counted in cubes, or a layer sampled as a cube: its faces, as view_of takes them: cube_view_layers)
        if (e->has_v && VKA_ENV("DM_VK_CUBE_VIEW_FIX", 1)) {
            int tgt = e->v.set_target ? e->v.target : e->t.d.target; uint32_t b0 = a0, bn = na;
            if (cube_view_range(e->v.set_layers, e->v.min_layer, e->v.nlayers, tgt == NVN_TEXTURE_TARGET_CUBEMAP || tgt == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY, 1, compat, layers, &b0, &bn)) na = bn;
        }
        ok = compat && na >= 6;
    }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
// Texture ID id as a buffer texture (NVN_TEXTURE_TARGET_BUFFER, which has no image: vka_buf_view binds its storage in place): its guest address, its bytes (elements times
// the texel) and the format a texel buffer view of it takes (its view's format when the registration names one; an 8-bit sRGB format as its UNORM twin, the raw bytes).
// 0: not a registered buffer texture, its pool finalized since, or a format with no texel of whole bytes (depth, block-compressed)
int vka_tex_id_buffer(int id, uint64_t *addr, uint64_t *bytes, VkFormat *fmt, uint32_t *texel) {
    pthread_mutex_lock(&g_tmu);
    if (id <= 0 || id >= g_ntreg || !g_treg[id].t.serial) { pthread_mutex_unlock(&g_tmu); return 0; }
    treg_ent e = g_treg[id];
    pthread_mutex_unlock(&g_tmu);
    if (e.t.d.target != NVN_TEXTURE_TARGET_BUFFER || !e.t.mem || treg_dead(id, &e)) return 0;
    vka_fmt f;
    if (!vka_fmt_of(e.has_v && e.v.set_format ? e.v.format : e.t.d.format, &f) || f.kind >= 3 || f.dec || f.bw > 1 || f.bh > 1 || !f.bpb) return 0;
    *addr = (uint64_t)(uintptr_t)e.t.mem; *bytes = (uint64_t)(e.t.d.width ? e.t.d.width : 1) * f.bpb; *fmt = f.vk; *texel = f.bpb;
    return 1;
}
int vka_tex_id_target(int id) {
    pthread_mutex_lock(&g_tmu);
    int t = id > 0 && id < g_ntreg && g_treg[id].t.serial ? (g_treg[id].has_v && g_treg[id].v.set_target ? g_treg[id].v.target : g_treg[id].t.d.target) : -1;
    pthread_mutex_unlock(&g_tmu);
    return t;
}
// The binding of texture ID id in shape dim (a shader image: storage) asks its image for a view in a format its list lacks, and only an open render pass can stand in the way
// of making it again: the draw ends its pass first (make_images). A binding id_view gives no view does not count (another class or sample count than the shader's, a finalized
// pool, no sampled use): it is never made again there, and every draw with it would end its pass
int vka_tex_id_relist_pending(int id, uint8_t dim, int storage) {
    pthread_mutex_lock(&g_tmu);
    smap_ent *s = id > 0 && id < g_ntreg && g_treg[id].t.serial ? map_get(g_treg[id].t.serial) : NULL;
    int r = 0; const treg_ent *e = s && s->im ? &g_treg[id] : NULL;
    if (e && s->im->f.kind == 0 && !s->im->no_relist && ((e->has_v && e->v.set_format) || (dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT)) || e->t.d.format != s->im->d.format)) {
        int want = dim & DMSH_VK_DIM_SINT ? 2 : dim & DMSH_VK_DIM_UINT ? 1 : 0;
        VkFormat over = storage && want && !compressed(&s->im->f) && vl_bytes(s->im->f.vk) == 4 ? want == 1 ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SINT : VK_FORMAT_UNDEFINED;   // (as id_view)
        int usable = dim_view_type(dim) >= 0 && ((dim & DMSH_VK_DIM_MS) != 0) == (s->im->samples > 1) && (storage || (s->im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) && !treg_dead(id, e);
        if (usable && (!want || over)) { vkrl_in q = relist_in(s->im, view_fmt(e, s->im, storage, over, NULL), VK_NULL_HANDLE, 0); r = vkrl_ends_pass(&q); }
    }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
int vka_tex_id_storage_pending(int id) {
    pthread_mutex_lock(&g_tmu);
    smap_ent *e = id > 0 && id < g_ntreg && g_treg[id].t.serial ? map_get(g_treg[id].t.serial) : NULL;
    int r = e && e->im && ((!(e->im->usage & VK_IMAGE_USAGE_STORAGE_BIT) && storage_able(e->im) && !e->im->holds) || e->im->m.z);   // (a zero-shared image gets memory of its own: outside the pass too)
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// A buffer texture never gets an image here (img_create_; vka_tbuf.c copies one for an image binding, vka_draw.c make_images): not pending, or every draw that bound
// one ended its render pass for an image that was never made
int vka_tex_id_pending(int id) {
    pthread_mutex_lock(&g_tmu);
    int r = id > 0 && id < g_ntreg && g_treg[id].t.serial && g_treg[id].t.d.target != NVN_TEXTURE_TARGET_BUFFER && !map_get(g_treg[id].t.serial);
    pthread_mutex_unlock(&g_tmu);
    return r;
}
VkSampler vka_samp_id(int id, int iv) {
    pthread_mutex_lock(&g_tmu);
    VkSampler s = VK_NULL_HANDLE; if (iv < 0 || iv > 2) iv = 0;
    if (id == VKA_SAMP_ZERO) { static VkSampler z[3]; if (!(s = z[iv])) s = z[iv] = sampler_of(&g_samp_zero, iv); pthread_mutex_unlock(&g_tmu); return s; }
    if (id > 0 && id < g_nsreg) {
        if (id >= g_nsres) { int n = g_nsreg; g_sres = realloc(g_sres, (size_t)n * sizeof *g_sres); memset(g_sres + g_nsres, 0, (size_t)(n - g_nsres) * sizeof *g_sres); g_nsres = n; }
        if (!(s = g_sres[id][iv])) s = g_sres[id][iv] = sampler_of(&g_sreg[id], iv);
    }
    pthread_mutex_unlock(&g_tmu);
    return s;
}
VkSampler vka_samp_default(void) {
    static VkSampler s;
    if (!s) { VkSamplerCreateInfo ci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
              vk.vkCreateSampler(V.dev, &ci, NULL, &s); }
    return s;
}

// Diagnostic (live): DM_VK_READWATCH=<KiB>, once per value: the storage pages of every image the GPU wrote (at most that size; -1: any size) are made inaccessible, and
// the first CPU access to each (the game reading what it believes the GPU rendered there, which the replay never writes back unless the texture is linear) is logged
#include <ucontext.h>
#include <sys/syscall.h>
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc));
enum { RW_N = 8192, RW_HITS = 256 };
static struct { uintptr_t lo, hi; uint64_t serial; uint32_t w, h, fmt; } g_rwr[RW_N]; static _Atomic int g_nrwr;
static struct { uintptr_t a, pc; int w, tid, i; } g_rwh[RW_HITS]; static _Atomic int g_nrwh; static int g_rwh_logged;
static int rw_fault(void *addr, int is_write, void *uc) {
    uintptr_t a = (uintptr_t)addr; int n = atomic_load(&g_nrwr);
    for (int i = 0; i < n; i++) if (a >= g_rwr[i].lo && a < g_rwr[i].hi) {
        int k = atomic_fetch_add(&g_nrwh, 1);
        if (k < RW_HITS) { g_rwh[k].a = a; g_rwh[k].w = is_write; g_rwh[k].i = i; g_rwh[k].tid = (int)syscall(__NR_gettid);
            g_rwh[k].pc = uc ? (uintptr_t)((ucontext_t *)uc)->uc_mcontext.pc : 0; }
        uintptr_t pg = a & ~(uintptr_t)4095; syscall(__NR_mprotect, pg, 4096, PROT_READ | PROT_WRITE);
        return 1;
    }
    return 0;
}
static void read_watch(void) {
    static int was, hooked; int kb = VKA_ENV("DM_VK_READWATCH", 0);
    int nh = atomic_load(&g_nrwh); if (nh > RW_HITS) nh = RW_HITS;
    for (; g_rwh_logged < nh; g_rwh_logged++) { typeof(g_rwh[0]) *h = &g_rwh[g_rwh_logged];
        VLOG("read watch: the CPU %s %#lx (pc %#lx, thread %d): storage %#lx-%#lx of texture serial %llu %ux%u format %#x, which the GPU wrote", h->w ? "writes" : "reads", (unsigned long)h->a, (unsigned long)h->pc, h->tid,
             (unsigned long)g_rwr[h->i].lo, (unsigned long)g_rwr[h->i].hi, (unsigned long long)g_rwr[h->i].serial, g_rwr[h->i].w, g_rwr[h->i].h, g_rwr[h->i].fmt); }
    if (kb == was) return;
    was = kb; if (!kb) return;
    if (!hooked) { hooked = 1; dm_fault_hook_register(rw_fault); }
    int n = atomic_load(&g_nrwr); uint64_t bytes = 0;
    for (int i = 0; i < g_nlive && n < RW_N; i++) { vka_img *im = g_live[i];
        if (!im->gpu_owned || !im->mem || im->vpool || img_pool_dead(im) || !im->L.size) continue;
        if (kb > 0 && im->L.size > (uint64_t)kb << 10) continue;
        uintptr_t lo = ((uintptr_t)im->mem + 4095) & ~(uintptr_t)4095, hi = ((uintptr_t)im->mem + im->L.size) & ~(uintptr_t)4095;
        if (hi <= lo) continue;
        g_rwr[n].lo = lo; g_rwr[n].hi = hi; g_rwr[n].serial = im->serial; g_rwr[n].w = im->w; g_rwr[n].h = im->h; g_rwr[n].fmt = im->d.format; n++; bytes += hi - lo;
    }
    int n0 = atomic_load(&g_nrwr); atomic_store(&g_nrwr, n);
    int bad = 0; for (int i = n0; i < n; i++) if (mprotect((void *)g_rwr[i].lo, g_rwr[i].hi - g_rwr[i].lo, PROT_NONE)) bad++;
    VLOG("read watch: %d storages of GPU-written images (%.1f MiB) made inaccessible (%d failed)", n - n0, bytes / 1048576.0, bad);
}
// ---------- Draining image memory blocks ----------
// Small images share 32 MiB blocks (vka_imgmem.c), and a block goes back only when its last image goes. A new image takes the fullest block with room, which halved what
// Ocarina of Time left free in blocks in Hyrule Field (546 -> 258 MiB of 1,216 on the POCO F7 Ultra, 2026-11-30: docs/reference/memory.md "Image memory blocks that do not
// drain"), but a block whose few images the game keeps stays, and that is committed memory on a phone near the low-memory killer. The idea from Asterwake 1.0.13, GPL-3.0:
// our own code. At most every 60 frames, while the free space in blocks is over DM_VK_IMG_DRAIN_MB (default 128; 0 = off; live), a pass at the start of a submission (the
// prepare, before its texture pool slots are written and before the prune) empties whole blocks, the emptiest first, up to 64 MiB of images a pass (vka_imgdrain.h
// vkid_select). An image in a block may go if the image cache would evict it (not GPU content, or superseded; unused for 300 frames or DM_VK_IMG_IDLE if longer, its last
// fence done, held only by its texture serials: refs == smap_n; not linear, not written back, not of a finalized pool): it is detached as the prune does and made again
// from its storage at its next use. Any other image may be moved instead (DM_VK_IMG_MOVE_MB, default 32 MiB a pass, at most 128 images; 0 = no moves; live): a new image of
// the same texture is made in another block (never a new one: vka_imem_no_new), every level and layer copied into it in the submission's command buffer, and the two swapped
// in place as img_storage_upgrade does (every serial and view that shares the image follows; the old image goes after the submission); the texture IDs that name it and the
// pool slots that hold one of its old views are written again in this prepare, the recording memo is dropped, and one full barrier ends the copies. Moves need a block more
// than half free and an idle GPU: every command buffer the replay committed done (vka_exec_quiet), since a pool slot is rewritten in place and a pending command buffer may
// read it; a pass that finds blocks to move while the GPU is busy looks again at each submission for up to 60 frames, then drains what needs no move. Never moved: held images
// (another thread reads img unlocked), the zero-shared and their old images, sparse ones (residency, a sparse pool, levels left out; a soft texture moves with its levels left out, "Soft textures"), multisampled ones, more than 16 levels,
// never written, an uncompressed image with a block-compressed alias, linear ones (the video decoder's, the write-back), an image a writeback waits for, one with references
// beside its serials (the upload queue of bc aliases, a pin), and depth / stencil images with DM_VK_IMG_MOVE_DS=0 (default 1, live: the A/B for the device losses seen with
// depth images; Asterwake moves them, they kept Ocarina of Time's half-free blocks there). The blocks a pass empties or leaves for its next one get no new image meanwhile
// (vka_imem_avoid). With eager slots (tex_eager) nothing is evicted: write_tex would make the image again at once for its live slot. One line a pass that did something
// (at most 1,000): "image memory blocks drained: ..."
enum { DRAIN_EVERY = 60, DRAIN_SOON = 8, DRAIN_KEEP = 300, DRAIN_STEP_MB = 64, DRAIN_MOVES = 128 };
static uint64_t g_drain_next, g_drain_wait0;   // (under g_tmu) the frame of the next pass; the frame a pass began to wait for an idle GPU to move images (0: none)
static int g_drain_avoid, g_drain_lines;       // (under g_tmu) blocks are avoided since the last pass; lines logged
static int drain_ptr_cmp(const void *a, const void *b) { uintptr_t x = (uintptr_t)*(void *const *)a, y = (uintptr_t)*(void *const *)b; return x < y ? -1 : x > y; }
static int drain_blk_cmp(const void *a, const void *b) { uintptr_t x = (uintptr_t)((const vka_imem_blkinfo *)a)->blk, y = (uintptr_t)((const vka_imem_blkinfo *)b)->blk; return x < y ? -1 : x > y; }
static void drain_unavoid(void) { if (g_drain_avoid) { vka_imem_avoid(NULL, 0); g_drain_avoid = 0; } }
// What a pass may do with an image in a block (vka_imgdrain.h VKID_*). moves: DM_VK_IMG_MOVE_MB is on (else what would move keeps its block). Caller holds g_tmu
static int drain_class(vka_img *im, uint64_t frame, uint64_t done, uint64_t keep, int eager, int moves, int ds) {
    uint64_t last = atomic_load(&im->last_frame);
    if (im->refs <= 0 || (uint32_t)im->refs != im->smap_n || im->holds || im->zold || im->wb_pending || im->m.z || img_pool_dead(im)
        || (im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET))) return VKID_USED;
    int gpu = im->gpu_owned && !im->superseded;
    if (!gpu && !eager && last + keep <= frame && done >= atomic_load(&im->last_fence)) return VKID_EVICT;
    if (!moves || im->rs || im->vbind || im->vpool || (im->base && !im->soft) || im->samples > 1 || im->levels > 16 || !im->inited || im->bc_src || im->mode == ST_SPARSE || (im->f.kind >= 3 && !ds))
        return gpu ? VKID_GPU : VKID_USED;
    return VKID_MOVE;
}
// im moved into another block (img_drain_blocks: no render pass open in cb, the GPU idle): a new image of its texture, its content copied in cb, swapped in place. The old
// image (destroyed by the caller after the submission), or NULL with nothing changed when no block had room for it (or the new image differs). Caller holds g_tmu
static vka_img *img_move(vka_img *im, VkCommandBuffer cb) {
    tex_t t = {0}; t.serial = im->serial; t.mem = (uint8_t *)im->mem; t.d = im->d; t.L = im->L;
    if (im->usage & VK_IMAGE_USAGE_STORAGE_BIT) t.d.flags |= NVN_TEXTURE_FLAGS_IMAGE;   // (made with storage use, or upgraded to it: it keeps it)
    g_move_quiet = 1; vka_imem_no_new(1);
    vka_img *n = img_create_(&t, &im->f, im->soft ? im->base : 0, 0, NULL, NULL);   // (g_zwant is 0: memory of its own; the blocks being drained avoided; a soft texture's levels left out again)
    vka_imem_no_new(0); g_move_quiet = 0;
    if (!n) return NULL;
    if (!n->m.blk || n->m.z || n->w != im->w || n->h != im->h || n->depth != im->depth || n->layers != im->layers || n->levels != im->levels || n->samples != im->samples
        || n->aspect != im->aspect || (n->usage & im->usage) != im->usage) { g_img_bytes -= n->bytes; img_destroy(n); return NULL; }
    vka_img_barrier(cb, n->img, n->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    img_copy_all(cb, im, im->img, n->img);
    img_swap_in(im, n);
    n->retired_bytes = n->bytes; atomic_fetch_add(&g_retired_bytes, n->retired_bytes);   // (counted until img_destroy runs)
    return n;
}
static void img_drain_blocks(VkCommandBuffer cb) {   // vka_tex_prepare (caller holds g_tmu and nvn_pool_use; no pass open in cb)
    int mark_mb = VKA_ENV("DM_VK_IMG_DRAIN_MB", 128), mv_mb = VKA_ENV("DM_VK_IMG_MOVE_MB", 32);
    uint64_t frame = vka_frame();
    if (mark_mb <= 0 || !cb || vka_hung()) { drain_unavoid(); g_drain_wait0 = 0; return; }
    if (frame < g_drain_next) return;
    int quiet = mv_mb > 0 && cb == vka_rp_cb() && !g_rp_open && !vka_rp_is_open() && vka_exec_quiet();
    if (g_drain_wait0 && !quiet && frame < g_drain_wait0 + DRAIN_EVERY) return;   // (waiting for an idle GPU to move images: looked at again at the next submission)
    int waited = g_drain_wait0 != 0; g_drain_wait0 = 0;
    g_drain_next = frame + DRAIN_EVERY;
    uint64_t mark = (uint64_t)mark_mb << 20, slack = vka_imem_slack();
    if (slack <= mark) { drain_unavoid(); return; }
    uint64_t t0 = img_time_ns();
    static vka_imem_blkinfo *bi; static int bicap;
    int nb = vka_imem_blocks(bi, bicap);
    if (nb > bicap) { int c = nb + 32; vka_imem_blkinfo *p = realloc(bi, (size_t)c * sizeof *p); if (!p) return; bi = p; bicap = c; nb = vka_imem_blocks(bi, bicap); if (nb > bicap) nb = bicap; }
    if (nb <= 0) return;
    qsort(bi, (size_t)nb, sizeof *bi, drain_blk_cmp);
    static vkid_img *ents; static vka_img **eim, **set; static uint8_t *act; static int ecap;
    static vkid_blk *vb; static uint8_t *bact, *bfail; static const void **av; static int vbcap;
    if (ecap < g_nlive || !ents) { int c = g_nlive + 256; vkid_img *e = realloc(ents, (size_t)c * sizeof *e); if (e) ents = e;
        vka_img **p = realloc(eim, (size_t)c * sizeof *p); if (p) eim = p; vka_img **s = realloc(set, (size_t)c * sizeof *s); if (s) set = s;
        uint8_t *a = realloc(act, (size_t)c); if (a) act = a;
        if (!e || !p || !s || !a) return; ecap = c; }
    if (vbcap < nb || !vb) { int c = nb + 32; vkid_blk *v = realloc(vb, (size_t)c * sizeof *v); if (v) vb = v; uint8_t *x = realloc(bact, (size_t)c); if (x) bact = x;
        uint8_t *f = realloc(bfail, (size_t)c); if (f) bfail = f; const void **q = realloc(av, (size_t)c * sizeof *q); if (q) av = q;
        if (!v || !x || !f || !q) return; vbcap = c; }
    for (int k = 0; k < nb; k++) { vb[k] = (vkid_blk){bi[k].size, bi[k].used, bi[k].images, bi[k].type}; bfail[k] = 0; }
    int eager = tex_eager(), ds = VKA_ENV("DM_VK_IMG_MOVE_DS", 1), n = 0;
    uint64_t done = vka_done(), keep = DRAIN_KEEP; { int idle = VKA_ENV("DM_VK_IMG_IDLE", VKTL_IDLE_FRAMES); if (idle > (int)keep) keep = (uint64_t)idle; }
    for (int i = 0; i < g_nlive; i++) {
        vka_img *im = g_live[i];
        if (!im->m.blk) continue;
        vka_imem_blkinfo key = {.blk = im->m.blk}; const vka_imem_blkinfo *at = bsearch(&key, bi, (size_t)nb, sizeof *bi, drain_blk_cmp);
        if (!at) continue;   // (a block made since the list was taken: its count will not match)
        ents[n] = (vkid_img){(uint32_t)(at - bi), (uint8_t)drain_class(im, frame, done, keep, eager, mv_mb > 0, ds), (uint64_t)im->m.units * 256}; eim[n++] = im;
    }
    vkid_lim lim = {mark, (uint64_t)DRAIN_STEP_MB << 20, quiet ? (uint64_t)mv_mb << 20 : 0, DRAIN_MOVES};
    vkid_res r; vkid_select(ents, n, vb, nb, &lim, act, bact, &r);
    int wait = r.wait && !quiet && !waited;   // (blocks to move, the GPU busy: looked at again at each submission for up to 60 frames)
    if (wait) { g_drain_wait0 = frame; g_drain_next = frame + 1; }
    else if (r.deferred) g_drain_next = frame + DRAIN_SOON;   // (blocks over this pass's caps: soon, so they are not avoided for long)
    int nav = 0;
    for (int k = 0; k < nb; k++) if (bact[k] == VKID_B_DRAIN || bact[k] == VKID_B_DEFER || (bact[k] == VKID_B_WAIT && wait)) av[nav++] = bi[k].blk;
    vka_imem_avoid(av, nav); g_drain_avoid = nav > 0;   // (before the moves: their new images go elsewhere)
    if (!r.drained) return;
    // Moves first: in a block where one found no room the rest stay (the block is not emptied: its evictions are left out too; the images moved out of it stay moved)
    enum { MOVED = 5 };   // (act: moved by this pass)
    static VkImageView *ov; static int ovcap; static vka_img *olds[DRAIN_MOVES];
    int nov = 0, nold = 0, moved = 0, refused = 0, evicted = 0; uint64_t mvb = 0, evb = 0;
    for (int i = 0; i < n; i++) {
        if (act[i] != VKID_MOVE) continue;
        vka_img *o = bfail[ents[i].blk] || nold >= DRAIN_MOVES ? NULL : img_move(eim[i], cb);
        if (!o) { if (!bfail[ents[i].blk]) refused++; bfail[ents[i].blk] = 1; act[i] = VKID_STAY; continue; }
        olds[nold++] = o; act[i] = MOVED; moved++; mvb += ents[i].bytes;
        for (view_ent *v = o->views; v; v = v->next) {
            if (nov == ovcap) { int c = ovcap ? ovcap * 2 : 256; VkImageView *p = realloc(ov, (size_t)c * sizeof *p); if (!p) break; ov = p; ovcap = c; }
            ov[nov++] = v->v;
        }
    }
    if (moved) { vka_barrier(cb); atomic_fetch_add_explicit(&g_tgen, 1, memory_order_release); }   // (the copies before anything that reads the images; views made of the old images are gone from the memo)
    // The texture IDs registered with an image that moved or goes, in one scan: written again at this prepare (the moved ones with their new views; redirty_ids, once for all)
    int ns = 0;
    for (int i = 0; i < n; i++) if (act[i] == MOVED || (act[i] == VKID_EVICT && !bfail[ents[i].blk])) set[ns++] = eim[i];
    vka_img **sset = set;
    qsort(sset, (size_t)ns, sizeof *sset, drain_ptr_cmp);
    if (ns) for (int id = 1; id < g_ntreg; id++) {
        if (!g_treg[id].t.serial) continue;
        smap_ent *e = map_get(g_treg[id].t.serial); vka_img *x = e ? e->im : NULL;
        if (x && bsearch(&x, sset, (size_t)ns, sizeof *sset, drain_ptr_cmp)) dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id);
    }
    // The pool slots that hold an old view, whatever ID they were registered under since: written again before the old image is destroyed (slots_let_go does this for an image that goes)
    if (nov && g_pool_written) {
        qsort(ov, (size_t)nov, sizeof *ov, drain_ptr_cmp);
        for (int id = 1; id <= g_pool_held_hi && id < g_pool_written_cap; id++)
            for (int k = 0; k < 2; k++) { VkImageView h = g_pool_written[id].held[k];
                if (h && bsearch(&h, ov, (size_t)nov, sizeof *ov, drain_ptr_cmp)) { g_pool_written[id].valid &= (uint8_t)~(1u << k); dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); } }
    }
    for (int j = 0; j < nold; j++) vka_after(vka_fence_last() + 1, img_destroy, olds[j]);   // (after the submission being recorded: its copies read them)
    // Then the evictions, as the prune's (their slots are let go in unref_locked_at); the image may be destroyed in the detach, so it is read before
    uint64_t later = vka_fence_last() + 1;
    for (int i = 0; i < n; i++) {
        if (act[i] != VKID_EVICT || bfail[ents[i].blk]) continue;
        vka_img *im = eim[i]; uint64_t at = atomic_load(&im->last_fence), bytes = ents[i].bytes;
        if (at < later) at = later;
        if (img_detach_ids(im, at, 0)) { evicted++; evb += bytes; }
    }
    int emptied = 0; for (int k = 0; k < nb; k++) emptied += bact[k] == VKID_B_DRAIN && !bfail[k];
    vka_imem_note_drain((unsigned)emptied, (unsigned)evicted, (unsigned)moved);
    if (g_drain_lines < 1000 && (emptied || refused)) { g_drain_lines++;
        VLOG("image memory blocks drained: %d blocks emptied (%d images evicted, %.1f MiB; %d moved, %.1f MiB copied, %d refused), %d left for the next pass, %.0f MiB free in %d blocks before; "
             "kept: %d by GPU-written, %d in use or held, %d not moved for want of an idle GPU; %.2f ms (DM_VK_IMG_DRAIN_MB %d, DM_VK_IMG_MOVE_MB %d)",
             emptied, evicted, evb / 1048576.0, moved, mvb / 1048576.0, refused, r.deferred, slack / 1048576.0, nb, r.kept_gpu, r.kept_use, r.wait, (img_time_ns() - t0) / 1e6, mark_mb, mv_mb); }
}
// ---------- Images filled level by level ----------
// A texture is its storage on the Switch, whoever writes it. Unreal Engine 5 (Yoshi and the Mysterious Book) streams a texture so: a new, larger texture object is made over
// storage cleared by buffer copies of zeros, the small levels that were resident are copied from the old one (texture → texture), and the CPU writes the new large ones into
// the storage as they are read from the file. The first copy made the image the GPU's (gpu_owned), and from then on every write into the storage was passed over, so the large
// levels stayed zero: black tree stumps, ground and leaves, and Yoshis of black and coloured blocks. So while only copies that name a level wrote an image (vka_lvown.h), its
// levels follow the storage one by one:
//   - the CPU's writes (the dirty tracker's pages) go into the levels no copy wrote. A copied level keeps its content: a page holds the ends of two levels, so a written page
//     does not say that the copied one changed (open: a CPU write into a level after the GPU copied into it)
//   - a buffer copy, fill or inline update, once done, goes into the levels it covers whose last copy was recorded before it. Stores whose bytes or place the host does not know
//     (GW_OPAQUE) stay out: their range is a bound, not what was written
// Only the bands written are uploaded (a band is one row of GOB blocks), or the whole level where the layout has none (3D). A draw, clear or store into the image ends it.
// DM_VK_TEX_LEVELS=0 (live): the image is the GPU's whole from the first copy, as before
static uint64_t g_lvo_n[2], g_lvo_bytes[2];
static int lvo_on(void) { return VKA_ENV("DM_VK_TEX_LEVELS", 1) != 0; }
static int img_lvo(const vka_img *im) {   // does it take writes into its storage by level?
    return im->gpu_owned && vlo_follows(im->lvo) && !im->wb_tiled && im->inited && im->mem && !im->vpool && !im->vbind && !im->rs && !im->m.z && im->samples <= 1 && im->f.kind < 3
        && !(im->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET));
}
// The storage's bytes [lo, hi) into im's levels: those of the done GPU write w, or (w NULL) the CPU's since the tracker's stamp old (all: whatever the tracker says).
// Caller holds g_tmu and nvn_pool_use
static void lvo_upload(vka_img *im, const gw_t *w, uint64_t lo, uint64_t hi, uint64_t old, int all, VkCommandBuffer cb) {
    const nvn_texdesc *d = &im->d; const vka_fmt *f = &im->f;
    if (hi > im->L.size) hi = im->L.size;
    if (lo >= hi || dm_guest_unmapped((uintptr_t)im->mem + lo, hi - lo)) return;
    int is3d = d->target == NVN_TEXTURE_TARGET_3D; uint64_t t0 = now_ns(), up = 0;
    for (uint32_t i = 0; i < im->levels; i++) {
        if (w ? !vlo_takes(im->lvo, i, w->seq) : !vlo_storage(im->lvo, i)) continue;
        uint32_t tl = i + im->base, lw = im->w >> i ? im->w >> i : 1, lh = im->h >> i ? im->h >> i : 1, lz = is3d ? (im->depth >> i ? im->depth >> i : 1) : 1;   // (image level i is texture level i + base)
        uint32_t bx = (lw + f->bw - 1) / f->bw, by = (lh + f->bh - 1) / f->bh; size_t pitch = (size_t)bx * f->bpb;
        uint32_t band_rows = by; uint64_t band_bytes = 0;
        if (is3d || nvn_deswizzle_block_rows(d, tl) != (int)by || nvn_deswizzle_bands(d, tl, &band_rows, &band_bytes)) band_rows = by, band_bytes = 0;
        uint32_t nb = band_bytes ? (by + band_rows - 1) / band_rows : 1;
        for (uint32_t ly = 0; ly < (is3d ? 1 : im->layers); ly++) {
            uint64_t off, len; uint32_t k0, k1; sub_range(d, &im->L, tl, ly, &off, &len);
            if (!vlo_bands(off, len, band_bytes, nb, lo, hi, &k0, &k1)) continue;
            for (uint32_t k = k0, e; k < k1; k = e) {   // runs of written bands
                #define WROTE(b) (w || all || ({ uint64_t bo_, bl_; vktr_band(len, band_bytes, b, &bo_, &bl_); bl_ && nvn_dirty_since_span(im->span, im->mem + off + bo_, bl_, old); }))
                e = k + 1;
                if (!WROTE(k)) continue;
                while (e < k1 && (size_t)(e + 1 - k) * band_rows * pitch <= (size_t)16 << 20 && WROTE(e)) e++;
                #undef WROTE
                uint32_t y0 = k * band_rows, y1 = e * band_rows < by ? e * band_rows : by; size_t sz = (size_t)(y1 - y0) * pitch * lz;
                uint32_t py0 = y0 * f->bh, py1 = y1 * f->bh > lh ? lh : y1 * f->bh;
                vka_span s = {0}; if (f->dec) { if (!(s.ptr = malloc(sz))) return; } else if (!vka_scratch(sz, vka_t2t_scratch_align(f->bpb), &s)) return;   // (decoded from heap memory: bc_copy)
                if (band_bytes ? nvn_deswizzle_rows(d, tl, ly, im->mem, s.ptr - (size_t)y0 * pitch, pitch, y0, y1) : nvn_deswizzle(d, tl, ly, im->mem, s.ptr, pitch)) {
                    VRED_ONCE("texture serial %llu format %#x target %d: no CPU deswizzle", (unsigned long long)im->serial, d->format, d->target); if (f->dec) free(s.ptr); return; }
                if (!up) { vka_barrier(cb); img_touch(im); }   // after the copies into the image and an earlier write's upload of the same band
                VkBufferImageCopy c = {s.off, bx * f->bw, (y1 - y0) * f->bh, {im->aspect, i, ly, 1}, {0, (int32_t)py0, 0}, {lw, py1 - py0, lz}};
                if (f->dec) { bc_copy(cb, im, s.ptr, pitch, bx, y1 - y0, lz, i, ly, 0, (int32_t)py0, 0, lw, py1 - py0); free(s.ptr); }
                else vk.vkCmdCopyBufferToImage(cb, s.buf, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
                up += sz;
            }
        }
    }
    if (!up) return;
    vka_barrier(cb);
    atomic_fetch_add_explicit(&g_up_ns, now_ns() - t0, memory_order_relaxed); atomic_fetch_add_explicit(&g_up_bytes, up, memory_order_relaxed);
    uint64_t k = ++g_lvo_n[!w]; g_lvo_bytes[!w] += up;
    if (k <= 4 || !(k & (k - 1))) VLOG("texture serial %llu %ux%u format %#x, %u levels, some copied by the GPU: %s write into its storage uploaded into the others (%llu so far, %.1f MiB; DM_VK_TEX_LEVELS=0 passes them over)",
                                       (unsigned long long)im->serial, im->w, im->h, d->format, im->levels, w ? "a buffer" : "the CPU's", (unsigned long long)k, g_lvo_bytes[!w] / 1048576.0);
}
// The CPU's writes into the storage of an image filled level by level, tracked from its first copy (caller holds g_tmu and nvn_pool_use)
static void lvo_scan(vka_img *im, VkCommandBuffer cb) {
    size_t lo = 0, hi = im->L.size; int all = im->lvo->start; uint64_t old = im->stamp;
    if (!vlo_any_storage(im->lvo, im->levels)) return;   // every level copied: nothing of it follows the storage, so its pages are not watched either
    if (all) {   // an image filled once from its storage is followed from here: what was written between that fill and now is not known, so its other levels are read again
        unsigned pf = 0; int sp = 0;
        im->lvo->start = 0;
        if (!im->pool || !nvn_pool_live(im->pool, &pf, &sp) || sp || (pf & (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_VIRTUAL)) || !VKA_ENV("DM_VK_TEX_TRACK", 1)
            || !(im->span = nvn_dirty_span(im->mem, im->L.size))) return;
        im->track = 1;
    } else if (!im->track || !nvn_dirty_bounds_since(im->span, im->mem, im->L.size, old, &lo, &hi)) return;
    im->stamp = nvn_dirty_now(); nvn_dirty_protect(im->mem, im->L.size);   // stamp, protect, then read (upload_tracked)
    lvo_upload(im, NULL, lo, hi, old, all, cb);
}

void vka_tex_prepare(VkCommandBuffer cb) {
    bindless_init();
    nvn_pool_use(1);   // the re-uploads below read guest storage: no pool is finalized (and unmapped) under them. Taken before g_tmu, as write_tex does
    pthread_mutex_lock(&g_tmu);
    pfb_consume_locked();   // the texture IDs read through the pool in submissions done: their images stamped used, null slots written again with their images ("Texture pool reads")
    img_drain_blocks(cb);   // image memory blocks emptied (before the slot writes below, which take the moved images' new views)
    vka_tex_prune_locked();
    bc_sync_flush(cb);
    read_watch();
    int n_up = 0;
    for (int i = 0; i < g_nredo; i++) {   // CPU writes to textures that already have an image (WriteTexels): from now on they follow their storage
        smap_ent *e = map_get(g_redo[i]); vka_img *im = e ? e->im : NULL;
        if (!im || !im->cpu_dirty) continue;
        im->cpu_dirty = 0;
        if (img_pool_dead(im)) continue;
        int wb_ok = (img_wb_kind(im) || im->wb_tiled) && VKA_ENV("DM_VK_WB_FOLLOW", 1) != 0;
        if (!wbf_follows(im->gpu_owned, wb_ok, im->wb_pending, im->wb_fence, vka_done())) continue;
        if (im->gpu_owned && im->wb_tiled) {
            im->gpu_owned = 0; im->wb_tiled = 0; im->from_mem = 1;
            if (im->tf_in) { vka_gwr_drop(&g_tfgw, im); im->tf_in = 0; }
        }
        if (im->tf && tf_skip_locked(im)) continue;   // (texture follow: a GPU write over the storage since its last upload wins)
        tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
        nvn_tex_layout(&t.d, &t.L);
        if (im->vtrack) { sparse_refresh(im, cb); g_reup++; n_up++; reg_gone_locked(im); continue; }
        // (one WriteTexels updates, wt, follows those writes, not its pages: mtl_tex_write_region)
        if (!im->wt && !im->track && (im->span = nvn_dirty_span(t.mem, t.L.size))) im->track = 1;
        if (im->track) upload_tracked(im, &t, cb); else upload_fill(im, &t, cb);
        g_reup++; n_up++;
        reg_gone_locked(im);   // (its queued region writes are in the storage this upload read)
    }
    g_nredo = 0;
    reg_drain(cb, n_up);   // WriteTexels regions into their images
    {   // Diagnostic (live): DM_VK_RETRACK=<n>, once per value: every image whose content comes from its storage and the GPU has not written is uploaded again
        // (1: the tracked ones, 2: those filled once too), 32 a submission
        static int was, cur = -1, nt, nf; int rt = VKA_ENV("DM_VK_RETRACK", 0);
        if (rt != was) { was = rt; cur = rt ? 0 : -1; nt = nf = 0; }
        if (cur >= 0) { int k = 0;
            for (; cur < g_nlive && k < 32; cur++) { vka_img *im = g_live[cur];
                if (im->gpu_owned || !im->mem || im->vpool || im->vtrack || img_pool_dead(im) || !im->from_mem) continue;
                if (!im->track && rt < 2) continue;
                tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
                if (im->track) { upload_tracked(im, &t, cb); nt++; } else { upload_fill(im, &t, cb); nf++; } k++; }
            if (cur >= g_nlive) { VLOG("DM_VK_RETRACK=%d: %d tracked and %d filled-once images uploaded again from their storage", rt, nt, nf); cur = -1; } }
    }
    // GPU writes whose submission is done: the images over them that did not get their bytes are uploaded again (see gw_t above)
    gml_poll();
    if (vka_nan_on()) watch_scan(cb);
    static uint64_t nprep, kinds[4], ntake; nprep++;
    if (vka_nan_on()) { for (int i = 0; i < g_ngw; i++) if (g_gw[i].fence && g_gw[i].fence <= vka_done()) kinds[g_gw[i].kind]++;
        if (nprep % 600 == 0) VLOG("NaN scan: GPU writes into guest memory done so far: %llu copies, %llu fills, %llu inline updates, %llu stores / texture → buffer copies (%llu pages from raw global memory logs, %llu logs full, %llu without a log); textures re-uploaded after them %llu", (unsigned long long)kinds[0], (unsigned long long)kinds[1], (unsigned long long)kinds[2], (unsigned long long)kinds[3], (unsigned long long)g_gml_pages, (unsigned long long)g_gml_full, (unsigned long long)g_gml_none, (unsigned long long)g_gw_late); }
    (void)ntake;
    if (g_ngw) {
        // The images whose content comes from their storage, by start address, searched for each done write (hundreds a frame, thousands of images)
        static vka_img **by; static int bycap; int nby = 0; uint64_t maxsz = 0, done = vka_done(); int k = 0, any = 0;
        for (int i = 0; i < g_ngw && !any; i++) any = g_gw[i].fence && g_gw[i].fence <= done;
        if (any) {
            int lvo = lvo_on();
            if (bycap < g_nlive) { bycap = g_nlive + 256; by = realloc(by, (size_t)bycap * sizeof *by); }
            for (int j = 0; j < g_nlive; j++) { vka_img *im = g_live[j]; if (((im->from_mem && !im->gpu_owned && im->mem && !im->vpool) || (lvo && img_lvo(im))) && !img_pool_dead(im)) { by[nby++] = im; if (im->L.size > maxsz) maxsz = im->L.size; } }
            qsort(by, (size_t)nby, sizeof *by, img_by_mem);
        }
        for (int i = 0; i < g_ngw; i++) {
            gw_t *w = &g_gw[i];
            if (!w->fence || w->fence > done) { g_gw[k++] = *w; continue; }
            int lo = 0, hi = nby;   // the first image starting at or after the write's end
            while (lo < hi) { int m = (lo + hi) / 2; if ((uint64_t)(uintptr_t)by[m]->mem < w->hi) lo = m + 1; else hi = m; }
            for (int j = lo - 1; j >= 0 && (uint64_t)(uintptr_t)by[j]->mem + maxsz > w->lo; j--) {
                vka_img *im = by[j]; uint64_t a = (uint64_t)(uintptr_t)im->mem;
                if (w->lo >= a + im->L.size || im->gw_seen >= w->seq) continue;
                if (im->gpu_owned) { if (w->kind != GW_OPAQUE && w->hi > a) lvo_upload(im, w, w->lo > a ? w->lo - a : 0, w->hi - a, 0, 0, cb); continue; }
                tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
                if (im->track) upload_tracked(im, &t, cb); else upload_fill(im, &t, cb);
                g_gw_late++; if (g_gw_late <= 8 || !(g_gw_late & (g_gw_late - 1))) VLOG("textures re-uploaded after a GPU write into their storage: %llu (uploads that applied pending GPU writes: %llu; pages raw global memory stores wrote: %llu)", (unsigned long long)g_gw_late, (unsigned long long)g_gw_over, (unsigned long long)g_gml_pages);
                if (g_gw_late <= 8) VLOG("texture serial %llu %ux%u format %#x: a GPU write into its storage (%s %#llx+%#llx) is done, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format,
                                          w->kind == GW_COPY ? "copy" : w->kind == GW_FILL ? "fill" : w->kind == GW_UPDATE ? "inline update" : "store", (unsigned long long)w->lo, (unsigned long long)(w->hi - w->lo));
            }
            free(w->data);
        }
        g_ngw = k;
    }
    // Tracked images whose pages the CPU wrote since their last upload (a write to a protected page moves the dirty clock, so nothing is scanned while it stands still)
    // Sparse pools' textures also when a mapping request came since (the page table's generation moved)
    static uint64_t seen, vseen; uint64_t now = nvn_dirty_now(), vnow = nvn_sparse_gen();
    static int g_wbf_wait; static uint64_t g_wbf_up, g_wbf_waits; int g_wbf_on = VKA_ENV("DM_VK_WB_FOLLOW", 1) != 0; uint64_t wbf_done = vka_done();   // g_wbf_wait: a GPU-written linear texture waited for its copy-back in the last scan
    int lvo = lvo_on();
    if (now != seen || vnow != vseen || g_wbf_wait || (lvo && atomic_exchange(&g_lvo_start, 0))) {
        seen = now; vseen = vnow; g_wbf_wait = 0;
        for (int i = 0; i < g_nlive; i++) {
            vka_img *im = g_live[i];
            if (img_pool_dead(im)) continue;
            if (im->vbind && im->mem) { if (nvn_sparse_since(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size, im->vgen, im->stamp)) sparse_bind(im, cb, 0); continue; }   // (GPU-written: binds only)
            if (im->vtrack && !im->gpu_owned && im->mem) {
                if (!nvn_sparse_since(im->vpool, (uint64_t)(uintptr_t)im->mem, im->L.size, im->vgen, im->stamp)) continue;
                sparse_refresh(im, cb);
                if (g_reup++ < 8) VLOG("sparse texture serial %llu %ux%u format %#x: its mappings or pages changed, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format);
                continue;
            }
            if (lvo && img_lvo(im)) { lvo_scan(im, cb); continue; }
            if (!im->track || !im->mem) continue;
            // A GPU-written image's content is the GPU's, except a linear one's (or a published tiled mip chain's) once its copy-back has run: then the CPU's later writes to the storage are uploaded (vka_wbfollow.h,
            // Banana Native #276: Mario Tennis Fever clears its 8192x2048 R8 glyph cache on the GPU and rasterizes glyphs into it on the CPU; skipped, every text box was blank).
            // While the copy-back is queued or on the GPU the image waits, and the scan runs again at the next prepare even if the CPU writes nothing more (g_wbf_wait)
            int wb_kind = img_wb_kind(im) || im->wb_tiled;
            if (!wbf_follows(im->gpu_owned, wb_kind && g_wbf_on, im->wb_pending, im->wb_fence, wbf_done)) {
                if (g_wbf_on && im->gpu_owned && wb_kind && (im->wb_pending || wbf_done < im->wb_fence)) { g_wbf_wait = 1; g_wbf_waits++; }
                continue;
            }
            int wbf = im->gpu_owned;
            uint64_t size = im->L.size;
            size_t lo, hi;
            if (!nvn_dirty_bounds_since(im->span, im->mem, size, im->stamp, &lo, &hi)) continue;
            if (im->tf && tf_skip_locked(im)) continue;   // (texture follow: a GPU write over the storage since its last upload wins)
            if (!wbf && img_edges_clean(im)) continue;   // (only the tracker blocks it shares at its ends were written, its own bytes there unchanged)
            if (wbf && im->wb_tiled) {
                im->gpu_owned = 0; im->wb_tiled = 0; im->from_mem = 1;
                if (im->tf_in) { vka_gwr_drop(&g_tfgw, im); im->tf_in = 0; }
            }
            tex_t t = {0}; t.serial = im->serial; t.d = im->d; t.L = im->L; t.mem = (uint8_t *)im->mem;
            if (wbf) { uint64_t k = ++g_wbf_up; if (k <= 4 || !(k & (k - 1))) VLOG("texture serial %llu %ux%u format %#x: the CPU wrote it after its copy-back, its written part uploaded (%llu so far; %llu scans waited for a copy-back; DM_VK_WB_FOLLOW=0 turns this off)",
                                                                         (unsigned long long)im->serial, im->w, im->h, im->d.format, (unsigned long long)k, (unsigned long long)g_wbf_waits); }
            int rows = VKA_ENV("DM_VK_ROWS", 1);
            // (the rows path's re-uploads were not counted in g_reup until 2026-11-07: the packaged-textures line's "re-uploads on pool content change" left out every
            // partial re-upload of a linear texture, which read as "the CPU's writes were never seen")
            if (rows && upload_rows_tracked(im, &t, cb, lo, hi)) { g_reup++; lin_note_reup(im, lo, hi, 1); continue; }
            if (upload_bands_tracked(im, &t, cb, lo, hi, im->stamp)) { g_reup++; continue; }   // (a block-linear one: the bands with a written page)
            upload_tracked(im, &t, cb); lin_note_reup(im, lo, hi, 0);
            if (g_reup++ < 8) VLOG("texture serial %llu %ux%u format %#x flags %#x target %d: its storage changed, re-uploaded", (unsigned long long)im->serial, im->w, im->h, im->d.format, im->d.flags, im->d.target);
        }
    }
    if (g_set) ahead_begin();   // ("Pool images ahead of their first read": the slot writes below may make some)
    nvn_pool_use(0);   // (write_tex takes it again for each ID, after letting g_tmu go: never twice on one thread)
    if (!g_set) { if (g_nswap) swap_old_sweep(0); g_ntd = g_nsd = 0; if (g_tdflag) memset(g_tdflag, 0, 1 << 20); if (g_sdflag) memset(g_sdflag, 0, 4096 * 4); pthread_mutex_unlock(&g_tmu); return; }
    enum { BATCH = 64 }; VkWriteDescriptorSet w[BATCH]; VkDescriptorImageInfo ii[BATCH]; int nw = 0;
    int nkept = 0, keep_on = slot_keep_on(); uint64_t slot_done = vka_done();   // ("Pool slots keep the image the GPU still reads")
    for (int k = 0; k < g_ntd; k++) {
        int id = g_tdirty[k]; g_tdflag[id] = 0;
        if (id >= (int)(g_treg[id].img ? g_nimg_slots : g_ntex_slots)) { VRED_ONCE("texture ID %d beyond the table", id); continue; }
        uint32_t g0 = atomic_load_explicit(&g_vgen, memory_order_acquire);   // (before the view is read: "Pool slot writes" below)
        uint64_t sig = reg_sig(&g_treg[id]), ready;   // (under g_tmu, before write_tex lets it go: registered again meanwhile, the ID is dirtied again)
        write_tex(id, cb, &w[nw], &ii[nw], &ready);
        int kd = w[nw].dstBinding == 2; pool_written *pk = id < g_pool_written_cap && g_pool_written ? &g_pool_written[id] : NULL;
        if (keep_on && pk && ii[nw].imageView != pk->held[kd] && vkss_keep(ready, slot_done, pk->held[kd] != VK_NULL_HANDLE, pk->sig[kd] == sig)) {
            if (!g_tdflag[id]) { g_tdflag[id] = 1; g_tdirty[nkept++] = id; g_slot_kept++; }   // (nkept <= k: this entry or an earlier one; dirtied again meanwhile: it is further down the list)
            continue;
        }
        if (!slot_write_keep(w[nw].pImageInfo)) continue;   // (a null-view write only with the pool reads reported: slot_write_keep)
        // Pool slot writes: a slot that already holds this view is not written again. Many IDs are dirtied with what they hold (every registration dirties its ID; a
        // pool read, a remade image or the blind fallback dirty many at once), and each write costs the driver, and rewrites a slot that pending command buffers may
        // read (UPDATE_UNUSED_WHILE_PENDING allows that only for descriptors they do not use dynamically, the same value or not). Correct because a binding's
        // descriptor type is fixed and its layout is always GENERAL (write_tex), so the same (binding, view handle) with no view destroyed since names the same live view:
        // a handle can be recycled only after a vkDestroyImageView, which img_destroy precedes with a bump of g_vgen and then of the handle's bucket g_vgen_h. The memo
        // stores the view's bucket generation b; a later write of the same handle with b unchanged is skipped (an old view's destroy would have bumped its bucket).
        // write_tex lets g_tmu go and may meet a concurrent img_destroy from vka_after, so the view it read may be destroyed while it runs: g_vgen is read before it
        // (g0) and after b (g1), b after write_tex. With g0 == g1 no destroy began in that window, and a destroy of the view after b's read would have bumped g_vgen
        // first (release) and b's acquire would have seen it there, so g1 would differ: the view was live when b was read (its destroy cannot have begun before g0:
        // write_tex found its image in the registry under g_tmu, held since g0, and retiring takes it out under g_tmu first). Otherwise the slot is written and its
        // memo dropped (a dead view stored with its bumped bucket would pass as unchanged once the handle comes back). Keyed per handle bucket, not on g_tgen (Erick's
        // 6e73a21), which moves at every unref, nor on g_vgen alone, which every retired image moves (most frames in a streaming game). The null view (VK_NULL_HANDLE,
        // never destroyed) is skipped the same way; null to a view and a view to null are writes. The memo's pointer is read after write_tex (treg may grow it while
        // g_tmu is let go). This relies on vka_tex_prepare being the only writer of g_set's bindings 0 and 2, and img_destroy the only place pool views are destroyed.
        // The memo is kept with the switch off too, so turning it on live is safe. DM_VK_POOL_SLOT_DEDUP=0 (live, default 1): every dirty slot written, as before
        {
            VkImageView view = ii[nw].imageView; int kind = w[nw].dstBinding == 2;
            uint32_t b = atomic_load_explicit(vgen_h(view), memory_order_acquire), g1 = atomic_load_explicit(&g_vgen, memory_order_acquire);
            pool_written *p = id < g_pool_written_cap && g_pool_written ? &g_pool_written[id] : NULL;
            if (g0 != g1) { if (p) p->valid &= (uint8_t)~(1u << kind); }
            else if (VKA_ENV("DM_VK_POOL_SLOT_DEDUP", 1) && p && (p->valid >> kind & 1) && p->view[kind] == view && p->gen[kind] == b) { p->sig[kind] = sig; g_pool_slot_skip++; continue; }
            else if (p) { p->view[kind] = view; p->gen[kind] = b; p->valid |= (uint8_t)(1u << kind); }
            if (p) { p->held[kind] = view; p->sig[kind] = sig; if (view && id > g_pool_held_hi) g_pool_held_hi = id; }   // (what the slot holds once this write is sent: slots_let_go)
            g_pool_slot_write++; nw++;
        }
        if (nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    g_ntd = nkept;
    if (g_nswap) swap_old_sweep(nkept);
    if (nprep % 600 == 0) { static uint64_t w0, s0;   // (the phone log's measure of the pool slot memo's hit rate)
        if (g_pool_slot_write != w0 || g_pool_slot_skip != s0) VLOG("pool slot writes: %llu written, %llu skipped as unchanged (DM_VK_POOL_SLOT_DEDUP), in the last 600 prepares; put off until a swapped image is filled: %llu so far (DM_VK_SLOT_KEEP), %d images waiting for them",
                                                                     (unsigned long long)(g_pool_slot_write - w0), (unsigned long long)(g_pool_slot_skip - s0), (unsigned long long)g_slot_kept, g_nswap);
        w0 = g_pool_slot_write; s0 = g_pool_slot_skip; }
    for (int k = 0; k < g_nsd; k++) {
        int id = g_sdirty[k]; g_sdflag[id] = 0;
        if (id >= (int)g_nsamp_slots) { VRED_ONCE("sampler ID %d beyond the table (%u)", id, g_nsamp_slots); continue; }
        VkSampler s = sampler_of(&g_sreg[id], 0); if (!s) continue;
        ii[nw] = (VkDescriptorImageInfo){s, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        w[nw] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = 1, .dstArrayElement = (uint32_t)id, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &ii[nw]};
        if (++nw == BATCH) { vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL); nw = 0; }
    }
    g_nsd = 0;
    if (nw) vk.vkUpdateDescriptorSets(V.dev, (uint32_t)nw, w, 0, NULL);
    pthread_mutex_unlock(&g_tmu);
}

// ---------- The frame capture (vka_capture.c, DM_NVN_CAPTURE) and its replayer (vka_replay.c) ----------
// Read under the texture lock: a registry entry (0 = none registered at id; *n = the table's size), a sampler entry, whether the CPU wrote a serial before its image existed,
// and an image a texture would share at its first use (same storage and shape: vka_tex_get), with a reference the caller drops (vka_tex_drop)
int vka_cap_treg(int id, tex_t *t, view_t *v, uint8_t *has_v, uint8_t *img, int *n) {
    pthread_mutex_lock(&g_tmu);
    if (n) *n = g_ntreg;
    int ok = id >= 0 && id < g_ntreg && g_treg[id].t.serial;
    if (ok) { *t = g_treg[id].t; *v = g_treg[id].v; *has_v = g_treg[id].has_v; *img = g_treg[id].img; }
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
int vka_cap_sreg(int id, samp_par *p, int *n) {
    static const samp_par zero;
    pthread_mutex_lock(&g_tmu);
    if (n) *n = g_nsreg;
    int ok = id >= 0 && id < g_nsreg && memcmp(&g_sreg[id], &zero, sizeof zero);
    if (ok) *p = g_sreg[id];
    pthread_mutex_unlock(&g_tmu);
    return ok;
}
int vka_cap_cpuw(uint64_t serial) {
    pthread_mutex_lock(&g_tmu);
    int r = vksm_get(&g_cpuw, serial) != NULL;
    pthread_mutex_unlock(&g_tmu);
    return r;
}
// With the pool reads reported ("Texture pool reads"), a registered texture's slot names its image only once the image is made: one a draw binds, or one whose read of
// the null view a submission reported (PFB_WANT, made at the next vka_tex_prepare). A live frame's slots name the images earlier frames asked for; a replayer that only
// registers the textures starts with the null view in every slot read through the pool alone (lightmaps behind handles in material records), and its first replay reads 0
// there. vka_cap_slot_named: whether texture ID id's slot names its image now (the capture writes it with each registry entry); vka_cap_slot_want: the replayer's ask
// for that image, taken as a reported read is (write_tex makes it at the next vka_tex_prepare, with the same first content as a live first use)
int vka_cap_slot_named(int id) {
    pthread_mutex_lock(&g_tmu);
    int r = 0;
    if (id > 0 && id < g_ntreg && g_treg[id].t.serial && !g_treg[id].img) { smap_ent *se = map_get(g_treg[id].t.serial); r = se && se->im && !(g_pfb_st && (g_pfb_st[id] & PFB_NULL)); }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
int vka_cap_slot_want(int id) {
    if (pfb_avail() <= 0 || tex_eager()) return 0;   // (eager slots: write_tex makes every registered texture's image anyway)
    pthread_mutex_lock(&g_tmu);
    int r = g_pfb_st && id > 0 && id < g_ntreg && g_treg[id].t.serial && !g_treg[id].img;
    if (r) { if (!(g_pfb_st[id] & PFB_WANT)) { g_pfb_st[id] |= PFB_WANT; g_pfb_wants++; } dirty(&g_tdirty, &g_ntd, &g_tdcap, &g_tdflag, 1 << 20, id); }
    pthread_mutex_unlock(&g_tmu);
    return r;
}
vka_img *vka_cap_shared(const tex_t *t) {
    vka_fmt f; vka_img *im = NULL;
    if (!t || !t->mem || !vka_fmt_of(t->d.format, &f)) return NULL;
    pthread_mutex_lock(&g_tmu);
    for (int i = 0; i < g_nlive && !im; i++) if (same_shape(g_live[i], t, &f, 0)) { im = g_live[i]; im->refs++; im->holds++; img_touch(im); }
    pthread_mutex_unlock(&g_tmu);
    return im;
}
// ---------- CPU texel reads (nvnTextureReadTexels; the Mac's is mtl_read_texels in nvn_mtl.m) ----------
// The game reads a texture's texels into its own memory (from Banana Native 0514dabb, Cer0-D, MIT). Two sources:
// - the GPU never wrote it: its guest storage holds the content, read (and de-swizzled) there;
// - the GPU wrote it (render target, copy destination, shader image): copied back from its Vulkan image.
// Android used to leave the destination unwritten: Pokémon Pokopia's sky was black (it reads back a GPU-written 30x16 texture). DM_VK_READTEXELS=0: the old behaviour
static pthread_mutex_t g_rtmu = PTHREAD_MUTEX_INITIALIZER;
static VkCommandPool g_rtpool; static VkCommandBuffer g_rtcb; static VkFence g_rtfe; static VkBuffer g_rtbuf; static VkDeviceMemory g_rtmem; static void *g_rtmap; static VkDeviceSize g_rtsize;
static int rt_buf(VkDeviceSize n) {   // the host-visible buffer the GPU copies into, grown to n bytes (under g_rtmu)
    if (g_rtsize >= n) return 1;
    if (g_rtbuf) { vk.vkDestroyBuffer(V.dev, g_rtbuf, NULL); vk.vkFreeMemory(V.dev, g_rtmem, NULL); g_rtbuf = VK_NULL_HANDLE; g_rtmem = VK_NULL_HANDLE; g_rtsize = 0; }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &g_rtbuf)) { g_rtbuf = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, g_rtbuf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &g_rtmem) || vk.vkBindBufferMemory(V.dev, g_rtbuf, g_rtmem, 0) || vk.vkMapMemory(V.dev, g_rtmem, 0, VK_WHOLE_SIZE, 0, &g_rtmap)) {
        if (g_rtmem) vk.vkFreeMemory(V.dev, g_rtmem, NULL);
        vk.vkDestroyBuffer(V.dev, g_rtbuf, NULL); g_rtbuf = VK_NULL_HANDLE; g_rtmem = VK_NULL_HANDLE; return 0;
    }
    g_rtsize = n; return 1;
}
// Copies region r of the image's level / layers into dst: one copy submitted once the queue is idle (so the GPU's writes are done), then waited for. 0 = not done
static int rt_gpu(vka_img *im, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img, size_t wb, size_t hb, int nz) {
    uint32_t lv = level;
    if (!vka_img_lv(im, &lv) || im->samples > 1 || (im->aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT)) return 0;
    int bw, bh, gbpb = nvn_fmt_bpb(im->d.format, &bw, &bh);
    if (gbpb != im->f.bpb || bw != im->f.bw || bh != im->f.bh) return 0;   // the image is not in the guest's bytes (a substituted format)
    int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    VkDeviceSize n = (VkDeviceSize)wb * hb * nz;
    pthread_mutex_lock(&g_rtmu);
    int ok = 0;
    if (!g_rtpool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
                     if (vk.vkCreateCommandPool(V.dev, &pi, NULL, &g_rtpool)) g_rtpool = VK_NULL_HANDLE; }
    if (g_rtpool && !g_rtcb) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_rtpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
                               if (vk.vkAllocateCommandBuffers(V.dev, &ai, &g_rtcb)) g_rtcb = VK_NULL_HANDLE; }
    if (!g_rtfe) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if (vk.vkCreateFence(V.dev, &fi, NULL, &g_rtfe)) g_rtfe = VK_NULL_HANDLE; }
    VkCommandBuffer cb = g_rtcb; VkFence fe = g_rtfe;
    if (cb && fe && rt_buf(n) && vka_queue_idle()) {
        if (!vk.vkResetCommandBuffer(cb, 0) && !vk.vkResetFences(V.dev, 1, &fe)) {
            VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            vk.vkBeginCommandBuffer(cb, &bi);
            VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            VkBufferImageCopy c[64]; int nc = 0;
            for (int z = 0; z < nz && nc < 64; z++) {
                uint32_t sl = is3d ? 0 : layer0 + (uint32_t)r->zoffset + (uint32_t)z;
                if (!is3d && sl >= im->layers) break;
                c[nc++] = (VkBufferImageCopy){(VkDeviceSize)z * wb * hb, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, lv, sl, 1},
                                              {r->xoffset, r->yoffset, is3d ? r->zoffset + z : 0}, {(uint32_t)r->width, (uint32_t)(r->height > 0 ? r->height : 1), 1}};
            }
            if (nc) vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, g_rtbuf, (uint32_t)nc, c);
            VkMemoryBarrier hb_ = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
            vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb_, 0, NULL, 0, NULL);
            vk.vkEndCommandBuffer(cb);
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
            pthread_mutex_lock(&V.qmu); VkResult sr = vk.vkQueueSubmit(V.q, 1, &si, fe); pthread_mutex_unlock(&V.qmu);
            if (nc == nz && !sr && !vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, vka_hang_ns())) {
                for (int z = 0; z < nz; z++) for (size_t y = 0; y < hb; y++) memcpy(dst + z * img + y * row, (uint8_t *)g_rtmap + ((size_t)z * hb + y) * wb, wb);
                ok = 1;
            }
        }
    }
    pthread_mutex_unlock(&g_rtmu);
    return ok;
}
// (hle_nvn.c read_texels: the game has waited for the GPU, as NVN requires; row and img are dst's pitches)
void mtl_read_texels(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst, size_t row, size_t img) {
    if (!t || !r || !dst || !VKA_ENV("DM_VK_READTEXELS", 1)) return;
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
    int nz = r->depth > 0 ? r->depth : 1, is3d = t->d.target == NVN_TEXTURE_TARGET_3D;
    if (!bpb || r->width <= 0) return;
    size_t wb = (size_t)((r->width + bw - 1) / bw) * bpb, hb = (size_t)((r->height > 0 ? r->height : 1) + bh - 1) / bh, x0 = (size_t)(r->xoffset / bw) * bpb, y0 = (size_t)r->yoffset / bh;
    vka_img *im = vka_ok() ? vka_tex_acquire(t->serial) : NULL;
    int gpu = im && im->gpu_owned, done = 0; const char *how = "storage";
    if (gpu) { done = rt_gpu(im, level, layer0, r, dst, row, img, wb, hb, nz); how = done ? "image (GPU-written)" : "storage (the GPU-written image could not be copied back)"; }
    if (!done && t->mem) {   // from guest storage
        const uint8_t *mem = t->mem; uint8_t *part = NULL;
        if (t->pool && pool_sparse(t->pool)) {   // through the page table, unmapped pages as 0 (the range itself may be inaccessible)
            if ((part = malloc(t->L.size ? t->L.size : 1))) { nvn_sparse_copy(t->pool, part, (uint64_t)(uintptr_t)t->mem, t->L.size); mem = part; }
        }
        uint32_t lw = t->d.width >> level ? t->d.width >> level : 1, lh = t->d.height >> level ? t->d.height >> level : 1, lz = is3d ? (t->d.depth >> level ? t->d.depth >> level : 1) : 1;
        size_t lp = (size_t)((lw + bw - 1) / bw) * bpb, lr = (lh + bh - 1) / bh;
        if (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) {   // rows at the texture's pitch (level 0, as the uploads take it)
            size_t pitch = nvn_tex_linear_stride(&t->d);
            if (level == 0 && !is3d) {
                for (int z = 0; z < nz; z++) { uint64_t lo = (uint64_t)(layer0 + r->zoffset + z) * t->L.layer_size;
                    for (size_t y = 0; y < hb; y++) { uint64_t so = lo + (y0 + y) * pitch + x0; if (so + wb <= t->L.size) memcpy(dst + z * img + y * row, mem + so, wb); else memset(dst + z * img + y * row, 0, wb); } }
                done = 1;
            }
        } else if (mem) {   // block-linear: the whole level de-swizzled, then the region's rows copied
            // lp, x0, wb are bytes; lr, y0, hb rows of blocks; nzs, z0 slices (3D) or layers. A region that starts outside the level gives zeros; one that runs over an end is cut there, as the
            // rows already were (peanuts-native 608c7100)
            int in = r->xoffset >= 0 && r->yoffset >= 0 && r->zoffset >= 0;
            size_t nzs = is3d ? lz : t->L.layers ? t->L.layers : 1, z0 = in ? (is3d ? 0 : (size_t)layer0) + (size_t)r->zoffset : 0;
            in = in && x0 < lp && y0 < lr && z0 < nzs;
            size_t cw = in && x0 + wb > lp ? lp - x0 : wb; int zn = in && z0 + (size_t)nz > nzs ? (int)(nzs - z0) : nz;
            if (!in || cw < wb || zn < nz || y0 + hb > lr) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8) VLOG("%sReadTexels: region %d,%d,%d %dx%dx%d reaches outside level %u of the texture: %s", in ? "" : "[RED] ", r->xoffset, r->yoffset, r->zoffset, r->width, r->height, r->depth, level, in ? "cut at its end" : "zeros"); }
            uint8_t *lin = in ? malloc(lp * lr * lz) : NULL; done = lin != NULL;
            if (lin && (cw < wb || zn < nz || y0 + hb > lr)) memset(dst, 0, img * (size_t)(nz - 1) + row * (hb - 1) + wb);   // the part outside reads as zeros
            for (int z = 0; z < zn && lin; z++) {
                unsigned layer = is3d ? 0 : layer0 + (unsigned)r->zoffset + (unsigned)z;
                if ((is3d && z == 0) || !is3d) if (nvn_deswizzle(&t->d, level, layer, mem, lin, lp)) { done = 0; break; }
                const uint8_t *src = lin + (is3d ? (size_t)(r->zoffset + z) * lp * lr : 0);
                for (size_t y = 0; y < hb && y0 + y < lr; y++) memcpy(dst + z * img + y * row, src + (y0 + y) * lp + x0, cw);
            }
            free(lin);
        }
        free(part);
    }
    if (!done) memset(dst, 0, img * (size_t)(nz - 1) + row * (hb - 1) + wb);   // zeros rather than whatever dst held
    static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 8)
        VLOG("%sReadTexels: texture serial %llu %ux%ux%u target %d format %#x flags %#x level %u layer %u, region %d,%d,%d %dx%dx%d: read from its %s%s", done ? "" : "[RED] ",
             (unsigned long long)t->serial, t->d.width, t->d.height, t->d.depth, t->d.target, t->d.format, t->d.flags, level, layer0, r->xoffset, r->yoffset, r->zoffset, r->width, r->height, r->depth,
             done ? how : "nothing readable", done ? "" : ": zeros");
    if (im) vka_tex_drop(im);
}
#endif
