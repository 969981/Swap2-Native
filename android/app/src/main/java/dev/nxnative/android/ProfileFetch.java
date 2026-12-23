package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URI;
import java.net.URISyntaxException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Profiles and shader delta manifests downloaded from the repository, with the APK's copy as the fallback (android/PROFILES.md). The data branch
 * (scripts/profiles_publish.py writes it) has a manifest.tsv:
 * <pre>
 * format	1
 * file	games/&lt;title ID&gt;/&lt;shader inputs&gt;/game.tsv	&lt;SHA-256&gt;	&lt;size&gt;
 * file	games/&lt;title ID&gt;/&lt;shader inputs&gt;/vk_delta-&lt;DMSH_VK_CHAIN&gt;.tsv	&lt;SHA-256&gt;	&lt;size&gt;
 * </pre>
 * The app takes only the files of its own games, of the shader inputs digest its profile has (the shader tables and keys are the APK's, so a profile of other inputs
 * would describe shaders this APK does not build) and of its own shader chain. Only data the launcher and the shader step already read at run time is taken, never code:
 * <ul>
 * <li>game.tsv: the launcher's keys (Game resolution, Scene resolution, foliage, effects, frame hold, low-RAM keys, release date), when its build rows are the APK's.
 *     The rewriter and the shader tables keep the APK's game.tsv (they are pack and library inputs: a change there needs an APK).</li>
 * <li>vk_delta-&lt;chain&gt;.tsv: the shader delta manifest (ShaderLibs.toTranslate, restamp, and vk_android_build.py through DMSH_VK_MANIFEST), when its version, game and
 *     inputs rows are this APK's.</li>
 * </ul>
 * The fetch is an anonymous GET of fixed paths: nothing about the user or the phone is sent. A file is kept only when its SHA-256 and size are the manifest's; the
 * manifest is written last, so a stopped fetch leaves the previous complete copy. No network, a timeout, a bad manifest: the cache stays as it was, and without a cache
 * the APK's copy is what counts. No Android classes: the JVM test (android/app/src/jvmtest ProfileFetchJvmTest) runs it.
 */
final class ProfileFetch {
    private ProfileFetch() {}

    static final String MANIFEST = "manifest.tsv";
    static final long MAX_MANIFEST = 1L << 20, MAX_FILE = 64L << 20;

    /** One GET of a whole body, at most max bytes (tests replace it) */
    interface Getter { byte[] get(String url, long max) throws IOException; }

    /** The manifest's files: path → { SHA-256, size }; null when it is not format 1 */
    static Map<String, String[]> parse(String text) {
        Map<String, String[]> out = new LinkedHashMap<>();
        boolean format = false;
        for (String l : text.split("\r?\n")) {
            String[] c = l.split("\t", -1);
            if (c.length == 2 && c[0].equals("format")) format = c[1].trim().equals("1");
            else if (c.length == 4 && c[0].equals("file") && safePath(c[1]) && c[2].matches("[0-9a-f]{64}") && c[3].matches("[0-9]{1,12}")) out.put(c[1], new String[] {c[2], c[3]});
        }
        return format ? out : null;
    }

    /** games/&lt;title ID&gt;/&lt;inputs&gt;/(game.tsv | vk_delta-&lt;chain&gt;.tsv): no other name, so a manifest cannot write anywhere else */
    static boolean safePath(String p) { return p.matches("games/[0-9A-F]{16}/[0-9a-f]{12}/(game\\.tsv|vk_delta-[0-9a-f]{12}\\.tsv)"); }

    static String gamePath(Profile p) { return "games/" + p.titleId + "/" + p.shaderInputs + "/game.tsv"; }

    static String deltaPath(Profile p, String chain) { return "games/" + p.titleId + "/" + p.shaderInputs + "/vk_delta-" + chain + ".tsv"; }

    /** The paths this APK takes: its built-in games' (a profile folder's inputs are "unknown": it has no downloaded copy) */
    static List<String> wanted(List<Profile> ps, String chain) {
        List<String> out = new ArrayList<>();
        for (Profile p : ps) {
            if (!p.shaderInputs.matches("[0-9a-f]{12}")) continue;
            out.add(gamePath(p));
            if (chain != null && chain.matches("[0-9a-f]{12}")) out.add(deltaPath(p, chain));
        }
        return out;
    }

    /**
     * Brings the cache (dir) up to the repository's manifest at base (ends in '/'): the wanted files it lists are downloaded when the cache's differ, checked, and
     * kept; wanted files it no longer lists are deleted; then its manifest is written. → the files that changed (network: call off the UI thread); IOException when
     * the manifest cannot be had (the cache is left as it was)
     */
    static int fetch(File dir, String base, List<Profile> ps, String chain, Getter get) throws IOException {
        Map<String, String[]> m = parse(new String(get.get(base + MANIFEST, MAX_MANIFEST), StandardCharsets.UTF_8));
        if (m == null) throw new IOException(base + MANIFEST + ": not a format 1 manifest");
        int changed = 0;
        for (String path : wanted(ps, chain)) {
            File f = new File(dir, path);
            String[] want = m.get(path);
            if (want == null) { if (f.delete()) changed++; continue; }
            if (f.isFile() && want[0].equals(sha256(f)) && f.length() == Long.parseLong(want[1])) continue;
            long size = Long.parseLong(want[1]);
            if (size > MAX_FILE) throw new IOException(path + ": " + size + " bytes, more than " + MAX_FILE);
            byte[] b = get.get(base + path, size);
            if (b.length != size || !want[0].equals(hex(sha(b)))) throw new IOException(path + ": not the manifest's file (" + b.length + " bytes)");
            write(f, b);
            changed++;
        }
        write(new File(dir, MANIFEST), manifestText(m, wanted(ps, chain)).getBytes(StandardCharsets.UTF_8));
        return changed;
    }

    /** The cache's manifest: the repository's rows of the wanted files only */
    private static String manifestText(Map<String, String[]> m, List<String> wanted) {
        StringBuilder b = new StringBuilder("format\t1\n");
        for (String p : wanted) { String[] v = m.get(p); if (v != null) b.append("file\t").append(p).append('\t').append(v[0]).append('\t').append(v[1]).append('\n'); }
        return b.toString();
    }

    /**
     * Applies the cache (dir) to the APK's profiles: a cached file counts only when the cache's manifest has its SHA-256 and size, and only as the class comment says.
     * → the log lines ("[RED] " for a file that does not fit this APK: the APK's copy counts then)
     */
    static List<String> apply(File dir, List<Profile> ps, String chain) {
        List<String> log = new ArrayList<>();
        Map<String, String[]> m;
        try { m = parse(new String(Files.readAllBytes(new File(dir, MANIFEST).toPath()), StandardCharsets.UTF_8)); }
        catch (IOException e) { return log; }   // never fetched: the APK's profiles
        if (m == null) return log;
        for (Profile p : ps) {
            if (!p.shaderInputs.matches("[0-9a-f]{12}")) continue;
            File g = checked(dir, m, gamePath(p));
            if (g != null) {
                Profile d = Profile.read(g.getParentFile(), p.titleId, g);
                if (d == null) log.add("[RED] profiles: " + gamePath(p) + " cannot be read: the APK's profile counts");
                else if (!d.buildMap().equals(p.buildMap())) log.add("[RED] profiles: " + gamePath(p) + " has other builds than this APK's profile: the APK's counts");
                else { p.launcherKeys(d); log.add("profiles: " + p.titleId + ": the downloaded game.tsv's launcher keys"); }
            }
            if (chain == null) continue;
            File v = checked(dir, m, deltaPath(p, chain));
            if (v != null) {
                String[] r = delta(v, chain, p.titleId, p.shaderInputs);
                if (r == null) log.add("[RED] profiles: " + deltaPath(p, chain) + " is not this APK's version, game and inputs: the APK's delta counts");
                else { p.delta = r[0]; p.stamp = r[1]; p.deltaFile = v.getPath(); log.add("profiles: " + p.titleId + ": the downloaded shader delta"); }
            }
        }
        return log;
    }

    /** The cached file of a path when the manifest has it and it is that file, else null */
    private static File checked(File dir, Map<String, String[]> m, String path) {
        String[] want = m.get(path);
        File f = new File(dir, path);
        if (want == null || !f.isFile() || f.length() != Long.parseLong(want[1])) return null;
        try { return want[0].equals(sha256(f)) ? f : null; } catch (IOException e) { return null; }
    }

    /**
     * A delta manifest's "from" rows ("version=count", ',' between them) and "stamp" rows ("version:old:new", ';' between them), as build.gradle's deltaOf and stampOf
     * make them; null unless its version, game and inputs rows are the ones given
     */
    static String[] delta(File f, String version, String game, String inputs) {
        String v = null, g = null, in = null;
        List<String> from = new ArrayList<>(), stamp = new ArrayList<>();
        try {
            for (String l : Files.readAllLines(f.toPath(), StandardCharsets.UTF_8)) {
                String[] c = l.split("\t", -1);
                if (c.length == 2 && c[0].equals("version")) v = c[1];
                else if (c.length == 2 && c[0].equals("game")) g = c[1];
                else if (c.length == 2 && c[0].equals("inputs")) in = c[1];
                else if (c.length == 3 && c[0].equals("from") && c[1].matches("[0-9a-f]{12}") && c[2].matches("\\d+")) from.add(c[1] + "=" + c[2]);
                else if (c.length == 4 && c[0].equals("stamp") && c[1].matches("[0-9a-f]{12}") && c[2].matches("[0-9a-f]{64}") && c[3].matches("[0-9a-f]{64}"))
                    stamp.add(c[1] + ":" + c[2] + ":" + c[3]);
            }
        } catch (IOException | RuntimeException e) { return null; }
        if (!version.equals(v) || !game.equals(g) || !inputs.equals(in)) return null;
        return new String[] {String.join(",", from), String.join(";", stamp)};
    }

    /**
     * Puts the delta manifest that counts where vk_android_build.py reads it (gameDir: dm/games/&lt;id&gt; of the unpacked tools): the downloaded file (a path, from apply),
     * or, with "", the APK's again. The APK's is kept the first time as vk_delta.tsv.apk (or vk_delta.tsv.none when the APK has none), so it can always come back.
     * → "downloaded" or "the APK's"
     */
    static String useDelta(File gameDir, String downloaded) throws IOException {
        File cur = new File(gameDir, "vk_delta.tsv"), apk = new File(gameDir, "vk_delta.tsv.apk"), none = new File(gameDir, "vk_delta.tsv.none");
        boolean kept = apk.isFile() || none.isFile();
        File d = downloaded.isEmpty() ? null : new File(downloaded);
        if (d != null && d.isFile()) {
            if (!kept) {
                if (cur.isFile()) write(apk, Files.readAllBytes(cur.toPath()));
                else write(none, new byte[0]);
            }
            write(cur, Files.readAllBytes(d.toPath()));
            return "downloaded";
        }
        if (apk.isFile()) write(cur, Files.readAllBytes(apk.toPath()));
        else if (none.isFile()) Files.deleteIfExists(cur.toPath());
        return "the APK's";
    }

    /** The real GET: https only, no redirect off https, no cookies or headers about the phone */
    static final Getter HTTPS = (url, max) -> {
        if (!url.startsWith("https://")) throw new IOException("not an https link: " + url);
        URI uri;
        try { uri = new URI(url); }
        catch (URISyntaxException e) { throw new IOException("invalid https link: " + url, e); }
        HttpURLConnection c = (HttpURLConnection) uri.toURL().openConnection();
        try {
            c.setRequestProperty("User-Agent", "Swap2-Native-profiles");
            c.setConnectTimeout(10000);
            c.setReadTimeout(20000);
            c.setUseCaches(false);
            int code = c.getResponseCode();
            if (code != 200) throw new IOException(url + ": HTTP " + code);
            if (!c.getURL().getProtocol().equals("https")) throw new IOException(url + ": redirected off https");
            try (InputStream in = c.getInputStream()) {
                byte[] b = in.readNBytes((int) Math.min(Integer.MAX_VALUE - 8, max + 1));
                if (b.length > max) throw new IOException(url + ": more than " + max + " bytes");
                return b;
            }
        } finally {
            c.disconnect();
        }
    };

    private static void write(File f, byte[] b) throws IOException {
        File p = f.getParentFile();
        if (!p.isDirectory() && !p.mkdirs()) throw new IOException("cannot make " + p);
        File tmp = new File(p, f.getName() + ".tmp");
        Files.write(tmp.toPath(), b);
        Files.move(tmp.toPath(), f.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }

    static String sha256(File f) throws IOException { return hex(sha(Files.readAllBytes(f.toPath()))); }

    private static byte[] sha(byte[] b) {
        try { return MessageDigest.getInstance("SHA-256").digest(b); } catch (NoSuchAlgorithmException e) { throw new IllegalStateException(e); }
    }

    private static String hex(byte[] b) {
        StringBuilder s = new StringBuilder();
        for (byte x : b) s.append(String.format(Locale.ROOT, "%02x", x));
        return s.toString();
    }
}
