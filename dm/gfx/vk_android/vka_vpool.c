// NVN virtual (sparse) pools as sparse buffer windows on the Vulkan replay (docs/reference/nvn-objects.md "Sparse virtual pools as sparse buffers on Android").
// A sparse virtual pool (hle_nvn.c, vmode 2) is an address range of its own whose pages the game maps, 4 KB at a time, onto pages of physical pools. On the Mac each
// request vm_remaps the physical pages over the range, so the virtual addresses are ordinary memory to the CPU and to Metal. On Android the range stays inaccessible
// (PROT_NONE) and the page table alone said what lies behind it: textures were read through it, and a buffer binding resolved to the first contiguous physical run of its
// address (vka_mem.c vka_gpu_addr_run). Raw global memory, copies, fills, inline updates, buffer <-> texture copies and indirect arguments found nothing there, and a
// binding that crossed a physical run was cut (Resident Evil Requiem's persistent GPU queue lives in such pools: in runs where the game puts its control block there,
// the queue stops after one frame; FINAL FANTASY VII REBIRTH's buffers of several 64 KB pages, each its own physical pool, were cut at the first page).
// Here the GPU sees the pool as NVN's GPU does: a pool whose buffer address leaves the host (hle_nvn.c vpool_gbuf: GetBufferAddress, a buffer's address or
// initialization on it, or a buffer the replay meets in it) is cut into slices of DM_VK_VPOOL_WINDOW_MB (2 GiB, 256 MiB on a small sparse address space; a pool of that size or less is one slice of its own
// size), and each slice the game maps into gets a window: one VkBuffer with SPARSE_BINDING | SPARSE_RESIDENCY | SPARSE_ALIASED and a device address, over the slice's
// guest range. Each mapped run is bound to the placed segment (vka_mem.c) that holds its physical bytes, at the segment's memory offset; an unmapped page is unbound and
// reads 0 (strict non-resident reads), as an unmapped NVN page does. The GPU's lookups (vka_addr_run, vka_gpu_addr*) find the window like a segment, raw global memory's
// table has one entry a window, and the window's device address never moves, so the table changes only when a window is made or dropped. The CPU still reads the pool
// through the page table (nvn_sparse_copy) and GPU writes land in the physical pools' memory, which the CPU reads at the physical address.
// Physical pages mapped into a window are placed (mtl_pool_place) when their request is applied. Pools that only hold textures get no window (Mario Kart World's
// 1.2 GiB of physical pools behind texture pools stay unplaced). Two virtual offsets over one physical page are two binds of one memory (Resident Evil Requiem maps one
// 4 MB physical pool at two offsets).
// Order. hle_nvn.c queues each request under its pools' lock (mtl_vpool_map / mtl_vpool_drop); the replay thread applies them at a submission's start, after the
// joins (vka_vpool_sub), and makes all binds and unbinds of that moment in one vkQueueBindSparse batch (vks_buffers_bind), which every later submission waits for.
// A segment's memory is unbound from every window before it is freed (vka_vpool_seg_gone, from seg_free and join; when the unbinds cannot be made, the memory is kept,
// not freed), and a part of a pool placed by parts that a window binds is not given back to grow another (vka_mem.c parts_grow, which holds the windows' lock from
// its check to the detach); a segment placed or joined later is bound at the next sync.
// Where a window does not bind what the game mapped (bytes off the sparse block, physical bytes no segment holds, a window whose binds are not made yet or failed),
// the GPU's lookups do not answer from it (vka_mem.c vw_gap_hit): those bytes go through the page table to their first physical run, as without windows. A slice
// whose window cannot be made (no sparse address space, a failed vkCreateBuffer) is never given one later, so no window lacks the requests made before it.
// Conditions (checked once, at the first request): sparse binding with residency buffers that may alias, strict non-resident reads, sparse binding on the replay's
// queue, buffer device addresses, pools that are placed maps or exported memory (a hardware buffer cannot be bound), exported memory that sparse buffers may share,
// sparse blocks of at most 64 KiB, sparse buffers that take the pools' memory type, and a self-test on the device (vpw_probe). DM_VK_VPOOL_SPARSE (restart) is on by default since 2026-12-28 (Final Fantasy VII Rebirth drew about a third of its draws without it: index buffers across physical pools); =0 turns it off;
// anything missing is one red line and the pools keep the first-run bindings
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_vpool_plan.h"
#include "vka_fd_alias.h"
#include "vka_capture.h"
#include "../nvn/nvn_mtl.h"
#include <stdlib.h>
#include <string.h>

int vka_mem_segs(vpp_seg *s, VkDeviceMemory *m, int max);   // vka_mem.c
uint64_t vka_mem_gen(void);                                  // vka_mem.c: bumped whenever a segment or a window comes or goes
#define VW_FLAGS (VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT)
enum { VW_NOTE = 16, VW_RED = 8, VW_FAILS = 3 };

int vka_vpool_wanted(void) { static int v = -1; if (v < 0) v = VKA_ENV("DM_VK_VPOOL_SPARSE", 1) == 1; return v; }

// ---------- Requests (hle_nvn.c, any thread, under its pools' lock: they only queue) ----------
typedef struct { uint8_t drop; uint64_t id, base, len, voff, n, phys; } vq_t;
static vq_t *g_vq; static uint32_t g_nvq, g_cvq;
static pthread_mutex_t g_vqmu = PTHREAD_MUTEX_INITIALIZER;   // a leaf
static _Atomic int g_state;   // 0 not tried, 1 on, -1 off (refused or given up)
static int vq_put(vq_t q) {
    pthread_mutex_lock(&g_vqmu);
    int ok = 1;
    if (g_nvq == g_cvq) { uint32_t c = g_cvq ? 2 * g_cvq : 256; vq_t *n = realloc(g_vq, (size_t)c * sizeof *n); if (n) { g_vq = n; g_cvq = c; } else ok = 0; }
    if (ok) g_vq[g_nvq++] = q;
    pthread_mutex_unlock(&g_vqmu);
    return ok;
}
int vka_vpool_on(void) { return vka_vpool_wanted() && atomic_load(&g_state) == 1; }
int mtl_vpool_live(void) { return vka_vpool_wanted() && atomic_load(&g_state) >= 0 && !vka_hung(); }   // (after a GPU hang nothing drains the queue: vka_rp_sub_begin)
int mtl_vpool_map(uint64_t id, const void *base, uint64_t len, uint64_t voff, uint64_t n, const void *phys) {
    if (!mtl_vpool_live()) return 0;
    return vq_put((vq_t){0, id, (uint64_t)(uintptr_t)base, len, voff, n, (uint64_t)(uintptr_t)phys});
}
void mtl_vpool_drop(uint64_t id, const void *base, uint64_t len) {
    if (!mtl_vpool_live()) return;
    if (!vq_put((vq_t){1, id, (uint64_t)(uintptr_t)base, len, 0, 0, 0})) VRED_ONCE("virtual pool windows: no memory to queue a pool's finalize: its windows stay until the process ends");
}

// ---------- Windows (made, changed and dropped by the replay thread; g_vwmu guards the list and the bound ranges against vka_vpool_seg_gone / _bound) ----------
typedef struct {
    uint64_t id; uint32_t k; int dead, dirty, broken;   // broken: a request could not be applied to its runs: the lookups never answer from it (vw_gaps)
    uint64_t glo, gend, size;            // guest [glo, gend) (the slice's part of the pool's reservation); size: the buffer's (whole blocks)
    VkBuffer buf; VkDeviceAddress bda;
    vpp_run *run; int nrun, crun;        // what the game maps into it (replay thread)
    vpp_bind *b; int nb;                 // what is bound (under g_vwmu)
} vwin;
static vwin **g_w; static int g_nw, g_cw;   // sorted by (id, k)
static pthread_mutex_t g_vwmu = PTHREAD_MUTEX_INITIALIZER;   // after g_pl, before g_rw, V.qmu and g_ks (vka_mem.c "Locks")
static int g_nbound;   // bound ranges in all windows (under g_vwmu: the segment hooks' quick answer)
typedef struct { uint64_t id; uint32_t k; } vref;
static vref *g_ref; static int g_nref, g_cref;   // slices whose window could not be made: never made later (under g_vwmu)
typedef struct { VkBuffer buf; uint64_t size, fence, batch; } vdead;
static vdead *g_dd; static int g_ndd, g_cdd;   // windows to destroy once the GPU is past them (replay thread)
static uint64_t g_al = 1, g_W, g_va, g_va_cap, g_last_batch, g_seen_gen;
static int g_fails;
static uint64_t g_nwin_made, g_binds, g_batches, g_unbound_gone, g_rebinds, g_sync_ns, g_placed_for, g_unplaced, g_misaligned, g_bytes_bound;
static uint64_t vw_key_cmp(const vwin *w, uint64_t id, uint32_t k) { return w->id != id ? (w->id < id ? 1 : 2) : w->k != k ? (w->k < k ? 1 : 2) : 0; }
static int vw_at(uint64_t id, uint32_t k, int *ins) {   // the window's index, or -1 with *ins where it would go (caller holds g_vwmu)
    int lo = 0, hi = g_nw;
    while (lo < hi) { int m = (lo + hi) / 2; uint64_t c = vw_key_cmp(g_w[m], id, k); if (!c) return m; if (c == 1) lo = m + 1; else hi = m; }
    if (ins) *ins = lo;
    return -1;
}
static void vw_count(void) { int n = 0; for (int i = 0; i < g_nw; i++) n += g_w[i]->nb; g_nbound = n; }   // (caller holds g_vwmu)
static uint32_t g_mtype = UINT32_MAX;   // the pools' memory type (the self-test's): every window must take it
// The window's gaps (vpp_gaps) into the lookups: what it maps and does not bind; whole: all of it (its binds failed or are not made yet). Caller holds g_vwmu
static void vw_gaps(const vwin *w, int whole) {
    static uint64_t *gl; static int cg;   // (under g_vwmu)
    int n = -1;
    if (!whole) for (;;) {
        n = vpp_gaps(w->run, w->nrun, w->b, w->nb, gl, gl ? gl + cg : NULL, cg);
        if (n >= 0) break;
        int c = cg ? 2 * cg : 64; uint64_t *q = realloc(gl, (size_t)c * 2 * sizeof *q); if (!q) break; gl = q; cg = c;
    }
    if (n >= 0) for (int i = 0; i < n; i++) { gl[i] += w->glo; gl[cg + i] += w->glo; }
    if (!vka_mem_vw_gaps((uintptr_t)w->glo, n > 0 ? gl : NULL, n > 0 ? gl + cg : NULL, n)) VRED_ONCE("virtual pool windows: no memory for a window's gaps: it stops answering for the GPU's lookups (first-run bindings there)");
}
// A sync's binds not made: the windows it would have changed (all: every one, the segments changed) stop answering until a sync makes them (caller holds g_vwmu)
static void vw_gaps_dirty(int all) { for (int i = 0; i < g_nw; i++) if ((all || g_w[i]->dirty) && !g_w[i]->dead) vw_gaps(g_w[i], 1); }
static int vw_refused(uint64_t id, uint32_t k) { for (int i = 0; i < g_nref; i++) if (g_ref[i].id == id && g_ref[i].k == k) return 1; return 0; }
static void vw_refuse(uint64_t id, uint32_t k) {
    if (g_nref == g_cref) { int c = g_cref ? 2 * g_cref : 32; vref *n = realloc(g_ref, (size_t)c * sizeof *n); if (!n) return; g_ref = n; g_cref = c; }
    g_ref[g_nref++] = (vref){id, k};
}
static void vw_unrefuse(uint64_t id) { int j = 0; for (int i = 0; i < g_nref; i++) if (g_ref[i].id != id) g_ref[j++] = g_ref[i]; g_nref = j; }
static VkBuffer vw_buffer(VkDeviceSize n, VkDeviceAddress *a, VkMemoryRequirements *mr) {
    VkExternalMemoryBufferCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};   // (exported memory goes only into such buffers)
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = V.fd_alias == 1 ? &ei : NULL, .size = n, .flags = VW_FLAGS, .usage = vka_guest_usage(1)};
    VkBuffer b = VK_NULL_HANDLE; if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) return VK_NULL_HANDLE;
    vk.vkGetBufferMemoryRequirements(V.dev, b, mr);
    VkBufferDeviceAddressInfo ai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b}; *a = vk.vkGetBufferDeviceAddress(V.dev, &ai);
    if (!*a) { vk.vkDestroyBuffer(V.dev, b, NULL); return VK_NULL_HANDLE; }
    return b;
}
static void vw_retire(vwin *w, uint64_t batch) {   // out of the list (caller holds g_vwmu and removes it), its buffer destroyed once the GPU is past it
    if (g_ndd == g_cdd) { int c = g_cdd ? 2 * g_cdd : 64; vdead *n = realloc(g_dd, (size_t)c * sizeof *n); if (n) { g_dd = n; g_cdd = c; } }
    if (g_ndd < g_cdd) g_dd[g_ndd++] = (vdead){w->buf, w->size, vka_fence_last(), batch};
    else { VRED_ONCE("virtual pool windows: no memory to note a window to destroy: its buffer is kept"); }
    free(w->run); free(w->b); free(w);
}
static void vw_reap(void) {   // windows whose last use and last bind batch are done
    uint64_t done = vka_done(); int j = 0;
    for (int i = 0; i < g_ndd; i++) {
        vdead d = g_dd[i];
        if (done < d.fence || !vks_wait(d.batch)) { g_dd[j++] = d; continue; }
        vka_mem_bv_drop(d.buf); vk.vkDestroyBuffer(V.dev, d.buf, NULL); vks_va_give(d.size); g_va -= d.size < g_va ? d.size : g_va;
    }
    g_ndd = j;
}
static vwin *vw_make(uint64_t id, uint32_t k, uint64_t base, uint64_t len, int ins);
// The window of slice k of pool id, made when missing (caller holds g_vwmu: the list changes); NULL = it could not be made, now or before (the slice is refused from then
// on: a window made later would lack the requests applied before it, and would hide their first-run bindings)
static vwin *vw_get(uint64_t id, uint32_t k, uint64_t base, uint64_t len) {
    int ins = 0, i = vw_at(id, k, &ins);
    if (i >= 0) return g_w[i];
    if (vw_refused(id, k)) return NULL;
    vwin *w = vw_make(id, k, base, len, ins);
    if (!w) vw_refuse(id, k);
    return w;
}
static vwin *vw_make(uint64_t id, uint32_t k, uint64_t base, uint64_t len, int ins) {
    uint64_t size = vpp_slice_size(k, g_W, len, g_al), glo = base + (uint64_t)k * g_W, gend = glo + vpp_slice_len(k, g_W, len);
    static _Atomic int nred;
    if (!size || (g_va_cap && g_va + size > g_va_cap) || !vks_va_take(size)) {
        if (atomic_fetch_add(&nred, 1) < VW_RED) VRED("virtual pool window: no sparse address space for pool %#llx slice %u (%llu MiB; %.0f MiB in %d windows): its pages stay bound one physical run at a time",
                                                      (unsigned long long)base, k, (unsigned long long)(size >> 20), g_va / 1048576.0, g_nw);
        return NULL;
    }
    VkMemoryRequirements mr; VkDeviceAddress bda = 0; VkBuffer b = vw_buffer(size, &bda, &mr);
    if (!b || mr.alignment > g_al || !(mr.memoryTypeBits >> g_mtype & 1)) {
        if (b) vk.vkDestroyBuffer(V.dev, b, NULL);
        vks_va_give(size);
        if (atomic_fetch_add(&nred, 1) < VW_RED) VRED("virtual pool window: pool %#llx slice %u: %s", (unsigned long long)base, k, !b ? "vkCreateBuffer or its device address failed" : mr.alignment > g_al ? "its sparse blocks are larger than the self-test's" : "it does not take the pools' memory type");
        return NULL;
    }
    vwin *w = calloc(1, sizeof *w);
    if (w && g_nw == g_cw) { int c = g_cw ? 2 * g_cw : 64; vwin **n = realloc(g_w, (size_t)c * sizeof *n); if (n) { g_w = n; g_cw = c; } }
    if (!w || g_nw == g_cw || !vka_mem_vw_add(glo, gend, b, bda)) {
        free(w); vk.vkDestroyBuffer(V.dev, b, NULL); vks_va_give(size);
        if (atomic_fetch_add(&nred, 1) < VW_RED) VRED("virtual pool window: pool %#llx slice %u: %s", (unsigned long long)base, k, w ? "it overlaps another window or no memory for its record" : "no memory for its record");
        return NULL;
    }
    *w = (vwin){.id = id, .k = k, .glo = glo, .gend = gend, .size = size, .buf = b, .bda = bda};
    memmove(&g_w[ins + 1], &g_w[ins], (size_t)(g_nw - ins) * sizeof *g_w); g_w[ins] = w; g_nw++;
    g_va += size; g_nwin_made++;
    vka_am_label((uint64_t)(uintptr_t)b, "the virtual pool window of guest %#llx-%#llx (pool %#llx slice %u)", (unsigned long long)glo, (unsigned long long)gend, (unsigned long long)base, k);
    if (g_nwin_made <= VW_NOTE || !(g_nwin_made & (g_nwin_made - 1)))
        VLOG("virtual pool window: pool %#llx+%#llx slice %u, guest %#llx-%#llx at device %#llx, %llu MiB (%.0f MiB of sparse address space in %d windows; %llu made so far)", (unsigned long long)base,
             (unsigned long long)len, k, (unsigned long long)glo, (unsigned long long)gend, (unsigned long long)bda, (unsigned long long)(size >> 20), g_va / 1048576.0, g_nw, (unsigned long long)g_nwin_made);
    return w;
}
static void windows_off(const char *why) {   // every window out of the lookups and destroyed later; pools keep the first-run bindings (caller holds g_vwmu)
    for (int i = 0; i < g_nw; i++) { if (!g_w[i]->dead) vka_mem_vw_del((uintptr_t)g_w[i]->glo); vw_retire(g_w[i], g_last_batch); }
    g_nw = 0; g_nbound = 0; atomic_store(&g_state, -1);
    VRED("virtual pool windows: off, %s: virtual pools' buffers stay bound one physical run at a time", why);
}

// ---------- The self-test ----------
// One window-shaped buffer of 4n bytes (n = 64 KiB, a multiple of the sparse block) and 2n of the pools' own kind of memory: its second half bound at the buffer's
// second block and again at its fourth (the alias). Bytes the CPU wrote read through both, nothing bound reads 0, a GPU fill through the alias is what the CPU reads
// in the memory and what the GPU reads through the other binding after a barrier. Twice: the second round's CPU writes come over lines the GPU has read.
// NULL = passed, else what failed; *al the sparse block, mt the memory's kind
static const char *vpw_probe(uint64_t *al, uint32_t *type, char *mt, size_t nmt) {
    const VkDeviceSize n = 65536; const char *why = NULL;
    VkMemoryRequirements mr; VkDeviceAddress a = 0;
    VkBuffer s = vw_buffer(4 * n, &a, &mr); if (!s) return "no aliased sparse buffer with a device address";
    *al = mr.alignment ? mr.alignment : 1;
    if (*al > n || (*al & (*al - 1))) { vk.vkDestroyBuffer(V.dev, s, NULL); return "its sparse blocks are larger than 64 KiB"; }
    VkDeviceMemory mem = VK_NULL_HANDLE; uint8_t *p = NULL; vcap_hbuf h = {0}; vka_fd_memory xm = {.fd = -1};
    if (V.fd_alias == 1) {   // the pools' own kind: exported, not dedicated (vka_mem.c place sets its own copy of the flag when windows are wanted)
        vka_fd_undedicated = 1;
        if (vka_fd_create(&vk, V.pd, V.dev, &V.memp, 2 * n, 1, &xm)) why = "no exported memory for the test";
        else if (!(mr.memoryTypeBits >> xm.type & 1)) why = "a sparse buffer does not take exported memory's type";   // (vka_fd_create picks it from a plain buffer's types)
        mem = xm.mem; p = xm.mapped; *type = xm.type; snprintf(mt, nmt, "exported, type %u", xm.type);
    } else if (V.guest_type == UINT32_MAX || !(mr.memoryTypeBits >> V.guest_type & 1)) why = "a sparse buffer does not take the pools' memory type";
    else {
        VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &af, .allocationSize = 2 * n, .memoryTypeIndex = V.guest_type};
        if (vk.vkAllocateMemory(V.dev, &ai, NULL, &mem) || vk.vkMapMemory(V.dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&p) || !p) why = "no memory for the test";
        *type = V.guest_type; snprintf(mt, nmt, "type %u", V.guest_type);
    }
    if (!why && !vcap_hbuf_make(&h, 4 * n + n / 2)) why = "no host buffer for the test";
    uint64_t v = 0;
    if (!why) {
        memset(p, 0, (size_t)(2 * n));
        VkSparseMemoryBind b[2] = {{.resourceOffset = n, .size = n, .memory = mem, .memoryOffset = n}, {.resourceOffset = 3 * n, .size = n, .memory = mem, .memoryOffset = n}};
        if (!(v = vks_buffer_bind(s, b, 2)) || !vks_wait(v)) why = "vkQueueBindSparse failed";
    }
    const size_t w = (size_t)n / 4;
    for (int round = 0; round < 2 && !why; round++) {
        uint32_t *m = (uint32_t *)(p + n), fill = 0x5eed1000u + (uint32_t)round;
        for (size_t i = 0; i < w; i++) m[i] = (uint32_t)i * 2654435761u + (uint32_t)round;
        VkCommandBuffer cb = vcap_cb_begin(); if (!cb) { why = "no command buffer"; break; }
        VkBufferCopy c = {0, 0, 4 * n}; vk.vkCmdCopyBuffer(cb, s, h.b, 1, &c);
        vka_barrier(cb);
        vk.vkCmdFillBuffer(cb, s, 3 * n + n / 2, n / 2, fill);   // through the alias
        vka_barrier(cb);
        VkBufferCopy c2 = {n + n / 2, 4 * n, n / 2}; vk.vkCmdCopyBuffer(cb, s, h.b, 1, &c2);   // read back through the first binding
        if (!vcap_cb_run(cb)) { why = "its commands did not run"; break; }
        const uint32_t *g = (const uint32_t *)h.p; size_t bad = 0;
        for (size_t i = 0; i < w; i++) bad += g[i] != 0 || g[2 * w + i] != 0;
        if (bad) { why = "bytes with no memory bound do not read as zeros"; break; }
        for (size_t i = 0; i < w; i++) bad += g[w + i] != (uint32_t)i * 2654435761u + (uint32_t)round || g[3 * w + i] != g[w + i];
        if (bad) { why = "the GPU does not read what the CPU wrote, through both bindings of one memory"; break; }
        for (size_t i = w / 2; i < w; i++) bad += m[i] != fill;
        if (bad) { why = "the CPU does not read what the GPU wrote through a sparse binding"; break; }
        for (size_t i = 0; i < w / 2; i++) bad += g[4 * w + i] != fill;
        if (bad) why = "a GPU write through one binding is not read through the other after a barrier";
    }
    if (v) { VkSparseMemoryBind b[2] = {{.resourceOffset = n, .size = n}, {.resourceOffset = 3 * n, .size = n}}; uint64_t u = vks_buffer_bind(s, b, 2); if (u) vks_wait(u); }
    if (h.b) vcap_hbuf_free(&h);
    if (V.fd_alias == 1) vka_fd_destroy(&vk, V.dev, &xm); else if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
    vk.vkDestroyBuffer(V.dev, s, NULL);
    return why;
}
static void vpw_start(void) {   // the first request: the device's conditions, the self-test, the slice size (replay thread)
    uint64_t t0 = now_ns(); const char *why = NULL; char mt[32] = "";
    VkPhysicalDeviceFeatures pf; vk.vkGetPhysicalDeviceFeatures(V.pd, &pf);
    uint32_t nq = 0; vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, NULL);
    VkQueueFamilyProperties *qp = calloc(nq ? nq : 1, sizeof *qp); if (qp) vk.vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &nq, qp);
    int qs = qp && V.qf < nq && (qp[V.qf].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT); free(qp);
    if (!pf.sparseBinding || !pf.sparseResidencyBuffer || !pf.sparseResidencyAliased) why = "no sparse residency buffers that may alias";
    else if (!V.props.sparseProperties.residencyNonResidentStrict) why = "unbound bytes of a sparse buffer do not read 0 (not strict)";
    else if (!qs) why = "the replay's queue has no sparse binding";
    else if (!V.bda) why = "no buffer device addresses";
    else if (V.fd_alias == 2) why = "the pools are hardware buffers, which a sparse buffer cannot bind";
    else if (V.fd_alias == 1 && (!vka_fd_shared(&vk, V.pd, 0, vka_guest_usage(1)) || !vka_fd_shared(&vk, V.pd, VW_FLAGS, vka_guest_usage(1)))) why = "exported memory cannot be shared with a sparse buffer";
    if (!why) why = vpw_probe(&g_al, &g_mtype, mt, sizeof mt);
    // (a red line only when the switch was set: on by default, a device without what the windows need, PanVK or a driver without aliased sparse residency, is
    // told in a plain line, as the pools then work as before the windows; each such pool's own red line still says what its buffers cannot reach)
    if (why) {
        atomic_store(&g_state, -1);
        const char *set = getenv("DM_VK_VPOOL_SPARSE");
        if (set && *set) VRED("virtual pool windows: off, %s (DM_VK_VPOOL_SPARSE=1): virtual pools' buffers stay bound one physical run at a time", why);
        else VLOG("virtual pool windows: off on this device, %s: virtual pools' buffers stay bound one physical run at a time", why);
        return;
    }
    uint64_t lim = V.props.limits.sparseAddressSpaceSize;
    g_va_cap = lim < (16ull << 30) ? lim / 2 : 0;   // a small address space (Qualcomm's 4095 MiB) keeps half for sparse residency images
    // One window a pool wherever the device allows it: a buffer of the game's that lies across two windows is cut at the first one's end, what a shader reads or writes past it
    // is lost (STREET FIGHTER 6's 512 MiB pool in two: the second of a character's three position buffers in turn lay across them, so the face was gone every third frame)
    VkPhysicalDeviceMaintenance4Properties m4 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES}; VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &m4};
    vk.vkGetPhysicalDeviceProperties2(V.pd, &p2);
    int def = g_va_cap ? 256 : 2048; while (def > 256 && m4.maxBufferSize < (uint64_t)def << 20) def /= 2;
    int mb = VKA_ENV("DM_VK_VPOOL_WINDOW_MB", 0);
    if (mb < 0 || (mb & (mb - 1))) { VLOG("DM_VK_VPOOL_WINDOW_MB=%d is not a power of two of at least 1: %d", mb, def); mb = 0; }
    if (!mb) mb = def;
    g_W = (uint64_t)mb << 20; if (g_W < g_al) g_W = g_al;
    atomic_store(&g_state, 1);
    VLOG("virtual pool windows: on: aliased sparse buffers, blocks of %llu bytes, %s memory, self-test passed in %.1f ms; windows of %d MiB%s (DM_VK_VPOOL_SPARSE=1)", (unsigned long long)g_al, mt,
         (now_ns() - t0) / 1e6, mb, g_va_cap ? ", at most half the sparse address space" : "");
}

// ---------- The sync (replay thread, a submission's start) ----------
typedef struct { uint64_t phys, n; } vplace;
static int cmp_place(const void *a, const void *b) { const vplace *x = a, *y = b; return x->phys < y->phys ? -1 : x->phys > y->phys; }
static void stats_line(double ms) {
    static uint64_t next_b = 1, next_bytes = 64ull << 20;
    if (g_binds < next_b && g_bytes_bound < next_bytes) return;
    while (next_b <= g_binds) next_b *= 2;
    while (next_bytes <= g_bytes_bound) next_bytes += 64ull << 20;
    char st[400]; vka_vpool_stats(st, sizeof st); VLOG("%s; sync %.1f ms", st, ms);
}
void vka_vpool_stats(char *o, size_t n) {
    pthread_mutex_lock(&g_vwmu);
    uint64_t ids = 0, last = ~0ull; for (int i = 0; i < g_nw; i++) if (g_w[i]->id != last) { ids++; last = g_w[i]->id; }
    snprintf(o, n, "virtual pool windows: %d windows (%.0f MiB of address space) for %llu pools; %.1f MiB bound in %llu binds / %llu batches; %llu ranges unbound for segments given back, %llu rebinds; "
             "mapped but not bound: %.1f MiB not placed, %.1f MiB off the %llu-byte block; %.0f MiB of physical pools placed for windows; %.0f ms in syncs",
             g_nw, g_va / 1048576.0, (unsigned long long)ids, g_bytes_bound / 1048576.0, (unsigned long long)g_binds, (unsigned long long)g_batches, (unsigned long long)g_unbound_gone,
             (unsigned long long)g_rebinds, g_unplaced / 1048576.0, g_misaligned / 1048576.0, (unsigned long long)g_al, g_placed_for / 1048576.0, g_sync_ns / 1e6);
    pthread_mutex_unlock(&g_vwmu);
}
static int grow_to(void **p, int *cap, int need, size_t sz) {
    if (need <= *cap) return 1;
    int c = *cap ? *cap : 64; while (c < need) c *= 2;
    void *q = realloc(*p, (size_t)c * sz); if (!q) return 0; *p = q; *cap = c; return 1;
}
void vka_vpool_sub(void) {
    if (!vka_vpool_wanted()) return;
    if (vka_hung()) { pthread_mutex_lock(&g_vqmu); g_nvq = 0; pthread_mutex_unlock(&g_vqmu); return; }   // nothing runs any more
    uint64_t gen = vka_mem_gen();
    pthread_mutex_lock(&g_vqmu);
    vq_t *q = g_vq; uint32_t nq = g_nvq; g_vq = NULL; g_nvq = g_cvq = 0;
    pthread_mutex_unlock(&g_vqmu);
    if (g_ndd) vw_reap();
    int st = atomic_load(&g_state);
    if (!nq && (st != 1 || gen == g_seen_gen)) return;
    if (st == 0) { vpw_start(); st = atomic_load(&g_state); }
    if (st != 1) { free(q); return; }
    uint64_t t0 = now_ns();
    // Requests in order (the list changes under g_vwmu: the segment hooks read it)
    vplace *pl = NULL; int npl = 0, cpl = 0;
    pthread_mutex_lock(&g_vwmu);
    for (uint32_t i = 0; i < nq; i++) {
        const vq_t *r = &q[i];
        if (r->drop) {   // out of the lookups now; its ranges are unbound in this sync's batch, then it goes
            for (int k = 0; k < g_nw; k++) if (g_w[k]->id == r->id && !g_w[k]->dead) { g_w[k]->dead = 1; vka_mem_vw_del((uintptr_t)g_w[k]->glo); }
            vw_unrefuse(r->id);
            continue;
        }
        static vpp_piece *pc; static int cpc;   // (the replay thread alone) one per slice the request touches
        uint64_t beyond = 0, at = r->voff, span = r->voff < r->len ? (r->n < r->len - r->voff ? r->n : r->len - r->voff) : 0;
        int need = (int)(span / g_W) + 2, np = -1;
        if (grow_to((void **)&pc, &cpc, need, sizeof *pc)) np = vpp_cut(r->voff, r->n, g_W, r->len, pc, cpc, &beyond);
        if (np < 0) {   // (no memory for the pieces: every window the request touches stops answering, as a request that cannot be applied, below)
            VRED_ONCE("virtual pool %#llx: no memory to cut a request of %#llx bytes into its windows: they stop answering for the GPU's lookups", (unsigned long long)r->base, (unsigned long long)r->n);
            for (int k = 0; k < g_nw; k++) if (g_w[k]->id == r->id && !g_w[k]->dead) { g_w[k]->broken = 1; g_w[k]->dirty = 1; }
            continue;
        }
        for (int j = 0; j < np; j++) {
            int wi = vw_at(r->id, pc[j].k, NULL); vwin *w = wi >= 0 ? g_w[wi] : NULL;
            uint64_t ph = r->phys ? r->phys + (at - r->voff) : 0;
            if (!w && ph) w = vw_get(r->id, pc[j].k, r->base, r->len);
            if (w && !w->dead) {
                int m;
                while ((m = vpp_apply(w->run, w->nrun, w->crun, pc[j].lo, pc[j].lo + pc[j].n, ph)) < 0 && grow_to((void **)&w->run, &w->crun, w->nrun + 3, sizeof *w->run)) {}
                if (m < 0) { VRED_ONCE("virtual pool window: no memory for its runs: a request is not applied, and the window stops answering for the GPU's lookups"); w->broken = 1; }
                else w->nrun = m;
                w->dirty = 1;
                if (ph && grow_to((void **)&pl, &cpl, npl + 1, sizeof *pl)) pl[npl++] = (vplace){ph, pc[j].n};
            }
            at += pc[j].n;
        }
    }
    pthread_mutex_unlock(&g_vwmu);
    free(q);
    // The physical pages behind them placed (no lock held: placing takes g_pl), so the binds below find their segments
    if (npl) {
        qsort(pl, (size_t)npl, sizeof *pl, cmp_place);
        int m = 0; for (int i = 0; i < npl; i++) { if (m && pl[m - 1].phys + pl[m - 1].n >= pl[i].phys) { uint64_t e = pl[i].phys + pl[i].n; if (e > pl[m - 1].phys + pl[m - 1].n) pl[m - 1].n = e - pl[m - 1].phys; } else pl[m++] = pl[i]; }
        uint64_t b0 = vka_mem_placed_bytes(NULL);
        for (int i = 0; i < m; i++) mtl_pool_place((const void *)(uintptr_t)pl[i].phys, pl[i].n, "a page mapped into an NVN virtual pool whose buffers the GPU reads");
        uint64_t b1 = vka_mem_placed_bytes(NULL); if (b1 > b0) g_placed_for += b1 - b0;
        gen = vka_mem_gen();
    }
    free(pl);
    // The binds: every window whose runs or whose segments changed, against the segments placed now; one batch
    static vpp_seg *sg; static VkDeviceMemory *sm; static int csg, csm;   // (the replay thread alone)
    pthread_mutex_lock(&g_vwmu);
    int ns;
    for (;;) {
        int cap = csg < csm ? csg : csm; ns = vka_mem_segs(sg, sm, cap); if (ns <= cap) break;
        if (!grow_to((void **)&sg, &csg, ns + 64, sizeof *sg) || !grow_to((void **)&sm, &csm, ns + 64, sizeof *sm)) { ns = -1; break; }
    }
    if (ns < 0) { vw_gaps_dirty(gen != g_seen_gen); pthread_mutex_unlock(&g_vwmu); VRED_ONCE("virtual pool windows: no memory for the segments' list: binds wait for the next submission"); return; }
    int all = gen != g_seen_gen, nwk = 0, cwk = 0, nop = 0, cop = 0, ok = 1;
    typedef struct { int w; vpp_bind *want; int nw, op0, nop; } work;
    work *wk = NULL; vpp_op *op = NULL; uint64_t un = 0, mis = 0;
    for (int i = 0; i < g_nw && ok; i++) {
        vwin *w = g_w[i]; if (!w->dead && !w->dirty && !all) continue;
        vpp_bind *want = NULL; int nw = 0, cw = 0;
        if (!w->dead) {
            uint64_t u = 0, m = 0;
            while ((nw = vpp_want(w->run, w->nrun, sg, ns, g_al, want, cw, &u, &m)) < 0) { u = m = 0; if (!grow_to((void **)&want, &cw, cw ? 2 * cw : 64, sizeof *want)) { ok = 0; break; } }
            if (!ok) { free(want); break; }
            un += u; mis += m;
        }
        if (!grow_to((void **)&wk, &cwk, nwk + 1, sizeof *wk) || !grow_to((void **)&op, &cop, nop + 2 * nw + w->nb + 1, sizeof *op)) { free(want); ok = 0; break; }
        int k = vpp_diff(w->b, w->nb, want, nw, op + nop);
        wk[nwk++] = (work){i, want, nw, nop, k}; nop += k;
    }
    uint64_t v = 0; int nbb = 0;
    VkSparseMemoryBind *sb = ok && nop ? malloc((size_t)nop * sizeof *sb) : NULL; VkSparseBufferMemoryBindInfo *bb = ok && nop ? malloc((size_t)nwk * sizeof *bb) : NULL;
    if (ok && nop && (!sb || !bb)) ok = 0;
    if (ok && nop) {
        uint64_t nb_bind = 0;
        for (int i = 0; i < nwk; i++) {
            if (!wk[i].nop) continue;
            bb[nbb++] = (VkSparseBufferMemoryBindInfo){g_w[wk[i].w]->buf, (uint32_t)wk[i].nop, &sb[wk[i].op0]};
            for (int j = wk[i].op0; j < wk[i].op0 + wk[i].nop; j++) {
                sb[j] = (VkSparseMemoryBind){.resourceOffset = op[j].lo, .size = op[j].hi - op[j].lo, .memory = op[j].si < 0 ? VK_NULL_HANDLE : sm[op[j].si], .memoryOffset = op[j].si < 0 ? 0 : op[j].memoff};
                nb_bind += op[j].si >= 0;
            }
        }
        if (!(v = vks_buffers_bind(bb, (uint32_t)nbb))) ok = 0;
        else { g_last_batch = v; g_batches++; g_binds += nb_bind; if (g_seen_gen && all) g_rebinds += nb_bind; }
    }
    if (ok) {
        g_fails = 0;
        for (int i = nwk - 1; i >= 0; i--) {   // (from the end: dead windows leave the list)
            vwin *w = g_w[wk[i].w];
            free(w->b); w->b = wk[i].want; w->nb = wk[i].nw; wk[i].want = NULL; w->dirty = 0;
            if (w->dead) { memmove(&g_w[wk[i].w], &g_w[wk[i].w + 1], (size_t)(g_nw - wk[i].w - 1) * sizeof *g_w); g_nw--; vw_retire(w, g_last_batch); }
            else vw_gaps(w, w->broken);   // (what it maps and does not bind goes through the page table: vka_mem.c vw_gap_hit)
        }
        g_seen_gen = gen;
        if (all) { g_unplaced = un; g_misaligned = mis; }   // (over every window only when all were resolved)
        if (nop) { uint64_t bytes = 0; for (int i = 0; i < g_nw; i++) for (int j = 0; j < g_w[i]->nb; j++) bytes += g_w[i]->b[j].hi - g_w[i]->b[j].lo; g_bytes_bound = bytes; }
        vw_count();
    } else if (++g_fails >= VW_FAILS) windows_off("binds failed three times in a row");
    else {
        vw_gaps_dirty(all);   // (until a sync makes them: their bound ranges are not what the game maps)
        static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < VW_RED) VRED("virtual pool windows: the binds of this submission were not made (%s): tried again at the next one", nop && (!sb || !bb) ? "no memory" : "vkQueueBindSparse failed"); }
    for (int i = 0; i < nwk; i++) free(wk[i].want);
    free(wk); free(op); free(sb); free(bb);
    g_sync_ns += now_ns() - t0;
    pthread_mutex_unlock(&g_vwmu);
    if (ok && (nop || nq)) stats_line((now_ns() - t0) / 1e6);
}

// ---------- Segments that go (vka_mem.c, any thread) ----------
// Always under g_vwmu (no lock-free early out): a sync holds it from its segment list (vka_mem_segs) to its bind batch, so a segment that leaves the table during a
// sync is seen here once that sync's binds are recorded, and unbound. → 1 nothing binds its memory any more (it may be freed), 0 some window may still bind it (the
// unbinds could not be made, or did not finish in the hang time): the caller keeps the memory, not freed, and the window ranges stay in its records, so a later sync
// unbinds them (the segment is no longer in the table)
int vka_vpool_seg_gone(uint64_t id) {
    if (!vka_vpool_wanted()) return 1;
    pthread_mutex_lock(&g_vwmu);
    int tot = 0; if (g_nbound) for (int i = 0; i < g_nw; i++) for (int j = 0; j < g_w[i]->nb; j++) tot += g_w[i]->b[j].seg == id;
    if (!tot) { pthread_mutex_unlock(&g_vwmu); return 1; }
    VkSparseBufferMemoryBindInfo *bb = malloc((size_t)g_nw * sizeof *bb); VkSparseMemoryBind *sb = malloc((size_t)tot * sizeof *sb); int nbb = 0, nop = 0;
    uint64_t v = 0;
    if (bb && sb) {
        for (int i = 0; i < g_nw; i++) {
            int k0 = nop;
            for (int j = 0; j < g_w[i]->nb; j++) if (g_w[i]->b[j].seg == id) sb[nop++] = (VkSparseMemoryBind){.resourceOffset = g_w[i]->b[j].lo, .size = g_w[i]->b[j].hi - g_w[i]->b[j].lo};
            if (nop > k0) bb[nbb++] = (VkSparseBufferMemoryBindInfo){g_w[i]->buf, (uint32_t)(nop - k0), &sb[k0]};
        }
        v = vks_buffers_bind(bb, (uint32_t)nbb);
    }
    if (v) {   // handed over: the ranges leave the records (bound again at the next sync if the bytes are placed again; until then the lookups take the page table there)
        g_last_batch = v; g_unbound_gone += (uint64_t)nop;
        for (int i = 0; i < g_nw; i++) if (vpp_gone(g_w[i]->b, &g_w[i]->nb, id, NULL, 0)) { g_w[i]->dirty = 1; if (!g_w[i]->dead) vw_gaps(g_w[i], g_w[i]->broken); }
        vw_count();
    }
    pthread_mutex_unlock(&g_vwmu);
    free(bb); free(sb);
    if (!v) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < VW_RED) VRED("virtual pool windows: the unbinds of a segment given back were not made (%s): its memory is kept, not freed, while %d ranges of windows bind it", bb && sb ? "vkQueueBindSparse failed" : "no memory", tot); return 0; }
    if (!vks_wait(v)) { VRED_ONCE("virtual pool windows: the unbinds of a segment given back did not finish in the hang time: its memory is kept, not freed"); return 0; }
    return 1;
}
// parts_grow (vka_mem.c, under g_pl) holds the windows' lock from its check to the detach, so no sync binds a part between the two (order: g_pl, g_vwmu, g_rw)
void vka_vpool_lock(void) { if (vka_vpool_wanted()) pthread_mutex_lock(&g_vwmu); }
void vka_vpool_unlock(void) { if (vka_vpool_wanted()) pthread_mutex_unlock(&g_vwmu); }
int vka_vpool_seg_bound_locked(uint64_t id) {   // some window binds the segment's memory (caller holds vka_vpool_lock)
    if (!vka_vpool_wanted() || !g_nbound) return 0;
    for (int i = 0; i < g_nw; i++) for (int j = 0; j < g_w[i]->nb; j++) if (g_w[i]->b[j].seg == id) return 1;
    return 0;
}
#endif
