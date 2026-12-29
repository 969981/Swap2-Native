// How long a pool's give-back waits for a fence (dm/gfx/vk_android/vka_backwait.h): while the replay thread still works towards it, no longer once the GPU has it or nothing
// moves. Build: clang -I.. t_android_backwait.c
#include "../../gfx/vk_android/vka_backwait.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c) do { if (!(c)) { printf("t_android_backwait: line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
int main(void) {
    vkbw_t w = vkbw_begin(100, 5, 9);                 // the replay is behind: it goes on while it moves
    for (uint64_t k = 1; k <= 20; k++) CHECK(vkbw_again(&w, 100 + k, 0, 5, 9, 0));
    CHECK(!vkbw_again(&w, 120, 0, 5, 9, 0));             // nothing moved in a whole try: as before
    w = vkbw_begin(100, 5, 9); CHECK(!vkbw_again(&w, 100, 0, 5, 9, 0));   // stuck from the start: one try, as before
    w = vkbw_begin(100, 5, 9);                        // inside one compile longer than a try: it goes on, and ends once the compile is over and nothing follows
    for (int k = 0; k < 3; k++) CHECK(vkbw_again(&w, 100, 1, 5, 9, 0));
    CHECK(!vkbw_again(&w, 100, 0, 5, 9, 0));
    w = vkbw_begin(100, 9, 9); CHECK(!vkbw_again(&w, 200, 0, 12, 9, 0));  // the GPU had it all along: a hang, whatever the replay does
    w = vkbw_begin(100, 5, 9);
    CHECK(vkbw_again(&w, 100, 0, 9, 9, 0));              // handed over during the try: the GPU gets a whole one
    CHECK(!vkbw_again(&w, 300, 0, 11, 9, 0));            // and only one
    w = vkbw_begin(100, 5, 9); CHECK(!vkbw_again(&w, 200, 0, 6, 9, 1));   // a declared hang ends it
    w = vkbw_begin(100, 9, 9); CHECK(!vkbw_again(&w, 100, 1, 9, 9, 0));   // nor does a compile excuse a GPU that has had the work
    printf("t_android_backwait: ok\n"); return 0;
}
