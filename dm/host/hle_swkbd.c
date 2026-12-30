// swkbd software keyboard (system applet) → host native input box. MakePreset / SetInitialTextUtf8 / GetRequired*Size are left to run as is in the SDK,
// here we only read the ShowKeyboardArg they write and write back String per the output convention of the real swkbd applet.
// Layout sources (offsets in the sdk image the host was first written against):
//   ShowKeyboard 0x3a6770 moves KeyboardConfig field by field into the applet arguments: +0x24 title u16[65], +0xa6 subtitle u16[129], +0x1a8 hint u16[257],
//     +0x3ac maximum length, +0x3b0 minimum length, +0x3bd isUseUtf8, +0x3c0 offset of the initial text within the work buffer, +0x3c4 UTF-16 length of the initial text;
//     work buffer pointer / size at +0x4d0 / +0x4d8 (handed to the applet together with CreateLargeStorage)
//   SetInitialTextUtf8 0x3a74c0: UTF-8 → UTF-16 written to work buffer+offset (offset 0x14, at most 500 characters + terminating 0)
//   ReadCloseResultAndString 0x3a63f0: output storage = u32 CloseResult + text area; the text area is copied as is into String{+0 pointer, +8 capacity}, at most the capacity, which it only reads (Pikmin 4: sdk+0x39b7d0)
//   ShowKeyboard wrap-up 0x3a6acc: CloseResult == 0 (OK) → Result 0, otherwise (cancel) → 0x29F; GetRequiredStringBufferSize = 0x7D4
// A game that sets isUseUtf8 = 1 after MakePreset reads the result back as a C string; UTF-16 output is supported as well per the original convention.
// No window and DM_KBD unset: return as cancel (no popup, no hang). DM_KBD="text": no popup, return that text directly as OK (windowless testing / lockstep comparison).
#include "hle.h"
#include <stddef.h>
#include <unistd.h>
#include "front.h"

enum { ARG_HEADER = 0x24, ARG_SUB = 0xa6, ARG_GUIDE = 0x1a8, ARG_MAXLEN = 0x3ac, ARG_MINLEN = 0x3b0, ARG_UTF8 = 0x3bd,
       ARG_INIT_OFF = 0x3c0, ARG_INIT_LEN = 0x3c4, ARG_WORKBUF = 0x4d0,
       HEADER_N = 65, SUB_N = 129, GUIDE_N = 257 };
#define SWKBD_RESULT_CANCELED 0x29Fu   // swkbd module 159 / description 1: the constant the SDK returns when CloseResult != 0

// UTF-16 (at most n units, stops at 0) → UTF-8, written to out (cap includes the terminating 0), returns the number of bytes written. Half a surrogate pair (a game cut its text
// inside an emoji) becomes U+FFFD: encoded as it is, it is not valid UTF-8, a front end's NSString of the text is nil, and AppKit raises on a nil title or field text, which ended the game
size_t swkbd_u16_to_u8(const uint16_t *s, size_t n, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n && s[i]; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        char b[4]; int k = c < 0x80 ? (b[0] = (char)c, 1) : c < 0x800 ? (b[0] = (char)(0xC0 | c >> 6), b[1] = (char)(0x80 | (c & 63)), 2)
                 : c < 0x10000 ? (b[0] = (char)(0xE0 | c >> 12), b[1] = (char)(0x80 | (c >> 6 & 63)), b[2] = (char)(0x80 | (c & 63)), 3)
                 : (b[0] = (char)(0xF0 | c >> 18), b[1] = (char)(0x80 | (c >> 12 & 63)), b[2] = (char)(0x80 | (c >> 6 & 63)), b[3] = (char)(0x80 | (c & 63)), 4);
        if (o + k + 1 > cap) break;
        memcpy(out + o, b, k); o += k;
    }
    if (cap) out[o] = 0;
    return o;
}
// UTF-8 → UTF-16, at most max_units units (surrogate pairs are not split), written to out (cap units including the terminating 0), returns the unit count
size_t swkbd_u8_to_u16(const char *s, size_t max_units, uint16_t *out, size_t cap) {
    size_t o = 0; const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        uint32_t c; int k = *p < 0x80 ? 1 : *p < 0xE0 ? 2 : *p < 0xF0 ? 3 : 4;
        c = k == 1 ? *p : k == 2 ? *p & 31 : k == 3 ? *p & 15 : *p & 7;
        for (int j = 1; j < k; j++) { if ((p[j] & 0xC0) != 0x80) { k = j; break; } c = c << 6 | (p[j] & 63); }
        size_t need = c >= 0x10000 ? 2 : 1;
        if (o + need > max_units || o + need + 1 > cap) break;
        if (need == 2) { c -= 0x10000; out[o++] = (uint16_t)(0xD800 | c >> 10); out[o++] = (uint16_t)(0xDC00 | (c & 0x3FF)); }
        else out[o++] = (uint16_t)c;
        p += k;
    }
    if (cap) out[o] = 0;
    return o;
}

// Core (called directly by unit tests): decode the display parameters from arg, get the user text through input (returns 1 OK / 0 cancel / -1 no window), write back out per the arg convention
// The game's offline character name rule (original image, judged byte by byte): 2–15 bytes, first and last must be a "letter", '-' and '_' at most one in total, the rest must be letters. The original game only accepts ASCII letters;
// hle_charname.c also lets bytes ≥0x80 through (Chinese names), so the rule becomes: English letters or Chinese characters, at most 15 UTF-8 bytes in total (3 bytes per Chinese character, at most 5).
// While the naming panel is open the front end blocks on the spot by this rule and writes the rule in the dialog. diag.c maintains this flag from UI messages.
int g_swkbd_name_panel;
int g_swkbd_min_chars = -1;     // ≥0 = this input needs at least that many characters (ShowKeyboardArg's minimum length; the applet keeps OK disabled until the text is long enough, so the front end's box keeps itself up until then)
int g_swkbd_numeric_max = -1;   // ≥0 = this input is a quantity box, value = upper limit (set by dm_textinput.c, read by the front end input box, set back to -1 after use)
int (*g_swkbd_unfilter)(void);   // registered by the host (dm_charname_unfilter in hle_charname.c; NULL in unit tests): keyboard requests from the naming panel bypass the game's ASCII typing filter
typedef int (*swkbd_input_fn)(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap);
Result swkbd_show(void *out, const void *arg_, swkbd_input_fn input) {
    const uint8_t *arg = arg_;
    char title[HEADER_N * 3 + 1], sub[SUB_N * 3 + 1], guide[GUIDE_N * 3 + 1], init[501 * 3 + 1] = "", text[1002 * 3 + 1];
    swkbd_u16_to_u8((const uint16_t *)(arg + ARG_HEADER), HEADER_N, title, sizeof title);
    swkbd_u16_to_u8((const uint16_t *)(arg + ARG_SUB), SUB_N, sub, sizeof sub);
    swkbd_u16_to_u8((const uint16_t *)(arg + ARG_GUIDE), GUIDE_N, guide, sizeof guide);
    int32_t maxlen, minlen, ilen, ioff; memcpy(&maxlen, arg + ARG_MAXLEN, 4); memcpy(&minlen, arg + ARG_MINLEN, 4); memcpy(&ilen, arg + ARG_INIT_LEN, 4); memcpy(&ioff, arg + ARG_INIT_OFF, 4);
    const uint8_t *work; memcpy(&work, arg + ARG_WORKBUF, 8);
    if (ilen > 0 && work) swkbd_u16_to_u8((const uint16_t *)(work + ioff), (size_t)ilen, init, sizeof init);

    const char *script = getenv("DM_KBD");
    // The guest clock keeps running while the keyboard is up, as on the Switch: the applet blocks the calling thread and the game's other threads go on in real time. d2r-mobile froze it here
    // (monsters should not attack while the player typed), which left the threads that wait on the clock spinning: Octopath Traveler 0's sound stuttered and the input box lagged on an iPhone
    // (5,035 wakeups a second while the box was up, about 1,800 otherwise; 7,936 on the Mac with the box held 8 s). The iOS input box froze it a second time around its own wait (front_ios.m),
    // which kept the stutter until that went too. The inline keyboard below still freezes it: there the host's input box blocks a game that on hardware keeps running and steps by real time (Monster Hunter Rise)
    // Test switch DM_TEST_SWKBD_HOLD_MS=<ms> (with DM_KBD): the keyboard stays up that long before DM_KBD's text is returned, the way a player types into the input box (for reproducing on the Mac what the game's other threads do meanwhile)
    static int hold = -1; if (hold < 0) { const char *h = getenv("DM_TEST_SWKBD_HOLD_MS"); hold = h ? atoi(h) : 0; }
    if (script && hold > 0) usleep((useconds_t)hold * 1000);
    int r = script ? (snprintf(text, sizeof text, "%s", script), 1) : (g_swkbd_min_chars = minlen > 0 ? minlen : -1, input(title, sub, guide, init, maxlen > 0 ? maxlen : 0, text, sizeof text));
    g_swkbd_numeric_max = -1;   // the numeric box mark applies to this one time only (set by dm_textinput.c before bringing up the keyboard)
    g_swkbd_min_chars = -1;     // the minimum length applies to this one time only
    LOG("swkbd: title '%s' initial '%s' limit %d min %d → %s%s%s", title, init, maxlen, minlen,
        r > 0 ? "OK '" : r == 0 ? "cancel" : "no window, treated as cancel", r > 0 ? text : "", r > 0 ? "'" : "");
    if (r <= 0) return SWKBD_RESULT_CANCELED;
    if (g_swkbd_name_panel && g_swkbd_unfilter && g_swkbd_unfilter()) LOG("swkbd: naming panel -- turned off the game's ASCII input filter on the returned string (Chinese names allowed, see hle_charname.c)");

    uint8_t *buf; uint64_t cap; memcpy(&buf, (uint8_t *)out, 8); memcpy(&cap, (uint8_t *)out + 8, 8);
    if (!buf || !cap) return RES_OK;                         // same as the SDK: if String has no buffer, the text is not read
    memset(buf, 0, cap);
    uint16_t u16[1003]; size_t n = swkbd_u8_to_u16(text, maxlen > 0 ? (size_t)maxlen : 1002, u16, 1003);   // truncate to the character limit (counted in UTF-16 units)
    if (arg[ARG_UTF8]) swkbd_u16_to_u8(u16, n, (char *)buf, cap);   // String's +8 stays the game's capacity: ReadCloseResultAndString only reads it (Pikmin 4's sdk+0x39b81c)
    else memcpy(buf, u16, (n + 1) * 2 <= cap ? n * 2 : (cap / 2 - 1) * 2);
    { const char *lag = getenv("DM_TEST_SWKBD_LAG_MS"); if (lag) usleep((useconds_t)atoi(lag) * 1000); }   // test: slow down "keyboard handed back → the game's thread gets the result" to verify that auto-accept does not jump the gun   // front end path cleanup (dm_cursor.c): auto-accept after the name is typed on the naming page
    return RES_OK;
}

HLE_FORCE_BIG("_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", "software keyboard applet → host native input box (DM_KBD gives the text directly)",
          Result, h_swkbd_Show, void *out, const void *arg) {
    DM_APPLET("software keyboard");
    return swkbd_show(out, arg, front_text_input);
}

// ---------- InlineKeyboard (Super Mario 3D World + Bowser's Fury) ----------
// On hardware Initialize starts a resident keyboard applet (swkbd::detail::InlineKeyboardImpl::Launch -> applet::CreateLibraryApplet); after that Calc collects its results every frame and calls the callbacks the game registered,
// Appear / Disappear / SetInputText / SetCursorPos send requests through applet storage, and GetImage takes the keyboard picture from shared memory. The host has no applet proxy: entering the save select after the character select, Initialize crashed on a null pointer in CreateLibraryApplet.
// Every entry that touches the applet is taken over here. Appear arms one request; the next Calc (on hardware the callbacks are called from Calc too) asks for the text the way ShowKeyboard does
// (DM_KBD, else the front end's input box) and hands it to the game's changed-string and enter callbacks, or calls its cancel callback (no callbacks, no input box, or the player cancelled).
// No picture (GetImage reports none). Monster Hunter Rise names the hunter, the Palico and the Palamute through it; with every Appear counted as a cancel the name box stayed empty for good
// The constructor, GetRequiredWorkBufferSize / GetImageMemoryRequirement / GetRequiredStringBufferSize and InputText::Set are pure computations and keep running in the SDK
typedef void (*ikb_cb0)(void);
// fin_init / released: callbacks the applet makes from Calc once Initialize / UnsetUserWordInfo have finished (Monster Hunter Rise, SDK 11); the host makes them on the next Calc
// The arguments of the changed-string and enter callbacks, as the game reads them (Monster Hunter Rise's callbacks main+0x6fb3910 / main+0x6fb3afc): the text inline, then its length;
// the changed-string one adds three cursor positions. AppearArg: textMaxLength at +0x20 (as libnx's SwkbdAppearArg)
typedef struct { uint16_t str[502]; int32_t length, dic_start, dic_end, cursor; } ikb_str_arg;
_Static_assert(offsetof(ikb_str_arg, length) == 0x3ec && offsetof(ikb_str_arg, cursor) == 0x3f8, "swkbd ChangedStringArg / DecidedEnterArg");
typedef void (*ikb_cb1)(const ikb_str_arg *);
// state: what Calc returns (nn::swkbd::State as Monster Hunter Rise reads it at main+0x6fb3e6c: it finishes an entered name only when Calc returns 1 after a non-zero value):
// 0 until initialization has finished, 1 ready / hidden, 3 shown. The hook used to return nothing, leaving w0 as whatever the host last held
static struct { const void *kb; ikb_cb0 cancel, fin_init, released, finished; ikb_cb1 enter, changed; int pending, fin_init_due, released_due, finished_due, max_len, state; } g_ikb[4];   // finished: called on the Calc after Disappear (the keyboard has closed)
static pthread_mutex_t g_ikb_mu = PTHREAD_MUTEX_INITIALIZER;
static int ikb_slot(const void *kb) {   // the caller holds the lock
    for (int i = 0; i < 4; i++) if (g_ikb[i].kb == kb) return i;
    for (int i = 0; i < 4; i++) if (!g_ikb[i].kb) { g_ikb[i].kb = kb; return i; }
    return -1;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard10InitializeEPv", "inline keyboard: no applet started (the host has no applet proxy), reports success", unsigned, h_ikb_Init, void *kb, void *work) {
    (void)work; pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].fin_init_due = 1; pthread_mutex_unlock(&g_ikb_mu);
    LOG("swkbd: inline keyboard Initialize %p (the host starts no applet; Appear asks for the text the way ShowKeyboard does)%s", kb, i < 0 ? "[RED] registration table full" : "");
    return 1;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard8FinalizeEv", "inline keyboard: no applet started, nothing to close", void, h_ikb_Fin, void *kb) {
    pthread_mutex_lock(&g_ikb_mu); for (int i = 0; i < 4; i++) if (g_ikb[i].kb == kb) memset(&g_ikb[i], 0, sizeof g_ikb[i]); pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboardD1Ev", "inline keyboard destructor: no applet started, only clears the registration", void, h_ikb_Dtor, void *kb) { h_ikb_Fin(kb); }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard24SetDecidedCancelCallbackEPFvvE", "inline keyboard: records the cancel callback", void, h_ikb_SetCancel, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].cancel = fn; pthread_mutex_unlock(&g_ikb_mu);
}
#define IKB_IGNORE_CB(mangled, cname) \
    HLE_FORCE(mangled, "inline keyboard: callbacks are recorded, never called (the keyboard never confirms / edits text / moves the cursor)", void, cname, void *kb, void *fn) { (void)kb; (void)fn; }
IKB_IGNORE_CB("_ZN2nn5swkbd14InlineKeyboard22SetMovedCursorCallbackEPFvPKNS0_14MovedCursorArgEE", h_ikb_SetMoved)
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard23SetDecidedEnterCallbackEPFvPKNS0_15DecidedEnterArgEE", "inline keyboard: records the enter callback", void, h_ikb_SetEnter, void *kb, ikb_cb1 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].enter = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard24SetChangedStringCallbackEPFvPKNS0_16ChangedStringArgEE", "inline keyboard: records the changed-string callback", void, h_ikb_SetChanged, void *kb, ikb_cb1 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].changed = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard27SetFinishedKeyboardCallbackEPFvvE", "inline keyboard: records the finished callback, called on the next Calc after Disappear", void, h_ikb_SetFinished, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].finished = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard6AppearERKNS0_9AppearArgE", "inline keyboard appears: the next Calc asks for the text (DM_KBD or the front end's input box)", void, h_ikb_Appear, void *kb, const void *arg) {
    int32_t max = 0; if (arg) memcpy(&max, (const uint8_t *)arg + 0x20, 4);
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) { g_ikb[i].pending = 1; g_ikb[i].state = 3; g_ikb[i].max_len = max > 0 && max <= 500 ? max : 0; } pthread_mutex_unlock(&g_ikb_mu);
    LOG("swkbd: inline keyboard Appear %p (at most %d characters) → text asked for on the next tick", kb, max);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard9DisappearEv", "inline keyboard hidden: the finished callback follows on the next Calc", void, h_ikb_Disappear, void *kb) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) { g_ikb[i].pending = 0; g_ikb[i].finished_due = 1; if (g_ikb[i].state) g_ikb[i].state = 1; } pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard4CalcEv", "inline keyboard per-frame update: a pending Appear gets the text and the game's callbacks; returns the keyboard state", int, h_ikb_Calc, void *kb) {
    ikb_cb0 fn = NULL, init = NULL, rel = NULL, fin = NULL; ikb_cb1 enter = NULL, changed = NULL; int ask = 0, max = 0;
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb);
    if (i >= 0 && g_ikb[i].fin_init_due) { if (!g_ikb[i].state) g_ikb[i].state = 1; if (g_ikb[i].fin_init) { g_ikb[i].fin_init_due = 0; init = g_ikb[i].fin_init; } }
    if (i >= 0 && g_ikb[i].released_due && g_ikb[i].released) { g_ikb[i].released_due = 0; rel = g_ikb[i].released; }
    if (i >= 0 && g_ikb[i].finished_due) { g_ikb[i].finished_due = 0; fin = g_ikb[i].finished; }
    if (i >= 0 && g_ikb[i].pending) { g_ikb[i].pending = 0; ask = 1; fn = g_ikb[i].cancel; enter = g_ikb[i].enter; changed = g_ikb[i].changed; max = g_ikb[i].max_len; }
    pthread_mutex_unlock(&g_ikb_mu);
    if (init) init();   // guest code, called on the guest thread that called Calc (as on hardware)
    if (rel) rel();
    if (fin) fin();
    if (!ask) return i >= 0 ? g_ikb[i].state : 0;
    char text[502 * 3 + 1]; int r = 0;
    if (enter) {   // as swkbd_show: DM_KBD answers without a box; the guest clock stands still while the box is up
        const char *script = getenv("DM_KBD");
        if (script) { snprintf(text, sizeof text, "%s", script); r = 1; }
        else { guest_clock_freeze_for(2, 1); r = front_text_input("", "", "", "", max, text, sizeof text); guest_clock_freeze_for(2, 0); }
    }
    LOG("swkbd: inline keyboard %p → %s%s%s", kb, r > 0 ? "OK '" : enter ? "cancel" : "no enter callback, cancel", r > 0 ? text : "", r > 0 ? "'" : "");
    pthread_mutex_lock(&g_ikb_mu); if (g_ikb[i].kb == kb) g_ikb[i].state = 1; pthread_mutex_unlock(&g_ikb_mu);   // the keyboard closes once the text is decided or cancelled
    if (r <= 0) { if (fn) fn(); return 1; }
    static ikb_str_arg a; memset(&a, 0, sizeof a);   // one keyboard request at a time; static keeps 1 KB off the guest stack
    size_t n = swkbd_u8_to_u16(text, max > 0 ? (size_t)max : 500, a.str, 502);
    a.length = (int32_t)n; a.cursor = (int32_t)n;
    if (changed) changed(&a);
    enter(&a);
    return 1;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard29SetFinishedInitializeCallbackEPFvvE", "inline keyboard: records the finished-initialize callback, called on the next Calc after Initialize", void, h_ikb_SetFinInit, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].fin_init = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard31SetReleasedUserWordInfoCallbackEPFvvE", "inline keyboard: records the released-user-words callback, called on the next Calc after UnsetUserWordInfo", void, h_ikb_SetReleased, void *kb, ikb_cb0 fn) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].released = fn; pthread_mutex_unlock(&g_ikb_mu);
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard15SetUserWordInfoERKNS0_12UserWordInfoE", "inline keyboard user words (sent through applet storage): the host keeps none", Result, h_ikb_SetWords, void *kb, const void *info) { (void)kb; (void)info; return RES_OK; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard17UnsetUserWordInfoEv", "inline keyboard user words released: the released callback follows on the next Calc", Result, h_ikb_UnsetWords, void *kb) {
    pthread_mutex_lock(&g_ikb_mu); int i = ikb_slot(kb); if (i >= 0) g_ikb[i].released_due = 1; pthread_mutex_unlock(&g_ikb_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard25SetCustomizedDictionariesERKNS0_23CustomizedDictionarySetE", "inline keyboard dictionaries (applet storage): the host keeps none", Result, h_ikb_SetDict, void *kb, const void *d) { (void)kb; (void)d; return RES_OK; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard27UnsetCustomizedDictionariesEv", "inline keyboard dictionaries: none kept", Result, h_ikb_UnsetDict, void *kb) { (void)kb; return RES_OK; }
// Appearance setters (sent to the applet with the next request): the host shows no keyboard, so they are ignored
#define IKB_IGNORE(mangled, cname, ...) HLE_FORCE(mangled, "inline keyboard appearance setting (the host does not show the keyboard, ignored)", void, cname, void *kb, __VA_ARGS__) { (void)kb; }
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard13SetWindowModeENS1_10WindowModeE", h_ikb_SetWinMode, int m)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard14SetFooterAlphaEf", h_ikb_SetFooterA, float a)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard14SetKeytopAlphaEf", h_ikb_SetKeyA, float a)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard14SetKeytopScaleEf", h_ikb_SetKeyScale, float a)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard18SetKeytopTranslateEff", h_ikb_SetKeyMove, float x, float y)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard15SetTouchEnabledEb", h_ikb_SetTouch, unsigned on)
IKB_IGNORE("_ZN2nn5swkbd14InlineKeyboard26SetHardwareKeyboardEnabledEb", h_ikb_SetHwKbd, unsigned on)
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard26IsUsedTouchPointByKeyboardEii", "inline keyboard touch hit test: the keyboard is never shown", unsigned, h_ikb_TouchHit, void *kb, int x, int y) { (void)kb; (void)x; (void)y; return 0; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard12GetMaxHeightEv", "inline keyboard height on screen: 400 of the 720 lines (the keyboard is never shown)", int, h_ikb_MaxH, void *kb) { (void)kb; return 400; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard12SetInputTextERKNS0_9InputTextE", "inline keyboard: set text (the host does not show it, ignored)", void, h_ikb_SetText, void *kb, const void *t) { (void)kb; (void)t; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard12SetCursorPosEi", "inline keyboard: set cursor (the host does not show it, ignored)", void, h_ikb_SetCursor, void *kb, int pos) { (void)kb; (void)pos; }
HLE_FORCE("_ZN2nn5swkbd14InlineKeyboard8GetImageEPvm", "inline keyboard image: none (returns false)", unsigned, h_ikb_GetImage, void *kb, void *buf, size_t n) { (void)kb; (void)buf; (void)n; return 0; }
// The keyboard draws into a 1280 × 720 picture on hardware; Monster Hunter Rise makes three textures of this size for it (a 0 × 0 answer made its texture creation return null, then a null read at main+0x7713044)
HLE_FORCE("_ZNK2nn5swkbd14InlineKeyboard13GetWindowSizeEPiS2_", "inline keyboard window size: 1280 × 720 as on hardware (no picture is ever delivered)", void, h_ikb_WinSize, const void *kb, int *w, int *h) { (void)kb; if (w) *w = 1280; if (h) *h = 720; }

// ---------- ModelessKeyboard and the input method sessions it types into (nn::swkbd::ModelessKeyboard, nn::imf; Street Fighter 6, SDK 20) ----------
// The successor of the inline keyboard. Initialize starts a resident applet as well (ModelessKeyboardImpl::Initialize -> applet::CreateLibraryApplet: a null read, the host has no applet proxy), Calc collects its results,
// but its four callbacks carry nothing but the game's own pointer: {void *user}. The text goes through nn::imf: the game opens a session (ServiceId::Swkbd), passes it its controller, keyboard and touch states every frame
// (PassHidStateSet) and answers its messages, from another thread than Calc's. The game keeps the text itself, as a text field does; the messages edit it. Offsets are bytes of UTF-8. The types, as the game handles
// them (main+0xa239640): 1 asks for the selection (answered with SetSelection), 2 sets it, 3 asks for the text in a range (WriteText), 4 replaces the selection with a text the game fetches (ReadText), 5 begins a composition,
// 6 ends it (the game cuts the text to its limit there; a text over the limit outside a composition is dropped or let through whole), 7 sets the composition's range.
// Here: Appear, then Calc asks the game for its text (3), then the input box comes up with it (DM_KBD answers without one), the answer replaces the whole text as one composition (5 2 4 2 6),
// and the confirmed (or cancelled) callback follows once the game has read every message. As with ShowKeyboard only the caller of Calc blocks while the box is up, and the guest clock runs.
// Not hooked: ReadText with a third integer (its order is not known; no game seen uses it)
typedef struct { uint8_t type, pad[7]; int32_t sel_start, sel_end, text_start, text_end, comp_start, comp_end; } imf_msg;
_Static_assert(offsetof(imf_msg, sel_start) == 8 && offsetof(imf_msg, text_start) == 0x10 && offsetof(imf_msg, comp_end) == 0x1c && sizeof(imf_msg) == 0x20, "nn::imf::Message");
enum { IMF_ASK_SELECTION = 1, IMF_SELECT, IMF_ASK_TEXT, IMF_INSERT, IMF_COMPOSE_BEGIN, IMF_COMPOSE_END, IMF_TEXT_MAX = 2048, IMF_UNIT = 0x800 };
static struct { void *work; imf_msg q[8]; int n, at, drained, answered; char text[IMF_TEXT_MAX + 1], insert[IMF_TEXT_MAX + 1]; int insert_len; } g_imf;   // the newest session; drained: the game has seen the queue empty
enum { MK_NONE, MK_APPEARING, MK_SHOWN, MK_DISAPPEARING, MK_HIDDEN };   // what Calc returns
enum { MK_CB_INIT, MK_CB_FORCED, MK_CB_CONFIRMED, MK_CB_CANCELED, MK_CBS };
enum { MK_IDLE, MK_ASK_TEXT, MK_BOX, MK_TELL };
typedef struct { void *user; } mk_cb_arg;
typedef void (*mk_cb)(const mk_cb_arg *);
static struct { const void *kb; mk_cb cb[MK_CBS]; void *user[MK_CBS]; int state, phase, ticks, ok, init_due; } g_mk;   // one keyboard at a time, as on hardware
static pthread_mutex_t g_mk_mu = PTHREAD_MUTEX_INITIALIZER;   // both of the above; never held in a callback or while the box is up

static void imf_push(imf_msg m) { if (g_imf.n < 8) g_imf.q[g_imf.n++] = m; }
static void imf_begin(void) { g_imf.n = g_imf.at = g_imf.drained = 0; }
HLE_FORCE("_ZN2nn3imf13CreateSessionEPNS0_13SessionHandleERKNS0_9ServiceIdEPvm", "input method session: kept by the host, the modeless keyboard types into it", void, h_imf_Create, void **handle, const void *service, void *work, size_t n) {
    (void)service; (void)n; pthread_mutex_lock(&g_mk_mu); memset(&g_imf, 0, sizeof g_imf); g_imf.work = work; pthread_mutex_unlock(&g_mk_mu);
    if (handle) *handle = work;   // as the SDK's: the handle is the work buffer
}
HLE_FORCE("_ZN2nn3imf13DeleteSessionERKNS0_13SessionHandleE", "input method session closed", void, h_imf_Delete, void *const *handle) {
    pthread_mutex_lock(&g_mk_mu); if (handle && g_imf.work == *handle) memset(&g_imf, 0, sizeof g_imf); pthread_mutex_unlock(&g_mk_mu);
}
HLE_FORCE("_ZN2nn3imf14IsSessionInUseERKNS0_13SessionHandleE", "input method session: messages left to read", unsigned, h_imf_InUse, void *const *handle) {
    pthread_mutex_lock(&g_mk_mu); int r = g_imf.work && g_imf.work == *handle && g_imf.at < g_imf.n; pthread_mutex_unlock(&g_mk_mu); return (unsigned)r;
}
HLE_FORCE("_ZN2nn3imf11ReadMessageEPNS0_7MessageERKNS0_13SessionHandleE", "input method session: the next message of the modeless keyboard's text", unsigned, h_imf_Read, imf_msg *out, void *const *handle) {
    int r = 0; memset(out, 0, sizeof *out);
    pthread_mutex_lock(&g_mk_mu);
    if (g_imf.work && g_imf.work == *handle) { if (g_imf.at < g_imf.n) { *out = g_imf.q[g_imf.at++]; r = 1; } else g_imf.drained = 1; }
    pthread_mutex_unlock(&g_mk_mu);
    return (unsigned)r;
}
HLE_FORCE("_ZN2nn3imf8ReadTextEPciRKNS0_13SessionHandleE", "input method session: the text of an insert message", int, h_imf_ReadText, char *out, int cap, void *const *handle) {
    pthread_mutex_lock(&g_mk_mu);
    int n = g_imf.work && g_imf.work == *handle ? g_imf.insert_len : 0; if (n > cap) n = cap;
    if (n > 0) memcpy(out, g_imf.insert, (size_t)n);
    pthread_mutex_unlock(&g_mk_mu);
    return n > 0 ? n : 0;
}
HLE_FORCE("_ZN2nn3imf9WriteTextERKNS0_13SessionHandleEPKci", "input method session: the game's text, the input box's initial text", int, h_imf_WriteText, void *const *handle, const char *text, int n) {
    pthread_mutex_lock(&g_mk_mu);
    if (n < 0 || !text || !g_imf.work || g_imf.work != *handle) n = 0;
    else {
        int k = n > IMF_TEXT_MAX ? IMF_TEXT_MAX : n;
        while (k < n && k > 0 && ((uint8_t)text[k] & 0xC0) == 0x80) k--;   // not through a character
        memcpy(g_imf.text, text, (size_t)k); g_imf.text[k] = 0; g_imf.answered = 1;
    }
    pthread_mutex_unlock(&g_mk_mu);
    return n;
}
HLE_FORCE("_ZN2nn3imf12SetSelectionERKNS0_13SessionHandleEii", "input method session: the game's selection (the input box edits the whole text)", void, h_imf_SetSelection, void *const *handle, int start, int end) { (void)handle; (void)start; (void)end; }
// A HidStateSet is two units: the current states, then room for the filtered ones, which the SDK copies over the first and clears. The box takes no input from the game's controllers, so nothing is filtered out
HLE_FORCE("_ZN2nn3imf15PassHidStateSetEPNS0_11HidStateSetERKNS0_13SessionHandleERKS1_", "input method session: controller, keyboard and touch states go through unchanged", void, h_imf_PassHid, uint8_t *out, void *const *handle, const uint8_t *in) {
    (void)handle; if (!out) return;
    if (out != in) memcpy(out, in, IMF_UNIT);
    memset(out + IMF_UNIT, 0, IMF_UNIT);
}
#define IMF_IGNORE(mangled, cname, ...) HLE_FORCE(mangled, "input method session: no composition, user words or dictionaries on the host", void, cname, void *const *handle, __VA_ARGS__) { (void)handle; }
IMF_IGNORE("_ZN2nn3imf20TerminateCompositionERKNS0_13SessionHandleE", h_imf_EndCompose, int unused)
IMF_IGNORE("_ZN2nn3imf15EnableUserWordsERKNS0_13SessionHandleEi", h_imf_WordsOn, int n)
IMF_IGNORE("_ZN2nn3imf16DisableUserWordsERKNS0_13SessionHandleE", h_imf_WordsOff, int unused)
IMF_IGNORE("_ZN2nn3imf12SetUserWordsERKNS0_13SessionHandleEPKNS0_8UserWordEi", h_imf_SetWords, const void *w, int n)
IMF_IGNORE("_ZN2nn3imf28EnableAdditionalDictionariesERKNS0_13SessionHandleEm", h_imf_DictsOn, uint64_t n)
IMF_IGNORE("_ZN2nn3imf29DisableAdditionalDictionariesERKNS0_13SessionHandleE", h_imf_DictsOff, int unused)

HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard10InitializeEPvm", "modeless keyboard: no applet started (the host has no applet proxy), reports success", unsigned, h_mk_Init, void *kb, void *work, size_t n) {
    (void)n; if (!work) return 0;
    pthread_mutex_lock(&g_mk_mu); int had = g_mk.kb == kb; const void *other = had ? NULL : g_mk.kb;
    if (!had) { memset(&g_mk, 0, sizeof g_mk); g_mk.kb = kb; g_mk.init_due = 1; }
    pthread_mutex_unlock(&g_mk_mu);
    if (other) LOG("[RED] swkbd: modeless keyboard %p starts while %p is open: the host keeps the new one", kb, other);
    return !had;
}
static void mk_close(const void *kb) { pthread_mutex_lock(&g_mk_mu); if (g_mk.kb == kb) memset(&g_mk, 0, sizeof g_mk); pthread_mutex_unlock(&g_mk_mu); }
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard8FinalizeEv", "modeless keyboard: no applet started, nothing to close", void, h_mk_Fin, void *kb) { mk_close(kb); }
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboardD1Ev", "modeless keyboard destructor: no applet started, only clears the registration", void, h_mk_Dtor, void *kb) { mk_close(kb); }
static void mk_set(const void *kb, int which, mk_cb fn, void *user) {
    pthread_mutex_lock(&g_mk_mu); if (g_mk.kb == kb) { g_mk.cb[which] = fn; g_mk.user[which] = user; } pthread_mutex_unlock(&g_mk_mu);
}
#define MK_SET(mangled, cname, which) HLE_FORCE(mangled, "modeless keyboard: records the callback, called from Calc", void, cname, void *kb, mk_cb fn, void *user) { mk_set(kb, which, fn, user); }
MK_SET("_ZN2nn5swkbd16ModelessKeyboard22SetInitializedCallbackEPFvPKNS0_14InitializedArgEEPv", h_mk_SetInit, MK_CB_INIT)
MK_SET("_ZN2nn5swkbd16ModelessKeyboard25SetForcedFinalizeCallbackEPFvPKNS0_17ForcedFinalizeArgEEPv", h_mk_SetForced, MK_CB_FORCED)   // never called: no applet that could exit on its own
MK_SET("_ZN2nn5swkbd16ModelessKeyboard25SetEntryConfirmedCallbackEPFvPKNS0_17EntryConfirmedArgEEPv", h_mk_SetConfirmed, MK_CB_CONFIRMED)
MK_SET("_ZN2nn5swkbd16ModelessKeyboard24SetEntryCanceledCallbackEPFvPKNS0_16EntryCanceledArgEEPv", h_mk_SetCanceled, MK_CB_CANCELED)
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard6AppearERKNS0_19ModelessKeyboardArgE", "modeless keyboard appears: the next Calc calls ask for the text", unsigned, h_mk_Appear, void *kb, const void *arg) {
    (void)arg; pthread_mutex_lock(&g_mk_mu); int r = g_mk.kb == kb && g_mk.state == MK_HIDDEN; if (r) g_mk.state = MK_APPEARING; pthread_mutex_unlock(&g_mk_mu);
    return (unsigned)r;
}
HLE_FORCE("_ZN2nn5swkbd16ModelessKeyboard9DisappearEv", "modeless keyboard hidden on the next Calc", unsigned, h_mk_Disappear, void *kb) {
    pthread_mutex_lock(&g_mk_mu); int r = g_mk.kb == kb && g_mk.state == MK_SHOWN; if (r) g_mk.state = MK_DISAPPEARING; pthread_mutex_unlock(&g_mk_mu);
    return (unsigned)r;
}
int swkbd_modeless_calc(const void *kb, swkbd_input_fn input) {
    char text[IMF_TEXT_MAX + 1]; text[0] = 0; int box = 0, call = -1, late = 0; mk_cb fn = NULL; mk_cb_arg a = {0};
    pthread_mutex_lock(&g_mk_mu);
    if (g_mk.kb != kb) { pthread_mutex_unlock(&g_mk_mu); return MK_NONE; }
    if (g_mk.init_due) { g_mk.init_due = 0; g_mk.state = MK_HIDDEN; call = MK_CB_INIT; }
    else if (g_mk.state == MK_APPEARING) {
        g_mk.state = MK_SHOWN; g_mk.phase = MK_ASK_TEXT; g_mk.ticks = 0;
        imf_begin(); g_imf.answered = 0; g_imf.text[0] = 0; imf_push((imf_msg){.type = IMF_ASK_TEXT, .text_end = IMF_TEXT_MAX});
    }
    else if (g_mk.state == MK_DISAPPEARING) { g_mk.state = MK_HIDDEN; g_mk.phase = MK_IDLE; }
    else if (g_mk.state == MK_SHOWN && g_mk.phase == MK_ASK_TEXT && (g_imf.answered || !g_imf.work || ++g_mk.ticks > 100)) { g_mk.phase = MK_BOX; box = 1; snprintf(text, sizeof text, "%s", g_imf.text); }
    else if (g_mk.state == MK_SHOWN && g_mk.phase == MK_TELL && (g_imf.drained || !g_imf.work || (late = ++g_mk.ticks > 300))) { g_mk.phase = MK_IDLE; call = g_mk.ok ? MK_CB_CONFIRMED : MK_CB_CANCELED; }
    if (call >= 0) { fn = g_mk.cb[call]; a.user = g_mk.user[call]; }
    pthread_mutex_unlock(&g_mk_mu);
    if (late) LOG("[RED] swkbd: modeless keyboard %p: the game did not read the text's messages; the keyboard closes without them", kb);
    if (box) {
        char out[IMF_TEXT_MAX + 1]; const char *script = getenv("DM_KBD");
        int r = script ? (snprintf(out, sizeof out, "%s", script), 1) : input("", "", "", text, 0, out, sizeof out);
        LOG("swkbd: modeless keyboard %p initial '%s' → %s%s%s", kb, text, r > 0 ? "OK '" : "cancel", r > 0 ? out : "", r > 0 ? "'" : "");
        pthread_mutex_lock(&g_mk_mu);
        if (g_mk.kb == kb && g_mk.state == MK_SHOWN && g_mk.phase == MK_BOX) {   // still up: another thread may have closed it meanwhile
            g_mk.phase = MK_TELL; g_mk.ticks = 0; g_mk.ok = r > 0; imf_begin();
            if (r > 0) {
                int n = g_imf.insert_len = (int)strlen(out), old = (int)strlen(g_imf.text); memcpy(g_imf.insert, out, (size_t)n);
                imf_push((imf_msg){.type = IMF_COMPOSE_BEGIN});
                imf_push((imf_msg){.type = IMF_SELECT, .sel_end = old});
                imf_push((imf_msg){.type = IMF_INSERT, .text_end = n});
                imf_push((imf_msg){.type = IMF_SELECT, .sel_start = n, .sel_end = n});
                imf_push((imf_msg){.type = IMF_COMPOSE_END});
            }
        }
        pthread_mutex_unlock(&g_mk_mu);
    }
    if (fn) fn(&a);   // guest code, on the guest thread that called Calc (as on hardware); it calls Disappear
    pthread_mutex_lock(&g_mk_mu); int st = g_mk.kb == kb ? g_mk.state : MK_NONE; pthread_mutex_unlock(&g_mk_mu);
    return st;
}
HLE_FORCE_BIG("_ZN2nn5swkbd16ModelessKeyboard4CalcEv", "modeless keyboard update: the input box, the text's messages and the game's callbacks; returns the keyboard state", int, h_mk_Calc, void *kb) { return swkbd_modeless_calc(kb, front_text_input); }
