package dev.nxnative.android;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInstaller;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.method.LinkMovementMethod;
import android.text.style.BackgroundColorSpan;
import android.text.style.BulletSpan;
import android.text.style.LeadingMarginSpan;
import android.text.style.RelativeSizeSpan;
import android.text.style.StyleSpan;
import android.text.style.TypefaceSpan;
import android.text.style.URLSpan;
import android.util.Log;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.ref.WeakReference;
import java.net.ConnectException;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

import javax.net.ssl.HttpsURLConnection;

/**
 * The in-app updater (release app only, com.swap2native: BuildConfig.NX_PLAY). Once per app start (a new process: not on a resume or a rotation), Home asks
 * GitHub's releases list of UpdateCheck.REPO (through a URL with a fresh cache-busting query parameter and Cache-Control: no-cache); when a release is newer
 * than this app (UpdateCheck.pick) a dialog shows its notes (ReleaseNotes, styled here) with Update and Later. Update downloads the release's own APK through
 * its browser_download_url (only on GitHub's hosts) into the cache, checks its size and the SHA-256 GitHub gives, and installs it with PackageInstaller
 * (limited to this package; Android itself refuses an update signed with another key); Android asks the player to confirm, and first to allow installs from
 * this app when that is off. A check that fails at start says nothing (a log line, tag nxupdate). Settings › About › Check for updates checks at once.
 * <p>
 * Test apps never check, unless their files folder (Android/data/&lt;app&gt;/files/update.txt, adb) holds KEY=VALUE lines: repo=&lt;owner/name&gt; (a GitHub
 * repository) and version=&lt;the version the app takes as its own&gt; (a test app's versionName, 0.1-bringup, is no release version). The install of a
 * release APK over a test app is refused by Android (another package): the test checks the rest.
 * <p>
 * Adapted from Banana Native f906fa0b (MIT, the same file): one source, no update channels, no release page with pictures, no save backup before the install
 * (Swap2-Native's saves stay in place: an update keeps app storage).
 */
final class Updater {
    private Updater() {}

    private static final String TAG = "nxupdate";
    private static final long MAX_APK = 1L << 30;
    private static final String ACTION = ".UPDATE_INSTALL_STATUS";
    private static final Handler UI = new Handler(Looper.getMainLooper());

    private static boolean checkedThisStart;   // one check per app start (process)
    private static File pending;   // a checked download waiting for "install unknown apps" (resume)
    private static boolean receiverOn;
    private static WeakReference<Activity> front = new WeakReference<>(null);

    /** A message for the player, without a stack trace */
    private static final class Failure extends IOException { Failure(String m) { super(m); } }

    // ---- Settings ----

    /** The test app's override (update.txt): key → value; empty in the release app and without the file */
    private static Map<String, String> override(Context c) {
        Map<String, String> m = new HashMap<>();
        if (BuildConfig.NX_PLAY) return m;
        File f = new File(c.getExternalFilesDir(null), "update.txt");
        try {
            if (!f.isFile()) return m;
            for (String line : new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8).split("\n")) {
                String l = line.trim();
                int eq = l.indexOf('=');
                if (l.isEmpty() || l.startsWith("#") || eq <= 0) continue;
                m.put(l.substring(0, eq).trim().toLowerCase(Locale.ROOT), l.substring(eq + 1).trim());
            }
        } catch (IOException | SecurityException e) { Log.w(TAG, "update.txt unreadable: " + e); }
        return m;
    }

    /** The source this app asks: UpdateCheck.SOURCE in the release app, update.txt's repo in a test app, else null (no check) */
    static UpdateCheck.Source source(Context c) {
        if (BuildConfig.NX_PLAY) return UpdateCheck.SOURCE;
        String repo = override(c).get("repo");
        return repo != null && repo.matches("[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+") ? UpdateCheck.github(repo) : null;
    }

    /** Whether this app checks at all */
    static boolean available(Context c) { return source(c) != null; }

    /** The version this app compares against: its versionName (a test app's update.txt version= instead) */
    static String version(Context c) { String v = override(c).get("version"); return v != null ? v : BuildConfig.VERSION_NAME; }

    /** The Check for updates row's value */
    static String versionText(Context c) {
        return c.getString(R.string.s2_update_check_note, version(c)) + (available(c) ? "" : "\n" + c.getString(R.string.s2_update_release_only));
    }

    // ---- The check ----

    private static final int API_CONNECT_MS = 6000, API_READ_MS = 8000;
    private static final int DL_CONNECT_MS = 15000, DL_READ_MS = 30000;
    private static final int MAX_LIST = 4 << 20;   // a releases list larger than this is not read

    /** An https GET of url; fresh asks every cache on the way to revalidate (the releases list), a download does not */
    private static HttpsURLConnection open(String url, String accept, String label, int connectMs, int readMs, boolean fresh) throws IOException {
        URL u = new URL(url);
        if (!"https".equals(u.getProtocol())) throw new Failure("not an https link: " + url);
        HttpsURLConnection c = (HttpsURLConnection) u.openConnection();
        c.setRequestProperty("User-Agent", "Swap2-Native-updater");
        c.setRequestProperty("Accept", accept);
        if (fresh) {
            c.setRequestProperty("Cache-Control", "no-cache");
            c.setRequestProperty("Pragma", "no-cache");
            c.setUseCaches(false);
        }
        c.setConnectTimeout(connectMs);
        c.setReadTimeout(readMs);
        c.setInstanceFollowRedirects(true);   // GitHub's release assets redirect to its object storage (https to https)
        int code = c.getResponseCode();
        if (code == 403 || code == 429) { c.disconnect(); throw new Failure(label + ": too many requests, try again later (HTTP " + code + ")"); }
        if (code != 200) { c.disconnect(); throw new Failure(label + " answered HTTP " + code); }
        return c;
    }

    private static String why(Throwable e, String label) {
        if (e instanceof UnknownHostException || e instanceof ConnectException) return "no network (" + label + " cannot be reached)";
        if (e instanceof SocketTimeoutException) return "no network (" + label + " did not answer in time)";
        if (e instanceof Failure) return e.getMessage();
        if (e instanceof IllegalArgumentException) return label + "'s answer could not be read: " + e.getMessage();
        return e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName();
    }

    /** The source's releases (network: call off the UI thread) */
    static List<UpdateCheck.Release> releases(UpdateCheck.Source s) throws IOException {
        HttpsURLConnection c = open(UpdateCheck.busted(s.api, Long.toString(System.currentTimeMillis())), s.accept, s.name, API_CONNECT_MS, API_READ_MS, true);
        String body;
        try (InputStream in = c.getInputStream()) {
            byte[] b = Streams.readUpTo(in, MAX_LIST + 1);
            if (b.length > MAX_LIST) throw new Failure(s.name + "'s answer is too large");
            body = new String(b, StandardCharsets.UTF_8);
        } finally { c.disconnect(); }
        return UpdateCheck.parse(body, s);
    }

    private static boolean gone(Activity a) { return a.isFinishing() || a.isDestroyed(); }

    /** Home's start (MainActivity.onCreate, once per process): old downloads go, then the check; a newer release opens the update dialog */
    static void onStart(Activity a) {
        if (checkedThisStart) return;
        checkedThisStart = true;
        Context app = a.getApplicationContext();
        new Thread(() -> {
            cleanup(app);
            UpdateCheck.Source s = source(app);
            if (s == null) return;
            int[] cur = UpdateCheck.appVersion(version(app));
            if (cur == null) { Log.i(TAG, "check skipped: version " + version(app) + " is not a release version"); return; }
            UpdateCheck.Update u;
            try { u = UpdateCheck.pick(releases(s), cur); }
            catch (Throwable e) { Log.w(TAG, "update check failed: " + why(e, s.name)); return; }   // silent: a log line only
            if (u == null) { Log.i(TAG, "up to date (" + version(app) + ")"); return; }
            Log.i(TAG, u.tag() + " is newer than " + version(app) + ": " + u.apk.name);
            UI.post(() -> { if (!gone(a)) popup(a, u); });
        }, "nx-update-check").start();
    }

    /** Settings › About › Check for updates: the update dialog when a newer release exists, else "You are up to date" */
    static void checkNow(Activity a) {
        UpdateCheck.Source s = source(a);
        if (s == null) { msg(a, a.getString(R.string.s2_update_check), a.getString(R.string.s2_update_release_only)); return; }
        int[] cur = UpdateCheck.appVersion(version(a));
        if (cur == null) { msg(a, a.getString(R.string.s2_update_check), a.getString(R.string.s2_update_release_only)); return; }
        AlertDialog wait = new AlertDialog.Builder(a).setMessage(a.getString(R.string.s2_update_checking)).setCancelable(false).create();
        wait.show();
        new Thread(() -> {
            UpdateCheck.Update u = null; String err = null;
            try { u = UpdateCheck.pick(releases(s), cur); }
            catch (Throwable e) { err = why(e, s.name); Log.w(TAG, "update check failed: " + err); }
            final UpdateCheck.Update got = u; final String fail = err;
            UI.post(() -> {
                if (gone(a)) return;
                wait.dismiss();
                if (fail != null) Toast.makeText(a, a.getString(R.string.s2_update_check_failed, fail), Toast.LENGTH_LONG).show();
                else if (got == null) Toast.makeText(a, a.getString(R.string.s2_update_none, version(a)), Toast.LENGTH_LONG).show();
                else popup(a, got);
            });
        }, "nx-update-check").start();
    }

    private static void msg(Activity a, String title, String msg) { new AlertDialog.Builder(a).setTitle(title).setMessage(msg).setPositiveButton(android.R.string.ok, null).show(); }

    /** The update dialog: the version, the download size, the release notes; Later, Update */
    static void popup(Activity a, UpdateCheck.Update u) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        box.addView(Ui.body(a, a.getString(R.string.s2_update_body, u.label(), version(a), UpdateCheck.mb(u.apk.size))));
        CharSequence notes = styled(a, ReleaseNotes.parse(u.release.body));
        if (notes.length() > 0) {
            TextView t = Ui.small(a, notes);
            t.setMovementMethod(LinkMovementMethod.getInstance());
            Ui.add(box, t, 12);
        }
        Ui.sheet(a, a.getString(R.string.s2_update_title), box)
                .setPositiveButton(a.getString(R.string.s2_update_now), (d, w) -> download(a, u))
                .setNegativeButton(a.getString(R.string.s2_update_later), null).show();
    }

    /** ReleaseNotes' blocks as styled text: headings bold and larger, bullets and numbers indented by their level, code monospace, links as their text */
    static CharSequence styled(Context c, List<ReleaseNotes.Block> blocks) {
        SpannableStringBuilder b = new SpannableStringBuilder();
        List<Object[]> spans = new ArrayList<>();   // { span, start, end, flags }, set once the text is complete: a paragraph span set earlier grows over text appended at its end
        int indent = Ui.dp(c, 18), gap = Ui.dp(c, 8), dot = Ui.dp(c, 3);
        int bullet = Ui.col(c, R.color.bn_text_2), codeBg = Ui.col(c, R.color.bn_card_stroke);
        ReleaseNotes.Kind prev = null;
        for (ReleaseNotes.Block x : blocks) {
            if (x.kind == ReleaseNotes.Kind.IMAGE) continue;   // no pictures in the dialog
            boolean item = x.kind == ReleaseNotes.Kind.BULLET || x.kind == ReleaseNotes.Kind.NUMBER;
            boolean prevItem = prev == ReleaseNotes.Kind.BULLET || prev == ReleaseNotes.Kind.NUMBER;
            if (b.length() > 0 && !(item && prevItem)) b.append("\n");   // a blank line between paragraphs, none between a list's items
            int start = b.length();
            String label = x.kind == ReleaseNotes.Kind.NUMBER ? x.label + " " : "";
            b.append(label).append(x.text);
            int off = start + label.length(), end = b.length();
            b.append("\n");   // each block ends its paragraph: its paragraph spans cover [start, end + 1) and never grow over what follows
            for (ReleaseNotes.Span sp : x.spans) {
                int s0 = off + sp.start, s1 = off + sp.end;
                if (s1 <= s0) continue;
                switch (sp.style) {
                    case BOLD: spans.add(new Object[] {new StyleSpan(Typeface.BOLD), s0, s1, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE}); break;
                    case ITALIC: spans.add(new Object[] {new StyleSpan(Typeface.ITALIC), s0, s1, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE}); break;
                    case CODE:
                        spans.add(new Object[] {new TypefaceSpan("monospace"), s0, s1, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE});
                        spans.add(new Object[] {new BackgroundColorSpan(codeBg), s0, s1, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE});
                        break;
                    case LINK:
                        if (sp.url != null && sp.url.startsWith("https://")) spans.add(new Object[] {new URLSpan(sp.url), s0, s1, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE});
                        break;
                }
            }
            if (end == start) { prev = x.kind; continue; }
            if (x.kind == ReleaseNotes.Kind.HEADING) {
                spans.add(new Object[] {new StyleSpan(Typeface.BOLD), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE});
                spans.add(new Object[] {new RelativeSizeSpan(x.level <= 1 ? 1.3f : x.level == 2 ? 1.2f : 1.1f), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE});
            } else if (x.kind == ReleaseNotes.Kind.BULLET) {
                if (x.level > 0) spans.add(new Object[] {new LeadingMarginSpan.Standard(indent * x.level), start, end + 1, Spanned.SPAN_PARAGRAPH});
                spans.add(new Object[] {new BulletSpan(gap, bullet, dot), start, end + 1, Spanned.SPAN_PARAGRAPH});
            } else if (x.kind == ReleaseNotes.Kind.NUMBER) {
                spans.add(new Object[] {new LeadingMarginSpan.Standard(indent * x.level, indent * x.level + indent + gap), start, end + 1, Spanned.SPAN_PARAGRAPH});
            }
            prev = x.kind;
        }
        int len = b.length();
        while (len > 0 && b.charAt(len - 1) == '\n') len--;
        b.delete(len, b.length());
        for (Object[] x : spans) b.setSpan(x[0], (int) x[1], Math.min(len, (int) x[2]), (int) x[3]);
        return b;
    }

    // ---- Download and install ----

    private static File dir(Context c) { return new File(c.getCacheDir(), "updates"); }

    /** Old downloads: everything in the cache's updates/ except a download waiting for its install */
    static void cleanup(Context c) {
        File[] l = dir(c).listFiles();
        if (l == null) return;
        for (File f : l) if (!f.equals(pending) && !f.delete()) Log.w(TAG, "could not delete " + f);
    }

    private static void download(Activity a, UpdateCheck.Update u) {
        LinearLayout box = new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView st = Ui.body(a, a.getString(R.string.s2_update_progress, UpdateCheck.mb(0), UpdateCheck.mb(u.apk.size)));
        box.addView(st);
        ProgressBar bar = Ui.progress(a);
        bar.setMax(1000);
        Ui.add(box, bar, 12);
        final boolean[] cancel = {false};
        AlertDialog d = Ui.sheet(a, a.getString(R.string.s2_update_downloading, u.label()), box).setCancelable(false)
                .setNegativeButton(android.R.string.cancel, (x, w) -> cancel[0] = true).show();
        Context app = a.getApplicationContext();
        new Thread(() -> {
            File f = null; String err = null;
            try { f = fetch(app, u, cancel, (n, total) -> UI.post(() -> {
                    bar.setProgress(total > 0 ? (int) (n * 1000 / total) : 0);
                    st.setText(a.getString(R.string.s2_update_progress, UpdateCheck.mb(n), UpdateCheck.mb(total)));
                })); }
            catch (Throwable e) { err = why(e, u.release.source.name); Log.w(TAG, "download of " + u.apk.url + " failed: " + err); }
            final File got = f; final String fail = err;
            UI.post(() -> {
                if (d.isShowing()) d.dismiss();
                if (cancel[0] || gone(a)) { if (got != null && !got.delete()) Log.w(TAG, "could not delete " + got); return; }
                if (fail != null) { msg(a, a.getString(R.string.s2_update_failed), fail); return; }
                install(a, got);
            });
        }, "nx-update-download").start();
    }

    interface Progress { void at(long n, long total); }

    /** Downloads the APK into the cache and checks it: the size the API gives, and the SHA-256 of its digest when it has one. Only a checked file is returned */
    static File fetch(Context c, UpdateCheck.Update u, boolean[] cancel, Progress p) throws IOException {
        long size = u.apk.size;
        if (size > MAX_APK) throw new Failure("the APK is larger than 1 GB");
        File d = dir(c);
        if (!d.isDirectory() && !d.mkdirs()) throw new Failure("cannot make " + d);
        String name = "swap2-native-" + u.tag().replaceAll("[^A-Za-z0-9._-]", "_");
        File part = new File(d, name + ".part"), apk = new File(d, name + ".apk");
        if (part.exists() && !part.delete() || apk.exists() && !apk.delete()) throw new Failure("cannot clear " + d);
        MessageDigest md;
        try { md = MessageDigest.getInstance("SHA-256"); } catch (NoSuchAlgorithmException e) { throw new Failure("no SHA-256"); }
        long n = 0;
        if (!UpdateCheck.allowedAsset(u.apk.url, u.release.source)) throw new Failure("the download link is not on " + u.release.source.name + ": " + u.apk.url);   // UpdateCheck.apk checked it already
        HttpsURLConnection conn = open(u.apk.url, "application/octet-stream", u.release.source.name, DL_CONNECT_MS, DL_READ_MS, false);
        try (InputStream in = conn.getInputStream(); OutputStream out = new FileOutputStream(part)) {
            byte[] b = new byte[1 << 16]; int k; long shown = 0;
            while ((k = in.read(b)) > 0) {
                if (cancel[0]) throw new Failure("cancelled");
                if ((n += k) > MAX_APK || (size > 0 && n > size)) throw new Failure("the download is larger than the release says");
                out.write(b, 0, k);
                md.update(b, 0, k);
                if (n - shown >= (256 << 10)) { shown = n; p.at(n, size); }
            }
        } catch (IOException e) { if (!part.delete()) Log.w(TAG, "could not delete " + part); throw e; }
        finally { conn.disconnect(); }
        p.at(n, size);
        if (size > 0 && n != size) { if (!part.delete()) Log.w(TAG, "could not delete " + part); throw new Failure("the download is incomplete (" + n + " of " + size + " bytes)"); }
        if (u.sha256 != null) {
            StringBuilder h = new StringBuilder();
            for (byte x : md.digest()) h.append(String.format(Locale.ROOT, "%02x", x));
            if (!h.toString().equals(u.sha256)) { if (!part.delete()) Log.w(TAG, "could not delete " + part); throw new Failure("the download's SHA-256 does not match the release (" + h + ")"); }
            Log.i(TAG, u.apk.name + ": " + n + " bytes, SHA-256 matches");
        } else Log.i(TAG, u.apk.name + ": " + n + " bytes (the release gives no SHA-256)");
        if (!part.renameTo(apk)) { if (!part.delete()) Log.w(TAG, "could not delete " + part); throw new Failure("cannot rename the download"); }
        return apk;
    }

    /** Installs a checked download; when installs from this app are not allowed yet, the system's screen for it first (resume continues) */
    private static void install(Activity a, File apk) {
        if (!a.getPackageManager().canRequestPackageInstalls()) {
            pending = apk;
            new AlertDialog.Builder(a).setTitle(a.getString(R.string.s2_update_allow_title))
                    .setMessage(a.getString(R.string.s2_update_allow_body))
                    .setPositiveButton(a.getString(R.string.s2_update_open_settings), (d, w) -> a.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:" + a.getPackageName()))))
                    .setNegativeButton(android.R.string.cancel, (d, w) -> { pending = null; if (!apk.delete()) Log.w(TAG, "could not delete " + apk); })
                    .setCancelable(false).show();
            return;
        }
        pending = null;
        try { commit(a, apk); }
        catch (IOException | RuntimeException e) { Log.w(TAG, "install failed: " + e); msg(a, a.getString(R.string.s2_update_failed), why(e, "the installer")); }
    }

    /** MainActivity.onResume: back from "Install unknown apps" with a download waiting */
    static void resume(Activity a) {
        front = new WeakReference<>(a);
        File f = pending;
        if (f == null) return;
        if (!f.isFile()) { pending = null; return; }
        if (a.getPackageManager().canRequestPackageInstalls()) install(a, f);
        else {
            pending = null;
            if (!f.delete()) Log.w(TAG, "could not delete " + f);
            Toast.makeText(a, a.getString(R.string.s2_update_denied), Toast.LENGTH_LONG).show();
        }
    }

    private static void commit(Activity a, File apk) throws IOException {
        Context app = a.getApplicationContext();
        receiver(app);
        PackageInstaller pi = app.getPackageManager().getPackageInstaller();
        PackageInstaller.SessionParams sp = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        sp.setAppPackageName(app.getPackageName());
        sp.setSize(apk.length());
        int id = pi.createSession(sp);
        try (PackageInstaller.Session s = pi.openSession(id)) {
            try (InputStream in = new FileInputStream(apk); OutputStream out = s.openWrite("base.apk", 0, apk.length())) {
                byte[] b = new byte[1 << 16]; int k;
                while ((k = in.read(b)) > 0) out.write(b, 0, k);
                s.fsync(out);
            }
            Intent i = new Intent(app.getPackageName() + ACTION).setPackage(app.getPackageName());
            PendingIntent sender = PendingIntent.getBroadcast(app, id, i, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_MUTABLE);   // mutable: the installer adds its status
            s.commit(sender.getIntentSender());
        } catch (IOException | RuntimeException e) { pi.abandonSession(id); throw e; }
        if (!apk.delete()) Log.w(TAG, "could not delete " + apk);   // the session holds its own copy
        Log.i(TAG, "install session " + id + " committed");
    }

    /** The installer's answers: its confirmation screen (the player taps Update there), or why it failed */
    private static synchronized void receiver(Context app) {
        if (receiverOn) return;
        receiverOn = true;
        BroadcastReceiver rx = new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                int st = i.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
                String msg = i.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
                Activity a = front.get();
                if (st == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                    Intent confirm = i.getParcelableExtra(Intent.EXTRA_INTENT, Intent.class);
                    if (confirm == null) return;
                    if (a != null && !gone(a)) a.startActivity(confirm);
                    else c.startActivity(confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                } else if (st == PackageInstaller.STATUS_SUCCESS) {
                    Log.i(TAG, "update installed");
                } else {
                    Log.w(TAG, "install failed: status " + st + (msg != null ? ": " + msg : ""));
                    if (st != PackageInstaller.STATUS_FAILURE_ABORTED && a != null && !gone(a))
                        msg(a, a.getString(R.string.s2_update_failed), msg != null ? msg : "the installer answered status " + st);
                }
            }
        };
        app.registerReceiver(rx, new IntentFilter(app.getPackageName() + ACTION), Context.RECEIVER_NOT_EXPORTED);
    }
}
