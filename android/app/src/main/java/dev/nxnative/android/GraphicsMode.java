package dev.nxnative.android;

/**
 * The Upscaler choice (Advanced graphics, the in-game panel), shared by the launcher and live controls: one choice the host applies wherever the game scales its picture.
 * Original keeps the game's own path (agl's NDSR network; for NVN2's DLSS the host's default stand-in, Snapdragon GSR2). FSR 1, SGSR 2 and FSR 3.1 name what runs in the
 * DLSS slot (DM_VK_DLSS 2, 3, 4: vka_exec.c dlss_eval); in the NDSR slot SGSR 2 is DM_VK_NDSR=gsr2 (temporal where the build's camera is known, EASU elsewhere) and FSR 3.1,
 * which needs the game's motion vectors, falls to FSR 1 EASU (DM_VK_NDSR=fsr); a picture smaller than the window gets FSR 1 at the present with any of the three
 * (DM_VK_FSR). S2NSR (S2nsr: our network on the Snapdragon NPU, DM_VK_NDSR=s2nsr) has a DLSS mode too (DM_VK_DLSS=5;
 * GSR2 there until its network is ready, or in a game whose NDSR slot has it).
 * Use this host's named NDSR modes, not upstream's numeric order.
 */
final class GraphicsMode {
    static final String[] VALUES = {"net", "fsr", "gsr2", "fsr3", "s2nsr"};
    /** Sharpness steps (off, softer, soft, default, strongest) as FSR 1's RCAS stops (DM_VK_FSR_SHARP; below 0 = off), the value the settings keep */
    static final float[] SHARPS = {-1f, 1f, .5f, .25f, 0f};
    /** The same steps for the DLSS stand-ins' RCAS (DM_VK_DLSS_SHARP, 0..100, the host's default 15) and FSR 3.1's (DM_VK_FSR3_SHARP, 0..1, default 0.5) */
    private static final int[] DLSS_SHARPS = {0, 5, 10, 15, 30};
    private static final float[] FSR3_SHARPS = {0f, .2f, .35f, .5f, .8f};

    /** A kept choice's index; the earlier "nearest" and "bilinear" (the present's filters, no upscaler) are Original now */
    static int index(String mode) {
        for (int i = 0; i < VALUES.length; i++) if (VALUES[i].equals(mode)) return i;
        return 0;
    }

    /** The nearest sharpness step of a kept value */
    static int sharpIndex(float sharp) {
        int best = 3;
        for (int i = 0; i < SHARPS.length; i++) if (Math.abs(SHARPS[i] - sharp) < Math.abs(SHARPS[best] - sharp)) best = i;
        return best;
    }

    /**
     * The Scaling filter (Image): how the present enlarges the finished picture (scene and HUD) to the screen when Game resolution is smaller than it
     * (DM_VK_PRESENT_FILTER, live: dm/gfx/vk_android/vka_present.c present_filter). "auto", the default, passes nothing: the Upscaler's lines decide as before (FSR 1 with
     * an upscaler, bilinear with Original). The others name the filter and win over the Upscaler's DM_VK_FSR
     */
    static final String[] FILTERS = {"auto", "nearest", "bilinear", "bicubic", "fsr1"};

    /** A kept filter's index; anything else is auto */
    static int filterIndex(String f) {
        for (int i = 0; i < FILTERS.length; i++) if (FILTERS[i].equals(f)) return i;
        return 0;
    }

    /** The filter's value for the host: empty for auto (a live "env DM_VK_PRESENT_FILTER=" line clears it) */
    static String filterValue(String f) { int i = filterIndex(f); return i == 0 ? "" : FILTERS[i]; }

    /**
     * Whether a picture of Game resolution size ("1920x1080") is enlarged on a screen of long x short pixels: fitted, when it is smaller in both directions; stretched,
     * in either. null: not known ("original", the game's own size, or not a size)
     */
    static Boolean scaledUp(String size, int longSide, int shortSide, boolean stretch) {
        int x = size == null ? -1 : size.indexOf('x');
        if (x <= 0 || longSide <= 0 || shortSide <= 0) return null;
        int w, h;
        try { w = Integer.parseInt(size.substring(0, x)); h = Integer.parseInt(size.substring(x + 1)); } catch (NumberFormatException e) { return null; }
        if (w <= 0 || h <= 0) return null;
        return stretch ? w < longSide || h < shortSide : w < longSide && h < shortSide;
    }

    static String[] lines(String mode, float sharp) {
        int m = index(mode), s = sharpIndex(sharp);
        String ndsr = m == 0 ? "net" : m == 2 ? "gsr2" : m == 4 ? "s2nsr" : "fsr";
        int dlss = m == 1 ? 2 : m == 3 ? 4 : m == 4 ? 5 : 3;
        return new String[] {"DM_VK_NDSR=" + ndsr, "DM_VK_FSR=" + (m == 0 ? 0 : 1), "DM_VK_FSR_SHARP=" + SHARPS[s], "DM_VK_PRESENT_NEAREST=0",
                "DM_VK_DLSS=" + dlss, "DM_VK_DLSS_SHARP=" + DLSS_SHARPS[s], "DM_VK_FSR3_SHARP=" + FSR3_SHARPS[s]};
    }
}
