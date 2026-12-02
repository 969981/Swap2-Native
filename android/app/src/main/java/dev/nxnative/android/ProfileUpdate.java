package dev.nxnative.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

import java.io.File;

/**
 * The launcher's download of profiles and shader delta manifests (ProfileFetch): when the launcher opens, at most once every few hours, on a thread of its own. It never
 * waits for the network and never asks: without the network, or on any error, the cache stays as it was, and without a cache the APK's copies count (android/PROFILES.md).
 * A change is applied by reading the profiles again (Profile.reload); the shader step reads them again itself when it starts (PackService).
 */
final class ProfileUpdate {
    private ProfileUpdate() {}

    private static final String TAG = "nxprofiles";
    private static final long EVERY_MS = 6L * 3600 * 1000;
    private static volatile boolean running;

    static void start(Context c) {
        String base = BuildConfig.NX_PROFILE_URL;
        if (base.isEmpty() || running) return;
        Context app = c.getApplicationContext();
        SharedPreferences sp = app.getSharedPreferences("profiles", Context.MODE_PRIVATE);
        long now = System.currentTimeMillis(), last = sp.getLong("last", 0);
        if (now - last >= 0 && now - last < EVERY_MS) return;
        running = true;
        new Thread(() -> {
            try {
                int n = ProfileFetch.fetch(new File(app.getFilesDir(), "profiles"), base, Profile.all(), BuildConfig.NX_DMSH_VK_CHAIN, ProfileFetch.HTTPS);
                sp.edit().putLong("last", System.currentTimeMillis()).apply();
                Log.i(TAG, "profiles checked: " + n + " file(s) changed");
                if (n > 0) Profile.reload();
            } catch (Exception e) {
                Log.i(TAG, "profiles not checked (the cached or the APK's copies count): " + e);
            } finally {
                running = false;
            }
        }, "profile-fetch").start();
    }
}
