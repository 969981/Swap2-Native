package dev.nxnative.android;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;
import java.util.HashSet;
import java.util.Set;
import java.util.TreeSet;
import java.util.regex.Pattern;

/**
 * The shaders made while the game runs (docs/reference/shaders.md "Shaders made while the game runs"; the layer and its folder's layout are Banana Native's, MIT):
 * &lt;pack&gt;/shaders/layer holds req/&lt;key&gt;.ctl + .code (written by the host for each shader the library lacks, and by a quick preparation for the profile's
 * shader_first.tsv) and lib/v-&lt;DMSH_VK_CHAIN&gt;/ (dmsh_vk.lib, built.tsv, built_pairs.tsv: dm/gfx/tools/shader_layer.py), which the host maps as it grows.
 * This class reads that folder and holds the build's rules (storage, battery, heat). No Android classes: the JVM test runs it (dm/tools/tests/test_android_layer.py).
 */
final class ShaderLayer {
    private ShaderLayer() {}

    static File dir(File packDir) { return new File(packDir, "shaders/layer"); }
    static File versionDir(File layer, String version) { return new File(layer, "lib/v-" + version); }

    /** The mark a quick preparation leaves when the starter shaders are in the layer's library of this version: the pack then plays with no library of its own */
    static File mark(File layer, String version) { return new File(versionDir(layer, version), "quick"); }

    /** Whether the pack plays on its layer alone: a quick preparation finished for this version */
    static boolean playable(File packDir, String version) {
        File l = dir(packDir);
        return mark(l, version).isFile() && new File(versionDir(l, version), "dmsh_vk.lib").length() > 0;
    }

    private static final Pattern PAIR = Pattern.compile("[0-9a-f]{16}\t[0-9a-f]{16}");

    private static Set<String> pairs(File file) {
        Set<String> out = new HashSet<>();
        try (BufferedReader r = new BufferedReader(new FileReader(file))) {
            for (String l; (l = r.readLine()) != null; ) if (PAIR.matcher(l).matches()) out.add(l);
        } catch (IOException e) { /* none yet, or read again at the next look */ }
        return out;
    }

    /** The requested keys (req/&lt;key&gt;.ctl), sorted */
    static Set<String> requested(File layer) {
        Set<String> req = new TreeSet<>();
        File[] fs = new File(layer, "req").listFiles((d, n) -> n.endsWith(".ctl") && n.length() == 20);
        if (fs != null) for (File f : fs) req.add(f.getName().substring(0, 16));
        return req;
    }

    /** What a look at the folder found: the requests this version has not settled, the shaders it has made, and a number that grows with each run that settles anything */
    static final class State {
        final Set<String> pending;
        final int built, settled;
        State(Set<String> pending, int built, int settled) { this.pending = pending; this.built = built; this.settled = settled; }
    }

    /**
     * built.tsv's rows (key, ok | fail, version; written by rename) settle their requests: a failure too, for this version only (each has its own file), so a shader the
     * tools cannot make is asked once. A pair of two made shaders that no run has built together yet leaves its vertex shader pending
     */
    static State look(File layer, String version) {
        Set<String> req = requested(layer), ok = new HashSet<>();
        File v = versionDir(layer, version);
        int settled = 0;
        try (BufferedReader r = new BufferedReader(new FileReader(new File(v, "built.tsv")))) {
            for (String l; (l = r.readLine()) != null; ) {
                String[] c = l.split("\t", -1);
                if (c.length < 2 || c[0].length() != 16) continue;
                settled++;
                req.remove(c[0]);
                if ("ok".equals(c[1])) ok.add(c[0]);
            }
        } catch (IOException e) { /* nothing made yet */ }
        Set<String> done = pairs(new File(v, "built_pairs.tsv"));
        for (String p : pairs(new File(layer, "req/pairs.tsv"))) {
            if (!done.contains(p) && ok.contains(p.substring(0, 16)) && ok.contains(p.substring(17))) req.add(p.substring(0, 16));
        }
        return new State(req, ok.size(), settled + done.size());
    }

    /** What the layer may hold: 4.5 times its library (the library, its results and the next one written beside it), at least 2 GiB, leaving 1 GiB free on the volume */
    static long quota(long used, long usable, long libBytes) {
        return Math.max(0, Math.min(Math.max(2L << 30, libBytes / 2 * 9), used + usable - (1L << 30)));
    }

    /** No build under this battery percent while the phone does not charge */
    static final int BATTERY_MIN = 15;

    static boolean batteryLow(int percent, boolean charging) { return percent >= 0 && percent < BATTERY_MIN && !charging; }

    /**
     * The build's workers beside a running game: 2 on 6 or more cores, 3 when many shaders wait (the picture is mostly missing then), 1 on a phone that is warm (thermal:
     * PowerManager's status, 1 light) or has few cores. Heat never stops it: a stopped build leaves the scene without its objects
     */
    static int workers(int cores, int thermal, int pending) { return cores < 6 || thermal >= 1 ? 1 : pending >= 150 ? 3 : 2; }
}
