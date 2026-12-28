package dev.nxnative.android;

import java.io.File;

/** ShaderLayer on the JVM: {@code look <layer> <version>} prints "pending <keys> built <n> settled <n>"; {@code playable <pack> <version>}; {@code rules} checks the build's rules. Run by test_android_layer.py */
public final class ShaderLayerJvmTest {
    private static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }

    public static void main(String[] a) {
        switch (a[0]) {
            case "look": {
                ShaderLayer.State s = ShaderLayer.look(new File(a[1]), a[2]);
                System.out.println("pending " + String.join(",", s.pending) + " built " + s.built + " settled " + s.settled);
                break;
            }
            case "playable": System.out.println(ShaderLayer.playable(new File(a[1]), a[2])); break;
            default: {
                long gib = 1L << 30;
                check(ShaderLayer.quota(0, 100 * gib, 0) == 2 * gib, "at least 2 GiB");
                check(ShaderLayer.quota(3 * gib, 100 * gib, gib) == gib / 2 * 9, "room for a whole layer of a large library");
                check(ShaderLayer.quota(gib, gib / 2, 0) == gib / 2, "1 GiB stays free");
                check(ShaderLayer.quota(0, gib / 2, 0) == 0, "no room at all");
                check(ShaderLayer.batteryLow(14, false) && !ShaderLayer.batteryLow(14, true) && !ShaderLayer.batteryLow(15, false) && !ShaderLayer.batteryLow(-1, false), "battery");
                check(ShaderLayer.workers(8, 0, 10) == 2 && ShaderLayer.workers(8, 0, 150) == 3 && ShaderLayer.workers(8, 1, 500) == 1 && ShaderLayer.workers(4, 0, 500) == 1, "workers");
                System.out.println("rules ok");
            }
        }
    }
}
