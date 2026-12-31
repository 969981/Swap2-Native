// Write-protect dirty-page tracking for guest memory: pool pages of packaged textures (CPU writes, GPU reads) are set read-only after upload, and as soon as the game writes it faults -> mark dirty, unprotect;
// before use, check the write generation of the covered pages and re-upload if newer than at upload time. NVN semantics: a texture descriptor points to pool memory, and the GPU reads the current content every time
// (measured: the game writes streamed assets into texture storage that is still being sampled, without re-registering).
// Signal handler constraint: the page-fault path uses only atomic operations and mprotect, no allocation, no locks.
#include "nvn_dirty.h"
#include "range_index.h"
#include "../../host/dm.h"
#include <stdatomic.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ANDROID__
#define DIRTY_BLOCK_KB 64
#else
#define DIRTY_BLOCK_KB 0
#endif

// Order of page state and mprotect: the side changing protection first sets the state to BUSY and sets the final state only after mprotect has landed; other threads wait when they see BUSY.
//   set read-only: NONE -> BUSY -> mprotect(read-only) -> PROT; unprotect: PROT -> BUSY -> mprotect(writable) -> NONE.
// Invariant: a page whose state is NONE is always writable, one whose state is PROT is always read-only. Setting read-only used to be "record PROT, then mprotect"; in between, another thread's unprotect-before-write
// (the movie decoder thread writing a frame into texture storage, a disk read into a guest buffer) could set the state back to NONE, then the mprotect landed => the page read-only with state NONE: a game thread writing it got only
// "re-execute" from the fault handler and spun forever; a host system call reading into it saw NONE in prep_write, skipped, and failed with EFAULT (reproduced by t_dirty_race).
// BUSY lasts at most one mprotect (plus a few atomic writes when setting read-only). The wait is capped at BUSY_WAIT_MS and reports red beyond it: in the fault handler it then returns "not our page" so the crash handler reports truthfully
// PG_SHARED_NONE / PG_SHARED_PROT: busy as well, held by protect_shared over a page several ranges share (it was NONE / PROT before) (Banana Native #834)
enum { PG_NONE = 0, PG_PROT = 1, PG_BUSY = 2, PG_SHARED_NONE, PG_SHARED_PROT };
static int page_busy(uint8_t state) { return state >= PG_BUSY; }
enum { BUSY_WAIT_MS = 2000 };
// Tracked ranges = the memory pools (registered by MemoryPoolInitialize). After a pool is destroyed its live=0 slot is reused; the signal handler scans without locks.
// The table grows in blocks of 1,024 slots, up to 262,144; a block is never moved or freed, so the signal handler reads it without locks. A pool past the end goes untracked: its textures count
// as dirty and are re-uploaded at every use. The table was a fixed 256 slots (Zelda has about 300 pools at the title), then a fixed 4,096, and Breath of the Wild reaches 4,006 pools in its first
// shrine. The scans only cover slots in use, so the capacity itself costs nothing
enum { BLK_SHIFT = 10, BLK = 1 << BLK_SHIFT, NBLK = 256, MAX_RANGE = BLK * NBLK };
// Ranges are rounded to host pages (16 KB) but guest memory pools are only 4 KB aligned: adjacent pools share their first / last pages, so one address can fall in several registered ranges.
// So: "is this texture tracked" looks for a range that holds its whole span; a fault / host pre-write unprotects and stamps every range covering that page; pool destruction identifies its range by the pool's exact start mem.
// (Previously the first range containing the address was always taken: two SMBW ASTC 6x5 textures whose pool's first page is shared with a small preceding pool were judged untracked and re-uploaded on every use, about 6 MB per frame)
typedef struct { uintptr_t base, end, mem; _Atomic uint8_t *state; _Atomic uint64_t *gen; uint8_t *ever; size_t cap; _Atomic int live, red, shared; _Atomic uint64_t latest; } range_t;   // shared: how many other live ranges overlap it (a host page holds the end of one pool and the start of the next); red: a write protection in it failed (logged once)
static _Atomic(range_t *) g_blk[NBLK];
static inline range_t *rg(int i) { return &atomic_load_explicit(&g_blk[i >> BLK_SHIFT], memory_order_acquire)[i & (BLK - 1)]; }
static _Atomic int g_nr;
static uintptr_t g_pg, g_shift;
// Protection changes in blocks of this many bytes, aligned to it, less one (DM_DIRTY_BLOCK_KB; 0 = by the page). Android's GPU memory is mapped by the kernel driver, and such maps never merge
// again once mprotect has split them: page-by-page tracking left a mapping per page ever protected, and Mario Kart World reached the system's limit of 65,530 mappings a process
// (39,726 of them single pages of /kgsl-3d0), after which any allocation in the process fails. In blocks, splits only land on block boundaries. The cost is on the safe side: a write
// stamps the whole block, so a texture beside the written one may upload again, so it starts only under pressure: when DM_DIRTY_BLOCK_AT separate regions have been protected for the first time. Regions, not pages:
// a large texture is many pages and one split, and Donkey Kong Bananza passes 16,384 pages at its title with 4,000 textures. Games that never get there stay page by page, with no extra uploads
static _Atomic uintptr_t g_bmask;
static uintptr_t g_bwant; static uint64_t g_ever, g_block_at;   // the block mask to use; regions first protected (under g_slot_mu), and the count where blocks start
static _Atomic uint64_t g_now = 1;
static _Atomic uint64_t g_faults, g_preps;
static _Atomic uint64_t g_adds_total;
static _Atomic int g_live, g_live_peak;   // number of registered pools and peak (for the memory readout line)
void nvn_dirty_stat(int *live, int *peak, int *cap) { *live = atomic_load(&g_live); *peak = atomic_load(&g_live_peak); *cap = MAX_RANGE; }
static _Atomic int g_overflow_logged;
static _Atomic uint64_t g_shared_protect;   // odd while protect_shared changes the protection of pages ranges share: a fault or host write that crossed it looks again
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // Pool creation, retirement and protection serialize descriptor lifetime; the page-fault path does not touch this mutex
static _Atomic uint64_t g_mp_calls, g_mp_pages, g_mp_ticks;   // This module's mprotect: call count, pages covered, time spent (mach timebase, safe in the page-fault path too)
// Failed mprotect calls: counted, with the last one's errno, address, length and protection (nvn_dirty_mp_fail, nvn_dirty_debug). A page's state follows what mprotect did, not
// what was asked: a protection that failed leaves the page NONE (writable) and GEN_UNPROT, an unprotection that failed leaves it PROT. Before, a failure was only counted
// and the pages were marked PROT anyway: a page left writable never faulted, every later CPU write into it was missed and its textures kept their first upload (near
// vm.max_map_count mprotect answers ENOMEM; upstream v0.2.6, docs/reference/memory.md "A failed write protection hid CPU writes")
static _Atomic uint64_t g_mp_fail; static _Atomic int g_mp_errno, g_mp_fail_prot; static _Atomic uintptr_t g_mp_fail_a; static _Atomic size_t g_mp_fail_n;
// 0 = done, else the errno. errno is put back as it was: this runs in the page-fault handler too, and the interrupted code may be reading it
static int mp(uintptr_t a, size_t len, int prot) {
    int saved = errno, err = 0;
    uint64_t t = plat_abs_time();
    if (mprotect((void *)a, len, prot)) {
        err = errno ? errno : -1;
        atomic_store(&g_mp_errno, err); atomic_store(&g_mp_fail_a, a); atomic_store(&g_mp_fail_n, len); atomic_store(&g_mp_fail_prot, prot); atomic_fetch_add(&g_mp_fail, 1);
    }
    atomic_fetch_add(&g_mp_ticks, plat_abs_time() - t); atomic_fetch_add(&g_mp_calls, 1); atomic_fetch_add(&g_mp_pages, len >> g_shift);
    errno = saved;
    return err;
}
// The generation of a page whose write protection failed: writable and never faulting, so no write to it can be seen. It is above every stamp, so each texture over it counts as
// written at every check (uploaded again, as an untracked texture is) until a later protection of the page succeeds and stamps it
#define GEN_UNPROT UINT64_MAX

static plat_timebase_t g_tb;   // obtained when the first pool is registered (the fault path only multiplies and divides)
static _Atomic int g_busy_red;
// Wait for this page to leave BUSY. Returns 1 = it has left; 0 = waited past the limit (reported red once). Usable in a signal handler: only atomic reads, mach_absolute_time and sched_yield
static int busy_wait(range_t *r, uintptr_t p) {
    uint64_t t0 = 0;
    for (unsigned n = 1; page_busy(atomic_load(&r->state[p])); n++) {
        if (n & 0x3ff) continue;
        uint64_t now = plat_abs_time(); if (!t0) t0 = now;
        if ((now - t0) * g_tb.numer / g_tb.denom > (uint64_t)BUSY_WAIT_MS * 1000000ull) {
            if (!atomic_exchange(&g_busy_red, 1)) LOG("[RED] dirty-page tracking: page %p stuck 'busy' for over %d ms (the thread changing its protection has not finished), no longer waiting", (void *)(r->base + (p << g_shift)), BUSY_WAIT_MS);
            return 0; }
        sched_yield();
    }
    return 1;
}
static int live_at(int i) { return atomic_load_explicit(&rg(i)->live, memory_order_acquire); }
static _Atomic uint64_t g_rgen;   // registrations and retirements (nvn_dirty_add_range, nvn_dirty_remove_range)
// The live ranges sorted by base (range_index.h), kept per thread and made again when g_rgen has moved: a host write (prep_write) and a texture's span (find_span) look their
// ranges up there instead of walking every one. Zelda registers thousands of pools, and the walks ran for every host write and every texture lookup. Never made from the
// fault handler (it allocates and sorts): on_fault reads the published index below. DM_DIRTY_INDEX=0 walks every range as before.
// From DroidPlay Core 9f4abede (MIT), which measured its completion thread 10.7 -> 2.3 ms of CPU a frame in Ocarina of Time
static int g_ri_on = -1;
static __thread ri_t t_ri;
static int ri_build(ri_t *x, uint64_t gen) {   // 0: no memory (the caller walks every range)
    int n = atomic_load(&g_nr);
    if (!ri_reserve(x, n)) return 0;
    for (int i = 0; i < n; i++) if (live_at(i)) { range_t *r = rg(i); ri_add(x, r->base, r->end, i); }
    ri_sort(x); x->gen = gen; return 1;
}
static ri_t *ri_now(void) {
    if (!g_ri_on) return NULL;
    uint64_t gen = atomic_load_explicit(&g_rgen, memory_order_acquire); ri_t *x = &t_ri;
    return x->gen == gen || ri_build(x, gen) ? x : NULL;
}
// The registered range that holds all of [a, a+len) (used for a texture's tracking / protection / dirty check). A range registered since the index was read holds nothing
// protected or stamped yet: not finding it reads as untracked, as before its registration
static range_t *find_span(uintptr_t a, size_t len) {
    const ri_t *x = ri_now();
    if (x) {
        for (int j = ri_first(x, a); j < x->n && x->e[j].lo <= a; j++) { int i = x->e[j].idx; range_t *r = rg(i);   // NOLINT(clang-analyzer-security.ArrayBound): ri_first returns 0..n
            if (live_at(i) && a >= r->base && a + len <= r->end) return r; }
        return NULL;
    }
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *r = rg(i); if (live_at(i) && a >= r->base && a + len <= r->end) return r; }
    return NULL;
}
// Pages p..q widened to their blocks, within the range
static void block_bounds(const range_t *r, uintptr_t *p, uintptr_t *q) {
    uintptr_t a = (r->base + (*p << g_shift)) & ~g_bmask, b = (r->base + (*q << g_shift)) | g_bmask;
    if (a < r->base) a = r->base;
    if (b >= r->end) b = r->end - 1;
    *p = (a - r->base) >> g_shift; *q = (b - r->base) >> g_shift;
}
// latest: no page of the range has a generation above it (a bound, raised with every generation stored), so a check since a stamp at or past it returns at once without
// reading the range's pages (Banana Native fbc3e414): most textures and buffers are clean at most checks, and a check walked every page of its span
static void gen_set(range_t *r, uintptr_t p, uint64_t g) {
    atomic_store(&r->gen[p], g);
    uint64_t l = atomic_load(&r->latest); while (g > l && !atomic_compare_exchange_weak(&r->latest, &l, g)) {}
}
static void stamp_pages(range_t *r, uintptr_t p, uintptr_t end) {   // p..end-1, one generation
    uint64_t gen = atomic_fetch_add(&g_now, 1) + 1;
    for (; p < end; p++) gen_set(r, p, gen);
    // Publish completion after the generation: a checker may have cached "clean" using the incremented clock before the generation store. Both fault and host-write paths
    // must invalidate that cached clock, as the page stays writable until the next upload protects it again.
    atomic_fetch_add(&g_now, 1);
}
static void stamp_page(range_t *r, uintptr_t p) { stamp_pages(r, p, p + 1); }
// Pages are stamped on both sides of the mprotect that makes them writable. Before: from the moment the kernel changes the page another thread's store does not fault, and an
// upload that hashed it must not find the page clean (it kept the old picture: a stale texture until the next write; docs/reference/memory.md). After: a stamp taken in between
// is older than a store that follows it, and that store does not fault either. A release that fails leaves a protected page stamped: one more check.
// (Seen in Asterwake and Banana Native 1e53971d.)
// The caller has already changed the state from PROT to BUSY. 0 = done; else the errno: the page is still read-only, so it stays PROT (NONE is always writable) and the caller
// reports it as not released (a fault on it then reaches the crash handler, which says what it is, instead of re-executing the write forever)
static int unprotect_page(range_t *r, uintptr_t p) {
    stamp_page(r, p);
    if (mp(r->base + (p << g_shift), g_pg, PROT_READ | PROT_WRITE)) { atomic_store(&r->state[p], PG_PROT); return 1; }
    stamp_page(r, p);
    atomic_store(&r->state[p], PG_NONE);
    return 0;
}
// Unprotect one page of a range: if protected, unprotect and stamp it; if another thread is changing its protection, wait for it to finish and look again -- if the other side was setting read-only, the page is PROT after the wait and still has to be unprotected
// (an unprotect-before-write never reaches the fault handler, so it must be done here). Returns 1 = this page is managed by this module; 0 = it is not, the wait on BUSY timed out, or it could not be made writable
static int release_page(range_t *r, uintptr_t p, _Atomic uint64_t *count) {
    for (;;) {
        uint8_t st = PG_PROT;
        if (atomic_compare_exchange_strong(&r->state[p], &st, PG_BUSY)) { if (unprotect_page(r, p)) return 0; if (count) atomic_fetch_add(count, 1); return 1; }
        if (!page_busy(st)) return atomic_load(&r->gen[p]) != 0;   // already NONE: just unprotected by another thread (the fault happened before the unprotect) -> re-execute; pages never protected are not ours
        if (!busy_wait(r, p)) return 0;
    }
}
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count);
// A write fault releases the run of protected pages around the faulting page (up to g_frun pages each way, DM_DIRTY_FAULT_RUN_KB, default 1024), in one mprotect, not
// the page alone. Placed GPU memory is mapped by the kernel driver (/dev/kgsl-3d0), and its maps never merge again once split: a page made writable in the middle of a
// read-only stretch left two more maps. Upstream Banana Native measured Kirby and the Forgotten Land overwriting hundreds of MiB of protected texture storage at an area
// load (60,864 write faults in about 10 s): page by page that passed vm.max_map_count between two looks of the maps budget, and every mmap, mprotect and thread creation
// failed with ENOMEM from then on. A whole run is one protection call's stretch (one texture's pages, nvn_dirty_protect), so releasing it splits nothing; the cap bounds
// what a write next to many textures stamps. The textures over the run upload again at their next use, as the pages the game is overwriting would anyway.
// From Banana Native 6624426f (MIT); Ocarina of Time's map-count deaths (Turnip, the Redmagic 11 Air) are the same front here
static uintptr_t g_frun = 256;
static void fault_run(range_t *r, uintptr_t *p, uintptr_t *q) {
    size_t np = (r->end - r->base) >> g_shift; uintptr_t s = *p, e = *q;
    while (s > 0 && *p - s < g_frun && atomic_load(&r->state[s - 1]) == PG_PROT) s--;
    while (e + 1 < np && e - *q < g_frun && atomic_load(&r->state[e + 1]) == PG_PROT) e++;
    *p = s; *q = e;
}
// The fault handler's index: the same sorted ranges, in one of two buffers made under g_slot_mu by nvn_dirty_protect (fi_refresh, which the handler can't do: it allocates
// and sorts) and published by pointer. A buffer is made again only while it is not the published one; its seq is odd while it is being made, and a handler that read it
// across a change (seq moved) walks every range instead, as it does when the index is older than g_rgen. Arrays outgrown are not freed, since a handler may still be
// reading them (as the page tables above): one block per size, grown by half. Made again only after a fault had to walk (g_fi_walks), so registrations in a burst, as at a
// load, don't make one each. From DroidPlay Core 9f4abede (MIT): 24 us a fault there, walking about 4,500 ranges
typedef struct { int cap; ri_e *e; uintptr_t *mx; } fi_arr;
typedef struct { _Atomic uint64_t seq; uint64_t gen; _Atomic int n; _Atomic(fi_arr *) arr; } fi_t;
static fi_t g_fib[2]; static _Atomic(fi_t *) g_fi; static _Atomic uint64_t g_fi_walks;
static void fi_refresh(void) {   // g_slot_mu held
    if (!g_ri_on) return;
    uint64_t gen = atomic_load_explicit(&g_rgen, memory_order_acquire); fi_t *p = atomic_load_explicit(&g_fi, memory_order_acquire);
    if ((p && p->gen == gen) || !atomic_load_explicit(&g_fi_walks, memory_order_relaxed)) return;
    fi_t *q = p == &g_fib[0] ? &g_fib[1] : &g_fib[0]; fi_arr *ar = atomic_load_explicit(&q->arr, memory_order_relaxed); int n = atomic_load(&g_nr);
    atomic_fetch_add_explicit(&q->seq, 1, memory_order_relaxed); atomic_thread_fence(memory_order_release);   // odd: a handler reading q looks again
    if (!ar || ar->cap < n) {
        int c = n + n / 2 + 64; fi_arr *na = malloc(sizeof *na + (size_t)c * (sizeof *na->e + sizeof *na->mx));
        if (!na) { atomic_thread_fence(memory_order_release); atomic_fetch_add_explicit(&q->seq, 1, memory_order_relaxed); return; }   // (unchanged, still stale: not published)
        na->cap = c; na->e = (ri_e *)(na + 1); na->mx = (uintptr_t *)(na->e + c); ar = na; atomic_store_explicit(&q->arr, na, memory_order_relaxed);
    }
    ri_t t = {gen, 0, ar->cap, ar->e, ar->mx};
    for (int i = 0; i < n; i++) if (live_at(i)) { range_t *r = rg(i); ri_add(&t, r->base, r->end, i); }
    ri_sort(&t); q->gen = gen; atomic_store_explicit(&q->n, t.n, memory_order_relaxed);
    atomic_thread_fence(memory_order_release); atomic_fetch_add_explicit(&q->seq, 1, memory_order_relaxed);
    atomic_store_explicit(&g_fi, q, memory_order_release); atomic_store_explicit(&g_fi_walks, 0, memory_order_relaxed);
}
static int fi_find(uintptr_t a, int *idx, int max) {   // the fault handler: the ranges holding a into idx, how many; -1: walk them all
    fi_t *p = atomic_load_explicit(&g_fi, memory_order_acquire); if (!p) return -1;
    uint64_t s = atomic_load_explicit(&p->seq, memory_order_acquire);
    if ((s & 1) || p->gen != atomic_load_explicit(&g_rgen, memory_order_acquire)) return -1;
    fi_arr *ar = atomic_load_explicit(&p->arr, memory_order_relaxed); int n = atomic_load_explicit(&p->n, memory_order_relaxed), cnt = 0;
    if (!ar || n > ar->cap) return -1;   // (read across a change: the arrays read are whole either way, never freed)
    ri_t t = {0, n, ar->cap, ar->e, ar->mx};
    for (int k = ri_first(&t, a); k < n && ar->e[k].lo <= a; k++) if (ar->e[k].end > a) { if (cnt == max) return -1; idx[cnt++] = ar->e[k].idx; }
    atomic_thread_fence(memory_order_acquire);
    return atomic_load_explicit(&p->seq, memory_order_relaxed) == s ? cnt : -1;
}
// One range holding the faulting address: the run of protected pages around it released in one mprotect, then the page itself
static int fault_in(range_t *r, uintptr_t a) {
    uintptr_t f = (a - r->base) >> g_shift, p = f, q = f;
    // (a page this range never protected releases nothing around it; nor does a range sharing pages with another: a widened run must not open the other's pages unseen)
    if (!atomic_load(&r->shared) && atomic_load(&r->state[f]) == PG_PROT) {
        if (g_bmask) block_bounds(r, &p, &q);
        fault_run(r, &p, &q);
        release_pages(r, p, q, &g_faults);   // (the faulting page among them, in one mprotect with its run)
    }
    return release_page(r, f, &g_faults);   // its state now: NONE (released above or by another thread) claims it; still PROT tries the page alone
}
static int on_fault(void *addr, int is_write, void *uc) {
    (void)uc;
    if (!is_write) return 0;
    uintptr_t a = (uintptr_t)addr; int claimed = 0;
    // A fault that crossed protect_shared (g_shared_protect moved or odd) looks again: one range's page may have been claimed before the shared span was made read-only
    for (unsigned attempt = 0; attempt < 64; attempt++) {
        uint64_t epoch = atomic_load(&g_shared_protect);
        int ours = 0, n = atomic_load(&g_nr), idx[16], nf = fi_find(a, idx, 16);
        if (nf >= 0) {   // (each checked again against its range: a slot reused since is not ours)
            for (int k = 0; k < nf; k++) { range_t *r = rg(idx[k]); if (live_at(idx[k]) && a >= r->base && a < r->end) ours |= fault_in(r, a); }
        } else {
            atomic_fetch_add_explicit(&g_fi_walks, 1, memory_order_relaxed);
            for (int i = 0; i < n; i++)   // Every range sharing the page must be released: releasing only one leaves the other range's state at "protected", and later writes no longer fault and are missed
                { range_t *r = rg(i); if (live_at(i) && a >= r->base && a < r->end) ours |= fault_in(r, a); }
        }
        claimed |= ours;
        if (!ours || (!(epoch & 1) && epoch == atomic_load(&g_shared_protect))) break;
    }
    return claimed;
}
// Unprotect pages p..q of a range with one mprotect per run of protected pages (a host write over a whole texture, e.g. WriteTexels, used to make one system call per 16 KB page:
// Link's Awakening, about 275 a frame). Pages another thread is changing are handled one by one after the run so far is finished, so no BUSY page is held while waiting
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count) {
    uintptr_t run = 0; int open = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_PROT; int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took) { if (!open) { run = i; open = 1; } continue; }
        if (open) {
            stamp_pages(r, run, i);   // before and after, as unprotect_page
            if (mp(r->base + (run << g_shift), (i - run) << g_shift, PROT_READ | PROT_WRITE)) {
                // Linux changes protection mapping by mapping, so part of the run may have become writable: page by page, each page's state as it ends up
                for (uintptr_t k = run; k < i; k++) {
                    if (mp(r->base + (k << g_shift), g_pg, PROT_READ | PROT_WRITE)) { atomic_store(&r->state[k], PG_PROT); continue; }   // still read-only: the write faults and is reported
                    stamp_page(r, k); atomic_store(&r->state[k], PG_NONE); if (count) atomic_fetch_add(count, 1);
                }
            } else {
                stamp_pages(r, run, i);
                for (uintptr_t k = run; k < i; k++) atomic_store(&r->state[k], PG_NONE);
                if (count) atomic_fetch_add(count, i - run);
            }
            open = 0;
        }
        if (i <= q && page_busy(st)) release_page(r, i, count);   // another thread is changing it: wait, then unprotect it if it ended up protected
    }
}
static void prep_write(void *addr, size_t len) {
    uintptr_t a = (uintptr_t)addr, e = a + len; int n = atomic_load(&g_nr);
    if (!len) return;
    for (unsigned attempt = 0; attempt < 64; attempt++) {   // (again when it crossed protect_shared, as on_fault)
        uint64_t epoch = atomic_load(&g_shared_protect); int released = 0;
        ri_t *x = ri_now();   // the walk goes through the index, from its first entry that can reach a
        for (int k = x ? ri_first(x, a) : 0; k < (x ? x->n : n); k++) {
            if (x && x->e[k].lo >= e) break;   // (sorted by base: no later entry reaches the write)
            int i = x ? x->e[k].idx : k; range_t *r = rg(i);
            if (!live_at(i) || e <= r->base || a >= r->end) continue;
            uintptr_t lo = a > r->base ? a : r->base, hi = e < r->end ? e : r->end;
            uintptr_t p = (lo - r->base) >> g_shift, q = (hi - 1 - r->base) >> g_shift;
            if (g_bmask) block_bounds(r, &p, &q);
            release_pages(r, p, q, &g_preps); released = 1;
        }
        if (!released || (!(epoch & 1) && epoch == atomic_load(&g_shared_protect))) break;
        n = atomic_load(&g_nr);
    }
}

void nvn_dirty_add_range(const void *mem, size_t size) {
    static int inited;
    if (!inited) { inited = 1; g_pg = (uintptr_t)getpagesize(); g_shift = __builtin_ctzl(g_pg); plat_timebase(&g_tb);
        { const char *e = getenv("DM_DIRTY_BLOCK_KB"); size_t kb = e ? strtoul(e, NULL, 0) : DIRTY_BLOCK_KB; size_t b = kb << 10;   // a power of two of at least a page, else by the page
          g_bwant = b > g_pg && !(b & (b - 1)) ? b - 1 : 0;
          e = getenv("DM_DIRTY_BLOCK_AT"); g_block_at = e ? strtoull(e, NULL, 0) : 8192;
          if (!g_block_at) g_bmask = g_bwant;
          e = getenv("DM_DIRTY_INDEX"); g_ri_on = !e || atoi(e) != 0;
          e = getenv("DM_DIRTY_FAULT_RUN_KB"); { size_t kb = e ? strtoul(e, NULL, 0) : 1024; g_frun = (kb << 10) >> g_shift; } } dm_fault_hook_register(on_fault); dm_guest_write_prep_register(prep_write); }
    atomic_fetch_add(&g_adds_total, 1);
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    int slot = -1;
    for (int i = 0; i < n; i++) if (!live_at(i)) { slot = i; break; }
    if (slot < 0) {
        if (n >= MAX_RANGE) {
            int expected = 0;
            if (atomic_compare_exchange_strong(&g_overflow_logged, &expected, 1)) LOG("[RED] dirty-page tracking ranges are full (%d), pool %p not tracked", MAX_RANGE, mem);
            pthread_mutex_unlock(&g_slot_mu); return;
        }
        slot = n;
        if (!atomic_load_explicit(&g_blk[n >> BLK_SHIFT], memory_order_acquire)) {   // published before g_nr counts the slot (the scans read g_nr first)
            range_t *b = calloc(BLK, sizeof *b); if (!b) die("dirty-page tracking range table allocation failed (block %d)", n >> BLK_SHIFT);
            atomic_store_explicit(&g_blk[n >> BLK_SHIFT], b, memory_order_release);
        }
    }
    { int lv = atomic_fetch_add(&g_live, 1) + 1, pk = atomic_load(&g_live_peak); while (lv > pk && !atomic_compare_exchange_weak(&g_live_peak, &pk, lv)) {} }
    range_t *r = rg(slot);
    uintptr_t base = (uintptr_t)mem & ~(g_pg - 1), end = ((uintptr_t)mem + size + g_pg - 1) & ~(g_pg - 1);
    size_t np = (end - base) >> g_shift;
    _Atomic uint8_t *state = r->state;
    _Atomic uint64_t *gen = r->gen;
    uint8_t *ever = r->ever;
    if (r->cap < np) {
        state = calloc(np, 1); gen = calloc(np, sizeof *gen); ever = calloc(np, 1);
        if (!state || !gen || !ever) die("dirty-page table allocation failed (%zu pages)", np);
        // The old array is not freed: the signal handler may still have a very brief stale reader; leak = 9 bytes per page.
        r->cap = np;
    } else {
        memset((void *)state, 0, np); memset((void *)gen, 0, np * sizeof *gen); memset(ever, 0, np);
    }
    r->base = base; r->end = end; r->mem = (uintptr_t)mem; r->state = state; r->gen = gen; r->ever = ever; atomic_store(&r->red, 0); atomic_store(&r->latest, 0);
    int shared = 0;   // the live ranges this one shares host pages with, and they with it (nvn_dirty_protect: protect_shared)
    for (int i = 0; i < n; i++) { range_t *o = rg(i); if (i != slot && live_at(i) && o->base < end && o->end > base) { atomic_fetch_add(&o->shared, 1); shared++; } }
    atomic_store(&r->shared, shared);
    if (slot == n) atomic_store(&g_nr, n + 1);
    atomic_store_explicit(&r->live, 1, memory_order_release);
    atomic_fetch_add_explicit(&g_rgen, 1, memory_order_release);
    pthread_mutex_unlock(&g_slot_mu);
}
// Pool destruction: first restore still-protected pages to writable (the pool memory may be reused for something else once returned to the game), then mark invalid
void nvn_dirty_remove_range(const void *mem) {
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = NULL; int n = atomic_load(&g_nr);
    for (int i = 0; i < n && !r; i++) if (live_at(i) && rg(i)->mem == (uintptr_t)mem) r = rg(i);   // Match by the pool's exact start: an adjacent pool sharing a page may have the same rounded base
    if (r) {
        prep_write((void *)r->base, r->end - r->base); atomic_store_explicit(&r->live, 0, memory_order_release);
        if (atomic_load(&r->shared)) for (int i = 0; i < n; i++) { range_t *o = rg(i); if (live_at(i) && o->base < r->end && o->end > r->base) atomic_fetch_sub(&o->shared, 1); }
        atomic_fetch_sub(&g_live, 1); atomic_fetch_add_explicit(&g_rgen, 1, memory_order_release);
    }
    pthread_mutex_unlock(&g_slot_mu);
}
int nvn_dirty_tracked(const void *addr, size_t len) {
    return find_span((uintptr_t)addr, len) != NULL;
}
// The tracked range holding [addr, addr+len), as a handle a caller keeps (packaged textures: the scan over every range ran twice per texture lookup). NULL = untracked
const void *nvn_dirty_span(const void *addr, size_t len) { return len ? find_span((uintptr_t)addr, len) : NULL; }
// Pages that several ranges share (pools not ending on a host page): the kernel has one protection per page, but each range keeps its own states and generations. Protecting
// through one range left the other's state NONE on a read-only page, or a release racing the protection left a range PROT on a writable page, and writes were missed
// (Banana Native #834). So every range's states over the span are claimed first (PG_SHARED_*, which the others wait out as busy), the span is protected in one mprotect,
// then each page is set PROT (stamped if it had failed before) or, when the mprotect failed, NONE and GEN_UNPROT. g_slot_mu held; 0 or the errno
static int protect_shared(uintptr_t lo, uintptr_t hi) {
    int n = atomic_load(&g_nr), err = 0, need = 0, blocked = 0;
    atomic_fetch_add(&g_shared_protect, 1);
    for (int i = 0; i < n && !blocked; i++) {
        range_t *r = rg(i);
        if (!live_at(i) || lo >= r->end || hi <= r->base) continue;
        uintptr_t a = lo > r->base ? lo : r->base, e = hi < r->end ? hi : r->end;
        for (uintptr_t p = (a - r->base) >> g_shift; p < (e - r->base) >> g_shift; p++) {
            uint8_t state = atomic_load(&r->state[p]);
            if (page_busy(state)) { if (!busy_wait(r, p)) { blocked = 1; break; } p--; continue; }
            uint8_t next = state == PG_PROT ? PG_SHARED_PROT : PG_SHARED_NONE;
            if (!atomic_compare_exchange_strong(&r->state[p], &state, next)) { p--; continue; }
            need |= next == PG_SHARED_NONE;
        }
    }
    int retry_pages = 0;
    if (!blocked && need && (err = mp(lo, hi - lo, PROT_READ))) retry_pages = mp(lo, hi - lo, PROT_READ | PROT_WRITE);
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if (!live_at(i) || lo >= r->end || hi <= r->base) continue;
        uintptr_t a = lo > r->base ? lo : r->base, e = hi < r->end ? hi : r->end;
        for (uintptr_t p = (a - r->base) >> g_shift; p < (e - r->base) >> g_shift; p++) {
            uint8_t state = atomic_load(&r->state[p]);
            if (state < PG_SHARED_NONE) continue;
            int ro = err && retry_pages && mp(r->base + (p << g_shift), g_pg, PROT_READ | PROT_WRITE);   // (Linux may have made part of the span read-only before failing)
            if (err) gen_set(r, p, GEN_UNPROT);
            else if (!blocked && atomic_load(&r->gen[p]) == GEN_UNPROT) stamp_page(r, p);
            atomic_store(&r->state[p], (blocked ? state == PG_SHARED_PROT : !err || ro) ? PG_PROT : PG_NONE);
        }
    }
    if (err) atomic_fetch_add(&g_now, 1);
    atomic_fetch_add(&g_shared_protect, 1);
    return err;
}
// Set read-only: mark the pages BUSY first and mark them PROT only after mprotect has landed (for the order and the invariant see the state notes at the top of the file)
void nvn_dirty_protect(const void *addr, size_t len) {
    // Keep this descriptor live through the last mprotect. Retirement restores
    // RW under this same mutex; it must not finish between lookup and PG_BUSY.
    pthread_mutex_lock(&g_slot_mu);
    fi_refresh();   // (the pages about to be protected fault next)
    range_t *r = len ? find_span((uintptr_t)addr, len) : NULL;
    if (!r) { pthread_mutex_unlock(&g_slot_mu); return; }
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    if (g_bmask) block_bounds(r, &p, &q);
    if (atomic_load(&r->shared)) {   // pages another range holds too: protect_shared
        uintptr_t lo = r->base + (p << g_shift), hi = r->base + ((q + 1) << g_shift);
        int err = protect_shared(lo, hi), report = err && !atomic_exchange(&r->red, 1);
        pthread_mutex_unlock(&g_slot_mu);
        if (report) LOG("[RED] dirty-page tracking: mprotect(read-only) of shared span %#lx-%#lx failed: %s", (unsigned long)lo, (unsigned long)hi, strerror(err));
        return;
    }
    // Consecutive pages are merged into one mprotect (per-page calls reach thousands per frame on the first upload of large textures; character select page startup frame 5: 4888 calls).
    // Pages already PROT / BUSY break the consecutive run: do not protect again, and do not touch pages another thread is changing.
    // A BUSY page is waited out (the run so far is protected first, so none of ours is BUSY meanwhile) and looked at again: an unprotect in progress leaves the page writable
    // with a generation the caller's stamp may cover, so skipped, its later writes never faulted and the texture stayed stale (MacNativeGames a166602)
    // A run whose mprotect fails is not protected (vm.max_map_count reached: ENOMEM; see the note at mp). Linux may have made part of it read-only before failing, so the run is
    // made writable again, and its pages stay NONE with GEN_UNPROT: the textures over them count as written at every check instead of keeping their first upload. The clock
    // moves, so the next check runs (vka_tex_prepare scans only when it moved). A page that cannot be made writable again either stays PROT (GEN_UNPROT too): NONE would
    // break the invariant, and its first write faults into unprotect_page. A later protection of such a page that succeeds stamps it (one more upload, then tracked as any
    // other). The failure is logged once per range, after the mutex is let go (a log line takes stderr's lock)
    uintptr_t run = 0, fa = 0; size_t fn = 0; int open = 0, fresh = 0, nfail = 0, ferr = 0, nstuck = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_NONE;
        int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took && !r->ever[i]) { r->ever[i] = 1; if (!fresh) { fresh = 1; if (++g_ever == g_block_at && g_bwant && g_bmask != g_bwant) { g_bmask = g_bwant; LOG("dirty-page tracking: %llu regions protected so far, from now on in blocks of %zu KiB", (unsigned long long)g_ever, (size_t)((g_bwant + 1) >> 10)); } } }
        else fresh = 0;
        if (took && !open) { run = i; open = 1; }
        if (!took && open) {
            uintptr_t ra = r->base + (run << g_shift); size_t rn = (i - run) << g_shift; int err = mp(ra, rn, PROT_READ);
            if (!err) { for (uintptr_t k = run; k < i; k++) { if (atomic_load(&r->gen[k]) == GEN_UNPROT) stamp_page(r, k); atomic_store(&r->state[k], PG_PROT); } }
            else {
                int rerr = mp(ra, rn, PROT_READ | PROT_WRITE);
                for (uintptr_t k = run; k < i; k++) {
                    int w = !rerr || !mp(r->base + (k << g_shift), g_pg, PROT_READ | PROT_WRITE);
                    gen_set(r, k, GEN_UNPROT); atomic_store(&r->state[k], w ? PG_NONE : PG_PROT); nstuck += !w;
                }
                atomic_fetch_add(&g_now, 1);
                if (!nfail++) { fa = ra; fn = rn; ferr = err; }
            }
            open = 0;
        }
        if (!took && i <= q && page_busy(st) && busy_wait(r, i)) i--;   // this page again
    }
    int red = nfail && !atomic_exchange(&r->red, 1); uintptr_t rb = r->base, re = r->end, rm = r->mem;
    pthread_mutex_unlock(&g_slot_mu);
    if (red) {
        long maps = -1, maxc = -1;
#if defined(__linux__)
        {   // the process's mappings and their limit: each protection splits a mapping, and past vm.max_map_count mprotect answers ENOMEM
            FILE *f = fopen("/proc/self/maps", "re"); if (f) { int c; maps = 0; while ((c = getc(f)) != EOF) maps += c == '\n'; fclose(f); }
            f = fopen("/proc/sys/vm/max_map_count", "re"); if (f) { if (fscanf(f, "%ld", &maxc) != 1) maxc = -1; fclose(f); }
        }
#endif
        LOG("[RED] dirty-page tracking: mprotect(read-only) of %#lx+%#zx failed (errno %d: %s; %d runs in this call, %llu mprotect failures so far) in pool %#lx (range %#lx-%#lx); "
            "process mappings %ld, vm.max_map_count %ld: those pages stay writable and their textures upload again at every check%s",
            (unsigned long)fa, fn, ferr, strerror(ferr > 0 ? ferr : 0), nfail, (unsigned long long)atomic_load(&g_mp_fail), (unsigned long)rm, (unsigned long)rb, (unsigned long)re, maps, maxc,
            nstuck ? "; some could not be made writable again and stay protected (their first write faults and unprotects them)" : "");
    }
}
// A swap of guest pages under the tracker (the Vulkan replay placing a pool whose textures it already tracks, vka_mem.c place): the swap reads the range's protections,
// copies the pages and puts the protections back on the new ones, so a page this module protected or unprotected meanwhile would come out with the wrong protection for
// its state (read-only and NONE: a writer spins forever; writable and PROT: its writes are missed). So the swap holds the tracker: every protected page of the range is
// released first, as a host write would (stamped: its textures upload again), and g_slot_mu stays held, so nvn_dirty_protect waits until the swap ends. With no page of
// the range protected, the fault and pre-write paths change nothing there. The holder must not wait for anything that waits on nvn_dirty_protect's callers
// Coarser blocks from now on (the Vulkan replay's memory maps budget, vka_mem.c maps_tick): a power of two of at least a page; the block size only grows. Blocks start at
// once whatever DM_DIRTY_BLOCK_AT says. A boundary of the coarser block is also one of every finer block, so no split made before lies where the new blocks would not
// have made one: from here on new splits land only on the coarse boundaries. Pages already protected stay as they are; the next protection or release of a block takes
// the whole coarse block. Returns the block size in force (0 = by the page: the tracker has not started)
size_t nvn_dirty_block_at_least(size_t bytes) {
    pthread_mutex_lock(&g_slot_mu);
    size_t cur = g_bmask ? (size_t)g_bmask + 1 : 0;
    if (g_pg && bytes > cur && bytes > g_pg && !(bytes & (bytes - 1))) {
        g_bwant = bytes - 1; atomic_store(&g_bmask, (uintptr_t)(bytes - 1)); cur = bytes;
        LOG("dirty-page tracking: in blocks of %zu KiB from now on (%llu regions protected so far)", bytes >> 10, (unsigned long long)g_ever);
    }
    pthread_mutex_unlock(&g_slot_mu);
    return cur;
}
size_t nvn_dirty_block_bytes(void) { uintptr_t m = atomic_load(&g_bmask); return m ? (size_t)m + 1 : 0; }
void nvn_dirty_hold(const void *addr, size_t len) { pthread_mutex_lock(&g_slot_mu); if (g_pg) prep_write((void *)addr, len); }
void nvn_dirty_unhold(void) { pthread_mutex_unlock(&g_slot_mu); }
// Every protected page of every live range made writable again, as a host write would (stamped: their textures upload again). The memory maps budget calls it when the
// guest block's anonymous maps are what climbs (vka_mem.c maps_tick): each protection split an anonymous mapping, and back to read-write the kernel merges the pieces
// with their neighbours (placed memory's kgsl maps never merge, which compaction handles). Returns the pages released
uint64_t nvn_dirty_release_all(void) {
    _Atomic uint64_t cnt = 0;
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) {
        if (!live_at(i)) continue;
        range_t *r = rg(i); size_t np = (r->end - r->base) >> g_shift;
        if (np) release_pages(r, 0, np - 1, &cnt);
    }
    pthread_mutex_unlock(&g_slot_mu);
    return atomic_load(&cnt);
}
uint64_t nvn_dirty_now(void) { return atomic_load(&g_now); }
int nvn_dirty_since_span(const void *span, const void *addr, size_t len, uint64_t stamp) {
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a0 = (uintptr_t)addr;   // the kept handle still holds the span (a slot reused by another pool over the same memory is as good): no scan
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a0 < r->base || a0 + len > r->end) r = find_span(a0, len);
    if (!r) return 1;   // When untracked, conservatively treat as dirty: better to upload more than to show stale content
    if (atomic_load(&r->latest) <= stamp) return 0;   // no page of the range written since
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) return 1;   // The generation of the last write before upload is <= the stamp; any later write must be > the stamp
    return 0;
}
// The written part of [addr, addr+len) since stamp, by pages: [*lo, *hi) as offsets from addr (clipped to the span). 0 = nothing written; untracked = all of it
int nvn_dirty_bounds_since(const void *span, const void *addr, size_t len, uint64_t stamp, size_t *lo, size_t *hi) {
    *lo = 0; *hi = len;
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a = (uintptr_t)addr;
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || a + len > r->end) r = find_span(a, len);
    if (!r) return 1;
    if (atomic_load(&r->latest) <= stamp) return 0;
    uintptr_t p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift, f = UINTPTR_MAX, l = 0;
    for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) { if (f == UINTPTR_MAX) f = i; l = i; }
    if (f == UINTPTR_MAX) return 0;
    uintptr_t b0 = r->base + (f << g_shift), b1 = r->base + ((l + 1) << g_shift);
    *lo = b0 > a ? b0 - a : 0; *hi = b1 - a < len ? b1 - a : len;
    return 1;
}
void nvn_dirty_debug(const void *span, const void *addr, size_t len, uint64_t stamp, char *out, size_t n) {   // diagnostics (DM_VK_NANSCAN): the kept range, the range now, page states and generations
    range_t *k = (range_t *)span, *r = find_span((uintptr_t)addr, len);
    int live = k && atomic_load(&k->live), np = 0, nn = 0, nb = 0, nl = 0; uint64_t mg = 0;
    if (r) { uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
        for (uintptr_t i = p; i <= q; i++) { uint8_t st = atomic_load(&r->state[i]); np += st == PG_PROT; nn += st == PG_NONE; nb += st == PG_BUSY; uint64_t g = atomic_load(&r->gen[i]); if (g > mg) mg = g; nl++; } }
    int nu = 0; if (r) { uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift; for (uintptr_t i = p; i <= q; i++) nu += atomic_load(&r->gen[i]) == GEN_UNPROT; }
    size_t o0 = (size_t)snprintf(out, n, "mprotect failures %llu (errno %d, last %#lx+%#zx prot %d); %d pages whose protection failed; ", (unsigned long long)atomic_load(&g_mp_fail), atomic_load(&g_mp_errno),
                                 (unsigned long)atomic_load(&g_mp_fail_a), (size_t)atomic_load(&g_mp_fail_n), atomic_load(&g_mp_fail_prot), nu);
    if (o0 >= n) return;
    out += o0; n -= o0;
    snprintf(out, n, "kept range %p (%s, %#lx-%#lx), range now %p (%#lx-%#lx, base mem %#lx); %d pages: %d protected, %d writable, %d busy; newest page generation %llu, stamp %llu, clock %llu",
             span, live ? "live" : "dead", k ? (unsigned long)k->base : 0ul, k ? (unsigned long)k->end : 0ul, (void *)r, r ? (unsigned long)r->base : 0ul, r ? (unsigned long)r->end : 0ul, r ? (unsigned long)r->mem : 0ul,
             nl, np, nn, nb, (unsigned long long)mg, (unsigned long long)stamp, (unsigned long long)atomic_load(&g_now));
}
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp) { return nvn_dirty_since_span(NULL, addr, len, stamp); }
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total) {
    int n = atomic_load(&g_nr), active = 0;
    for (int i = 0; i < n; i++) active += live_at(i) != 0;
    *live = active; *used_slots = n; *adds_total = atomic_load(&g_adds_total);
}
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps) { *faults = atomic_load(&g_faults); *preps = atomic_load(&g_preps); }
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns) {
    static plat_timebase_t tb; if (!tb.denom) plat_timebase(&tb);
    *calls = atomic_load(&g_mp_calls); *pages = atomic_load(&g_mp_pages); *ns = atomic_load(&g_mp_ticks) * tb.numer / tb.denom;
}

void nvn_dirty_mp_fail(uint64_t *fails, int *err, uintptr_t *addr, size_t *len, int *prot) {
    *fails = atomic_load(&g_mp_fail); *err = atomic_load(&g_mp_errno); *addr = atomic_load(&g_mp_fail_a); *len = atomic_load(&g_mp_fail_n); *prot = atomic_load(&g_mp_fail_prot);
}
