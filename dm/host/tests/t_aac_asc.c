// aac_asc.h: how many samples an AAC packet gives, named SBR (object type 5 or 29) or implicit (the track's rate twice the core's)
#include <stdio.h>
#include "../aac_asc.h"
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
int main(void) {
    const uint8_t lc24[2] = {0x13, 0x10};   // AAC-LC, 24000 Hz core (index 6), 2 channels
    const uint8_t lc48[2] = {0x11, 0x90};   // AAC-LC, 48000 Hz (index 3), 2 channels
    const uint8_t he[2] = {0x2b, 0x10};     // object type 5 (SBR named)
    CHECK(aac_packet_samples(48000, lc24, 2) == 2048, "implicit SBR: a 48 kHz track of a 24 kHz core");
    CHECK(aac_packet_samples(24000, lc24, 2) == 1024, "the core's own rate: AAC-LC");
    CHECK(aac_packet_samples(48000, lc48, 2) == 1024, "plain AAC-LC");
    CHECK(aac_packet_samples(0, lc24, 2) == 1024, "no track rate: AAC-LC");
    CHECK(aac_packet_samples(44100, he, 2) == 2048, "SBR named by the object type");
    CHECK(aac_packet_samples(48000, NULL, 0) == 1024, "no configuration");
    uint8_t a[5] = {0x13, 0x10};
    CHECK(aac_asc_name_sbr(a, 2, 48000) == 5 && a[2] == 0x56 && a[3] == 0xe5 && a[4] == (0x80 | 3 << 3), "the extension names SBR at 48 kHz");
    printf(fails ? "t_aac_asc: %d FAILED\n" : "t_aac_asc: OK\n", fails); return fails != 0;
}
