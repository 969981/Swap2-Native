// The replay's own copies of SET_RT's texture objects (dm/gfx/vk_android/vka_rtown.h; vka_exec.c rt_own): the copy outlives the game's reuse of the record's memory,
// the same object read from two records gives the same copy (so rt_same's pointer equality finds it), a full table starts again with the old copies still readable
// until the next start, and without reset a full table answers with the record itself
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_rtown.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
typedef struct { uint64_t addr; uint32_t w, h, fmt, serial; uint8_t rest[40]; } obj;   // a texture object's stand-in (tex_t)

static obj mk(uint32_t serial) { obj o; memset(&o, 0, sizeof o); o.addr = 0x100000ull * serial; o.w = 1280; o.h = 720; o.fmt = 0x25; o.serial = serial; return o; }

int main(void) {
    vkro t; vkro_init(&t, sizeof(obj), 2048); int ev;
    CHECK(vkro_get(&t, NULL, 1, &ev) == NULL && !ev, "NULL stays NULL");
    // Command buffer 1 sets target 7; the game reuses that memory for other records before buffer 2 draws into it
    obj cmd1 = mk(7);
    const obj *c = vkro_get(&t, &cmd1, 1, &ev);
    CHECK(c && c != &cmd1 && !memcmp(c, &cmd1, sizeof cmd1) && !ev, "a copy, not the record");
    memset(&cmd1, 0xA5, sizeof cmd1);
    CHECK(c->serial == 7 && c->w == 1280 && c->h == 720, "the copy outlives the record's memory being reused (w %u)", c->w);
    // The same object from another record: the same copy; another object: another copy
    obj cmd2 = mk(7), cmd3 = mk(8);
    CHECK(vkro_get(&t, &cmd2, 1, &ev) == c, "same bytes, same copy");
    const obj *d = vkro_get(&t, &cmd3, 1, &ev);
    CHECK(d && d != c && d->serial == 8, "another object, another copy");
    cmd3.rest[39] = 1;
    CHECK(vkro_get(&t, &cmd3, 1, &ev) != d, "one byte differs: another copy");
    // Copies keep their place as the table grows past a chunk
    const obj *p[2048]; p[0] = c;
    for (uint32_t i = 1; i < 2045; i++) { obj o = mk(1000 + i); p[i] = vkro_get(&t, &o, 1, &ev); CHECK(p[i] && p[i]->serial == 1000 + i, "copy %u", i); }
    CHECK(t.n == 2047, "2,047 copies (%u)", t.n);
    for (uint32_t i = 1; i < 2045; i += 97) { obj o = mk(1000 + i); CHECK(vkro_get(&t, &o, 1, &ev) == p[i] && !ev, "found again %u", i); }
    obj last = mk(5000); vkro_get(&t, &last, 1, &ev);
    CHECK(t.n == 2048 && !ev, "full at the capacity");
    // Full, reset asked: a new table; the old copy is still readable (a pass may point into it) and the object gets a new copy
    obj o9 = mk(9);
    const obj *e = vkro_get(&t, &o9, 1, &ev);
    CHECK(ev == VKRO_STARTED && t.n == 1 && t.fills == 1 && e && e->serial == 9, "started again (ev %d, n %u)", ev, t.n);
    CHECK(c->serial == 7 && p[100]->serial == 1100, "copies of the table before stay valid until the next start");
    CHECK(vkro_get(&t, &cmd2, 1, &ev) != c && !ev, "an object from before gets a copy in the new table");
    vkro_free(&t);
    // Full without reset: the record itself, and the copies kept
    vkro_init(&t, sizeof(obj), 1024);
    for (uint32_t i = 0; i < 1024; i++) { obj o = mk(i + 1); vkro_get(&t, &o, 0, &ev); }
    obj o1 = mk(1), on = mk(4096);
    CHECK(vkro_get(&t, &o1, 0, &ev) != &o1 && !ev, "a known object still finds its copy when full");
    CHECK(vkro_get(&t, &on, 0, &ev) == &on && ev == VKRO_FULL && t.fills == 0, "full, no reset: the record (ev %d)", ev);
    vkro_free(&t);
    printf("t_android_rtown: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
