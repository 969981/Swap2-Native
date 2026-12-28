// Driver rules of the Vulkan replay (Android) that depend only on what the driver reports, never on its name (Peanuts Native 6ea3acb0, MIT; there this header also
// holds the [auto] rule table, which this tree does not have). Header-only: tested by dm/host/tests/t_android_auto.c
#ifndef VKA_AUTO_H
#define VKA_AUTO_H
#include <stdio.h>

enum { VKA_DRV_QCOM = 8, VKA_DRV_TURNIP = 18, VKA_DRV_PANVK = 20 };   // VK_DRIVER_ID_QUALCOMM_PROPRIETARY, VK_DRIVER_ID_MESA_TURNIP, VK_DRIVER_ID_MESA_PANVK

// Qualcomm's own driver before 512.800: driverID 8 and a driverVersion of 512.x with x below 800. Qualcomm packs the version as major << 22 | minor << 12 | patch
// (0x802a4000 = 512.676.0 on an Adreno 740, 0x802fa029 = 512.762.41 on a Snapdragon 8 Gen 3; the driver called 891.17 reports 512.891.17, 0x8037b011); another major or
// another driver ID never counts. Read by the prewarm's default (vka_pso.c qcom_old), the dynamic state filter's (vka_draw.c dyn_filter_default) and the descriptor lock
// (vka_dev.c)
static inline int vka_qcom_old(int driver_id, unsigned driver_version) {
    return driver_id == VKA_DRV_QCOM && (driver_version >> 22) == 512 && (driver_version >> 12 & 0x3ff) < 800;
}
// The same version as Qualcomm writes it (512.676.53), for the log
static inline void vka_qcom_version(unsigned driver_version, char *b, size_t n) {
    snprintf(b, n, "%u.%u.%u", driver_version >> 22, driver_version >> 12 & 0x3ff, driver_version & 0xfff);
}
// Qualcomm's own driver before 512.891 writes nothing for a vkCmdFillBuffer below 64 KiB at a multiple of 64 KiB in its buffer (measured on 512.800.75, an Adreno 830; 512.891.14
// and 512.891.17 on the same phone write them all): vka_dev.c fill_install writes those with vkCmdUpdateBuffer there; docs/reference/rendering.md "Small buffer fills lost on Qualcomm's driver before 512.891"
static inline int vka_qcom_fill_lost(int driver_id, unsigned driver_version) { return driver_id == VKA_DRV_QCOM && driver_version < (512u << 22 | 891u << 12); }
// PanVK on a Valhall v9 Mali (G57, G68, G77, G78). The device ID is the GPU ID (0x92041010 on a G68), whose top 4 bits are the architecture. A pixel shader that this
// driver compiles without its vertex shader reads every input as zero, so graphics pipeline libraries are off there (vka_dev.c; docs/reference/rendering.md "Pixel shader
// inputs are zero in pipelines linked from libraries"). Other architectures take other paths of the driver, which set those inputs up
static inline int vka_panvk_v9(int driver_id, unsigned device_id) { return driver_id == VKA_DRV_PANVK && device_id >> 28 == 9; }
#endif
