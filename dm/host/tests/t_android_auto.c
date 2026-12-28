// Which drivers are "Qualcomm before 512.800" (dm/gfx/vk_android/vka_auto.h vka_qcom_old: the prewarm's default, the dynamic state filter's, DM_VK_DESC_LOCK in
// vka_dev.c): driverID 8 and 512.x below 512.800 only, never 891.x, Turnip or another driver with the same version number (Peanuts Native 6ea3acb0, MIT); and which are
// "PanVK on a Valhall v9 Mali" (vka_panvk_v9: no graphics pipeline libraries by default), and which lose small buffer fills (vka_qcom_fill_lost)
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_auto.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    CHECK(vka_qcom_old(VKA_DRV_QCOM, 0x802a4000u), "512.676.0 (Adreno 740) is old");
    CHECK(vka_qcom_old(VKA_DRV_QCOM, 512u << 22 | 676u << 12 | 53u), "512.676.53 is old");
    CHECK(vka_qcom_old(VKA_DRV_QCOM, 0x802fa029u), "512.762.41 (Snapdragon 8 Gen 3) is old");
    CHECK(vka_qcom_old(VKA_DRV_QCOM, 512u << 22 | 799u << 12 | 0xfffu), "512.799.4095 is old");
    CHECK(vka_qcom_old(VKA_DRV_QCOM, 512u << 22), "512.0.0 is old");
    CHECK(!vka_qcom_old(VKA_DRV_QCOM, 512u << 22 | 800u << 12), "512.800.0 is not");
    CHECK(!vka_qcom_old(VKA_DRV_QCOM, 512u << 22 | 863u << 12 | 7u), "512.863.7 is not");
    CHECK(!vka_qcom_old(VKA_DRV_QCOM, 512u << 22 | 1023u << 12), "512.1023 is not");
    CHECK(!vka_qcom_old(VKA_DRV_QCOM, 891u << 22 | 14u << 12) && !vka_qcom_old(VKA_DRV_QCOM, 891u << 22 | 17u << 12), "891.14 / 891.17 (the POCO's) are not");
    CHECK(!vka_qcom_old(VKA_DRV_QCOM, 511u << 22 | 676u << 12) && !vka_qcom_old(VKA_DRV_QCOM, 513u << 22 | 676u << 12) && !vka_qcom_old(VKA_DRV_QCOM, 842u << 22 | 8u << 12), "another major is not");
    CHECK(!vka_qcom_old(VKA_DRV_TURNIP, 0x802a4000u) && !vka_qcom_old(9, 0x802a4000u) && !vka_qcom_old(0, 0x802a4000u), "another driver with the same version number is not");
    CHECK(!vka_qcom_old(VKA_DRV_TURNIP, 0x06802063u), "a Turnip version is not");
    CHECK(!vka_qcom_old(VKA_DRV_QCOM, 0x8037b00eu) && !vka_qcom_old(VKA_DRV_QCOM, 0x8037b011u), "891.14 / 891.17 as they report themselves (512.891.x) are not");
    CHECK(vka_qcom_fill_lost(VKA_DRV_QCOM, 0x8032004bu) && vka_qcom_fill_lost(VKA_DRV_QCOM, 0x802a4000u) && vka_qcom_fill_lost(VKA_DRV_QCOM, 512u << 22 | 890u << 12), "fills as updates: 512.800.75 (the POCO's) and what comes before 512.891");
    CHECK(!vka_qcom_fill_lost(VKA_DRV_QCOM, 0x8037b00eu) && !vka_qcom_fill_lost(VKA_DRV_QCOM, 0x8037b011u) && !vka_qcom_fill_lost(VKA_DRV_QCOM, 842u << 22 | 8u << 12), "512.891.14 and 512.891.17 write every fill, and a later major is taken to");
    CHECK(!vka_qcom_fill_lost(VKA_DRV_TURNIP, 0x06863063u) && !vka_qcom_fill_lost(VKA_DRV_PANVK, 0x8032004bu), "another driver writes every fill");
    char b[32];
    vka_qcom_version(0x802fa029u, b, sizeof b);
    CHECK(!strcmp(b, "512.762.41"), "version as written: %s", b);
    vka_qcom_version(512u << 22 | 676u << 12 | 53u, b, sizeof b);
    CHECK(!strcmp(b, "512.676.53"), "version as written: %s", b);
    vka_qcom_version(0x8037b011u, b, sizeof b);
    CHECK(!strcmp(b, "512.891.17"), "version as written: %s", b);
    CHECK(vka_panvk_v9(VKA_DRV_PANVK, 0x92041010u), "a Mali-G68 with PanVK");
    CHECK(vka_panvk_v9(VKA_DRV_PANVK, 0x90910010u) && vka_panvk_v9(VKA_DRV_PANVK, 0x90000000u), "other v9 GPU IDs with PanVK");
    CHECK(!vka_panvk_v9(9, 0x92041010u), "the same Mali with Arm's own driver is not");
    CHECK(!vka_panvk_v9(VKA_DRV_PANVK, 0x72120000u) && !vka_panvk_v9(VKA_DRV_PANVK, 0xa8670000u) && !vka_panvk_v9(VKA_DRV_PANVK, 0xc8700000u), "Bifrost v7 and v10 / v12 with PanVK are not");
    CHECK(!vka_panvk_v9(VKA_DRV_TURNIP, 0x92041010u) && !vka_panvk_v9(VKA_DRV_QCOM, 0x92041010u), "another driver is not");
    if (fails) { printf("t_android_auto: %d failed\n", fails); return 1; }
    printf("t_android_auto: ok\n");
    return 0;
}
