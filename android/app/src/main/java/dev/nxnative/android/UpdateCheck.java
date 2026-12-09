package dev.nxnative.android;

import java.net.URI;
import java.net.URISyntaxException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The in-app updater's decisions, plain Java (no Android; checked on the JVM by dm/tools/tests/test_android_update.py with UpdateCheckJvmTest): where releases
 * are published (GitHub's releases list of SOURCE), the list's JSON as Release objects (parse), which release is newer than this app (pick), the version
 * numbers, the asset's host (only GitHub's download hosts) and its SHA-256 digest. Adapted from Banana Native f906fa0b (MIT, the same file): one source
 * (no Forgejo mirror), no update channels, and Swap2-Native's version numbers (three or four parts and a suffix: 0.2.3-beta, 0.2.0.2-beta).
 */
final class UpdateCheck {
    private UpdateCheck() {}

    /** One asset of a release, as the releases API lists it: name, browser_download_url, size, digest (null when the API gives none) */
    static final class Asset {
        final String name, url, digest; final long size;
        Asset(String name, String url, long size, String digest) { this.name = name; this.url = url; this.size = size; this.digest = digest; }
    }

    /** Where releases are published: a releases API (https), the hosts its assets' browser_download_url may name (a release whose APK names another host is never offered) */
    static final class Source {
        final String name, api, accept, page; final List<String> assetHosts;
        Source(String name, String api, String accept, String page, String... assetHosts) {
            this.name = name; this.api = api; this.accept = accept; this.page = page; this.assetHosts = Arrays.asList(assetHosts);
        }
    }

    static final String GITHUB_HOST = "github.com";

    /** GitHub's releases of owner/name, the list (not /releases/latest: every Swap2-Native release is a pre-release, which /latest skips); assets on github.com, which redirects to its object storage */
    static Source github(String repo) {
        return new Source("GitHub", "https://api." + GITHUB_HOST + "/repos/" + repo + "/releases?per_page=10", "application/vnd.github+json",
                "https://" + GITHUB_HOST + "/" + repo + "/releases", GITHUB_HOST, "objects.githubusercontent.com", "release-assets.githubusercontent.com");
    }

    static final String REPO = "mamcjr/Swap2-Native";
    static final Source SOURCE = github(REPO);

    /** One release: tag_name, draft, prerelease, body and its assets, and the source that listed it */
    static final class Release {
        final String tag, body; final boolean draft, prerelease; final List<Asset> assets; final Source source;
        Release(String tag, boolean draft, boolean prerelease, String body, List<Asset> assets, Source source) {
            this.tag = tag; this.draft = draft; this.prerelease = prerelease; this.body = body; this.assets = assets; this.source = source;
        }
        Release(String tag, boolean draft, boolean prerelease, String body, List<Asset> assets) { this(tag, draft, prerelease, body, assets, SOURCE); }
    }

    /**
     * url with a cache-busting query parameter, {@code _=token}, appended with {@code ?} or {@code &} as the URL needs (before a {@code #}): each check is its own
     * cache key, so no shared cache in front of the API answers with an old list (Banana Native saw one do so for hours)
     */
    static String busted(String url, String token) {
        if (url == null) return null;
        int hash = url.indexOf('#');
        String base = hash < 0 ? url : url.substring(0, hash), frag = hash < 0 ? "" : url.substring(hash);
        String sep = base.indexOf('?') < 0 ? "?" : base.endsWith("?") || base.endsWith("&") ? "" : "&";
        return base + sep + "_=" + token + frag;
    }

    /** A releases API's answer (a JSON array of releases) as Releases of source s; IllegalArgumentException when it is not one */
    static List<Release> parse(String json, Source s) {
        Object root = Json.parse(json);
        if (!(root instanceof List)) throw new IllegalArgumentException("not a list of releases");
        List<Release> out = new ArrayList<>();
        for (Object o : (List<?>) root) {
            if (!(o instanceof Map)) continue;
            Map<?, ?> r = (Map<?, ?>) o;
            List<Asset> assets = new ArrayList<>();
            Object as = r.get("assets");
            if (as instanceof List) for (Object x : (List<?>) as) {
                if (!(x instanceof Map)) continue;
                Map<?, ?> a = (Map<?, ?>) x;
                String n = Json.str(a, "name"), u = Json.str(a, "browser_download_url");
                assets.add(new Asset(n == null ? "" : n, u == null ? "" : u, Json.num(a, "size"), Json.str(a, "digest")));
            }
            String tag = Json.str(r, "tag_name"), body = Json.str(r, "body");
            out.add(new Release(tag == null ? "" : tag, Json.bool(r, "draft"), Json.bool(r, "prerelease"), body == null ? "" : body, assets, s));
        }
        return out;
    }

    /** Whether url is an https link on one of the source's asset hosts (no other port, no user part); a null source allows no host */
    static boolean allowedAsset(String url, Source s) {
        if (url == null || s == null) return false;
        URI u;
        try { u = new URI(url); } catch (URISyntaxException e) { return false; }
        if (!"https".equals(u.getScheme()) || u.getRawUserInfo() != null || (u.getPort() != -1 && u.getPort() != 443)) return false;
        String h = u.getHost();
        return h != null && s.assetHosts.contains(h.toLowerCase(Locale.ROOT));
    }

    /** The update the dialog offers: the release, its version and its APK */
    static final class Update {
        final Release release; final int[] version; final Asset apk; final String sha256;   // sha256: lower-case hex, null when the asset has no digest
        Update(Release r, int[] v, Asset a, String sha256) { release = r; version = v; apk = a; this.sha256 = sha256; }
        String tag() { return release.tag; }
        /** The version as players read it: the tag without its v ("0.2.3-beta") */
        String label() { String t = release.tag.trim(); return t.startsWith("v") || t.startsWith("V") ? t.substring(1) : t; }
    }

    /** A version: three or four numbers (0.2.3, 0.2.0.2), then an optional suffix (-beta) that does not count. A tag may start with v */
    private static final Pattern VERSION = Pattern.compile("[vV]?(\\d{1,6})\\.(\\d{1,6})\\.(\\d{1,6})(?:\\.(\\d{1,6}))?(-[A-Za-z0-9.]+)?");
    private static final Pattern HEX = Pattern.compile("[0-9a-fA-F]{64}");

    /** A release tag's version (v0.2.3-beta, v0.2.0.2-beta), else null (names, dates and rc tags with other text are not releases the updater offers) */
    static int[] tagVersion(String tag) { return match(tag); }

    /** The app's own version (versionName, 0.2.3-beta), else null: a test app's 0.1-bringup never checks */
    static int[] appVersion(String name) { return match(name); }

    private static int[] match(String s) {
        if (s == null) return null;
        Matcher m = VERSION.matcher(s.trim());
        if (!m.matches()) return null;
        return new int[] {Integer.parseInt(m.group(1)), Integer.parseInt(m.group(2)), Integer.parseInt(m.group(3)), m.group(4) == null ? 0 : Integer.parseInt(m.group(4))};
    }

    /** Numeric comparison, part by part (0.2.10 is above 0.2.9; 0.2.0.2 above 0.2.0, which is 0.2.0.0) */
    static int compare(int[] a, int[] b) {
        for (int k = 0; k < 4; k++) if (a[k] != b[k]) return Integer.compare(a[k], b[k]);
        return 0;
    }

    static String text(int[] v) { return v[0] + "." + v[1] + "." + v[2] + (v[3] != 0 ? "." + v[3] : ""); }

    /** Marks an asset whose digest names SHA-256 but is not 64 hex digits: it cannot be verified, so it is never installed */
    static final String BAD_DIGEST = "";

    /**
     * The asset's digest field as a SHA-256: "sha256:&lt;64 hex&gt;" gives the hex in lower case; null when there is no digest or it names another algorithm
     * (nothing to check against: the size is still checked); BAD_DIGEST when it says sha256 but the value is malformed.
     */
    static String sha256(String digest) {
        if (digest == null) return null;
        String d = digest.trim();
        if (d.isEmpty()) return null;
        int c = d.indexOf(':');
        if (c < 0 || !d.substring(0, c).trim().equalsIgnoreCase("sha256")) return null;
        String hex = d.substring(c + 1).trim();
        return HEX.matcher(hex).matches() ? hex.toLowerCase(Locale.ROOT) : BAD_DIGEST;
    }

    /** A release's APK: the first asset whose name ends in .apk with an https download link on its source's asset hosts and a usable digest; null when it has none */
    static Asset apk(Release r) {
        if (r.assets == null) return null;
        for (Asset a : r.assets) {
            if (a == null || a.name == null || a.url == null) continue;
            if (!a.name.toLowerCase(Locale.ROOT).endsWith(".apk") || !allowedAsset(a.url, r.source)) continue;
            if (BAD_DIGEST.equals(sha256(a.digest))) continue;
            return a;
        }
        return null;
    }

    /**
     * The newest release above the app's version (current), or null: drafts are skipped, pre-releases count (every release is one), tags that are not
     * versions are skipped, and so is a release without an APK. The highest version wins whatever the list's order; on a tie the first in the list.
     */
    static Update pick(List<Release> releases, int[] current) {
        if (releases == null || current == null) return null;
        Update best = null;
        for (Release r : releases) {
            if (r == null || r.draft) continue;
            int[] v = tagVersion(r.tag);
            if (v == null || compare(v, current) <= 0) continue;
            if (best != null && compare(v, best.version) <= 0) continue;
            Asset a = apk(r);
            if (a == null) continue;
            best = new Update(r, v, a, sha256(a.digest));
        }
        return best;
    }

    /** "12.3 MB" */
    static String mb(long bytes) { return String.format(Locale.US, "%.1f MB", bytes / 1048576.0); }
}
