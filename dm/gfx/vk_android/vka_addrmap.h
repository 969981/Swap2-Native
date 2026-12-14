// GPU address ranges as the driver reports them (VK_EXT_device_address_binding_report, vka_dev.c DM_VK_ADDR_REPORT): which object a GPU page fault's address
// belongs to, or belonged to. A KGSL page fault gives only an address; the placed segments (vka_mem.c vka_mem_describe_gpu) cover the guest's pools and nothing else,
// so a fault in the replay's own buffers, an image, the driver's memory or a range given back earlier read "no placed segment's buffer". Turnip reports every memory
// object (and its own internal ones, owned by the device) as bound and unbound, and every buffer and image bind; this keeps the live ranges and the last VKAM_GONE ones
// unbound, so a fault names the object that holds the address, or the one that held it and when it went (a use after free). Pure: no Vulkan calls, the caller locks.
// Two rings of unbinds: the application's objects (memory, buffers, images: VKAM_GONE) and the driver's internal ones (VKAM_IGONE). Turnip reports an unbind each time a
// reference to a shared BO is let go (tu_bo_finish; its pipeline and other suballocators' 128 KiB BOs take one reference a suballocation), not only when the BO is freed:
// in Ocarina of Time's Kokiri runs 250,000 unbinds reached back only 13 s in one ring, and a live suballocated BO reads as unbound (the KGSL lookup at the fault,
// vka_dev.c kg_name_addr, says what is really there). The application's own unbinds are rare and stay apart, kept for minutes. Mesa marks an object internal while
// its handle is not yet the application's, so a memory object's bind (inside vkAllocateMemory) reads internal and its unbind does not: "internal memory" is ours.
// The driver's large BOs (VKAM_BIG and up: its shaders' private memory, the binning pass's visibility stream, command streams; rare, and GPU-written) also go to a
// third ring, VKAM_IBIG, one entry a BO: a repeated unbind of it (another reference let go) moves its time instead of taking a slot, so it reaches back the whole run
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { VKAM_LIVE = 1 << 16, VKAM_GONE = 1 << 14, VKAM_IGONE = 1 << 13, VKAM_IBIG = 1 << 10, VKAM_SHOW = 3 };
#define VKAM_BIG (256ull << 10)
typedef struct { uint64_t base, size, handle, t; uint32_t otype; uint8_t internal, used; } vkam_ent;
typedef struct {
    vkam_ent live[VKAM_LIVE];   // open addressing on (base, handle), linear probing, deletion by backward shift
    vkam_ent gone[VKAM_GONE];   // a ring of the last unbinds of the application's objects; t = when it was unbound
    vkam_ent igone[VKAM_IGONE]; // the same of the driver's internal ones
    vkam_ent ibig[VKAM_IBIG];   // the driver's large ones, one entry a BO (base, size, handle), t its latest unbind
    uint32_t nlive, gone_next, igone_next, ibig_next;
    uint64_t nbind, nunbind, nlost, nmiss;   // lost: a bind with the table full; miss: an unbind of a range not in it
} vkam_map;

static inline uint32_t vkam_slot(uint64_t base, uint64_t handle) {
    uint64_t h = (base ^ (handle * 0x9E3779B97F4A7C15ull)) * 0xC2B2AE3D27D4EB4Full;
    return (uint32_t)(h >> 40) & (VKAM_LIVE - 1);
}
static inline void vkam_bind(vkam_map *m, uint64_t base, uint64_t size, uint32_t otype, uint64_t handle, int internal, uint64_t t) {
    m->nbind++;
    if (m->nlive >= VKAM_LIVE - VKAM_LIVE / 8) { m->nlost++; return; }   // (kept under 7/8 full: probes stay short)
    uint32_t i = vkam_slot(base, handle);
    while (m->live[i].used && !(m->live[i].base == base && m->live[i].handle == handle)) i = (i + 1) & (VKAM_LIVE - 1);
    if (!m->live[i].used) m->nlive++;
    m->live[i] = (vkam_ent){base, size, handle, t, otype, (uint8_t)(internal != 0), 1};
}
// Returns 1 when the range was live (the first unbind of a BO the driver reports more than once)
static inline int vkam_unbind(vkam_map *m, uint64_t base, uint64_t size, uint32_t otype, uint64_t handle, int internal, uint64_t t) {
    m->nunbind++;
    uint32_t i = vkam_slot(base, handle);
    while (m->live[i].used && !(m->live[i].base == base && m->live[i].handle == handle)) i = (i + 1) & (VKAM_LIVE - 1);
    vkam_ent g = {base, size, handle, t, otype, (uint8_t)(internal != 0), 1};
    int was = m->live[i].used;
    if (was) {
        if (!size) g.size = m->live[i].size;
        // backward-shift deletion: an entry further on whose home slot is not between the hole and it moves into the hole
        uint32_t hole = i, j = i;
        for (;;) {
            j = (j + 1) & (VKAM_LIVE - 1);
            if (!m->live[j].used) break;
            uint32_t home = vkam_slot(m->live[j].base, m->live[j].handle);
            if (((j - home) & (VKAM_LIVE - 1)) >= ((j - hole) & (VKAM_LIVE - 1))) { m->live[hole] = m->live[j]; hole = j; }
        }
        m->live[hole].used = 0; m->nlive--;
    } else m->nmiss++;
    if (otype == 3 || internal) {   // (the driver's own BOs come under the device, which the application sees: by type)
        m->igone[m->igone_next++ % VKAM_IGONE] = g;
        if (g.size >= VKAM_BIG) {
            uint32_t tot = m->ibig_next < VKAM_IBIG ? m->ibig_next : VKAM_IBIG, k;
            for (k = 0; k < tot; k++) { vkam_ent *e = &m->ibig[(m->ibig_next - 1 - k) % VKAM_IBIG]; if (e->base == g.base && e->size == g.size && e->handle == g.handle) { e->t = g.t; break; } }
            if (k == tot) m->ibig[m->ibig_next++ % VKAM_IBIG] = g;
        }
    } else m->gone[m->gone_next++ % VKAM_GONE] = g;
    return was;
}
static inline const char *vkam_type_name(uint32_t t) {
    switch (t) {
    case 3: return "the driver's own memory";   // VK_OBJECT_TYPE_DEVICE: Turnip's internal BOs (command streams, scratch, its own buffers)
    case 8: return "memory";                    // VK_OBJECT_TYPE_DEVICE_MEMORY
    case 9: return "buffer";                    // VK_OBJECT_TYPE_BUFFER
    case 10: return "image";                    // VK_OBJECT_TYPE_IMAGE
    default: return "object";
    }
}
// What holds va (up to VKAM_SHOW live ranges, the smallest first: an image or buffer before the memory under it) and what held it (up to VKAM_SHOW unbinds, the latest
// first; the application's before the driver's internal ones). name(otype, handle, gone, out, n) may add the replay's own name for an object (a placed segment, a
// texture's serial): gone is when an unbound one was unbound (a name given to the handle later is another object's), 0 for a live one; it may be NULL. Returns the bytes written
typedef void (*vkam_namer)(uint32_t otype, uint64_t handle, uint64_t gone, char *out, size_t n);
static inline size_t vkam_describe(const vkam_map *m, uint64_t va, uint64_t now, vkam_namer name, char *out, size_t n) {
    size_t o = 0; if (!n) return 0; out[0] = 0;
#define VKAM_PUT(...) do { if (o < n) { int w_ = snprintf(out + o, n - o, __VA_ARGS__); if (w_ > 0) o += (size_t)w_ < n - o ? (size_t)w_ : n - o - 1; } } while (0)
    const vkam_ent *hit[VKAM_SHOW]; int nh = 0;
    for (uint32_t i = 0; i < VKAM_LIVE; i++) {
        const vkam_ent *e = &m->live[i];
        if (!e->used || va < e->base || va - e->base >= e->size) continue;
        int k = nh < VKAM_SHOW ? nh++ : VKAM_SHOW;   // insertion by size, the largest dropped when full
        if (k == VKAM_SHOW) { if (e->size >= hit[VKAM_SHOW - 1]->size) continue; k = VKAM_SHOW - 1; }
        while (k > 0 && hit[k - 1]->size > e->size) { hit[k] = hit[k - 1]; k--; }
        hit[k] = e;
    }
    for (int k = 0; k < nh; k++) {
        const vkam_ent *e = hit[k]; char nm[160] = "";
        if (name) name(e->otype, e->handle, 0, nm, sizeof nm);
        VKAM_PUT("%sin %s%s %#llx [%#llx, +%#llx) at +%#llx, bound %.0f ms before%s%s%s", k ? "; " : "", e->internal && e->otype != 3 ? "internal " : "", vkam_type_name(e->otype),
                 (unsigned long long)e->handle, (unsigned long long)e->base, (unsigned long long)e->size, (unsigned long long)(va - e->base),
                 now > e->t ? (now - e->t) / 1e6 : 0.0, *nm ? " (" : "", nm, *nm ? ")" : "");
    }
    int ng = 0; uint32_t total = m->gone_next < VKAM_GONE ? m->gone_next : VKAM_GONE, itotal = m->igone_next < VKAM_IGONE ? m->igone_next : VKAM_IGONE,
                         btotal = m->ibig_next < VKAM_IBIG ? m->ibig_next : VKAM_IBIG;
    for (int ring = 0; ring < 3; ring++) {   // the application's unbinds, the driver's large BOs, then the driver's others (its large ones are in the ring before)
        const vkam_ent *rg = ring == 2 ? m->igone : ring ? m->ibig : m->gone;
        uint32_t cap = ring == 2 ? VKAM_IGONE : ring ? VKAM_IBIG : VKAM_GONE, next = ring == 2 ? m->igone_next : ring ? m->ibig_next : m->gone_next, tot = ring == 2 ? itotal : ring ? btotal : total;
        for (uint32_t k = 0, nr = 0; k < tot && nr < VKAM_SHOW; k++) {
            const vkam_ent *e = &rg[(next - 1 - k) % cap];
            if (va < e->base || va - e->base >= e->size || (ring == 2 && e->size >= VKAM_BIG)) continue;
            char nm[160] = ""; if (name) name(e->otype, e->handle, e->t, nm, sizeof nm);
            VKAM_PUT("%s%s %s%s %#llx [%#llx, +%#llx) at +%#llx unbound %.0f ms before%s%s%s", o ? "; " : "", ng ? "earlier," : "was", e->internal && e->otype != 3 ? "internal " : "",
                     vkam_type_name(e->otype), (unsigned long long)e->handle, (unsigned long long)e->base, (unsigned long long)e->size, (unsigned long long)(va - e->base),
                     now > e->t ? (now - e->t) / 1e6 : 0.0, *nm ? " (" : "", nm, *nm ? ")" : "");
            ng++; nr++;
        }
    }
    if (!nh && !ng) {
        // Nothing reported holds it: the live ranges next to it (a write just past an object's end; or a mapping the driver does not report, such as an imported
        // dma-buf: Turnip's tu_bo_init_dmabuf has no report)
        const vkam_ent *lo = NULL, *hi = NULL;
        for (uint32_t i = 0; i < VKAM_LIVE; i++) {
            const vkam_ent *e = &m->live[i]; if (!e->used) continue;
            if (e->base + e->size <= va) { if (!lo || e->base + e->size > lo->base + lo->size || (e->base + e->size == lo->base + lo->size && e->size < lo->size)) lo = e; }
            else if (e->base > va) { if (!hi || e->base < hi->base || (e->base == hi->base && e->size < hi->size)) hi = e; }
        }
        VKAM_PUT("no range the driver reported holds it or held it in its last %u unbinds of the application's objects, %u of its own and %u of its own large BOs", total, itotal, btotal);
        if (lo) VKAM_PUT("; below: %s%s %#llx [%#llx, +%#llx) ends %#llx before", lo->internal && lo->otype != 3 ? "internal " : "", vkam_type_name(lo->otype), (unsigned long long)lo->handle,
                         (unsigned long long)lo->base, (unsigned long long)lo->size, (unsigned long long)(va - (lo->base + lo->size)));
        if (hi) VKAM_PUT("; above: %s%s %#llx [%#llx, +%#llx) starts %#llx after", hi->internal && hi->otype != 3 ? "internal " : "", vkam_type_name(hi->otype), (unsigned long long)hi->handle,
                         (unsigned long long)hi->base, (unsigned long long)hi->size, (unsigned long long)(hi->base - va));
        VKAM_PUT(" (%u live", m->nlive);
        VKAM_PUT(", %llu unbinds in all", (unsigned long long)m->nunbind);
        if (total) { const vkam_ent *old = &m->gone[(m->gone_next - total) % VKAM_GONE];   // how far back the unbinds kept reach
            VKAM_PUT(", the application's oldest kept %llu ms before", (unsigned long long)(now > old->t ? (now - old->t) / 1000000 : 0)); }
        if (itotal) { const vkam_ent *old = &m->igone[(m->igone_next - itotal) % VKAM_IGONE];
            VKAM_PUT(", the driver's %llu ms before", (unsigned long long)(now > old->t ? (now - old->t) / 1000000 : 0)); }
        if (btotal) { uint64_t ot = UINT64_MAX; for (uint32_t k = 0; k < btotal; k++) if (m->ibig[k].t < ot) ot = m->ibig[k].t;   // (times move: the oldest by time)
            VKAM_PUT(", its large BOs' %llu ms before", (unsigned long long)(now > ot ? (now - ot) / 1000000 : 0)); }
    }
    else VKAM_PUT(" (%u live ranges", m->nlive);
    VKAM_PUT("%s)", m->nlost ? ", the table was full: some binds not kept" : "");
#undef VKAM_PUT
    return o;
}
