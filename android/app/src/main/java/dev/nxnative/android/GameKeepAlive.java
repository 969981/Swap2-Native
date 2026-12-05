package dev.nxnative.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

/**
 * Keeps a suspended game's process from being the first one Android's low memory killer ends (Banana Native 4b961873, MIT).
 * <p>
 * A game in the background is suspended (no CPU, GPU or audio: GameActivity.onStop, Native.lifecycle), but its process stays as large as it was: Ocarina of Time holds
 * about 9.5 GB with what it has in swap. As a background process it is ranked with the apps Android ends first (oom_score_adj 700), and the largest of those goes first,
 * so opening another app ended the game and everything since its last save. A foreground service in the game's own process ranks the process with what the player
 * perceives, which the killer only ends when memory is short for everything. Asked for while the game's screen shows (Android 12 and later refuse to start one from the
 * background), at each return until it runs, it runs for the whole process: the process ends with the game (GameActivity.end), and the service with it.
 * <p>
 * Swiping the app away from the recent apps still ends the game, as it did without the service (onTaskRemoved): Android would leave a process with a foreground
 * service running. Not sticky, but Android can still deliver a start request after the process that sent it ended, in a new process with no game: there the service
 * shows its notification (a start through startForegroundService must) and stops at once, without the host's log. Without the notification permission Android still
 * runs the service, it only hides the notification.
 */
public final class GameKeepAlive extends Service {
    private static final String TAG = "GameKeepAlive";
    private static final String CHANNEL = "game_kept";
    private static final String GAME = "game_intent";
    private static final int ID = 0x6b61;

    /** The service runs in the foreground in this process (set once startForeground took it, cleared in onDestroy) */
    private static volatile boolean on;
    /** A game's host runs in this process (ensure is called only once it started): the host's log is there */
    private static volatile boolean gameUp;

    /** From GameActivity, while its screen shows and the game runs: asks for the service unless it already runs. A refusal is asked for again at the next return */
    static void ensure(Context c, Intent game) {
        gameUp = true;
        if (on) return;
        try {
            c.startForegroundService(new Intent(c, GameKeepAlive.class).putExtra(GAME, new Intent(game)));
        } catch (RuntimeException e) {
            Native.note("keep-alive service not started (asked again at the next return): " + e);
        }
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        NotificationManager nm = getSystemService(NotificationManager.class);
        // Low: no sound and no heads-up, but in the shade as a foreground service's notification must be
        if (nm != null) nm.createNotificationChannel(new NotificationChannel(CHANNEL, getString(R.string.s2_kept_channel), NotificationManager.IMPORTANCE_LOW));
        Intent game = intent == null ? null : intent.getParcelableExtra(GAME, Intent.class);
        String title = game == null ? null : game.getStringExtra("name");
        Notification.Builder b = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.s2_ic_gamepad)
                .setContentTitle(title == null || title.isEmpty() ? getString(R.string.s2_kept_title) : title)
                .setContentText(getString(R.string.s2_kept_text))
                .setOngoing(true);
        if (game != null)   // a tap goes back to the game's screen (the launcher's icon would open the library over it)
            b.setContentIntent(PendingIntent.getActivity(this, 0, game.setClass(this, GameActivity.class).setFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                    PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT));
        try {
            if (Build.VERSION.SDK_INT >= 34) startForeground(ID, b.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            else startForeground(ID, b.build());   // Android 13 has no special-use type
        } catch (RuntimeException e) {
            note("keep-alive service refused by Android (asked again at the next return): " + e);
            stopSelf();
            return START_NOT_STICKY;
        }
        if (!gameUp) {   // a start request delivered after its game's process ended: nothing to keep
            Log.i(TAG, "no game in this process: the keep-alive service stops");
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf();
            return START_NOT_STICKY;
        }
        if (!on) note("keep-alive service on: the game's process ranks as perceptible while it is in the background");
        on = true;
        return START_NOT_STICKY;
    }

    /** The task with the game's screen swiped away: the player closed the game (the other tasks of the app, the shortcuts' and frontends' passages, are not it) */
    @Override public void onTaskRemoved(Intent rootIntent) {
        ComponentName root = rootIntent == null ? null : rootIntent.getComponent();
        if (!gameUp || root == null) return;
        String c = root.getClassName();
        // The task of the game's screen: the launcher's, or the one a shortcut or a frontend made with the game (or its pipeline warm) as the root
        if (!c.equals(MainActivity.class.getName()) && !c.equals(GameActivity.class.getName()) && !c.equals(WarmActivity.class.getName())) return;
        note("the app was swiped away from the recent apps: the game ends");
        ExitWatch.stopped();   // the launcher tells of no crash for it
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    @Override public void onDestroy() {
        on = false;
        super.onDestroy();
    }

    /** The host's log when a game runs in this process, else logcat (the host library is not loaded) */
    private static void note(String line) {
        if (gameUp) Native.note(line);
        else Log.i(TAG, line);
    }

    @Override public IBinder onBind(Intent intent) { return null; }
}
