// A thread's name for the kernel (Android, plat_android.c plat_thread_set_name). The kernel keeps 15 bytes of it (comm). A guest's name is UTF-8 (Zelda: Ocarina of
// Time's movie reader is "\xE3\x83\xA0\xE3\x83\xBC\xE3\x83\x93..." ("movie input reader" in Japanese, 24 bytes), named "0x1066 <it>" here), and a cut inside a character leaves comm invalid UTF-8. Java code that reads the
// process's threads then makes a string of it: MediaTek's boost framework runs in the app's process and, on a scroll gesture over the on-screen controls, reads every
// thread's name through Process.readProcFile, and CheckJNI (the test app is debuggable) aborts the process: "input is not valid Modified UTF-8: illegal continuation
// byte 0xa" (Redmi Note 12 Pro+, 2026-12-07). So the name is cut at a character boundary, and what is not a well-formed sequence of up to three bytes becomes '?'
// (four-byte forms are not Modified UTF-8, which JNI takes)
#pragma once
#include <stddef.h>
#include <string.h>

// dst (cap bytes, at least 1) gets name made valid as above, cut to cap - 1 bytes at most; returns its length
static inline size_t thread_name_cut(char *dst, size_t cap, const char *name) {
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)(name ? name : "");
    while (*s && o + 1 < cap) {
        unsigned c = *s, n = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : 0, k = 1;
        while (k < n && (s[k] & 0xc0) == 0x80) k++;
        if (!n || k < n || (n == 2 && c < 0xc2) || (n == 3 && ((c == 0xe0 && s[1] < 0xa0) || (c == 0xed && s[1] >= 0xa0)))) {   // a stray or truncated byte, an overlong form, a surrogate
            dst[o++] = '?'; s++; continue;
        }
        if (o + n > cap - 1) break;   // the character does not fit: the name ends before it
        memcpy(dst + o, s, n); o += n; s += n;
    }
    dst[o] = 0;
    return o;
}
