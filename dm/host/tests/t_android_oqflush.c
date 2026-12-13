// Occlusion queries handed back at every submission's end (dm/gfx/vk_android/vka_oqflush.h; vka_exec.c oq_flush, DM_VK_OQ_RETIRE). A model of the replay thread
// (queries begun by draws, samples-passed reports and resets, the segments they end, commits with or without a signal, the carry list) and of the completion thread
// (lists taken in signal order, each with the carried lists its signal covers first; the running count; the pieces' table; the queries given back), run three ways:
// no pieces (the behaviour before), pieces as vka_exec.c gates them (vkoq_flush_ordered), and a piece at every commit (ungated). Checked:
// - every report reads exactly what it read before, also with carried commits that make the completion thread take lists out of recording order; with every commit
//   signalled in order that is NVN's count (cumulative, in recording order);
// - ungated, a carried piece is summed after its report somewhere, which is why the gate is there;
// - a game that reports rarely gets its queries back at each submission's end: none stay in flight after a completion, where before they piled up to the report;
// - the pieces' table and the predicates.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_oqflush.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { MAXQ = 1 << 16, MAXR = 1 << 14, MAXOPS = 64, MAXCARRY = 64, NPART = 64 };
typedef struct { int kind, mode, id; uint64_t q0, q1, seg; } op;   // kind 4 a counted report (id), 5 a reset's queries given back unread, 10 a piece (vka_exec.c's kinds)
typedef struct { uint64_t fence; op ops[MAXOPS]; int n; } list_t;
typedef struct { int kind; uint32_t samples; } ev;   // 0 a draw beginning a query (its samples), 1 a report, 2 a reset
typedef struct { ev e[32]; int n; int carried; int fence_ahead; } sub_t;

static uint32_t g_samples[MAXQ];
static uint32_t rnd(uint32_t *s) { *s = *s * 1103515245u + 12345u; return *s >> 8; }

typedef struct {
    // the replay thread
    uint64_t head, seg0, seg, sigctr; int fresh, pieces, nrep;
    list_t carry[MAXCARRY]; int ncarry;
    // the completion thread
    uint64_t acc, returned_hi, inflight_max; unsigned char back[MAXQ];
    vkoq_part part[NPART]; int part_meet, pend_max;
    uint64_t out[MAXR];
} model;

static void take(model *m, const list_t *l) {   // post_run: in order (oq_done)
    for (int i = 0; i < l->n; i++) {
        const op *o = &l->ops[i];
        uint64_t sum = 0; for (uint64_t q = o->q0; q < o->q1; q++) sum += g_samples[q];
        if (o->kind == 10) { if (!vkoq_part_add(m->part, NPART, o->seg, sum)) m->part_meet++; }
        else if (o->kind == 5) vkoq_part_take(m->part, NPART, o->seg);
        else {
            sum += vkoq_part_take(m->part, NPART, o->seg);
            if (o->mode) m->acc = 0;
            m->acc += sum; m->out[o->id] = m->acc;
        }
        for (uint64_t q = o->q0; q < o->q1; q++) m->back[q] = 1;
        int pend = 0; for (int k = 0; k < NPART; k++) pend += m->part[k].seg1 != 0;
        if (pend > m->pend_max) m->pend_max = pend;
    }
    while (m->back[m->returned_hi]) m->returned_hi++;
}
static void run(model *m, const sub_t *subs, int nsubs, int flush) {   // flush: 0 none, 1 gated (vka_exec.c), 2 every commit
    memset(m, 0, sizeof *m);
    m->fresh = 1;   // (a samples-passed reset before the first submission: counting)
    for (int s = 0; s < nsubs; s++) {
        list_t cur = {0};
        for (int i = 0; i < subs[s].n; i++) {
            const ev *e = &subs[s].e[i];
            if (e->kind == 0) { g_samples[m->head] = e->samples; m->head++; }
            else if (e->kind == 1) { cur.ops[cur.n++] = (op){4, m->fresh, m->nrep++, m->seg0, m->head, m->seg}; m->seg0 = m->head; m->fresh = 0; m->seg++; m->pieces = 0; }   // oq_report
            else { if (m->head > m->seg0 || m->pieces) cur.ops[cur.n++] = (op){5, 0, -1, m->seg0, m->head, m->seg}; m->seg0 = m->head; m->fresh = 1; m->seg++; m->pieces = 0; }   // oq_reset
        }
        // the commit (sub_commit): carried without a signal, else signalled in increasing order; the last covers every carried list
        uint64_t signal = 0, fence;
        if (subs[s].carried && s + 1 < nsubs) fence = m->sigctr + 1 + (uint64_t)subs[s].fence_ahead;
        else { m->sigctr += s + 1 == nsubs ? 100 : 1; fence = signal = m->sigctr; }
        uint64_t hi = 0; for (int i = 0; i < m->ncarry; i++) if (m->carry[i].fence > hi) hi = m->carry[i].fence;
        int go = flush == 2 || (flush == 1 && vkoq_flush_ordered(signal, hi));
        if (go && vkoq_flush_wanted(1, 0, m->seg0, m->head, 0)) { cur.ops[cur.n++] = (op){10, 0, -1, m->seg0, m->head, m->seg}; m->seg0 = m->head; m->pieces = 1; }   // oq_flush
        cur.fence = fence;
        if (!signal) { if (m->ncarry == MAXCARRY) { printf("model: carry list full\n"); exit(2); } m->carry[m->ncarry++] = cur; continue; }
        int k = 0;
        for (int i = 0; i < m->ncarry; i++) { if (m->carry[i].fence <= signal) take(m, &m->carry[i]); else m->carry[k++] = m->carry[i]; }
        m->ncarry = k;
        take(m, &cur);
        if (m->head - m->returned_hi > m->inflight_max) m->inflight_max = m->head - m->returned_hi;
    }
}
// NVN's counts: the cumulative count in recording order
static int truth(const sub_t *subs, int nsubs, uint64_t *t) {
    uint64_t acc = 0; int n = 0;
    for (int s = 0; s < nsubs; s++) for (int i = 0; i < subs[s].n; i++) {
        const ev *e = &subs[s].e[i];
        if (e->kind == 0) acc += e->samples; else if (e->kind == 1) t[n++] = acc; else acc = 0;
    }
    return n;
}
static void gen(sub_t *subs, int nsubs, uint32_t *seed, int carry_pct, int report_pct) {
    for (int s = 0; s < nsubs; s++) {
        sub_t *u = &subs[s]; u->n = (int)(rnd(seed) % 12); u->carried = (int)(rnd(seed) % 100) < carry_pct; u->fence_ahead = (int)(rnd(seed) % 3);
        for (int i = 0; i < u->n; i++) {
            uint32_t r = rnd(seed) % 100;
            u->e[i] = r < (uint32_t)report_pct ? (ev){1, 0} : r < (uint32_t)report_pct + 3 ? (ev){2, 0} : (ev){0, rnd(seed) % 6};
        }
    }
}

static model A, B, C;
static sub_t subs[2000];
static uint64_t T[MAXR];

int main(void) {
    uint32_t seed = 12345;
    // Every commit signalled in order: pieces, gated or not, change no report, and each reads NVN's count
    for (int t = 0; t < 300; t++) {
        int n = 1 + (int)(rnd(&seed) % 60); gen(subs, n, &seed, 0, 15); int nr = truth(subs, n, T);
        run(&A, subs, n, 0); run(&B, subs, n, 1); run(&C, subs, n, 2);
        for (int r = 0; r < nr; r++)
            CHECK(A.out[r] == T[r] && B.out[r] == T[r] && C.out[r] == T[r], "in order: case %d report %d: before %llu, gated %llu, ungated %llu, NVN %llu", t, r,
                  (unsigned long long)A.out[r], (unsigned long long)B.out[r], (unsigned long long)C.out[r], (unsigned long long)T[r]);
        CHECK(B.returned_hi == B.head, "in order: every query given back with the pieces (case %d)", t);
    }
    // Carried commits (a part cut at a GPU wait, a submission replayed while a lower fence is parked; lists taken out of recording order): the gated pieces change no
    // report; ungated, some report misses a piece summed after it
    int differ_ungated = 0;
    for (int t = 0; t < 3000; t++) {
        int n = 2 + (int)(rnd(&seed) % 40); gen(subs, n, &seed, 25, 10); int nr = truth(subs, n, T);
        run(&A, subs, n, 0); run(&B, subs, n, 1); run(&C, subs, n, 2);
        CHECK(A.nrep == nr && B.nrep == nr, "every report counted (case %d)", t);
        for (int r = 0; r < nr; r++) {
            CHECK(B.out[r] == A.out[r], "carried: case %d report %d: gated %llu, before %llu (NVN %llu)", t, r, (unsigned long long)B.out[r], (unsigned long long)A.out[r], (unsigned long long)T[r]);
            if (C.out[r] != A.out[r]) differ_ungated++;
        }
        CHECK(B.ncarry == 0 && B.returned_hi == B.head, "every carried list taken and every query given back by the last commit (case %d)", t);
        CHECK(B.part_meet == 0 && B.pend_max <= 1, "at most one segment's pieces wait at a time (case %d: %d)", t, B.pend_max);
    }
    CHECK(differ_ungated > 0, "ungated pieces change some report (the gate is needed)");
    // A game that reports rarely (one report in 2,000 submissions of 10 queries): before, every query stays in flight until the report; with the pieces none after a
    // completion. The report reads the same
    {
        int n = 2000;
        for (int s = 0; s < n; s++) { subs[s].n = 10; subs[s].carried = 0; for (int i = 0; i < 10; i++) subs[s].e[i] = (ev){0, 1}; }
        subs[n - 1].e[9] = (ev){1, 0};
        int nr = truth(subs, n, T);
        run(&A, subs, n, 0); run(&B, subs, n, 1);
        CHECK(nr == 1 && A.out[0] == T[0] && B.out[0] == T[0], "the rare report reads NVN's count (before %llu, gated %llu, NVN %llu)", (unsigned long long)A.out[0], (unsigned long long)B.out[0], (unsigned long long)T[0]);
        CHECK(A.inflight_max >= 19990, "before: the queries pile up (%llu in flight)", (unsigned long long)A.inflight_max);
        CHECK(B.inflight_max == 0, "with the pieces: each submission's queries given back at its end (%llu in flight after a completion)", (unsigned long long)B.inflight_max);
    }
    // The predicates and the table
    CHECK(!vkoq_flush_ordered(0, 0), "a commit without a signal is carried: no piece");
    CHECK(vkoq_flush_ordered(5, 0) && vkoq_flush_ordered(5, 5), "nothing carried above the signal: a piece");
    CHECK(!vkoq_flush_ordered(5, 6), "a list recorded before waits for a later signal: no piece");
    CHECK(!vkoq_flush_wanted(0, 0, 0, 4, 0), "not counting");
    CHECK(!vkoq_flush_wanted(1, 1, 0, 4, 0), "a repeated segment (DM_VK_OQ_REUSE) has no piece");
    CHECK(!vkoq_flush_wanted(1, 0, 4, 4, 0) && vkoq_flush_wanted(1, 0, 4, 4, 2) && vkoq_flush_wanted(1, 0, 3, 4, 0), "queries or draws counted 1");
    {
        vkoq_part t[4] = {{0, 0}};
        CHECK(vkoq_part_add(t, 4, 0, 5) && vkoq_part_add(t, 4, 0, 7) && vkoq_part_add(t, 4, 1, 3), "pieces of two segments");
        CHECK(vkoq_part_take(t, 4, 2) == 0 && vkoq_part_take(t, 4, 0) == 12 && vkoq_part_take(t, 4, 0) == 0, "taken once, by its own segment");
        CHECK(!vkoq_part_add(t, 4, 5, 9) && vkoq_part_take(t, 4, 1) == 0 && vkoq_part_take(t, 4, 5) == 9, "a meeting in the table is reported, the newer kept");
    }
    if (fails) { printf("%d failed\n", fails); return 1; }
    printf("oqflush: all passed (%d reports changed by ungated pieces)\n", differ_ungated);
    return 0;
}
