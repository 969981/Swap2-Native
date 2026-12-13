// Image memory: small images share 32 MiB blocks instead of a VkDeviceMemory each (android/PORTING.md, NVN → Vulkan replay, Textures).
// Every image had a dedicated allocation of its own. Beside the placed pool segments (vka_mem.c) that runs into the device's maxMemoryAllocationCount: Mario Kart World's
// image allocations all failed from about 2,300 images on (beside 1,732 segments, "-2; 262 MiB in images", small images too), and Donkey Kong Bananza keeps about 7,200.
// The count problem is thousands of small images, so only an image under VKA_IMEM_MAX (4 MiB) whose memory requirements neither require nor prefer a dedicated allocation
// (VkMemoryDedicatedRequirements) takes space in a block of its memory type: exactly the 256-byte units its size needs, at its alignment, first fit (vka_extents.h) in the
// fullest block with room, so the others drain and can be freed (DM_VK_IMGMEM_FULLEST=0: the newest block with room). Larger
// images, the ones the driver wants dedicated, every image with DM_VK_IMGMEM=0, and an image whose block could not be allocated keep a dedicated allocation as before.
// Only optimal-tiling images live in the blocks, so bufferImageGranularity (which separates linear from optimal resources) does not apply between them.
// Memory overhead: block space no image uses is committed memory too (the "free in blocks" of the stats line), which matters to a game near the low-memory killer (Donkey Kong
// Bananza: 8.07 GB RSS, killed at about 9.2 GB); an earlier version rounded every image up to a power of two (a third more for mipped textures, up to half for 8-16 MiB ones).
// Lifetime: as before, an image's memory is given back in img_destroy, which runs once the GPU is done with the image (vka_after), after vkDestroyImage. A block with no image
// left is freed, except one empty block a memory type keeps for the next images. The block's vkAllocateMemory runs outside the lock (other threads' allocations and frees go on).
// Large never-written GPU-content images instead alias one zeroed allocation per create info (vka_imem_bind_zero; vka_tex.c "Zero-shared images")
// Draining (vka_tex.c img_drain_blocks, vka_imgdrain.h; the idea from Asterwake 1.0.13, GPL-3.0: our own code): each block counts its images (runs), the blocks a drain pass
// empties or leaves for its next pass are avoided by new images (vka_imem_avoid: take_any leaves them out until they empty or the next pass), and a move's new image takes
// no new block (vka_imem_no_new: the move is refused instead, as moving into a fresh 32 MiB block would give nothing back)
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_extents.h"
#include "vka_imgdrain.h"
#include "vka_zshare.h"
#include <stdlib.h>

#define UNIT 256ull
#define BLOCK (32ull << 20)                  // (64 MiB until 2026-11-30: with one freed only when empty, Ocarina of Time's Hyrule Field left 546 MiB of 1,216 free in blocks on a full phone)
#define VKA_IMEM_MAX (4ull << 20)            // images of at least 4 MiB keep their own allocation
// runs: the images in it (vka_imem_blocks: a drain pass empties a block only when it found all of them); avoid: new images leave it out (vka_imem_avoid; cleared when it empties)
typedef struct iblock { struct iblock *next; VkDeviceMemory dm; uint32_t type, runs; uint8_t avoid; vke_list free; } iblock;
static iblock *g_blocks[VK_MAX_MEMORY_TYPES];
static pthread_mutex_t g_imu = PTHREAD_MUTEX_INITIALIZER;
// Stats (under g_imu): blocks, images in blocks (count, units' bytes, the images' own sizes), dedicated allocations (count, bytes), blocks freed, block allocations that failed;
// the drain passes' totals (vka_imem_note_drain): blocks emptied, images evicted and moved
static struct { uint64_t blocks, runs, run_bytes, req_bytes, ded, ded_bytes, freed, fail, dr_blocks, dr_ev, dr_mv; } S;
static _Thread_local int g_no_new;   // this thread's image binds take no new block (vka_imem_no_new)

// Shared memory for the image (it fits a block): 1, or 0 (a dedicated allocation)
static int sharable(VkImage img, uint32_t type, const VkMemoryRequirements *mr) {
    if (!VKA_ENV("DM_VK_IMGMEM", 1) || mr->size >= VKA_IMEM_MAX || mr->alignment > VKA_IMEM_MAX || type >= VK_MAX_MEMORY_TYPES || BLOCK > V.max_alloc
        || !vk.vkGetImageMemoryRequirements2) return 0;
    VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
    VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
    vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
    return !dr.prefersDedicatedAllocation && !dr.requiresDedicatedAllocation;
}
static VkResult dedicated(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) {   // as before: one allocation for the image
    VkMemoryDedicatedAllocateInfo dai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = img};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dai, .allocationSize = mr->size, .memoryTypeIndex = type};
    VkResult r;
    if ((r = vk.vkAllocateMemory(V.dev, &ai, NULL, &m->dm))) { m->dm = VK_NULL_HANDLE; return r; }
    vka_am_label((uint64_t)(uintptr_t)m->dm, "an image's own memory, %llu KiB (image %#llx)", (unsigned long long)(mr->size >> 10), (unsigned long long)(uintptr_t)img);
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, 0))) { vk.vkFreeMemory(V.dev, m->dm, NULL); m->dm = VK_NULL_HANDLE; return r; }
    m->size = mr->size;
    pthread_mutex_lock(&g_imu); S.ded++; S.ded_bytes += mr->size; pthread_mutex_unlock(&g_imu);
    return VK_SUCCESS;
}
static void took(iblock *b, int64_t u, uint32_t n, const VkMemoryRequirements *mr, vka_imem *m) {   // units [u, u + n) of b are the image's now (caller holds g_imu)
    S.runs++; S.run_bytes += n * UNIT; S.req_bytes += mr->size; b->runs++;
    m->dm = b->dm; m->off = (uint64_t)u * UNIT; m->blk = b; m->units = n; m->size = mr->size;
}
static int take(iblock *b, uint32_t n, uint32_t al, const VkMemoryRequirements *mr, vka_imem *m) {   // n units of b (caller holds g_imu): 1, or 0 when they do not fit
    int64_t u = vke_alloc(&b->free, n, al);
    if (u < 0) return 0;
    took(b, u, n, mr, m);
    return 1;
}

// n units of the fullest of the type's blocks that has room, the avoided ones left out (vka_imgdrain.h vkid_take_fullest; caller holds g_imu)
static int take_any(uint32_t type, uint32_t n, uint32_t al, const VkMemoryRequirements *mr, vka_imem *m) {
    if (!VKA_ENV("DM_VK_IMGMEM_FULLEST", 1)) { for (iblock *b = g_blocks[type]; b; b = b->next) if (!b->avoid && take(b, n, al, mr, m)) return 1; return 0; }
    enum { MAXB = 256 };   // (8 GiB of blocks of one type; any beyond are not tried: a new block instead)
    iblock *bs[MAXB]; vke_list *ls[MAXB]; uint8_t av[MAXB]; int nb = 0;
    for (iblock *b = g_blocks[type]; b && nb < MAXB; b = b->next) { bs[nb] = b; ls[nb] = &b->free; av[nb] = b->avoid; nb++; }
    int at = -1; int64_t u = vkid_take_fullest(ls, av, nb, n, al, &at);
    if (u < 0) return 0;
    took(bs[at], u, n, mr, m);
    return 1;
}

// The image's memory (type: the memory type the caller picked from mr's memoryTypeBits): space in a block, or a dedicated allocation as before; bound to the image.
// VK_SUCCESS, or the Vulkan error with nothing allocated
VkResult vka_imem_bind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) {
    memset(m, 0, sizeof *m);
    if (!sharable(img, type, mr)) return dedicated(img, type, mr, m);
    uint32_t n = (uint32_t)((mr->size + UNIT - 1) / UNIT), al = mr->alignment > UNIT ? (uint32_t)(mr->alignment / UNIT) : 1;
    if (al & (al - 1)) return dedicated(img, type, mr, m);   // (Vulkan alignments are powers of two)
    pthread_mutex_lock(&g_imu);
    int got = 0;
    got = take_any(type, n, al, mr, m);
    pthread_mutex_unlock(&g_imu);
    if (!got && g_no_new) return VK_ERROR_OUT_OF_DEVICE_MEMORY;   // (a drain pass's move: refused, nothing allocated)
    if (!got) {   // a new block, allocated without the lock; another thread may have added one meanwhile, which is tried first
        iblock *nb = calloc(1, sizeof *nb);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = BLOCK, .memoryTypeIndex = type};
        int ok = nb && vke_init(&nb->free, (uint32_t)(BLOCK / UNIT)) && !vk.vkAllocateMemory(V.dev, &ai, NULL, &nb->dm);
        if (nb && !ok) nb->dm = VK_NULL_HANDLE;
        if (ok) vka_am_label((uint64_t)(uintptr_t)nb->dm, "an image memory block, 32 MiB, memory type %u", type);
        pthread_mutex_lock(&g_imu);
        got = take_any(type, n, al, mr, m);
        if (!got && ok) { nb->type = type; nb->next = g_blocks[type]; g_blocks[type] = nb; S.blocks++; got = take(nb, n, al, mr, m); nb = NULL; }
        if (!ok) S.fail++;
        pthread_mutex_unlock(&g_imu);
        if (nb) { if (nb->dm) vk.vkFreeMemory(V.dev, nb->dm, NULL); vke_fini(&nb->free); free(nb); }   // not needed (another thread's block had room) or not allocated
        if (!got) return dedicated(img, type, mr, m);   // the block could not be allocated: this image as before
    }
    VkResult r;
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, m->off))) { vka_imem_free(m); return r; }
    return VK_SUCCESS;
}

// Zero-shared memory (vka_zshare.h; vka_tex.c "Zero-shared images"): the image is bound at offset 0 of the allocation its key names, made (size mr->size, type) at the key's
// first image. *fresh: 1 when this call made it (the caller counts its bytes once). VK_SUCCESS, or the Vulkan error with nothing bound (the caller binds the image as before).
// An image the driver requires a dedicated allocation for is refused (VK_ERROR_FEATURE_NOT_PRESENT): a dedicated allocation names one image
static vkz_tab Z;
VkResult vka_imem_bind_zero(VkImage img, uint32_t type, const VkMemoryRequirements *mr, const void *key, uint32_t klen, vka_imem *m, int *fresh) {
    memset(m, 0, sizeof *m); *fresh = 0;
    if (klen > VKZ_KEY) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (vk.vkGetImageMemoryRequirements2) {
        VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
        VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
        vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
        if (dr.requiresDedicatedAllocation) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    pthread_mutex_lock(&g_imu);
    int i = vkz_ref(&Z, key, klen);
    VkDeviceMemory dm = i >= 0 ? (VkDeviceMemory)(uintptr_t)Z.e[i].h : VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_imu);
    VkResult r;
    if (i < 0) {   // the key's first image: its allocation (callers hold vka_tex.c's table lock, so no other image of the key comes meanwhile)
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr->size, .memoryTypeIndex = type};
        if ((r = vk.vkAllocateMemory(V.dev, &ai, NULL, &dm))) return r;
        vka_am_label((uint64_t)(uintptr_t)dm, "a zero-shared image allocation, %llu KiB", (unsigned long long)(mr->size >> 10));
        if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) { vk.vkFreeMemory(V.dev, dm, NULL); return r; }
        pthread_mutex_lock(&g_imu); int k = vkz_add(&Z, key, klen, (uint64_t)(uintptr_t)dm, mr->size); pthread_mutex_unlock(&g_imu);
        if (k < 0) { m->dm = dm; return VK_SUCCESS; }   // no room in the table: the allocation is this image's own (size 0: freed outside the stats)
        *fresh = 1;
    } else if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) {
        pthread_mutex_lock(&g_imu); vkz_unref(&Z, (uint64_t)(uintptr_t)dm); pthread_mutex_unlock(&g_imu);   // (not the last: the entry's other images hold it)
        return r;
    }
    m->dm = dm; m->size = mr->size; m->z = 1;
    return VK_SUCCESS;
}
uint64_t vka_imem_zbytes(void) { uint64_t b; pthread_mutex_lock(&g_imu); vkz_stats(&Z, NULL, NULL, &b, NULL); pthread_mutex_unlock(&g_imu); return b; }
uint64_t vka_imem_zbytes_nolock(void) { uint64_t b = 0; for (int i = 0; i < Z.n; i++) b += Z.e[i].size; return b; }   // (a log line's value, read without the lock)
void vka_imem_zowned(void) { pthread_mutex_lock(&g_imu); vkz_note_own(&Z); pthread_mutex_unlock(&g_imu); }
int vka_imem_adopt_zero(vka_imem *m) {
    if (!m->z) return 0;
    pthread_mutex_lock(&g_imu);
    uint64_t size = vkz_take_sole(&Z, (uint64_t)(uintptr_t)m->dm);
    if (size) { m->z = 0; m->size = size; S.ded++; S.ded_bytes += size; }
    pthread_mutex_unlock(&g_imu); return size != 0;
}

// The memory back (after vkDestroyImage of the image bound to it, once the GPU is done with it)
void vka_imem_free(vka_imem *m) {
    if (!m->dm) return;
    if (m->z) {   // a zero-shared allocation: freed with its last image
        pthread_mutex_lock(&g_imu); int last = vkz_unref(&Z, (uint64_t)(uintptr_t)m->dm); pthread_mutex_unlock(&g_imu);
        if (last < 0) VRED_ONCE("zero-shared image memory given back twice or never taken (left as it is)");
        if (last == 1) vk.vkFreeMemory(V.dev, m->dm, NULL);
        memset(m, 0, sizeof *m); return;
    }
    if (!m->blk) {
        vk.vkFreeMemory(V.dev, m->dm, NULL);
        if (m->size) { pthread_mutex_lock(&g_imu); S.ded--; S.ded_bytes -= m->size; pthread_mutex_unlock(&g_imu); }   // (size 0: an allocation made elsewhere, vka_framegen.c)
        memset(m, 0, sizeof *m); return;
    }
    iblock *b = m->blk, *gone = NULL;
    pthread_mutex_lock(&g_imu);
    int fr = vke_free(&b->free, (uint32_t)(m->off / UNIT), m->units);
    if (fr == -2) VRED_ONCE("image memory block: units %llu+%u given back twice or never given (left as they are)", (unsigned long long)(m->off / UNIT), m->units);
    else if (fr) { VRED_ONCE("image memory block: free extent list not grown, %u units lost to reuse until the block empties", m->units); b->free.used -= m->units; }   // still counted free: the block can be released
    if (fr != -2) { S.runs--; S.run_bytes -= m->units * UNIT; S.req_bytes -= m->size; if (b->runs) b->runs--; }   // a bad free was never a run
    if (vke_empty(&b->free)) b->avoid = 0;   // (an emptied block a drain pass avoided: kept as its type's empty one, it takes new images again)
    // Keep one empty block only when occupied blocks lack 16 MiB free or a 4 MiB run.
    uint64_t available = 0; int large_run = 0, empties = 0;
    for (iblock *x = g_blocks[b->type]; x; x = x->next) {
        if (vke_empty(&x->free)) { empties++; continue; }
        available += (uint64_t)(x->free.units - x->free.used) * UNIT;
        for (uint32_t i = 0; i < x->free.nf; i++) large_run |= x->free.f[i].n >= VKA_IMEM_MAX / UNIT;
    }
    int keep = available < (16ull << 20) || !large_run;
    if (empties > keep) for (iblock **p = &g_blocks[b->type]; *p;) {
        iblock *x = *p;
        if (!vke_empty(&x->free) || (keep && keep--)) { p = &x->next; continue; }
        *p = x->next; x->next = gone; gone = x; S.blocks--; S.freed++;
    }
    pthread_mutex_unlock(&g_imu);
    while (gone) { iblock *x = gone; gone = x->next; vk.vkFreeMemory(V.dev, x->dm, NULL); vke_fini(&x->free); free(x); }
    memset(m, 0, sizeof *m);
}

// For the stats line: the blocks, the bytes the images in them take, what rounding to units and the blocks' free space leave unused, the dedicated allocations
void vka_imem_stats(char *o, size_t n) {
    pthread_mutex_lock(&g_imu);
    snprintf(o, n, "image memory: %llu blocks (%.0f MiB, %llu freed), used %.1f MiB by %llu images (wasted %.2f MiB rounding to units, %.1f MiB free in blocks), %llu dedicated (%.0f MiB)",
             (unsigned long long)S.blocks, S.blocks * (double)BLOCK / 1048576.0, (unsigned long long)S.freed, S.req_bytes / 1048576.0, (unsigned long long)S.runs,
             (S.run_bytes - S.req_bytes) / 1048576.0, (S.blocks * (double)BLOCK - S.run_bytes) / 1048576.0, (unsigned long long)S.ded, S.ded_bytes / 1048576.0);
    if (S.fail) { size_t l = strlen(o); snprintf(o + l, n - l, "; %llu block allocations failed (those images dedicated)", (unsigned long long)S.fail); }
    {   // blocks that hold little (what a drain pass could empty) and what the passes did (vka_tex.c img_drain_blocks)
        int quarter = 0; for (int t = 0; t < VK_MAX_MEMORY_TYPES; t++) for (iblock *b = g_blocks[t]; b; b = b->next) quarter += b->free.used && b->free.used * 4ull < b->free.units;
        size_t l = strlen(o);
        if (quarter || S.dr_blocks) snprintf(o + l, n - l, "; %d blocks under a quarter used, %llu emptied by drain passes (%llu images evicted, %llu moved; DM_VK_IMG_DRAIN_MB)", quarter,
                                             (unsigned long long)S.dr_blocks, (unsigned long long)S.dr_ev, (unsigned long long)S.dr_mv);
    }
    if (Z.made) { uint64_t zi, za, zb, zs; vkz_stats(&Z, &zi, &za, &zb, &zs); size_t l = strlen(o);
        snprintf(o + l, n - l, "; zero-shared: %llu images in %llu allocations (%.0f MiB, %.0f MiB saved), %llu made their own", (unsigned long long)zi, (unsigned long long)za, zb / 1048576.0, zs / 1048576.0, (unsigned long long)Z.owned); }
    pthread_mutex_unlock(&g_imu);
}
uint64_t vka_imem_allocations(void) { pthread_mutex_lock(&g_imu); uint64_t c = S.blocks + S.ded + (uint64_t)Z.n; pthread_mutex_unlock(&g_imu); return c; }

// ---------- Draining (vka_tex.c img_drain_blocks, vka_imgdrain.h) ----------
// Every block now (at most max filled): what a drain pass chooses from; the count of blocks
int vka_imem_blocks(vka_imem_blkinfo *o, int max) {
    int k = 0;
    pthread_mutex_lock(&g_imu);
    for (int t = 0; t < VK_MAX_MEMORY_TYPES; t++)
        for (iblock *b = g_blocks[t]; b; b = b->next, k++)
            if (k < max) o[k] = (vka_imem_blkinfo){b, (uint32_t)t, b->runs, (uint64_t)b->free.units * UNIT, (uint64_t)b->free.used * UNIT, b->avoid};
    pthread_mutex_unlock(&g_imu);
    return k;
}
// The image memory committed now: the blocks (every image in them, retired ones waiting for their fence too, and their free space), the dedicated allocations and the
// zero-shared ones; *slack: the free bytes in blocks (vka_tex.c's RAM saver: the cache's share of the process, vka_texlimit.h vktl_saver_cap)
uint64_t vka_imem_cache_bytes(uint64_t *slack) {
    pthread_mutex_lock(&g_imu);
    uint64_t z = 0; vkz_stats(&Z, NULL, NULL, &z, NULL);
    uint64_t blocks = S.blocks * BLOCK, b = blocks + S.ded_bytes + z;
    if (slack) *slack = blocks > S.run_bytes ? blocks - S.run_bytes : 0;
    pthread_mutex_unlock(&g_imu);
    return b;
}
uint64_t vka_imem_slack(void) {   // the free bytes in blocks (the stats line's "free in blocks"): a drain pass looks at the blocks only past DM_VK_IMG_DRAIN_MB of it
    pthread_mutex_lock(&g_imu); uint64_t f = S.blocks * BLOCK > S.run_bytes ? S.blocks * BLOCK - S.run_bytes : 0; pthread_mutex_unlock(&g_imu); return f;
}
// From now until the next call, new images leave out these blocks (a drain pass's, emptied or left for its next pass; n 0: none): an image made meanwhile would keep the block.
// Only live blocks are marked (a pointer of a block given back since is ignored), and a block that empties takes new images again (vka_imem_free)
void vka_imem_avoid(const void *const *blks, int n) {
    pthread_mutex_lock(&g_imu);
    for (int t = 0; t < VK_MAX_MEMORY_TYPES; t++)
        for (iblock *b = g_blocks[t]; b; b = b->next) { b->avoid = 0; for (int i = 0; i < n; i++) if (blks[i] == b) { b->avoid = !vke_empty(&b->free); break; } }
    pthread_mutex_unlock(&g_imu);
}
void vka_imem_no_new(int on) { g_no_new = on; }
void vka_imem_note_drain(unsigned blocks, unsigned evicted, unsigned moved) { pthread_mutex_lock(&g_imu); S.dr_blocks += blocks; S.dr_ev += evicted; S.dr_mv += moved; pthread_mutex_unlock(&g_imu); }
#endif
