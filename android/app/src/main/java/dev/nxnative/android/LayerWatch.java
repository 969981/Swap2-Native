package dev.nxnative.android;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.os.BatteryManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.PowerManager;
import android.os.ResultReceiver;
import android.os.SystemClock;

import java.io.File;

/**
 * Shaders made while the game runs, the game process's side (ShaderLayer; after Banana Native's LayerWatch, MIT): every 2 s it counts the requests the host wrote and no
 * run has settled, shows the count over the game, and asks LayerService (the packer's process, which has the tools) for a run when none is on. Its work is on a thread of its own:
 * the folder may be on shared storage, and the main thread delivers the controller's events.
 */
final class LayerWatch {
    /** By name: an APK without the on-device packer has no such service */
    static final String SERVICE = "dev.nxnative.android.LayerService";
    static final String EXTRA_GAME = "game", EXTRA_ROOT = "root", EXTRA_WORKERS = "workers", EXTRA_MAX_BYTES = "max_bytes", EXTRA_RECEIVER = "receiver";
    /** Between two looks; from one run to the next; and after runs that settled nothing (the packer is busy with a preparation, or cannot run) */
    private static final long TICK_MS = 2000, NEXT_MS = 3000, SLOW_MS = 60_000;
    /** A run whose answer never comes (its process was killed) stops counting this long after its log last grew */
    private static final long LOST_MS = 120_000;

    interface Shown { void show(int pending); }

    private final Context ctx;
    private final String titleId, version = BuildConfig.NX_DMSH_VK_CHAIN;
    private final File root;
    private final Shown shown;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private HandlerThread thread;
    private Handler work;
    private volatile boolean on;
    private boolean running, slow, noted;
    private long askedAt = -SLOW_MS;
    private int settledAt;

    LayerWatch(Context c, String titleId, File root, Shown shown) { ctx = c.getApplicationContext(); this.titleId = titleId; this.root = root; this.shown = shown; }

    void start() {
        if (on) return;
        on = true;
        thread = new HandlerThread("nxlayer-watch");
        thread.start();
        work = new Handler(thread.getLooper());
        work.postDelayed(this::tick, TICK_MS);
    }

    void stop() {
        if (!on) return;
        on = false;
        work.removeCallbacksAndMessages(null);
        thread.quitSafely();
        ui.removeCallbacksAndMessages(null);
    }

    private void tick() {
        if (!on) return;
        try { look(); } catch (RuntimeException e) { android.util.Log.w("nxlayer", "look", e); }
        work.postDelayed(this::tick, TICK_MS);
    }

    private void look() {
        ShaderLayer.State s = ShaderLayer.look(root, version);
        int n = s.pending.size();
        ui.post(() -> { if (on) shown.show(n); });
        long now = SystemClock.elapsedRealtime();
        if (running && now - askedAt > LOST_MS && System.currentTimeMillis() - new File(root, "layer.log").lastModified() > LOST_MS) running = false;
        if (n == 0 || running || now - askedAt < (slow ? SLOW_MS : NEXT_MS)) return;
        BatteryManager bm = ctx.getSystemService(BatteryManager.class);
        if (bm != null && ShaderLayer.batteryLow(bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY), bm.isCharging())) return;
        PowerManager pm = ctx.getSystemService(PowerManager.class);
        int workers = ShaderLayer.workers(Runtime.getRuntime().availableProcessors(), pm == null ? 0 : pm.getCurrentThermalStatus(), n);
        running = true;
        askedAt = now;
        settledAt = s.settled;
        ResultReceiver r = new ResultReceiver(work) {
            @Override protected void onReceiveResult(int code, Bundle b) { ended(code); }
        };
        try {
            ctx.startService(new Intent().setComponent(new ComponentName(ctx, SERVICE)).putExtra(EXTRA_GAME, titleId).putExtra(EXTRA_ROOT, root.getPath())
                    .putExtra(EXTRA_WORKERS, workers).putExtra(EXTRA_RECEIVER, r));
        } catch (RuntimeException e) {   // no packer in this APK, or the system refuses the start: the game goes on without these shaders
            ended(-1);
            if (!noted) Native.note("[RED] shader layer: the packer cannot be started: " + e);
            noted = true;
        }
    }

    private void ended(int code) {
        running = false;
        askedAt = SystemClock.elapsedRealtime();
        int settled = ShaderLayer.look(root, version).settled;
        slow = settled <= settledAt;
        if (slow && code > 0 && code != 75 && !noted) {   // (75: a preparation holds the packer, asked again later)
            noted = true;
            Native.note("[RED] shader layer: a run ended with code " + code + " and made nothing (log: " + new File(root, "layer.log") + ")");
        }
    }
}
