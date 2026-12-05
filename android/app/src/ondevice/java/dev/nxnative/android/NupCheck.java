package dev.nxnative.android;

import android.app.AlertDialog;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ResultReceiver;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The launcher's side of Check game file (a .nup's Options and Game settings › Files): starts NupCheckService, shows its progress behind a dialog that keeps the
 * screen on (Cancel stops the run), then says what the check found and offers the report to share. A player without a computer checks their copy with it.
 */
final class NupCheck {
    private static final Handler UI = new Handler(Looper.getMainLooper());
    private static final Pattern PROGRESS = Pattern.compile("progress (\\d+) (\\d+) verify");
    private static final int POLL_MS = 500;
    /** Polls without a new line in the run's log after which the run is taken as gone (its process killed): before its first progress line (the tools unpack,
     *  a large package's index is read), and after (a line every half second) */
    private static final int QUIET_START = 360, QUIET = 120;

    private NupCheck() {}

    static void run(MainActivity a, Game g) {
        File game = new File(g.gameDir);
        if (a.needAccess(game)) return;
        long run = System.currentTimeMillis();
        File[] old = a.getCacheDir().listFiles((d, n) -> n.startsWith("nup-check-"));
        if (old != null) for (File f : old) if (f.getName().endsWith(".log")) f.delete();

        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView status = Ui.add(box, Ui.body(a, a.getString(R.string.s2_check_starting)), 8);
        ProgressBar bar = Ui.add(box, Ui.progress(a), 16);
        bar.setMax(1000);
        bar.setIndeterminate(true);
        boolean[] done = {false};
        AlertDialog d = Ui.sheet(a, a.getString(R.string.s2_check_file), box).setNegativeButton(android.R.string.cancel, null).setCancelable(false).create();
        d.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        d.setOnDismissListener(x -> {
            if (done[0]) return;
            done[0] = true;
            try { NupCheckService.cancelFlag(a, run).createNewFile(); } catch (IOException e) { android.util.Log.w("nxcheck", "cancel: " + e); }
        });
        d.show();

        NupCheckService.start(a, g.titleId, game, run, new ResultReceiver(UI) {
            @Override protected void onReceiveResult(int code, Bundle data) {
                if (done[0]) return;
                done[0] = true;
                close(a, d);
                result(a, g, run, code, data == null ? null : data.getString(NupCheckService.MESSAGE));
            }
        });
        UI.postDelayed(new Runnable() {
            long size = -1;
            int quiet;
            boolean moving;

            @Override public void run() {
                if (done[0]) return;
                if (a.isDestroyed()) { close(a, d); return; }
                File log = NupCheckService.log(a, run);
                if (log.length() != size) {
                    size = log.length();
                    quiet = 0;
                    long[] p = progress(log);
                    if (p != null && p[1] > 0) {
                        moving = true;
                        bar.setIndeterminate(false);
                        bar.setProgress((int) (p[0] * 1000 / p[1]));
                        status.setText(a.getString(R.string.s2_check_progress, GameFlow.gb(p[0]), GameFlow.gb(p[1])));
                    }
                } else if (++quiet > (moving ? QUIET : QUIET_START)) {
                    done[0] = true;
                    close(a, d);
                    a.error(a.getString(R.string.s2_check_stopped));
                    return;
                }
                UI.postDelayed(this, POLL_MS);
            }
        }, POLL_MS);
    }

    private static void close(MainActivity a, AlertDialog d) {
        if (a.isDestroyed()) return;
        try { d.dismiss(); } catch (RuntimeException ignored) { /* its window is gone */ }
    }

    /** {done, total} bytes of the last progress line in the log's last kilobyte, or null */
    private static long[] progress(File log) {
        try (RandomAccessFile f = new RandomAccessFile(log, "r")) {
            long n = f.length();
            f.seek(Math.max(0, n - 1024));
            byte[] b = new byte[(int) Math.min(n, 1024)];
            f.readFully(b);
            Matcher m = PROGRESS.matcher(new String(b, StandardCharsets.UTF_8));
            long[] last = null;
            while (m.find()) last = new long[] {Long.parseLong(m.group(1)), Long.parseLong(m.group(2))};
            return last;
        } catch (IOException | NumberFormatException e) {
            return null;
        }
    }

    private static List<String> lines(File f) {
        try { return Files.readAllLines(f.toPath(), StandardCharsets.UTF_8); } catch (IOException e) { return new ArrayList<>(); }
    }

    /** What the run found: the tool's exit code and its report's RESULT line (nup_check.py) */
    private static void result(MainActivity a, Game g, long run, int code, String msg) {
        if (a.isFinishing() || a.isDestroyed()) return;
        File report = NupCheckService.report(a, g.titleId);
        String text = String.join("\n", lines(report));
        boolean whole = report.isFile() && text.contains("RESULT:");
        String say;
        if (code == 0 && text.contains("RESULT: OK")) say = a.getString(R.string.s2_check_ok);
        else if (text.contains("RESULT: DAMAGED OR NOT READABLE")) say = a.getString(R.string.s2_check_unreadable);
        else if (code == 2 && text.contains("RESULT: DAMAGED")) say = a.getString(R.string.s2_check_damaged);
        else if (code == NupCheckService.RUNNING) say = a.getString(R.string.s2_check_running);
        else {
            String why = code == NupCheckService.BUSY ? a.getString(R.string.s2_scene_busy) : msg;
            if (why == null) why = SceneOverlay.why(lines(NupCheckService.log(a, run)));
            if (why == null) why = a.getString(R.string.s2s_exit_code, code);
            say = a.getString(R.string.s2_check_failed, why);
        }
        AlertDialog.Builder b = new AlertDialog.Builder(a).setTitle(R.string.s2_check_file).setMessage(say).setPositiveButton(R.string.s2l_done, null);
        if (whole) b.setNeutralButton(R.string.s2_check_share, (x, w) -> a.shareLog(report));
        b.show();
    }
}
