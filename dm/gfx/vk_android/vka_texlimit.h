// The texture cache's size and eviction policy (vka_tex.c vka_tex_prune_locked), free of Vulkan so the Mac's unit test (dm/host/tests/t_android_texlimit.c) can check it.
// The limit is the most image memory the device can hold without pushing the game or the system out of RAM, measured, not guessed: the images' own bytes plus what the
// process could still allocate (the smaller of Android's MemAvailable less a reserve and the image heap's budget, VK_EXT_memory_budget, less what else uses that heap), never
// under a floor, and no more than the images it holds while the system stalls on memory (vktl_pressure_limit). DM_VK_IMG_LIMIT_MB, when set, replaces it. Eviction is least recently used first and
// takes only an image unused for VKTL_IDLE_FRAMES (2 under hard memory pressure), and stops for a while when evicted images keep being made again (vktl_churn): when
// everything over the limit is in use the cache stays over it (a working set larger than the limit would otherwise be uploaded again every frame: the thrash
// docs/reference/memory.md "Texture cache thrash" describes)
#ifndef VKA_TEXLIMIT_H
#define VKA_TEXLIMIT_H
#include <stddef.h>
#include <stdint.h>

#define VKTL_MIB (1ull << 20)
enum { VKTL_KEEP_FRAMES = 2,      // an image used in the current or the previous frame stays
       VKTL_GPU_FRAMES = 120 };   // an image whose content is only the GPU's (rendered, not uploaded) stays this long unused, and goes after every image that can be uploaded again
#define VKTL_FLOOR (512 * VKTL_MIB)

typedef struct {
    uint64_t mem_total, mem_avail;     // /proc/meminfo MemTotal and MemAvailable (0 = not known)
    uint64_t heap_size;                // the image memory type's heap (0 = not known)
    uint64_t heap_budget, heap_usage;  // VK_EXT_memory_budget for that heap (budget 0 = not available)
    uint64_t img_bytes;                // the cache's own image bytes now (part of mem_total - mem_avail and of heap_usage)
    double psi_some10;                 // /proc/pressure/memory "some avg10": the share of the last 10 s some task stalled on memory, in percent (<= 0 = none or not known)
    uint64_t fb_bytes;                 // guest pool bytes backed by files (vka_mem.c, RAM saver): counted in MemAvailable as page cache the kernel can drop (0 = none, or not counted)
    uint64_t recent_bytes;             // the cache's bytes used within the keep window (DM_VK_IMG_KEEP_FRAMES), the floor of the RAM rule while fb_bytes is counted (vktl_fb_counted)
} vktl_in;

static inline uint64_t vktl_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }
// What RAM keeps free for the game's own growth, the rest of the process and the system: a 32nd, at least 512 MiB. Small on purpose: Android keeps MemAvailable low while
// it has cached apps and compressed swap to give (Mario Kart World runs at 0.7-1 GB of it on a 16 GB phone), so a larger reserve would put a game that fits over the limit
// On a device of 12 GB or less (MemTotal up to 12 GiB) an eighth (upstream 483ce24a): there the game itself needs nearly all the RAM the system leaves (Ocarina of Time
// on an Odin 2 Portal, 11 GiB: the images grew to 3.2 GiB without one prune while MemAvailable stayed above 512 MiB, and lmkd killed the game), and Android's compressed
// swap keeps MemAvailable up while the game already stalls
static inline uint64_t vktl_reserve(uint64_t mem_total) {
    if (mem_total && mem_total <= 12 * 1024 * VKTL_MIB) return mem_total / 8;
    uint64_t r = mem_total / 32; return r < 512 * VKTL_MIB ? 512 * VKTL_MIB : r;
}
// Memory pressure (Linux PSI): Android's lmkd kills the foreground game by how long tasks stall on memory, not by how much is free, so the cache follows it too.
// From VKTL_PSI_HOLD percent of the last 10 s stalled the cache stops growing (the limit is what it holds: a new image evicts an old one); from VKTL_PSI_SHRINK it gives
// an eighth back at each limit update, down to the floor. Images in use stay either way (vktl_evictable). The RAM rule's deficit (below) may already be lower: the smaller wins
#define VKTL_PSI_HOLD 5.0
#define VKTL_PSI_SHRINK 15.0
static inline uint64_t vktl_pressure_limit(uint64_t lim, uint64_t img_bytes, double psi_some10) {
    if (psi_some10 >= VKTL_PSI_SHRINK) { uint64_t l = img_bytes - img_bytes / 8; if (l < lim) lim = l; }
    else if (psi_some10 >= VKTL_PSI_HOLD) { if (img_bytes < lim) lim = img_bytes; }
    return lim < VKTL_FLOOR ? VKTL_FLOOR : lim;
}
// Memory pressure where the app may not read /proc/pressure/memory (Android's SELinux denies it to apps on some phones: the POCO F7 Ultra): the process's own major
// faults stand in for it. There the RAM rule above is blind: Android's compressed swap (zram) keeps MemAvailable above the reserve by swapping the game's own memory out,
// so the limit (images + MemAvailable - reserve) grows with every image the cache makes while the game's heap goes to swap (Ocarina of Time on that 16 GB phone: images
// 2.0-2.5 GiB, MemAvailable 0.5-0.9 GiB, 5.9 GiB of the process swapped, its anonymous memory 0.1-0.3 GiB resident, 13,000 major faults a second, 0.1-0.5 fps;
// docs/reference/memory.md "Image cache limit blind to swap"). A major fault is a page read back (from zram, or a file), the stall PSI would count: each is taken as
// VKTL_FAULT_US of stall and averaged like "some avg10" (a 10 s exponential average, the time constant approximated as dt / (10 + dt)). Measured on that phone:
// a run that plays has 2-400 faults a second (under 1 %), a load spikes to 2,000-5,000 for a few seconds (averaged under the hold mark), the thrash 3,000-56,000
// sustained (from 6 % to 100 %: holding, then shrinking)
#define VKTL_FAULT_US 20.0
static inline double vktl_fault_psi(double prev, uint64_t dfaults, double dt_s) {
    if (dt_s <= 0) return prev;
    double inst = (double)dfaults / dt_s * VKTL_FAULT_US * 1e-4;   // faults/s x µs each = µs stalled per s; / 1e4 = percent
    if (inst > 100.0) inst = 100.0;
    double a = dt_s / (10.0 + dt_s);
    return prev + (inst - prev) * a;
}
// File-backed pools left out of MemAvailable (the idea from Asterwake 1.0.13, GPL-3.0: our own code). With the RAM saver's texture pools on files (vka_mem.c,
// DM_MEM_FILEBACK_KINDS texture) the pools' pages are page cache, which MemAvailable counts as free: the RAM rule saw room the game's own pools take, and the cache grew
// into it. Once the file-backed bytes reach the reserve they are taken out of MemAvailable for the RAM rule (vktl_limit), a shortfall below the reserve then gives back
// half of itself at each update (not all at once: the file's pages may be dropped by the kernel before the images are needed), and that rule never goes below what the
// keep window used (recent_bytes), at least the floor. vktl_ram_short keeps the raw MemAvailable: whether RAM is short is not the file's to say. While counted the prune
// takes only images unused for the keep window (VKTL_FB_KEEP frames, DM_VK_IMG_KEEP_FRAMES) unless memory pressure is past VKTL_PSI_SHRINK or RAM is short
enum { VKTL_FB_KEEP = 300 };
static inline int vktl_fb_counted(const vktl_in *in) {
    return in->fb_bytes && in->mem_total && in->mem_avail && in->fb_bytes >= vktl_reserve(in->mem_total);
}
// The limit in bytes; floor when nothing is known
static inline uint64_t vktl_limit(const vktl_in *in) {
    uint64_t lim = UINT64_MAX;
    if (in->mem_total && in->mem_avail) {
        uint64_t reserve = vktl_reserve(in->mem_total), l;
        if (vktl_fb_counted(in)) {   // (above: the file-backed pools' page cache is not room for images)
            uint64_t avail = vktl_sub(in->mem_avail, in->fb_bytes);
            l = avail >= reserve ? in->img_bytes + (avail - reserve) : vktl_sub(in->img_bytes, (reserve - avail) / 2);
            uint64_t floor = in->recent_bytes > VKTL_FLOOR ? in->recent_bytes : VKTL_FLOOR;
            if (l < floor) l = floor;
        } else
        // Below the reserve, reclaim the deficit too. Clamping available-reserve to zero would leave
        // the limit equal to the current cache, so memory pressure could never trigger eviction.
        l = in->mem_avail >= reserve ? in->img_bytes + (in->mem_avail - reserve)
                                     : vktl_sub(in->img_bytes, reserve - in->mem_avail);
        if (l < lim) lim = l;
    }
    if (in->heap_budget) {   // the budget is the process's whole share of the heap: what else uses it (guest RAM, buffers, other images) is not the cache's
        uint64_t other = vktl_sub(in->heap_usage, in->img_bytes);
        uint64_t l = vktl_sub(in->heap_budget - in->heap_budget / 16, other); if (l < lim) lim = l;
    } else if (in->heap_size) { uint64_t l = in->heap_size / 2; if (l < lim) lim = l; }   // (no budget: half the heap, which on a unified-memory phone is the RAM)
    if (lim == UINT64_MAX || lim < VKTL_FLOOR) lim = VKTL_FLOOR;
    if (in->psi_some10 > 0) lim = vktl_pressure_limit(lim, in->img_bytes, in->psi_some10);
    return lim;
}
// Prune down to this once over the limit (a margin, so one new image does not start another prune)
static inline uint64_t vktl_target(uint64_t limit) { return limit - limit / 16; }

// Whether an image may be evicted now: not held from outside the recording thread, not a playing video's, its last submission done, unused for min_age frames
// (VKTL_GPU_FRAMES when its content is the GPU's, if longer). last_frame 0 = never used (kept: it was just made)
static inline int vktl_evictable_age(uint64_t cur_frame, uint64_t last_frame, int holds, int gpu_owned, int video_playing, int fence_pending, uint64_t min_age) {
    if (holds || video_playing || fence_pending || !last_frame || cur_frame <= last_frame) return 0;
    if (gpu_owned && min_age < VKTL_GPU_FRAMES) min_age = VKTL_GPU_FRAMES;
    return cur_frame - last_frame >= min_age;
}
static inline int vktl_evictable(uint64_t cur_frame, uint64_t last_frame, int holds, int gpu_owned, int video_playing, int fence_pending) {
    return vktl_evictable_age(cur_frame, last_frame, holds, gpu_owned, video_playing, fence_pending, VKTL_KEEP_FRAMES);
}

// The idle age and the churn guard (the idea of DroidPlay Core 5dd44f1a, img_evict.h, MIT: clean images go only after 60 presents without a lookup, and a count of the
// evicted ones made again; written anew for this cache). An image unused for 2 frames was a candidate, so a working set over the limit whose images come back every few
// frames was evicted and made again over and over: Ocarina of Time on a POCO F7 Ultra in Castle Town under a 1280 MiB ceiling (the scene holds 2.2 GiB, 1.5 GiB of it
// GPU-written and never evicted) pruned 1,651 times and ran at about 12 fps against 14.5 without the ceiling, the replay threads busy some 170 ms a frame
// (docs/reference/memory.md "Image cache churn under a limit below the working set"). Now:
// - an image may go only after VKTL_IDLE_FRAMES frames unused, unless memory pressure (PSI, or the major faults that stand in for it) is past VKTL_PSI_SHRINK: then the
//   system stalls on memory now, and the old 2 frames hold (at 0.1-0.5 fps of a swap thrash 60 frames would be minutes);
// - an evicted image's storage and shape are remembered (vktl_recent, direct-mapped: a lost entry only undercounts); one made again within VKTL_REMAKE_FRAMES of its eviction
//   counts as remade (it was still in use);
// - VKTL_CHURN_MIN remakes or more in a window of VKTL_CHURN_WINDOW frames, and at least a quarter of that window's and the previous one's evictions, are churn: the cache
//   stops evicting for VKTL_CHURN_HOLD frames (it stays over its limit, the limit in effect rising to what it holds) unless memory pressure reaches VKTL_PSI_HOLD or RAM
//   runs short (vktl_ram_short), which still evict: what is measured outranks the limit's margin and the low-RAM ceiling (vka_lowram.h). It may start again after the hold
enum { VKTL_IDLE_FRAMES = 60, VKTL_REMAKE_FRAMES = 600, VKTL_CHURN_WINDOW = 120, VKTL_CHURN_MIN = 32, VKTL_CHURN_HOLD = 1800, VKTL_FUTILE_IDLE = 300 };
static inline uint64_t vktl_min_idle(double psi_some10, uint64_t idle) { return psi_some10 >= VKTL_PSI_SHRINK ? VKTL_KEEP_FRAMES : idle; }
// Futile eviction under pressure: three quarters or more of what goes is made again soon after (vktl_churn), so eviction frees nothing that stays free, and it makes the
// pressure it answers: each remade image is read again from the game's memory, which is swapped out (a major fault a page), and those faults are what vktl_fault_psi
// counts. Ocarina of Time walked through Hyrule Field on a POCO F7 Ultra (16 GiB, 891.14, 5.8 GiB of the game swapped): 33,864 images evicted in 190 s, 31,853 of them
// made again, 2 million major faults, 4-6 fps (docs/reference/memory.md "Image cache eviction that feeds the pressure it answers"). While it lasts the idle age is at
// least VKTL_FUTILE_IDLE whatever the pressure: what the scene uses stays, what it left still goes
// RAM short (vktl_ram_short: MemAvailable under the reserve, or the heap past its budget) counts as pressure past the shrink mark too: where PSI cannot be read its
// stand-in, the major faults, may stay low while the system has almost nothing left (Ocarina of Time on a Mali-G720 with 11 GiB: 4.5-7.2 % against the 15 % mark,
// 0.4-0.5 GiB available, the images at 2-4 GiB under a 1280 MiB limit, and nothing evicted for minutes; issues #15, #17). ram_short 0 = as before
static inline uint64_t vktl_min_idle_futile(double psi_some10, uint64_t idle, int futile, int ram_short) {
    uint64_t a = ram_short ? VKTL_KEEP_FRAMES : vktl_min_idle(psi_some10, idle);
    return futile && a < VKTL_FUTILE_IDLE ? VKTL_FUTILE_IDLE : a;
}
// The idle age in time as well as in frames: an image unused for VKTL_IDLE_MS may go even before VKTL_IDLE_FRAMES frames have passed (never before VKTL_KEEP_FRAMES).
// At the frame rates of a load or a swap stall (0.1-1 fps) 60 frames are one to ten minutes, and what the previous scene left stayed that long (issue #15: the cache
// never evicted during a load). A ring of the last VKTL_CLOCK frames' times (vktl_clock_put once a frame) gives the newest frame that had begun VKTL_IDLE_MS ago; an
// image last used at or before it has been idle that long. At 60 fps the ring spans about 4 s, less than VKTL_IDLE_MS, and the frame age alone applies, as before.
// Not while eviction is futile (vktl_churn_futile): the scene still uses what comes back
enum { VKTL_CLOCK = 256, VKTL_IDLE_MS = 10000 };
typedef struct { uint64_t frame[VKTL_CLOCK], ns[VKTL_CLOCK]; uint32_t n, next; } vktl_clock;
static inline void vktl_clock_put(vktl_clock *c, uint64_t frame, uint64_t ns) {
    if (c->n && c->frame[(c->next + VKTL_CLOCK - 1) % VKTL_CLOCK] >= frame) return;   // (once a frame)
    c->frame[c->next] = frame; c->ns[c->next] = ns; c->next = (c->next + 1) % VKTL_CLOCK; if (c->n < VKTL_CLOCK) c->n++;
}
// The newest recorded frame that began at or before ns_cut; 0 = none recorded that early
static inline uint64_t vktl_clock_frame_at(const vktl_clock *c, uint64_t ns_cut) {
    for (uint32_t k = 1; k <= c->n; k++) { uint32_t i = (c->next + VKTL_CLOCK - k) % VKTL_CLOCK; if (c->ns[i] <= ns_cut) return c->frame[i]; }
    return 0;
}
// min_age bounded by the age of an image last used before frame_then (vktl_clock_frame_at(now - idle): a use during that frame may be later than the cut), at least
// VKTL_KEEP_FRAMES; frame_then 0 or futile: min_age unchanged
static inline uint64_t vktl_min_idle_time(uint64_t min_age, uint64_t cur_frame, uint64_t frame_then, int futile) {
    if (futile || !frame_then || cur_frame <= frame_then) return min_age;
    uint64_t a = cur_frame - frame_then + 1; if (a < VKTL_KEEP_FRAMES) a = VKTL_KEEP_FRAMES;
    return a < min_age ? a : min_age;
}
typedef struct { uint64_t win0, hold_until, futile_until; uint32_t ev, ev_prev, re, re_prev; uint64_t n_ev, n_re, n_holds, n_futile; } vktl_churn;   // n_*: cumulative
static inline int vktl_churn_futile(const vktl_churn *c, uint64_t frame) { return frame < c->futile_until; }
static inline void vktl_churn_roll(vktl_churn *c, uint64_t frame) {
    if (frame < c->win0 + VKTL_CHURN_WINDOW) return;
    int next = frame < c->win0 + 2 * VKTL_CHURN_WINDOW;
    c->ev_prev = next ? c->ev : 0; c->re_prev = next ? c->re : 0; c->ev = c->re = 0; c->win0 = frame;
}
static inline void vktl_churn_evicted(vktl_churn *c, uint64_t frame, uint32_t n) { vktl_churn_roll(c, frame); c->ev += n; c->n_ev += n; }
// One evicted image made again: 1 when it starts a hold
static inline int vktl_churn_remade(vktl_churn *c, uint64_t frame) {
    vktl_churn_roll(c, frame); c->re++; c->n_re++;
    if (c->re + c->re_prev >= VKTL_CHURN_MIN && 4ull * ((uint64_t)c->re + c->re_prev) >= 3ull * ((uint64_t)c->ev + c->ev_prev)) { if (frame >= c->futile_until) c->n_futile++; c->futile_until = frame + VKTL_CHURN_HOLD; }
    if (frame < c->hold_until || c->re < VKTL_CHURN_MIN || 4ull * c->re < (uint64_t)c->ev + c->ev_prev) return 0;
    c->hold_until = frame + VKTL_CHURN_HOLD; c->n_holds++; return 1;
}
// Whether eviction stops now: a hold, memory pressure below the hold mark (psi < 0: not known) and RAM not short (ram_short: MemAvailable under the reserve, or the heap's
// usage past its budget: vktl_ram_short)
static inline int vktl_churn_holding(const vktl_churn *c, uint64_t frame, double psi_some10, int ram_short) { return frame < c->hold_until && psi_some10 < VKTL_PSI_HOLD && !ram_short; }
static inline int vktl_ram_short(const vktl_in *in) {
    return (in->mem_total && in->mem_avail && in->mem_avail < vktl_reserve(in->mem_total)) || (in->heap_budget && in->heap_usage > in->heap_budget);
}
enum { VKTL_RECENT = 4096 };   // a power of two
typedef struct { uint64_t key[VKTL_RECENT], frame[VKTL_RECENT]; } vktl_recent;
// An image's key: its storage address and its shape (width, height, depth, levels, format), mixed; never 0 (an empty slot)
static inline uint64_t vktl_key(uint64_t mem, uint64_t shape) {
    uint64_t k = mem ^ (shape * 0x9E3779B97F4A7C15ull);
    k ^= k >> 30; k *= 0xBF58476D1CE4E5B9ull; k ^= k >> 27; k *= 0x94D049BB133111EBull; k ^= k >> 31;
    return k ? k : 1;
}
static inline void vktl_recent_put(vktl_recent *r, uint64_t key, uint64_t frame) { size_t i = (size_t)(key & (VKTL_RECENT - 1)); r->key[i] = key; r->frame[i] = frame; }
// An image made now: 1 when it was evicted within VKTL_REMAKE_FRAMES (its entry goes either way)
static inline int vktl_recent_take(vktl_recent *r, uint64_t key, uint64_t frame) {
    size_t i = (size_t)(key & (VKTL_RECENT - 1));
    if (r->key[i] != key) return 0;
    r->key[i] = 0; return frame >= r->frame[i] && frame - r->frame[i] <= VKTL_REMAKE_FRAMES;
}
// Whether GPU-written images may go at all (Banana Native #700, MIT; DM_VK_IMG_GPU_AVAIL_MB): MemAvailable under gpu_avail (0: off, or not known: no). Those go last and
// after VKTL_GPU_FRAMES unused; what is drawn again comes back empty, so it is off without the switch
static inline int vktl_gpu_gate(uint64_t mem_avail, uint64_t gpu_avail) { return gpu_avail && mem_avail && mem_avail < gpu_avail; }
// Eviction order: images that can be uploaded again before GPU-only ones, then least recently used first (qsort-style: < 0 = a goes first)
static inline int vktl_order(int gpu_a, uint64_t last_a, int gpu_b, uint64_t last_b) {
    if (gpu_a != gpu_b) return gpu_a - gpu_b;
    return last_a < last_b ? -1 : last_a > last_b;
}
// An image made now: 1 when it was evicted within win frames (vktl_recent_take with a window of its own; its entry goes either way)
static inline int vktl_recent_take_win(vktl_recent *r, uint64_t key, uint64_t frame, uint64_t win) {
    size_t i = (size_t)(key & (VKTL_RECENT - 1));
    if (r->key[i] != key) return 0;
    r->key[i] = 0; return frame >= r->frame[i] && frame - r->frame[i] <= win;
}

// The RAM saver's process budget (the idea from Asterwake 1.0.12, GPL-3.0: our own code; DM_VK_RAM_SAVER, which the launcher's RAM saver sets). The limits above
// follow what the system has left; with the RAM saver on, the cache also answers to the process's own size: a budget of VKTL_SAVER_PCT percent of MemTotal
// (DM_VK_RAM_BUDGET_MB replaces it), the process's estimate (anonymous resident + swapped + the GPU's memory: KGSL's count, else VK_EXT_memory_budget's usage of
// the device-local heaps, else the cache's own bytes), and a cap on the cache: the budget less what the rest of the process holds. The live limit is the cap less the free
// space in the image blocks (committed, counted in the estimate, holding no image), never under the keep amount: the floor, and what the cache used within the keep window
// (DM_VK_RAM_SAVER_KEEP_FRAMES, VKTL_SAVER_KEEP), so the scene in view is not evicted for the budget. Images evicted for the budget and made again within VKTL_SAVER_BACK
// frames are counted (they were still wanted) and kept for that long afterwards
enum { VKTL_SAVER_PCT = 70, VKTL_SAVER_KEEP = 300, VKTL_SAVER_BACK = 1800 };
static inline uint64_t vktl_saver_budget(uint64_t mem_total, uint64_t budget_mb) {
    return budget_mb ? budget_mb * VKTL_MIB : mem_total / 100 * VKTL_SAVER_PCT;
}
// The GPU memory figure: KGSL's (have_kgsl), else the device-local heaps' usage (have_heap), else the cache's own bytes. *src: 2 KGSL, 1 the budget extension, 0 the cache
static inline uint64_t vktl_saver_gpu(int have_kgsl, uint64_t kgsl, int have_heap, uint64_t heap_usage, uint64_t cache_bytes, int *src) {
    if (have_kgsl) { *src = 2; return kgsl; }
    if (have_heap) { *src = 1; return heap_usage; }
    *src = 0; return cache_bytes;
}
// The cache's cap: the budget less the rest of the process (its estimate less the cache's bytes), at least keep
static inline uint64_t vktl_saver_cap(uint64_t budget, uint64_t proc_total, uint64_t cache_bytes, uint64_t keep) {
    uint64_t cap = vktl_sub(budget, vktl_sub(proc_total, cache_bytes));
    return cap > keep ? cap : keep;
}
// The live limit on the images: the cap less the free space in blocks, at least keep
static inline uint64_t vktl_saver_live(uint64_t cap, uint64_t slack, uint64_t keep) {
    uint64_t l = vktl_sub(cap, slack);
    return l > keep ? l : keep;
}
// The keep amount: the floor, or what the keep window used if more
static inline uint64_t vktl_saver_keep(uint64_t recent_bytes) { return recent_bytes > VKTL_FLOOR ? recent_bytes : VKTL_FLOOR; }
// Whether the RAM saver's prune may take an image: uploadable (not the GPU's), not held, not a playing video's, its submission done, unused for the keep window
// (back_win when it came back after such an eviction)
static inline int vktl_saver_evictable(uint64_t cur_frame, uint64_t last_frame, int holds, int gpu_owned, int video_playing, int fence_pending, uint64_t keep_frames, int came_back, uint64_t back_win) {
    if (gpu_owned) return 0;
    return vktl_evictable_age(cur_frame, last_frame, holds, 0, video_playing, fence_pending, came_back && back_win > keep_frames ? back_win : keep_frames);
}
#endif
