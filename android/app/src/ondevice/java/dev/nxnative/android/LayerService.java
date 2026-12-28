package dev.nxnative.android;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;
import android.os.ResultReceiver;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * One run of dm/gfx/tools/shader_layer.py for a running game (LayerWatch asks for it; after Banana Native's LayerService, MIT): the shaders the host asked for and the
 * library lacks, into the layer's library, which the host maps when the run ends. A plain started service in the packer's process: the game is in front, which keeps the
 * app active. One tool at a time in the process: while a preparation's step runs the answer is PackNative.BUSY, and a preparation that starts waits for this run's end
 * (at most the shaders of one run).
 */
public final class LayerService extends Service {
    private static final String TAG = "nxlayer";

    @Override public IBinder onBind(Intent i) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        String game = intent == null ? null : intent.getStringExtra(LayerWatch.EXTRA_GAME), root = intent == null ? null : intent.getStringExtra(LayerWatch.EXTRA_ROOT);
        if (game == null || root == null || !game.matches("[0-9A-F]{16}")) { stopSelf(startId); return START_NOT_STICKY; }
        ResultReceiver r = intent.getParcelableExtra(LayerWatch.EXTRA_RECEIVER, ResultReceiver.class);
        int workers = Math.max(1, Math.min(3, intent.getIntExtra(LayerWatch.EXTRA_WORKERS, 1)));
        new Thread(() -> {
            int code = 1;
            try { code = build(game, new File(root), workers); }
            catch (Throwable e) { Log.e(TAG, "layer build", e); }   // never this process's end: a preparation may share it
            if (r != null) r.send(code, null);
            stopSelf(startId);
        }, "nxlayer").start();
        return START_NOT_STICKY;
    }

    private int build(String game, File root, int workers) throws IOException {
        PackEngine e = PackEngine.create(this);
        if (e.simulated()) return 1;
        File log = new File(root, "layer.log");
        if (!root.isDirectory()) return 1;
        Files.write(log.toPath(), new byte[0]);   // one run's log: the last
        long lib = new File(ShaderLayer.versionDir(root, BuildConfig.NX_DMSH_VK_CHAIN), "dmsh_vk.lib").length(), used = usage(root);
        String[] argv = {"--game", game, "--root", root.getPath(), "--build", "--max-bytes", Long.toString(Math.max(1, ShaderLayer.quota(used, root.getUsableSpace(), lib)))};
        long t0 = System.currentTimeMillis();
        int code = PackNative.packTryRun("dm/gfx/tools/shader_layer.py", argv, log.getPath(), env(this, game, workers));
        if (code != PackNative.BUSY) Log.i(TAG, "shader_layer.py: exit " + code + " in " + (System.currentTimeMillis() - t0) + " ms, " + workers + " workers");
        return code;
    }

    /** A layer tool's environment, whole: nothing of a preparation's (PackEngine.ENV) reaches it, and nothing of it a preparation's */
    static Map<String, String> env(android.content.Context c, String game, int workers) {
        Map<String, String> m = new LinkedHashMap<>();
        m.put("DM_GAME", game);
        File user = Profile.userDir();
        if (user.isDirectory()) m.put("DM_GAMES_DIR", user.getPath());
        m.put("XLATE", "libdmsh_xlate.so");
        m.put("SPIRV_VAL", "libSPIRV-Tools-shared.so");
        m.put("DMSH_VK_XLATE_J", "1");
        m.put("J", String.valueOf(workers));
        m.put("TMPDIR", c.getCacheDir().getPath());
        m.put("DM_PACKER_COMMIT", BuildConfig.NX_COMMIT);
        return m;
    }

    private static long usage(File f) {
        File[] l = f.listFiles();
        if (l == null) return f.length();
        long n = 0;
        for (File x : l) n += usage(x);
        return n;
    }
}
