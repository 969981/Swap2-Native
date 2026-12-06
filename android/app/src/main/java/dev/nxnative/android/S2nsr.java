package dev.nxnative.android;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;
import android.os.Build;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

/**
 * S2NSR (Swap2-Neural Super Resolution): our network on the Snapdragon NPU in place of agl's NDSR upscaler network (dm/gfx/vk_android/vka_npu.c, DM_VK_NDSR=s2nsr).
 * The Upscaler offers it for a game only when all of these hold: the APK has QNN's runtime (BuildConfig.NX_QNN: build.gradle nxQnnAssets), the phone's SoC has a
 * Hexagon NPU the APK has a skeleton for (HEXAGON) and there are trained weights for the game, which says it has agl's NDSR networks
 * (dm/gfx/vk_android/fsr/ndsr_npu_train.py): the player's own file, Android/data/&lt;app&gt;/files/npu/ndsr-&lt;title ID&gt;.ndsw, which wins, else the APK's
 * assets/s2nsr/ndsr-&lt;title ID&gt;.ndsw (build.gradle nxS2nsrAssets, from a folder outside the repository: they are trained on the game's own frames).
 * At a game's start the runtime is unpacked from assets/qnn/ (&lt;name&gt;.so.qnn: deflated in the APK) into the cache folder the NPU helper loads it from (&lt;cache&gt;/qnn),
 * once per APK build, and the helper's service is bound (S2nsrService, the :npu process: QNN is never loaded in the game's process, whose host is GPL with LSFG).
 */
final class S2nsr {
    private S2nsr() {}

    static final String MODE = "s2nsr";
    /** SoC (Build.SOC_MODEL) to its Hexagon version, the ones the APK has a stub and skeleton for */
    private static final String[][] HEXAGON = {{"SM8550", "73"}, {"SM8650", "75"}, {"SM8750", "79"}, {"SM8850", "81"}};

    /** The phone's Hexagon version ("79"), or null when the APK has nothing for its SoC */
    static String hexagon() {
        String soc = Build.SOC_MODEL == null ? "" : Build.SOC_MODEL.toUpperCase(java.util.Locale.ROOT);
        for (String[] h : HEXAGON) if (soc.startsWith(h[0])) return h[1];
        return null;
    }

    /** The player's own weights for the game (they win over the APK's), whether or not the file is there */
    static File userWeights(Context c, String id) {
        File ext = c.getExternalFilesDir(null);
        return ext == null || id == null ? null : new File(ext, "npu/ndsr-" + id + ".ndsw");
    }

    /** Whether the APK carries weights for the game (assets/s2nsr/) */
    static boolean bundled(Context c, String id) {
        if (id == null) return false;
        try {
            String[] names = c.getAssets().list("s2nsr");
            if (names != null) for (String n : names) if (n.equals("ndsr-" + id + ".ndsw")) return true;
        } catch (IOException e) { /* none */ }
        return false;
    }

    /** Which weights the game gets, for AutoDiag: the player's file, the APK's, or null */
    static String weights(Context c, String id) {
        File u = userWeights(c, id);
        return u != null && u.isFile() ? u.getPath() : bundled(c, id) ? "the APK's" : null;
    }

    /** Why S2NSR is not offered for this game (English, for the log and AutoDiag), or null when it is */
    static String missing(Context c, String id) {
        if (!BuildConfig.NX_QNN) return "this build has no QNN runtime";
        if (hexagon() == null) return "no supported Snapdragon NPU (SoC " + Build.SOC_MODEL + "; Hexagon v73, v75, v79 and v81 are)";
        // (no Profile.hasNdsr check: the launcher's own profile rows may not say it, only the pack's do; the weights are trained on the game's NDSR slot, so they say it)
        if (weights(c, id) == null) return "no trained weights for the game (neither the APK's nor " + userWeights(c, id) + ")";
        return null;
    }

    static boolean available(Context c, String id) { return missing(c, id) == null; }

    /** The NPU helper's abstract socket name (S2nsrService listens, the host connects: DM_VK_NDSR_NPU_SOCK); the package's own, so the test app and the play app differ */
    static String socket(Context c) { return c.getPackageName() + ".s2nsr"; }

    private static final ServiceConnection BOUND = new ServiceConnection() {   // (the binding only keeps the helper's process alive; nothing goes through it)
        @Override public void onServiceConnected(ComponentName n, IBinder b) {}
        @Override public void onServiceDisconnected(ComponentName n) {}
    };
    private static boolean bound;

    /**
     * The launch's lines for a game S2NSR is offered for (whatever the Upscaler's choice, so the in-game panel can switch to it): the unpacked runtime's folder and the
     * game's weights. Nothing otherwise, or when the runtime could not be unpacked (the [RED] line says why; the host then runs FSR 1 EASU for S2NSR)
     */
    static void env(Context c, String id, List<String> env) {
        if (!available(c, id)) return;
        File dir = unpack(c);
        if (dir == null) return;
        if (!bound) bound = c.getApplicationContext().bindService(new Intent(c, S2nsrService.class), BOUND, Context.BIND_AUTO_CREATE);
        if (!bound) { Native.note("[RED] [nxlaunch] S2NSR: the NPU helper's service (S2nsrService) was not bound: FSR 1 in its place"); return; }
        env.add("DM_VK_NDSR_NPU_SOCK=" + socket(c));
        env.add("DM_VK_NDSR_NPU_DIR=" + dir);
        File u = userWeights(c, id), w = u != null && u.isFile() ? u : new File(dir, "ndsr-" + id + ".ndsw");
        if (w != u && !copyAsset(c, "s2nsr/ndsr-" + id + ".ndsw", w)) return;
        env.add("DM_VK_NDSR_NPU_WEIGHTS=" + w);
    }

    /** assets/qnn/ (the phone's Hexagon only) into &lt;cache&gt;/qnn, unless the stamp says this build's files are there already */
    static File unpack(Context c) {
        String hex = hexagon();
        File dir = new File(c.getCacheDir(), "qnn"), stamp = new File(dir, "stamp.txt");
        String want = BuildConfig.VERSION_CODE + " " + BuildConfig.NX_COMMIT + " v" + hex + "\n";
        String[] names = {"libQnnHtp.so", "libQnnHtpPrepare.so", "libQnnHtpV" + hex + "Stub.so", "libQnnHtpV" + hex + "Skel.so"};
        try {
            boolean ok = stamp.isFile() && want.equals(new String(Files.readAllBytes(stamp.toPath()), StandardCharsets.UTF_8));
            for (String n : names) ok &= new File(dir, n).isFile();
            if (ok) return dir;
            if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot make " + dir);
            stamp.delete();
            for (String n : names) copy(c, "qnn/" + n + ".qnn", new File(dir, n));
            Files.write(stamp.toPath(), want.getBytes(StandardCharsets.UTF_8));
            return dir;
        } catch (IOException e) {
            Native.note("[RED] [nxlaunch] S2NSR: QNN's runtime was not unpacked into " + dir + ": " + e);
            return null;
        }
    }

    /** An asset into a file (through &lt;file&gt;.part, so a stopped copy never leaves a short file under the name) */
    private static void copy(Context c, String asset, File to) throws IOException {
        File tmp = new File(to.getPath() + ".part");
        byte[] buf = new byte[1 << 16];
        try (InputStream in = c.getAssets().open(asset); OutputStream out = new FileOutputStream(tmp)) {
            for (int r; (r = in.read(buf)) > 0; ) out.write(buf, 0, r);
        }
        if (!tmp.renameTo(to)) throw new IOException("cannot rename " + tmp);
    }

    /** The APK's weights for a game into the runtime's folder, at every start (134 KB: an APK update with new weights needs no stamp) */
    private static boolean copyAsset(Context c, String asset, File to) {
        try { copy(c, asset, to); return true; }
        catch (IOException e) { Native.note("[RED] [nxlaunch] S2NSR: the APK's weights " + asset + " were not unpacked into " + to + ": " + e); return false; }
    }
}
