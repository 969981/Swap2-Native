// DM_VK_PASSSCAN=<n> (diagnostic, live: once per value): one frame's colour targets and storage images, as each render pass and dispatch left them. After a pass ends (and after a dispatch)
// each colour target (each storage image bound for writing) is blitted, nearest, into a 16x16 tile of one RGBA16F image, which is read back later: 256 samples a tile, logged as the largest
// and the mean of R, G and B and how many are not zero, with the pass's pixel shaders (the dispatch's key) and the texture's serial. So a picture that goes black names the first pass or
// dispatch it is black in. Depth and integer targets, and images without transfer use, are named and not read. Every scanned pass ends with a full barrier, and so does every dispatch.
#if defined(__ANDROID__)
#include "vka.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t vka_frame(void);
vka_img *vka_tex_id_acquire(int id, VkImageView v, int *own_view);
enum { NT = 512, T = 16, COLS = 16, NL = 1024 };   // NT tiles of T x T in COLS columns; NL lines
typedef struct { char s[232]; int tile; } line_t;
static struct {
    int state, val; uint64_t frame, read_at; int nt, nl, npass;
    VkImage img; VkDeviceMemory mem, bmem; VkBuffer buf; void *map;
    line_t *l; uint64_t fs[6]; int nfs, ndraw;
} P;   // state: 0 off, 1 waiting for its frame, 2 scanning, 3 scanned (the copy is to be recorded), 4 copied (read at read_at)

static int make(VkCommandBuffer cb) {
    if (P.img) return 1;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {T * COLS, T * (NT / COLS), 1}, .mipLevels = 1,
        .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &P.img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, P.img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = r ? 0 : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &P.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, P.img, P.mem, 0);
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)NT * T * T * 8, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    if (!r) r = vk.vkCreateBuffer(V.dev, &bi, NULL, &P.buf);
    if (!r) vk.vkGetBufferMemoryRequirements(V.dev, P.buf, &mr);
    ai.allocationSize = mr.size; ai.memoryTypeIndex = r ? 0 : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &P.bmem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, P.buf, P.bmem, 0);
    if (!r) r = vk.vkMapMemory(V.dev, P.bmem, 0, VK_WHOLE_SIZE, 0, &P.map);
    if (!r) P.l = calloc(NL, sizeof *P.l);
    if (r || !P.l) { VRED("pass scan: its image or buffer: %d", r); P.img = VK_NULL_HANDLE; return 0; }   // (a diagnostic: what was made stays)
    vka_img_barrier(cb, P.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    return 1;
}
static float half(uint16_t h) {
    int s = h >> 15, e = h >> 10 & 31, m = h & 1023; float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : ldexpf((float)(m | 1024), e - 25);
    return s ? -v : v;
}
static void report(void) {
    VLOG("pass scan of frame %llu: %d lines, %d tiles", (unsigned long long)P.frame, P.nl, P.nt);
    for (int i = 0; i < P.nl; i++) {
        line_t *l = &P.l[i];
        if (l->tile < 0) { VLOG("pscan %s", l->s); continue; }
        const uint16_t *px = P.map; float mx[3] = {0}, sum[3] = {0}; int nz = 0, nan = 0, inf = 0;
        for (int y = 0; y < T; y++) for (int x = 0; x < T; x++) {
            const uint16_t *t = px + ((size_t)(l->tile / COLS * T + y) * (T * COLS) + (size_t)(l->tile % COLS * T + x)) * 4; int any = 0;
            for (int c = 0; c < 3; c++) { float v = half(t[c]); if (isnan(v)) { nan++; continue; } if (isinf(v)) { inf++; continue; } if (fabsf(v) > mx[c]) mx[c] = fabsf(v); sum[c] += v; any |= v != 0; }
            nz += any;
        }
        VLOG("pscan %s: %d of 256 not zero, max %.4g %.4g %.4g, mean %.4g %.4g %.4g%s%s", l->s, nz, mx[0], mx[1], mx[2], sum[0] / 256, sum[1] / 256, sum[2] / 256, nan ? ", NaN" : "", inf ? ", infinite" : "");
    }
}
// Called at a dispatch, with no pass open: the state's steps that record or read
void vka_pscan_tick(VkCommandBuffer cb) {
    int v = VKA_ENV("DM_VK_PASSSCAN", 0); uint64_t f = vka_frame();
    if (P.state == 0 && v && v != P.val) { P.val = v; P.state = 1; P.frame = f + 1; }
    if (P.state == 1 && f >= P.frame) { if (!make(cb)) { P.state = 0; return; } P.frame = f; P.nt = P.nl = P.npass = P.nfs = P.ndraw = 0; P.state = 2; }
    else if (P.state == 2 && f > P.frame) {
        vka_barrier(cb);
        VkBufferImageCopy rg = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {T * COLS, T * (NT / COLS), 1}};
        vk.vkCmdCopyImageToBuffer(cb, P.img, VK_IMAGE_LAYOUT_GENERAL, P.buf, 1, &rg);
        vka_barrier(cb); P.state = 4; P.read_at = f + 30;
    } else if (P.state == 4 && f >= P.read_at) { report(); P.state = 0; }
}
int vka_pscan_on(void) { return P.state == 2 && vka_frame() == P.frame; }
void vka_pscan_draw(uint64_t fs) {   // a draw of the open pass
    if (!vka_pscan_on()) return;
    P.ndraw++;
    for (int i = 0; i < P.nfs; i++) if (P.fs[i] == fs) return;
    if (P.nfs < 6) P.fs[P.nfs++] = fs;
}
static void scan(VkCommandBuffer cb, vka_img *im, uint32_t lv, uint32_t l0, const char *what) {
    if (P.nl == NL) return;
    line_t *l = &P.l[P.nl++]; l->tile = -1;
    int plain = im->f.kind == 0 && im->samples == 1 && (im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (im->aspect & VK_IMAGE_ASPECT_COLOR_BIT) && P.nt < NT;
    snprintf(l->s, sizeof l->s, "%s serial %llu VkFormat %d %ux%u level %u layer %u%s", what, (unsigned long long)im->serial, im->f.vk, im->w, im->h, lv, l0, plain ? "" : " (not read)");
    if (!plain) return;
    int t = l->tile = P.nt++; int32_t w = (int32_t)(im->w >> lv ? im->w >> lv : 1), h = (int32_t)(im->h >> lv ? im->h >> lv : 1), x = t % COLS * T, y = t / COLS * T;
    VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, lv, im->depth > 1 ? 0 : l0, 1}, {{0, 0, 0}, {w, h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{x, y, 0}, {x + T, y + T, 1}}};
    vk.vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, P.img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
}
void vka_pscan_pass(VkCommandBuffer cb, vka_img *const *im, const uint32_t *lv, const uint32_t *l0, int n) {   // after a pass ended, behind its full barrier
    if (!vka_pscan_on()) return;
    char k[128]; int o = 0; k[0] = 0; for (int i = 0; i < P.nfs; i++) o += snprintf(k + o, sizeof k - (size_t)o, " %016llx", (unsigned long long)P.fs[i]);
    for (int i = 0; i < n; i++) { char w[176]; snprintf(w, sizeof w, "pass %d (%d draws,%s) target %d", P.npass, P.ndraw, k, i); scan(cb, im[i], lv[i], l0[i], w); }
    if (!n && P.nl < NL) { line_t *l = &P.l[P.nl++]; l->tile = -1; snprintf(l->s, sizeof l->s, "pass %d (%d draws,%s) no colour target", P.npass, P.ndraw, k); }
    vka_barrier(cb); P.npass++; P.nfs = P.ndraw = 0;
}
void vka_pscan_dispatch(VkCommandBuffer cb, uint64_t key, const vka_res *r, int n) {   // after a dispatch
    if (!vka_pscan_on()) return;
    vka_barrier(cb);
    for (int i = 0; i < n; i++) {
        if (r[i].what != VKA_R_IMG || r[i].desc != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || !r[i].tid) continue;
        int own; vka_img *im = vka_tex_id_acquire(r[i].tid, VK_NULL_HANDLE, &own); if (!im) continue;
        char w[64]; snprintf(w, sizeof w, "dispatch %016llx binding %u", (unsigned long long)key, r[i].binding); scan(cb, im, 0, 0, w);
        vka_tex_drop(im);
    }
    vka_barrier(cb);
}
#endif
