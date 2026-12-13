// Occlusion queries handed back at every submission's end (vka_exec.c oq_flush, DM_VK_OQ_RETIRE; from peanuts-native eafa425e, MIT; the same idea in Banana Native
// dfbe300a). The queries went to the completion thread only with a samples-passed report or reset, so a game that begins queries every frame and reports rarely kept
// them all in flight until the ring was full, and its draws then counted 1 without a query. At a submission's end the queries closed since the last report now go to
// the completion thread as a piece of the next report's segment: the completion thread reads them, gives them back, and keeps their sum for that report.
//
// Every report reads what it read without the pieces, whatever order the completion thread takes the lists in:
// - A piece is named by the segment it belongs to (the replay counts the segments a report or reset ends: a piece of segment n is summed into the n-th report, or
//   dropped by the n-th reset), and its sum waits in a table for that report (vkoq_part_*). Pieces do not touch the running count, nor the report's "from 0 after a
//   reset", so a report processed out of recording order (a carried list) is no worse than before.
// - A piece goes only with a commit whose list the completion thread takes after every list recorded before it and before every list recorded after it
//   (vkoq_flush_ordered): the commit signals (one without a signal waits in the carry list for a later one) and no list recorded before it waits for a signal above
//   this one (a part cut at a GPU wait, or a submission replayed while a lower fence is parked). So every piece is summed before its report. Otherwise the queries stay
//   with the next report or submission end, as before.
// Pure: the host test is t_android_oqflush.c
#pragma once
#include <stdint.h>

// signal: the timeline value this commit signals (0: none, its list is carried); carry_hi: the highest fence of the carried lists before this commit's carry_take
// (0: none). 1 = this commit's list is taken after every list recorded before it and before every list recorded after it
static inline int vkoq_flush_ordered(uint64_t signal, uint64_t carry_hi) {
    return signal != 0 && carry_hi <= signal;
}
// Whether there is a piece to hand back: counting (a samples-passed reset or report came), the segment is counted (not one DM_VK_OQ_REUSE repeats, which begins no
// query), and it holds queries or draws counted 1
static inline int vkoq_flush_wanted(int counting, int repeated, uint64_t seg0, uint64_t head, uint32_t lost) {
    return counting && !repeated && (head > seg0 || lost);
}
// The pieces' sums by segment, until the segment's report or reset takes them (the completion thread). With the gate at most one segment has pieces waiting: a piece
// goes only once every list recorded before it is taken, which holds the report or reset of every earlier segment. Direct-mapped on the segment number all the same;
// a meeting of two segments n apart is reported (0) and the newer piece replaces the older
typedef struct { uint64_t seg1, sum; } vkoq_part;   // seg1: the segment + 1 (0: empty)
static inline int vkoq_part_add(vkoq_part *t, uint32_t n, uint64_t seg, uint64_t sum) {
    vkoq_part *p = &t[seg % n]; int ok = 1;
    if (p->seg1 != seg + 1) { ok = p->seg1 == 0; p->seg1 = seg + 1; p->sum = 0; }
    p->sum += sum; return ok;
}
static inline uint64_t vkoq_part_take(vkoq_part *t, uint32_t n, uint64_t seg) {
    vkoq_part *p = &t[seg % n];
    if (p->seg1 != seg + 1) return 0;
    uint64_t s = p->sum; p->seg1 = 0; p->sum = 0; return s;
}
