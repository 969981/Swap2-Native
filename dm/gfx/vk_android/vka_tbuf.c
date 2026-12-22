// Buffer textures (NVN_TEXTURE_TARGET_BUFFER) read through a sampled-image binding. Maxwell / Ampere fetch a buffer texture and a 1D texture with the same instructions
// (TLD with integer coordinates, TLDS Texture1DLodZero), and the bound descriptor decides which it is. Without a type answer the translator reads such a slot as a 2D
// image at (x & 0x3FFF, x >> 14) and flags its binding (DMSH_VK_BF_FETCH1D; docs/reference/rendering.md "Buffer textures read by 1D integer fetches (row wrap)"): the Mac
// host binds a buffer texture there as a linear 2D texture of 16384-texel rows over the pool memory (nvn_mtl.m tbuf_as_2d). Vulkan has no image view of a buffer, so here
// the buffer is copied on the GPU into an image of 16384-texel rows (a 1D image for a 1D binding), from the same placed guest memory, outside the render pass and between
// full barriers: at its first use in a frame and again after a GPU write into its memory was recorded since its last copy (vka_tbuf_wrote, from vka_tex.c gw_add), so it
// reads what the work recorded before it wrote. Ported from Banana Native v0.3.53-preview's vka_tbuf.c (MIT; its texel buffer part is this tree's vka_buf_view), on this
// tree's vka_tex_id_buffer, with the image's format the caller's (the texel buffer format in the binding's numeric class, vka_draw.c tbuf_class_twin) and its memory from
// the image allocator (vka_imgmem.c).
// Pokemon Pokopia's compute 9b2f28c9920548aa reads its two RGBA32F tables (1024 and 64 texels) this way; without it they read as unbound, zeros.
// Not done: a buffer texture bound as a storage image (its writes would have to go back to the memory); it stays unbound, as before (stage_writes logs it).
// DM_VK_TBUF_IMG=0 (live): no copies, such bindings read as unbound, as before
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_tbuf_index.h"
#include "../nvn/nvn_mtl.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

uint64_t vka_frame(void);
enum { ROW = 16384 };

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
typedef struct { uint64_t addr, bytes; uint32_t elems, texel; VkFormat f; } tb_t;
static int tb_of(int id, VkFormat f, tb_t *t) {
    VkFormat own; uint32_t tx;
    if (!f || !vka_tex_id_buffer(id, &t->addr, &t->bytes, &own, &tx) || !tx) return 0;
    t->texel = tx; t->elems = (uint32_t)(t->bytes / tx); t->f = f;
    return t->elems != 0;
}
// The image shapes a buffer texture can be read as: 2D (rows of ROW texels) or 1D; no array, multisample or depth compare
static int shape(uint8_t dim, int *is2d) {
    if (dim & (DMSH_VK_DIM_ARRAY | DMSH_VK_DIM_MS | DMSH_VK_DIM_DEPTH)) return 0;
    int d = dim & DMSH_VK_DIM_MASK;
    if (d == 0 || d == 1) { *is2d = d == 1; return 1; }
    return 0;
}
int vka_tbuf_img_on(void) { return VKA_ENV("DM_VK_TBUF_IMG", 1) != 0; }

typedef struct { uint64_t addr, bytes, last, copied_frame; uint32_t elems, w, h; VkFormat f; int is2d, laid, dirty, copied; VkImage img; vka_imem m; VkImageView v; } timg;
// The images, packed in the index's order (vka_tbuf_index.h: found by a hash, up to 4,096, the idle ones going first); g_ni mirrors the count for vka_tbuf_wrote's
// lock-free early out
static timg g_i[TBI_MAX]; static tbi_t g_x; static _Atomic int g_ni;
static void wrote_hit(void *ctx, int i) { (void)ctx; g_i[i].dirty = 1; }
void vka_tbuf_wrote(uint64_t addr, uint64_t n) {
    if (!atomic_load_explicit(&g_ni, memory_order_relaxed)) return;
    pthread_mutex_lock(&g_mu);
    tbi_overlap(&g_x, addr, n, wrote_hit, NULL);
    pthread_mutex_unlock(&g_mu);
}
static void destroy_img(void *a) {
    timg *x = a;
    if (x->v) vk.vkDestroyImageView(V.dev, x->v, NULL);
    if (x->img) vk.vkDestroyImage(V.dev, x->img, NULL);
    if (x->m.dm) vka_imem_free(&x->m);
    free(x);
}
static void retire_img(const timg *x) { timg *c = malloc(sizeof *c); if (!c) return; *c = *x; vka_after(vka_fence_last(), destroy_img, c); }
static tbi_key key_of(const tb_t *t, int is2d) { tbi_key k = {t->addr, t->elems, (int32_t)t->f, is2d}; return k; }
static timg *img_find(const tb_t *t, int is2d) {   // (g_mu held)
    tbi_key k = key_of(t, is2d); int i = tbi_find(&g_x, &k);
    return i < 0 ? NULL : &g_i[i];
}
static void img_retire(void *ctx, int i) { (void)ctx; retire_img(&g_i[i]); }   // (once the GPU is past the work recorded so far)
static void img_move(void *ctx, int to, int from) { (void)ctx; g_i[to] = g_i[from]; }
// DM_VK_TBUF_IMAGES (live, default 4096, 1 to 4096): the most images of buffer textures kept
static int img_max(void) { return (int)VKA_ENV("DM_VK_TBUF_IMAGES", TBI_MAX); }
static timg *img_make(int id, const tb_t *t, int is2d) {   // (g_mu held)
    uint32_t w, h;
    if (is2d) {
        w = t->elems < ROW ? t->elems : ROW; h = (t->elems + ROW - 1) / ROW;
        if (w > V.props.limits.maxImageDimension2D || h > V.props.limits.maxImageDimension2D) { VRED_ONCE("buffer texture of %u elements read as 2D rows of %d: larger than the device's 2D images, not bound", t->elems, ROW); return NULL; }
    } else {
        w = t->elems; h = 1;
        if (w > V.props.limits.maxImageDimension1D) { w = V.props.limits.maxImageDimension1D; VRED_ONCE("buffer texture of %u elements read as a 1D image: only its first %u (the device's 1D images)", t->elems, w); }
    }
    if (tbi_room(&g_x, vka_frame(), img_max(), img_retire, img_move, NULL)) atomic_store(&g_ni, g_x.n);   // (before the new image takes memory)
    VkImageType it = is2d ? VK_IMAGE_TYPE_2D : VK_IMAGE_TYPE_1D;
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageFormatProperties ip;
    VkResult r = vk.vkGetPhysicalDeviceImageFormatProperties(V.pd, t->f, it, VK_IMAGE_TILING_OPTIMAL, u, 0, &ip);
    timg x; memset(&x, 0, sizeof x);
    x.addr = t->addr; x.bytes = t->bytes; x.elems = t->elems; x.w = w; x.h = h; x.f = t->f; x.is2d = is2d;
    if (!r) {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = it, .format = t->f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = u, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
        r = vk.vkCreateImage(V.dev, &ci, NULL, &x.img);
    }
    if (!r) {
        VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, x.img, &mr);
        uint32_t ty = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); if (ty == UINT32_MAX) ty = vka_mem_type(mr.memoryTypeBits, 0, 0);
        r = ty == UINT32_MAX ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vka_imem_bind(x.img, ty, &mr, &x.m);
    }
    if (!r) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = x.img, .viewType = is2d ? VK_IMAGE_VIEW_TYPE_2D : VK_IMAGE_VIEW_TYPE_1D, .format = t->f,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        r = vk.vkCreateImageView(V.dev, &vi, NULL, &x.v);
    }
    if (r) {
        static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("buffer texture ID %d (%u elements, VkFormat %d): its %s image %ux%u could not be made (%d): it reads as unbound", id, t->elems, t->f, is2d ? "2D" : "1D", w, h, r);
        timg *c = malloc(sizeof *c); if (c) { *c = x; destroy_img(c); }   // (nothing recorded uses it yet)
        return NULL;
    }
    tbi_key k = key_of(t, is2d);
    int slot = tbi_add(&g_x, &k, t->bytes, vka_frame());
    if (slot < 0) { timg *c = malloc(sizeof *c); if (c) { *c = x; destroy_img(c); } return NULL; }   // (tbi_room left room: not reached)
    x.last = vka_frame(); g_i[slot] = x; atomic_store(&g_ni, g_x.n);
    static int high = 128;   // the most images held, logged at each doubling from 256 (the old limit): whether a game needs more than it
    if (g_x.n >= 2 * high) { high = g_x.n; VLOG("buffer textures: %d images held (frame %llu; the limit is %d, DM_VK_TBUF_IMAGES)", g_x.n, (unsigned long long)vka_frame(), img_max()); }
    return &g_i[slot];
}
int vka_tbuf_img_pending(int id, uint8_t dim, VkFormat f) {
    tb_t t; int is2d;
    if (!vka_tbuf_img_on() || !shape(dim, &is2d) || !tb_of(id, f, &t)) return 0;
    pthread_mutex_lock(&g_mu);
    const timg *x = img_find(&t, is2d);
    int p = !x || !x->copied || x->copied_frame != vka_frame() || x->dirty;
    pthread_mutex_unlock(&g_mu);
    return p;
}
void vka_tbuf_img_refresh(int id, uint8_t dim, VkFormat f, VkCommandBuffer cb) {
    tb_t t; int is2d;
    if (!cb || !vka_tbuf_img_on() || !tb_of(id, f, &t)) return;
    if (!shape(dim, &is2d)) { VRED_ONCE("buffer texture ID %d read as an image of shape %#x (not 1D or 2D): it reads as unbound", id, dim); return; }
    uint64_t fr = vka_frame();
    pthread_mutex_lock(&g_mu);
    timg *x = img_find(&t, is2d); if (!x) x = img_make(id, &t, is2d);
    if (!x || (x->copied && x->copied_frame == fr && !x->dirty)) { pthread_mutex_unlock(&g_mu); return; }
    uint64_t n = is2d ? t.elems : x->w, bytes = n * t.texel;
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceSize off = 0;
    if (vka_addr_run(t.addr, bytes, &buf, &off) < bytes) { pthread_mutex_unlock(&g_mu); mtl_pool_need((const void *)(uintptr_t)t.addr, bytes, "a buffer texture"); pthread_mutex_lock(&g_mu);
        if (!(x = img_find(&t, is2d))) { pthread_mutex_unlock(&g_mu); return; } }   // (an image made meanwhile may have moved or dropped this one)   // (Banana Native 2d6acab2, MIT: a pool nothing placed)
    if (vka_addr_run(t.addr, bytes, &buf, &off) < bytes) {
        pthread_mutex_unlock(&g_mu); static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8)
            VRED("buffer texture ID %d at %#llx: its %llu bytes are not in one segment of placed guest memory: not copied into its image", id, (unsigned long long)t.addr, (unsigned long long)bytes);
        return;
    }
    if (off % t.texel) {   // (Vulkan takes a copy's buffer offset only as a multiple of the texel's size)
        pthread_mutex_unlock(&g_mu); static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8)
            VRED("buffer texture ID %d at %#llx: offset %#llx in its segment is not a multiple of its texel size (%u): not copied into its image", id, (unsigned long long)t.addr, (unsigned long long)off, t.texel);
        return;
    }
    vka_barrier(cb);   // the work recorded before (stores into the memory) before the copy reads it
    if (!x->laid) {
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                  .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = x->img,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        x->laid = 1;
    }
    VkBufferImageCopy rg[2]; uint32_t nr = 0;
    if (is2d) {
        uint32_t full = t.elems / ROW, rem = t.elems % ROW;
        if (full) rg[nr++] = (VkBufferImageCopy){off, ROW, full, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {ROW, full, 1}};
        if (rem) rg[nr++] = (VkBufferImageCopy){off + (VkDeviceSize)full * ROW * t.texel, rem, 1, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)full, 0}, {rem, 1, 1}};
    } else rg[nr++] = (VkBufferImageCopy){off, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {x->w, 1, 1}};
    vk.vkCmdCopyBufferToImage(cb, buf, x->img, VK_IMAGE_LAYOUT_GENERAL, nr, rg);
    vka_barrier(cb);   // the copy before the reads
    x->copied = 1; x->copied_frame = fr; x->dirty = 0; x->last = fr; g_x.last[x - g_i] = fr;
    static int noted; if (!noted++) VLOG("buffer textures read through image bindings: copied from guest memory into %s images on the GPU at their first use in a frame and after GPU writes (first: texture ID %d, %u elements, VkFormat %d)",
                                         is2d ? "2D (16384-texel rows)" : "1D", id, t.elems, t.f);
    pthread_mutex_unlock(&g_mu);
}
VkImageView vka_tbuf_img_view(int id, uint8_t dim, VkFormat f) {
    tb_t t; int is2d;
    if (!vka_tbuf_img_on() || !shape(dim, &is2d) || !tb_of(id, f, &t)) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu);
    timg *x = img_find(&t, is2d); VkImageView v = VK_NULL_HANDLE;
    if (x && x->copied) { x->last = g_x.last[x - g_i] = vka_frame(); v = x->v; }
    pthread_mutex_unlock(&g_mu);
    return v;
}
#endif
