package dev.nxnative.android;

import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.os.IBinder;
import android.os.ParcelFileDescriptor;
import android.os.ResultReceiver;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Check game file (android/NUP.md "Checking a game file"): dm/tools/nup_check.py reads every file of a .nup and compares it with the SHA-256 the package holds,
 * in the packer's process (:pack, where the embedded Python runs). Started by the launcher (NupCheck) while it is in front, whose dialog follows the run's log
 * (its progress lines) and is answered on its ResultReceiver with the tool's exit code and, for a run that could not check, why. One check at a time (RUNNING),
 * none while a Prepare step runs (PackNative.BUSY). The report goes to the logs folder (report()), where Share report reads it.
 */
public final class NupCheckService extends Service {
    static final String EXTRA_ID = "title_id", EXTRA_GAME = "game", EXTRA_RUN = "run", EXTRA_RECEIVER = "receiver", MESSAGE = "message";
    static final int BUSY = PackNative.BUSY, RUNNING = 76;
    private static final String TAG = "nxcheck", TOOL = "dm/tools/nup_check.py";
    private static final AtomicBoolean ACTIVE = new AtomicBoolean();

    static void start(Context c, String titleId, File game, long run, ResultReceiver r) {
        c.startService(new Intent(c, NupCheckService.class).putExtra(EXTRA_ID, titleId).putExtra(EXTRA_GAME, game.getPath()).putExtra(EXTRA_RUN, run)
                .putExtra(EXTRA_RECEIVER, r));
    }

    /** The game's last check report, in the logs folder */
    static File report(Context c, String titleId) { return new File(LogProvider.dir(c), titleId + LogProvider.CHECK); }

    /** A run's tool output (its progress lines), and the flag the launcher creates to stop it: both in the cache */
    static File log(Context c, long run) { return new File(c.getCacheDir(), "nup-check-" + run + ".log"); }

    static File cancelFlag(Context c, long run) { return new File(c.getCacheDir(), "nup-check-" + run + ".cancel"); }

    @Override public IBinder onBind(Intent i) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null) { stopSelf(startId); return START_NOT_STICKY; }
        new Thread(() -> {
            ResultReceiver r = intent.getParcelableExtra(EXTRA_RECEIVER, ResultReceiver.class);
            int code;
            String msg = null;
            try {
                if (!ACTIVE.compareAndSet(false, true)) code = RUNNING;
                else try {
                    long run = intent.getLongExtra(EXTRA_RUN, 0);
                    code = check(intent.getStringExtra(EXTRA_ID), new File(intent.getStringExtra(EXTRA_GAME)), run);
                } finally { ACTIVE.set(false); }
            } catch (Throwable e) {   // never this process's end: a Prepare may share it
                Log.e(TAG, "game file check", e);
                code = 1;
                msg = e.getMessage() != null ? e.getMessage() : String.valueOf(e);
            }
            Bundle b = new Bundle();
            b.putString(MESSAGE, msg);
            if (r != null) r.send(code, b);
            stopSelf(startId);
        }, "nx-check").start();
        return START_NOT_STICKY;
    }

    private int check(String id, File game, long run) throws IOException {
        File log = log(this, run), cancel = cancelFlag(this, run), report = report(this, id);
        report.delete();
        String head = "== " + Prefs.buildTag(this) + ": " + TOOL + " " + game.getPath() + "\n";
        Files.write(log.toPath(), head.getBytes(StandardCharsets.UTF_8), StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING);
        List<String> argv = new ArrayList<>(Arrays.asList(game.getPath(), "--report", report.getPath(), "--cancel", cancel.getPath(),
                "--note", Prefs.buildTag(this) + "; " + Build.MANUFACTURER + " " + Build.MODEL + ", Android " + Build.VERSION.RELEASE));
        // a .nup picked with the file picker is read through a descriptor of its provider (PickedNup), held until the tool ends
        int fd = Nup.picked(game) ? PickedNup.detachedFd(this, game) : -1;
        try (ParcelFileDescriptor held = fd < 0 ? null : ParcelFileDescriptor.adoptFd(fd)) {
            if (held != null) { argv.add("--fd"); argv.add(String.valueOf(held.getFd())); }
            PackEngine e = PackEngine.create(this);
            String[] a = argv.toArray(new String[0]);
            int code = e.simulated() ? e.run(TOOL, a, log.getPath()) : PackNative.packTryRun(TOOL, a, log.getPath());
            Log.i(TAG, TOOL + ": exit " + code + " (report " + report + ")");
            return code;
        } finally {
            cancel.delete();
        }
    }
}
