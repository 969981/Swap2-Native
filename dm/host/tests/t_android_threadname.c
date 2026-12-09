// thread_name_cut (dm/host/plat/thread_name.h): a thread's name cut to the kernel's 15 bytes at a UTF-8 character, never leaving bytes that are not well-formed
// Modified UTF-8 (CheckJNI aborted the process on such a name: the Redmi Note 12 Pro+, MediaTek's boost framework reading the threads' names)
#include "plat/thread_name.h"
#include <stdio.h>
#include <stdlib.h>

static int fails;
static void eq(const char *in, const char *want) {
    char b[16]; size_t n = thread_name_cut(b, sizeof b, in);
    if (strcmp(b, want) || n != strlen(want)) { printf("FAIL %s: got \"%s\" (%zu), want \"%s\"\n", in, b, n, want); fails++; }
}
// 1 when s is well-formed UTF-8 of one- to three-byte forms with no overlong form or surrogate (what CheckJNI's Modified UTF-8 check takes, NUL aside)
static int valid(const char *p) {
    const unsigned char *s = (const unsigned char *)p;
    while (*s) {
        unsigned c = *s, n = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : 0;
        if (!n) return 0;
        for (unsigned k = 1; k < n; k++) if ((s[k] & 0xc0) != 0x80) return 0;
        if (n == 2 && c < 0xc2) return 0;
        if (n == 3 && ((c == 0xe0 && s[1] < 0xa0) || (c == 0xed && s[1] >= 0xa0))) return 0;
        s += n;
    }
    return 1;
}

int main(void) {
    eq("vk-prewarm", "vk-prewarm");
    eq("0x1001 main thread", "0x1001 main thr");   // ASCII: 15 bytes, as snprintf cut it before
    // The name that aborted the game: "0x1066 " and two characters (13 bytes) fit, the third (3 bytes) would end at byte 16
    eq("0x1066 \xE3\x83\xA0\xE3\x83\xBC\xE3\x83\x93\xE3\x83\xBC\xE5\x85\xA5\xE5\x8A\x9B\xE8\xAA\xAD\xE8\xBE\xBC", "0x1066 \xE3\x83\xA0\xE3\x83\xBC");
    eq("0x10 \xE3\x83\xA0\xE3\x83\xBC\xE3\x83\x93\xE3\x83\xBC", "0x10 \xE3\x83\xA0\xE3\x83\xBC\xE3\x83\x93");   // three characters fit exactly (14 bytes), the fourth does not
    eq("ab\xC3\xA9", "ab\xC3\xA9");                // a two-byte character
    eq("a\x80" "b", "a?b");                        // a stray continuation byte
    eq("a\xE3\x83" "b", "a?" "?b");                // a truncated sequence: each byte of it
    eq("a\xC0\xAF", "a??");                        // an overlong form
    eq("a\xED\xA0\x80" "b", "a???b");              // a surrogate
    eq("x\xF0\x9F\x98\x80" "y", "x????y");         // a four-byte form (not Modified UTF-8)
    eq("", "");
    eq(NULL, "");
    // Every two-byte prefix of a long name of mixed widths, cut and checked
    unsigned char buf[64]; unsigned long seed = 1; int checked = 0;
    for (int round = 0; round < 200000; round++) {
        int len = 0;
        while (len < 40) { seed = seed * 6364136223846793005ul + 1442695040888963407ul; buf[len++] = (unsigned char)(seed >> 33); }
        buf[len] = 0;
        char b[16]; size_t n = thread_name_cut(b, sizeof b, (const char *)buf);
        if (n > 15 || strlen(b) != n || !valid(b)) { printf("FAIL random round %d: \"%s\"\n", round, b); fails++; break; }
        checked++;
    }
    if (fails) return 1;
    printf("ok (%d random names)\n", checked);
    return 0;
}
