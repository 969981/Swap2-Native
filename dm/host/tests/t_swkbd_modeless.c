// The modeless keyboard and its input method session (hle_swkbd.c) against a text field that handles the messages as Street Fighter 6 does (main+0xa239640), one thread playing both of the game's
// Build and run: the t_swkbd_modeless rule of the Makefile
#include "../hle_swkbd.c"
#include <stdio.h>
#include "bigstack_stub.h"

void dm_applet_enter(const char *name) { (void)name; }
void dm_applet_leave(void) {}
void guest_clock_freeze_for(int reason, int on) { (void)reason; (void)on; }
int front_text_input(const char *t, const char *s, const char *g, const char *i, int m, char *o, int c) { (void)t; (void)s; (void)g; (void)i; (void)m; (void)o; (void)c; return -1; }

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  ✗ "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void *kb; static uint8_t work[0x1000]; static void *session; static int marker;
static int n_init, n_ok, n_cancel, boxes, box_ret; static char box_initial[64]; static const char *box_text;
static char field[256]; static int len, sel0, sel1, composing, limit, reads;
static void on_init(const mk_cb_arg *a) { CHECK(a->user == &marker, "initialized: user pointer"); n_init++; }
static void on_ok(const mk_cb_arg *a) { CHECK(a->user == &marker, "confirmed: user pointer"); n_ok++; CHECK(h_mk_Disappear(&kb), "Disappear inside the callback"); }
static void on_cancel(const mk_cb_arg *a) { CHECK(a->user == &marker, "cancelled: user pointer"); n_cancel++; h_mk_Disappear(&kb); }
static int box(const char *t, const char *s, const char *g, const char *i, int m, char *o, int c) {
    (void)t; (void)s; (void)g; (void)m; boxes++; snprintf(box_initial, sizeof box_initial, "%s", i); if (box_ret > 0) snprintf(o, (size_t)c, "%s", box_text); return box_ret;
}
static int clampi(int v) { return v < 0 ? 0 : v > len ? len : v; }
static void field_pump(void) {   // the game's per-frame side
    imf_msg m;
    while (h_imf_Read(&m, &session)) {
        reads++;
        switch (m.type) {
        case 1: h_imf_SetSelection(&session, sel0, sel1); break;
        case 2: sel0 = clampi(m.sel_start); sel1 = clampi(m.sel_end); break;
        case 3: { int e = clampi(m.text_end), s = clampi(m.text_start); CHECK(h_imf_WriteText(&session, field + s, e - s) == e - s, "WriteText count"); break; }
        case 4: {
            char t[256]; int n = m.text_end - m.text_start; CHECK(h_imf_ReadText(t, n, &session) == n, "ReadText count");
            memmove(field + sel0 + n, field + sel1, (size_t)(len - sel1)); memcpy(field + sel0, t, (size_t)n); len += n - (sel1 - sel0); field[len] = 0; break; }
        case 5: composing = 1; break;
        case 6: { int k = 0, c = 0; while (k < len && c < limit) { k++; while (k < len && (field[k] & 0xC0) == 0x80) k++; c++; } len = k; field[len] = 0; sel0 = clampi(sel0); sel1 = clampi(sel1); composing = 0; break; }
        default: CHECK(0, "message type %d", m.type);
        }
    }
}
static void start(const char *text, int lim) { snprintf(field, sizeof field, "%s", text); len = sel0 = sel1 = (int)strlen(field); limit = lim; n_ok = n_cancel = boxes = reads = 0; }
static int run(int pump) {   // Appear, then Calc until it is hidden again; the number of Calc calls
    CHECK(h_mk_Appear(&kb, "") == 1, "Appear"); CHECK(h_mk_Appear(&kb, "") == 0, "a second Appear while up");
    for (int i = 1; i < 1000; i++) { int st = swkbd_modeless_calc(&kb, box); if (pump) field_pump(); if (st == MK_HIDDEN) return i; }
    return -1;
}

int main(void) {
    unsetenv("DM_KBD");
    printf("1 start\n");
    CHECK(h_mk_Appear(&kb, "") == 0, "Appear before Initialize");
    CHECK(swkbd_modeless_calc(&kb, box) == MK_NONE, "Calc before Initialize");
    CHECK(h_mk_Init(&kb, NULL, 0x1f0) == 0, "Initialize without memory");
    CHECK(h_mk_Init(&kb, work, 0x1f0) == 1, "Initialize"); CHECK(h_mk_Init(&kb, work, 0x1f0) == 0, "Initialize twice");
    h_mk_SetInit(&kb, on_init, &marker); h_mk_SetConfirmed(&kb, on_ok, &marker); h_mk_SetCanceled(&kb, on_cancel, &marker); h_mk_SetForced(&kb, on_cancel, &marker);
    CHECK(n_init == 0, "initialized called outside Calc"); CHECK(swkbd_modeless_calc(&kb, box) == MK_HIDDEN && n_init == 1, "the first Calc reports the start");
    CHECK(swkbd_modeless_calc(&kb, box) == MK_HIDDEN && n_init == 1, "reported once");
    h_imf_Create(&session, NULL, work, 0x10000); CHECK(session == work, "session handle");

    printf("2 empty field, text typed\n");
    start("", 15); box_ret = 1; box_text = "Blanka"; CHECK(run(1) > 0, "never hidden");
    CHECK(!strcmp(field, "Blanka") && n_ok == 1 && !n_cancel && boxes == 1, "'%s' ok %d cancel %d boxes %d", field, n_ok, n_cancel, boxes); CHECK(!composing && sel0 == 6 && sel1 == 6, "cursor at the end");

    printf("3 the field's text is the box's initial text and is replaced whole, not cut inside a character\n");
    start("Jos\xC3\xA9", 15); box_text = "\xC3\x89lo"; run(1);
    CHECK(!strcmp(box_initial, "Jos\xC3\xA9"), "initial '%s'", box_initial); CHECK(!strcmp(field, "\xC3\x89lo"), "field '%s'", field);

    printf("4 a text over the game's limit is cut by the game\n");
    start("ab", 3); box_text = "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9"; run(1); CHECK(!strcmp(field, "\xC3\xA9\xC3\xA9\xC3\xA9"), "field '%s'", field);

    printf("5 cancel leaves the text\n");
    start("Luke", 15); box_ret = 0; run(1); CHECK(!strcmp(field, "Luke") && !n_ok && n_cancel == 1, "'%s' ok %d cancel %d", field, n_ok, n_cancel);

    printf("6 a game that never reads its messages: the keyboard still closes\n");
    start("Luke", 15); box_ret = 1; box_text = "X"; int c = run(0); CHECK(c > 0 && n_ok == 1 && boxes == 1 && reads == 0, "Calc calls %d ok %d", c, n_ok); field_pump(); start("", 15);

    printf("7 DM_KBD answers without a box\n");
    setenv("DM_KBD", "Kbd", 1); run(1); CHECK(!strcmp(field, "Kbd") && boxes == 0, "'%s' boxes %d", field, boxes); unsetenv("DM_KBD");

    printf("8 controller states pass unchanged; the filtered unit is cleared\n");
    static uint8_t a[0x1000], b[0x1000]; for (int i = 0; i < 0x1000; i++) a[i] = (uint8_t)(i * 7 + 1);
    h_imf_PassHid(b, &session, a); CHECK(!memcmp(a, b, 0x800) && !b[0x800] && !b[0xfff], "copy"); uint8_t keep = a[0x7ff]; h_imf_PassHid(a, &session, a); CHECK(a[0x7ff] == keep && !a[0x800], "in place"); h_imf_PassHid(NULL, &session, a);

    printf("9 closed\n");
    h_imf_Delete(&session); h_mk_Fin(&kb); CHECK(swkbd_modeless_calc(&kb, box) == MK_NONE && !h_mk_Appear(&kb, ""), "alive after Finalize");
    imf_msg m; CHECK(!h_imf_Read(&m, &session), "message after DeleteSession");
    printf("%s: %d/%d\n", fails ? "FAILED" : "all passed", checks - fails, checks);
    return fails != 0;
}
