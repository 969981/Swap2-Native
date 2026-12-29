package dev.nxnative.android;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * The pipeline warm's bookkeeping (WarmActivity): whether a game's pipeline cache needs warming before Play, the environment the warm runs with, and the record of the
 * last complete warm. The host fills the cache of the GPU driver the game will run on (vka_pso.c "Warming with the game closed"), so a warm holds for one driver, one shader
 * library, one host build and one system build: a change of any of them (a new GPU driver picked or installed, a system update, a shader update, a new APK) asks for another.
 * Another warm after a change is short where the cache still holds the pipelines (a pipeline already in it is found, not compiled). The idea is SCSKiller's: compile with
 * the game closed (docs/ANALISE-SCSKILLER-2026-11-16.md).
 */
final class Warm {
    private Warm() {}

    /** The record of the last complete warm: temp/&lt;title ID&gt;/pipelines.warm in the app's external files, beside the cache it describes (DM_TEMP) */
    static File record(Context c, String id) { return new File(c.getExternalFilesDir(null), "temp/" + id + "/pipelines.warm"); }

    /** Written as a warm starts and removed as it returns (begin, ended): still there afterwards, the warm's process died with it under way */
    private static File underWay(Context c, String id) { return new File(record(c, id).getPath() + "ing"); }

    /** What a warm holds for: the system build, the GPU driver the game runs on, its shader library (path, size, time) and this host build */
    static String stamp(Context c, String id, File pack) {
        GpuDriver.Info d = GpuDriver.selected(c, id);
        File lib = Pack.loadedLibrary(pack, id);
        return "system " + Build.FINGERPRINT + "\ndriver " + (d == null ? "system" : d.dir.getName()) + "\nlibrary " + (lib == null ? "none" : lib.getPath() + " " + lib.length() + " " + lib.lastModified())
                + "\nhost " + BuildConfig.VERSION_CODE + " " + BuildConfig.NX_COMMIT + "\n";
    }

    /**
     * Whether Play warms first: on (Prefs "warm_before_play", default on), a shader library the host loads, a list of pipelines to make from it, and no complete warm of
     * this very stamp. A pack on the run-time shader layer alone (Pack.onLayer) has no library: its game makes pipelines as its shaders come. (Until 2026-12-28 this asked
     * for Pack.playableLibrary, which is never this version's own, so an up-to-date pack was never warmed.)
     * Not after a warm of this very stamp died: a GPU driver whose compiler crashes takes the process with it, and Play would open the same warm, and close, every time
     * (issue 16, a Mali-G720). The game then starts and makes its pipelines as it plays; another driver, library, system or app version is tried again.
     */
    static boolean wanted(Context c, String id, File pack) {
        if (!Prefs.of(c).getBoolean("warm_before_play", true)) return false;
        if (Pack.loadedLibrary(pack, id) == null) return false;   // nothing to compile from yet (the shader update or Prepare comes first)
        if (!ShaderLibs.prewarmList(pack, record(c, id).getParentFile())) return false;   // nothing known to compile: a first start without a seed list
        String now = stamp(c, id, pack);
        if (now.equals(read(record(c, id)))) return false;
        if (!now.equals(read(underWay(c, id))) || !died(c, underWay(c, id).lastModified())) return true;
        Log.w("Swap2Native", id + ": the last pipeline warm died before its end with this driver and library: the game starts without one");
        return false;
    }

    /** Whether the warm begun at since died: its process is gone (a Play from the launcher finds one still at work), and not closed by the player (recent apps, Force stop) */
    private static boolean died(Context c, long since) {
        ActivityManager am = c.getSystemService(ActivityManager.class);
        List<ActivityManager.RunningAppProcessInfo> alive = am.getRunningAppProcesses();   // this app's own
        if (alive != null) for (ActivityManager.RunningAppProcessInfo p : alive) if (p.processName.endsWith(":warm")) return false;
        for (ApplicationExitInfo e : am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 0))   // newest first
            if (e.getProcessName().endsWith(":warm")) return e.getTimestamp() < since || e.getReason() != ApplicationExitInfo.REASON_USER_REQUESTED;
        return true;
    }

    static void begin(Context c, String id, File pack) { write(underWay(c, id), stamp(c, id, pack)); }
    /** The warm returned, whatever it says: nothing crashed */
    static void ended(Context c, String id) { underWay(c, id).delete(); }
    static void done(Context c, String id, File pack) { write(record(c, id), stamp(c, id, pack)); }

    private static void write(File f, String s) {
        try { File p = f.getParentFile(); if (p != null) p.mkdirs(); Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8)); } catch (IOException e) { /* asked again next time */ }
    }

    /**
     * How long the warm before a game may take: DM_VK_WARM_MAX_S seconds (the last line of the environment that names it), default 300, 0 no limit. Five minutes is about
     * what the longest list known takes to compile on a phone of the day; a slower phone or driver goes on at the next Play and beside the game
     */
    static long maxMs(List<String> env) {
        long s = 300;
        for (String kv : env) if (kv.startsWith("DM_VK_WARM_MAX_S=")) try { s = Long.parseLong(kv.substring(17).trim()); } catch (NumberFormatException e) { /* the default */ }
        return Math.max(0, s) * 1000;
    }

    private static String read(File f) {
        try { return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8); } catch (IOException e) { return null; }
    }

    /**
     * The game's environment as far as it decides the pipeline cache and its pipelines: DM_TEMP (the cache file's folder) and HOME as GameActivity sets them, the game's
     * graphics settings (GameGraphics), its GPU driver (GpuDriver), then env.txt, the game's own lines and env-&lt;title ID&gt;.txt (the keys only the launcher sets left out)
     */
    static List<String> env(Context c, String id) {
        File files = c.getExternalFilesDir(null), temp = new File(files, "temp/" + id);
        temp.mkdirs();
        List<String> env = new ArrayList<>(List.of("DM_TEMP=" + temp, "HOME=" + files, "TMPDIR=" + c.getCacheDir(), "DM_BUILD_COMMIT=" + BuildConfig.NX_COMMIT));
        env.add(0, "NX_BUILD_TAG=" + Prefs.buildTag(c) + " · signer " + Prefs.signerId(c));
        GameGraphics.env(c, id, env);
        GpuDriver.env(c, id, env);
        List<String> user = new ArrayList<>(lines(new File(files, "env.txt")));
        user.addAll(GameActivity.envLines(Prefs.gameEnv(c, id)));
        user.addAll(lines(new File(files, "env-" + id + ".txt")));
        for (String kv : user) if (!GameActivity.PROTECTED.contains(kv.substring(0, kv.indexOf('=')).trim())) env.add(kv);
        return env;
    }

    private static List<String> lines(File f) {
        String s = f.isFile() ? read(f) : null;
        return s == null ? new ArrayList<>() : GameActivity.envLines(s);
    }
}
