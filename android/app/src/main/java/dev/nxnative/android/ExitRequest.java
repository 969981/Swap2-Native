package dev.nxnative.android;

import android.os.Handler;
import android.os.Looper;

/**
 * Stop for a game that saves on Exit: once per game process, the host sends message 4 to a game that holds an exit request handling section and waits until it
 * leaves it (nxhost_request_exit), off the UI thread and at most TIMEOUT_MS; then the stop goes on. The screen stays attached meanwhile, since the game still draws.
 * A game without a section ends at once, as before (Banana Native 039d721d)
 */
final class ExitRequest {
    private static boolean asked;   // the main thread's, across a recreated activity
    private static final int TIMEOUT_MS = 15000;

    private ExitRequest() {}

    static void then(Runnable end) {
        if (asked) return;
        asked = true;
        Handler main = new Handler(Looper.getMainLooper());
        Runnable deadline = () -> {   // bounds the whole request, a native lifecycle lock held too
            Native.note("[RED] Stop timed out waiting for the game to handle Exit");
            end.run();
        };
        main.postDelayed(deadline, TIMEOUT_MS);
        new Thread(() -> {
            int result;
            try { result = Native.requestExit(TIMEOUT_MS); }
            catch (UnsatisfiedLinkError unavailable) { result = -1; }   // the host never loaded (the start failed)
            int status = result;
            main.post(() -> {
                if (!main.hasCallbacks(deadline)) return;
                main.removeCallbacks(deadline);
                if (status == 1) Native.note("Stop: the game left its exit request handling section");
                if (status == 2) Native.note("[RED] Stop timed out waiting for the exit request handling section");
                end.run();
            });
        }, "exit-request").start();
    }
}
