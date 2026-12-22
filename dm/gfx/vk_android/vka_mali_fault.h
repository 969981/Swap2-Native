// GPU faults of Arm's own Mali driver, read from what the driver prints (vka_dev.c mali_fault_main). On a fault the driver's event thread writes to the standard output:
//   [107241.724311] (mali-event-hand) BASE: basep_event_dump_error <unknown>
//   ==>[WARN] Received a GROUP_ERROR_FATAL error on group(0)
//   ==>[WARN] sideband(0x60639b8000), status(0x30002c1)
// and Vulkan may report nothing: Ocarina of Time on a Mali-G925 (r49p1, 2026-12-19) ran on for minutes with 711 of them and a black and white picture. status is the
// kernel's fault status word (kbase, mali_kbase_gpu_regmap): bits 0-7 the exception, 8-9 the access, 16-31 the source; sideband is the address of a memory fault.
// Pure: no Vulkan calls, no locks; the reader feeds the log's bytes and gets each fault, and a table counts them by address so that hundreds of repeats stay a few lines.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VKMF_LINE = 256, VKMF_ADDRS = 64 };
typedef struct { char line[VKMF_LINE]; uint32_t n; } vkmf_scan;   // the line being read: its first VKMF_LINE - 1 bytes (the driver's lines are short; ours can be long)
typedef void (*vkmf_fn)(uint64_t addr, uint32_t status, void *u);

static inline int vkmf_parse(const char *l, uint64_t *addr, uint32_t *status) {
    const char *a = strstr(l, "sideband(0x"), *s = a ? strstr(a, "status(0x") : NULL; char *e;
    if (!s) return 0;
    *addr = strtoull(a + 9, &e, 16); if (*e != ')') return 0;
    unsigned long long v = strtoull(s + 7, &e, 16); if (*e != ')' || v > UINT32_MAX) return 0;
    *status = (uint32_t)v; return 1;
}
static inline void vkmf_feed(vkmf_scan *s, const char *p, size_t n, vkmf_fn fn, void *u) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != '\n') { if (s->n < VKMF_LINE - 1) s->line[s->n++] = p[i] ? p[i] : ' '; continue; }
        s->line[s->n] = 0; s->n = 0;
        uint64_t a; uint32_t st; if (vkmf_parse(s->line, &a, &st)) fn(a, st, u);
    }
}

// The exceptions of the memory management unit: the only ones whose sideband is an address
static inline int vkmf_is_memory(uint32_t status) { uint32_t x = status & 0xff; return x >= 0xc0 && x <= 0xef; }
static inline void vkmf_status(uint32_t status, char *out, size_t n) {
    static const char *const acc[4] = {"atomic", "execute", "read", "write"};
    uint32_t x = status & 0xff;
    const char *k = x < 0xc0 || x > 0xef ? NULL : x < 0xc8 ? "translation fault (nothing mapped there)" : x < 0xd0 ? "permission fault" : x < 0xd8 ? "translation table bus fault"
                  : x < 0xe0 ? "access flag fault" : x < 0xe8 ? "address size fault" : "memory attributes fault";
    if (k) snprintf(out, n, "%s, %s, level %u, source %#x (status %#x)", acc[status >> 8 & 3], k, x < 0xc8 ? x & 7 : x & 3, status >> 16, status);
    else snprintf(out, n, "not a memory fault: exception %#x (status %#x)", x, status);
}

typedef struct { uint64_t addr; uint32_t status, n; } vkmf_ent;
typedef struct { vkmf_ent e[VKMF_ADDRS]; uint32_t used, other, all; } vkmf_table;   // other: faults at addresses past the table
// Counts a fault. Returns its count at this address when it is to be reported (the 1st, 10th, 100th, 1000th ...), else 0. The same address with another exception or
// access is another entry; the source varies from fault to fault and does not count
static inline uint32_t vkmf_count(vkmf_table *t, uint64_t addr, uint32_t status) {
    uint32_t k = 0; t->all++;
    while (k < t->used && !(t->e[k].addr == addr && (t->e[k].status & 0x3ff) == (status & 0x3ff))) k++;
    if (k == t->used) { if (k == VKMF_ADDRS) { t->other++; return 0; } t->e[t->used++] = (vkmf_ent){addr, status, 0}; }
    uint32_t c = ++t->e[k].n, p = 1; while (p < c && p <= UINT32_MAX / 10) p *= 10;
    return p == c ? c : 0;
}
