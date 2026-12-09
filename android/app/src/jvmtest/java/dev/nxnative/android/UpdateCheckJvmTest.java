package dev.nxnative.android;

import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/**
 * The in-app updater's decisions (UpdateCheck) on the JVM (no Android): version numbers and their order (Swap2-Native's: three or four parts and a suffix),
 * the release it picks (drafts, pre-releases, tags that are not versions, releases without an APK, the list's order), the asset digest and host, the
 * cache-busting of the list's URL, GitHub's JSON, and the dialog's notes (ReleaseNotes). Run by dm/tools/tests/test_android_update.py; prints "ok &lt;n&gt;"
 * and exits 0, or the first failure and exits 1. Adapted from Banana Native f906fa0b (MIT, the same file); the notes() cases are its own.
 */
public final class UpdateCheckJvmTest {
    private static int n;

    static void eq(Object want, Object got, String what) {
        if (want == null ? got != null : !want.equals(got)) throw new AssertionError(what + ": want " + want + ", got " + got);
        n++;
    }

    static String v(int[] x) { return x == null ? null : UpdateCheck.text(x); }

    static final String HEX = "ad232b1c519e8f14d1f6dbeaa2569847002714306bc93f18924dd3a7e8abe23e";

    static UpdateCheck.Asset apk(String tag) {
        String t = tag.startsWith("v") ? tag.substring(1) : tag;
        return new UpdateCheck.Asset("swap2-native-" + t + ".apk", "https://github.com/mamcjr/Swap2-Native/releases/download/" + tag + "/swap2-native-" + t + ".apk", 121312436, "sha256:" + HEX);
    }
    static UpdateCheck.Release rel(String tag, boolean draft, boolean pre, UpdateCheck.Asset... as) { return new UpdateCheck.Release(tag, draft, pre, "notes of " + tag, Arrays.asList(as)); }
    static String pick(int[] cur, UpdateCheck.Release... rs) { UpdateCheck.Update u = UpdateCheck.pick(Arrays.asList(rs), cur); return u == null ? null : u.tag(); }
    static String md(String m) { return ReleaseNotes.plain(ReleaseNotes.parse(m)); }
    static String spans(String m) {
        StringBuilder b = new StringBuilder();
        for (ReleaseNotes.Block x : ReleaseNotes.parse(m)) for (ReleaseNotes.Span sp : x.spans) b.append(sp.style).append(':').append(x.text, sp.start, sp.end).append(sp.url != null ? "->" + sp.url : "").append(';');
        return b.toString();
    }
    static String images(String m) {
        StringBuilder b = new StringBuilder();
        for (ReleaseNotes.Block x : ReleaseNotes.parse(m)) if (x.kind == ReleaseNotes.Kind.IMAGE) b.append(b.length() > 0 ? ";" : "").append(x.url).append('|').append(x.text);
        return b.toString();
    }
    static String kinds(String m) {
        StringBuilder b = new StringBuilder();
        for (ReleaseNotes.Block x : ReleaseNotes.parse(m)) b.append(x.kind).append(x.level).append(' ');
        return b.toString().trim();
    }

    static void notes() {
        eq("", md(null), "no body");
        eq("", md("  \r\n "), "blank body");
        eq("HEADING1 HEADING2 HEADING3 PARAGRAPH0", kinds("# One\n## Two ##\n### Three\nText"), "headings, closing hashes");
        eq("Two", md("## Two ##"), "closing hashes go");
        eq("a b\nc", md("a\nb\n\nc"), "lines joined, blank lines split paragraphs");
        eq("a\nb", md("a\r\n\r\nb"), "CRLF");
        eq("• one\n• two\n  • nested\n• three", md("- one\n* two\n  - nested\n+ three"), "bullets and nesting");
        eq("BULLET0 BULLET0 BULLET1 BULLET0", kinds("- one\n* two\n  - nested\n+ three"), "bullet levels");
        eq("1. first line and its next\n2) second", md("1. first line\n   and its next\n2) second"), "numbers, an item's next line");
        eq("PARAGRAPH0 NUMBER0 NUMBER1", kinds("Intro\n1. a\n   1. b"), "numbered nesting");
        eq("bold italic code link", md("**bold** *italic* `code` [link](https://x.y/z)"), "inline markers go");
        eq("BOLD:bold;ITALIC:italic;CODE:code;LINK:link->https://x.y/z;", spans("**bold** *italic* `code` [link](https://x.y/z)"), "inline spans");
        eq("BOLD:b;ITALIC:i;", spans("__b__ _i_"), "underscores");
        eq("snake_case_name stays", md("snake_case_name stays"), "underscores inside a word");
        eq("", spans("snake_case_name stays"), "no italic inside a word");
        eq("2 * 3 * 4", md("2 * 3 * 4"), "spaced stars are no emphasis");
        eq("CODE:040074A01BF12000;BOLD:040074A01BF12000: 30 fps;", spans("**`040074A01BF12000`: 30 fps** more"), "code inside bold");
        eq("CODE:a*b*c;", spans("`a*b*c`"), "no emphasis inside code");
        eq("*not italic* [x]", md("\\*not italic\\* \\[x\\]"), "escapes");
        eq("Setup: frontend guide.", md("Setup: [frontend guide](https://github.com/a/b/blob/v0.1.1/x.md)."), "link text");
        eq("LINK:guide->https://a.b/c;", spans("[guide](https://a.b/c \"title\")"), "link title goes");
        eq("before after\n[image: shot]", md("before ![shot](https://a.b/c.png)after"), "an image after its block");
        eq("PARAGRAPH0 IMAGE0", kinds("before ![shot](https://a.b/c.png)after"), "image block kinds");
        eq("https://a.b/c.png|shot", images("![shot](https://a.b/c.png)"), "image url and alt");
        eq("IMAGE0", kinds("![shot](https://a.b/c.png)"), "an image alone has no empty paragraph");
        eq("https://a.b/c.png|", images("![](https://a.b/c.png)"), "no alt");
        eq("https://a.b/c.png|a b", images("![a **b**](https://a.b/c.png \"title\")"), "alt text plain, title goes");
        eq("https://a.b/x.png|one;https://a.b/y.png|two", images("![one](https://a.b/x.png) text ![two](https://a.b/y.png)"), "two images in order");
        eq("", images("![x](http://a.b/c.png) ![y](/rel.png) ![z](javascript:alert(1)) ![w](file:///x.png)"), "only https images");
        eq("https://a.b/c.png|shot", images("<img src=\"https://a.b/c.png\" alt=\"shot\">"), "HTML img");
        eq("https://a.b/c.png?x=1&y=2|", images("<img width='300' src='https://a.b/c.png?x=1&amp;y=2'/>"), "HTML img, single quotes, entity, no alt");
        eq("", images("<img alt=\"no source\">"), "HTML img without a src");
        eq("IMAGE0", kinds("[![shot](https://a.b/c.png)](https://a.b/page)"), "an image inside a link");
        eq("BULLET0 IMAGE0 BULLET0", kinds("- one ![p](https://a.b/c.png)\n- two"), "an image after its list item");
        eq("HEADING2 PARAGRAPH0 IMAGE0 PARAGRAPH0", kinds("## H\ntext\n\n![p](https://a.b/c.png)\n\nmore"), "an image between paragraphs");
        eq("a\nb", md("a\n<!-- hidden\nlines -->\nb"), "HTML comment left out");
        eq("a", md("a <!-- unclosed"), "unclosed comment left out");
        eq("a\nb", md("a\n\n---\n\nb"), "rule left out");
        eq("https://github.com/x/y stays", md("https://github.com/x/y stays"), "bare URL as is");
        eq("**open", md("**open"), "an unclosed marker stays");
        eq("[x](", md("[x]("), "a broken link stays");
    }

    public static void main(String[] args) throws java.io.IOException {
        if (args.length == 2 && args[0].equals("notes")) {   // notes <file>: the parsed notes, then the spans, for the Python side
            String m = new String(java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(args[1])), java.nio.charset.StandardCharsets.UTF_8);
            System.out.println(md(m));
            System.out.println("--");
            System.out.println(kinds(m));
            System.out.println(spans(m));
            return;
        }
        if (args.length == 2 && args[0].equals("github")) {   // github <releases JSON>: the release a 0.2.2-beta app is offered, from a recorded answer
            String j = new String(java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(args[1])), java.nio.charset.StandardCharsets.UTF_8);
            List<UpdateCheck.Release> l = UpdateCheck.parse(j, UpdateCheck.SOURCE);
            UpdateCheck.Update u = UpdateCheck.pick(l, UpdateCheck.appVersion("0.2.2-beta"));
            System.out.println(l.size() + " " + (u == null ? "none" : u.tag() + " " + u.apk.name + " " + u.apk.size + " " + u.sha256));
            System.out.println(UpdateCheck.pick(l, UpdateCheck.appVersion("0.2.3-beta")) == null ? "latest: none" : "latest: offered");
            return;
        }
        // versions: three or four parts, an optional suffix that does not count
        eq("0.2.3", v(UpdateCheck.tagVersion("v0.2.3-beta")), "a release tag");
        eq("0.2.0.2", v(UpdateCheck.tagVersion("v0.2.0.2-beta")), "four parts");
        eq("0.2.3", v(UpdateCheck.tagVersion("0.2.3")), "bare tag, no suffix");
        eq("1.20.300", v(UpdateCheck.tagVersion("V1.20.300")), "upper-case V, several digits");
        eq(null, v(UpdateCheck.tagVersion("v0.2")), "two parts");
        eq(null, v(UpdateCheck.tagVersion("v0.2.3.4.5")), "five parts");
        eq(null, v(UpdateCheck.tagVersion("nightly")), "a name");
        eq(null, v(UpdateCheck.tagVersion("v0.2.3 beta")), "text after a space");
        eq(null, v(UpdateCheck.tagVersion("")), "empty");
        eq(null, v(UpdateCheck.tagVersion(null)), "null");
        eq("0.2.3", v(UpdateCheck.appVersion("0.2.3-beta")), "the app's versionName");
        eq(null, v(UpdateCheck.appVersion("0.1-bringup")), "the test app's: no check");
        eq(null, v(UpdateCheck.appVersion("0.1.1234567")), "a part of more than six digits");
        eq(1, Integer.signum(UpdateCheck.compare(UpdateCheck.tagVersion("v0.2.10-beta"), UpdateCheck.tagVersion("v0.2.9-beta"))), "numeric, not text");
        eq(1, Integer.signum(UpdateCheck.compare(UpdateCheck.tagVersion("v0.2.0.2-beta"), UpdateCheck.tagVersion("v0.2.0-beta"))), "a fourth part above none");
        eq(-1, Integer.signum(UpdateCheck.compare(UpdateCheck.tagVersion("v0.2.0.2-beta"), UpdateCheck.tagVersion("v0.2.1-beta"))), "0.2.0.2 below 0.2.1");
        eq(0, UpdateCheck.compare(UpdateCheck.tagVersion("v0.2.3-beta"), UpdateCheck.appVersion("0.2.3-beta")), "equal");
        eq(0, UpdateCheck.compare(UpdateCheck.tagVersion("v0.2.3"), UpdateCheck.appVersion("0.2.3-beta")), "the suffix does not count");

        // picking
        int[] cur = UpdateCheck.appVersion("0.2.2-beta");
        eq("v0.2.3-beta", pick(cur, rel("v0.2.3-beta", false, true, apk("v0.2.3-beta")), rel("v0.2.2-beta", false, true, apk("v0.2.2-beta"))), "a newer pre-release counts");
        eq("v0.2.3", pick(cur, rel("v0.2.3", false, false, apk("v0.2.3"))), "a full release too");
        eq(null, pick(cur, rel("v0.2.2-beta", false, true, apk("v0.2.2-beta")), rel("v0.2.1-beta", false, true, apk("v0.2.1-beta"))), "nothing newer");
        eq(null, pick(UpdateCheck.appVersion("0.2.3-beta"), rel("v0.2.3", false, false, apk("v0.2.3"))), "the same numbers are not newer");
        eq(null, pick(cur, rel("v0.2.5-beta", true, true, apk("v0.2.5-beta"))), "a draft is skipped");
        eq("v0.2.4-beta", pick(cur, rel("v0.2.5-beta", true, true, apk("v0.2.5-beta")), rel("v0.2.4-beta", false, true, apk("v0.2.4-beta"))), "the newest that is no draft");
        eq("v0.2.10-beta", pick(cur, rel("v0.2.9-beta", false, true, apk("v0.2.9-beta")), rel("v0.2.10-beta", false, true, apk("v0.2.10-beta")), rel("v0.2.4-beta", false, true, apk("v0.2.4-beta"))), "the highest whatever the order");
        eq("v0.2.2.1-beta", pick(cur, rel("v0.2.2.1-beta", false, true, apk("v0.2.2.1-beta"))), "a four-part hotfix above its base");
        eq("v0.2.4-beta", pick(cur, rel("nightly", false, true, apk("nightly")), rel("v0.2.4-beta", false, true, apk("v0.2.4-beta"))), "names skipped");
        UpdateCheck.Asset zip = new UpdateCheck.Asset("swap2-native-0.2.6-beta-source.zip", "https://github.com/mamcjr/Swap2-Native/releases/download/v0.2.6-beta/swap2-native-0.2.6-beta-source.zip", 10, "sha256:" + HEX);
        eq("v0.2.4-beta", pick(cur, rel("v0.2.6-beta", false, true, zip), rel("v0.2.5-beta", false, true), rel("v0.2.4-beta", false, true, apk("v0.2.4-beta"))), "a release without an APK is skipped");
        UpdateCheck.Asset http = new UpdateCheck.Asset("x.apk", "http://github.com/x.apk", 10, null);
        eq(null, pick(cur, rel("v0.2.6-beta", false, true, http)), "an APK without an https link is skipped");
        UpdateCheck.Asset other = new UpdateCheck.Asset("x.apk", "https://example.org/x.apk", 10, null);
        eq(null, pick(cur, rel("v0.2.6-beta", false, true, other)), "an APK on another host is skipped");
        UpdateCheck.Asset bad = new UpdateCheck.Asset("x.apk", "https://github.com/x/y/releases/download/v0.2.6-beta/x.apk", 10, "sha256:1234");
        eq(null, pick(cur, rel("v0.2.6-beta", false, true, bad)), "an APK whose SHA-256 is malformed is skipped");
        UpdateCheck.Asset upper = new UpdateCheck.Asset("Swap2-Native.APK", "https://github.com/x/y/releases/download/v0.2.6-beta/Swap2-Native.APK", 10, null);
        UpdateCheck.Update u = UpdateCheck.pick(Collections.singletonList(rel("v0.2.6-beta", false, true, zip, upper)), cur);
        eq("Swap2-Native.APK", u == null ? null : u.apk.name, "the .apk asset, any case, beside other assets");
        eq(null, u == null ? "x" : u.sha256, "no digest: nothing to compare");
        u = UpdateCheck.pick(Collections.singletonList(rel("v0.2.3-beta", false, true, apk("v0.2.3-beta"))), cur);
        eq(HEX, u == null ? null : u.sha256, "the digest's hex");
        eq(121312436L, u == null ? null : u.apk.size, "size");
        eq("0.2.3-beta", u == null ? null : u.label(), "the label: the tag without v");
        eq(null, UpdateCheck.pick(Collections.singletonList(rel("v0.2.3-beta", false, true, apk("v0.2.3-beta"))), null), "no app version: no update");
        eq(null, UpdateCheck.pick(null, cur), "no list");
        List<UpdateCheck.Release> withNull = Arrays.asList(null, new UpdateCheck.Release("v0.2.4-beta", false, true, null, null));
        eq(null, UpdateCheck.pick(withNull, cur), "null entries and null assets");

        // asset hosts
        UpdateCheck.Source s = UpdateCheck.SOURCE;
        eq("https://api.github.com/repos/mamcjr/Swap2-Native/releases?per_page=10", s.api, "the list, not /releases/latest (every release is a pre-release)");
        eq(true, UpdateCheck.allowedAsset("https://github.com/mamcjr/Swap2-Native/releases/download/v0.2.3-beta/swap2-native-0.2.3-beta.apk", s), "github.com");
        eq(false, UpdateCheck.allowedAsset("https://github.com.evil.org/x.apk", s), "a host that only starts with an allowed one");
        eq(false, UpdateCheck.allowedAsset("https://user@github.com/x.apk", s), "no user part");
        eq(false, UpdateCheck.allowedAsset("https://github.com:8443/x.apk", s), "no other port");
        eq(false, UpdateCheck.allowedAsset("http://github.com/x.apk", s), "no cleartext");
        eq(false, UpdateCheck.allowedAsset(null, s), "null url");
        eq(false, UpdateCheck.allowedAsset("https://github.com/x.apk", null), "null source");

        // digests
        eq(HEX, UpdateCheck.sha256("sha256:" + HEX), "sha256");
        eq(HEX, UpdateCheck.sha256("SHA256:" + HEX.toUpperCase()), "upper case");
        eq(HEX, UpdateCheck.sha256("  sha256:" + HEX + " \n"), "spaces");
        eq(null, UpdateCheck.sha256(null), "absent");
        eq(null, UpdateCheck.sha256(""), "empty");
        eq(null, UpdateCheck.sha256("sha512:" + HEX + HEX), "another algorithm: not checked");
        eq(null, UpdateCheck.sha256(HEX), "no algorithm: not checked");
        eq(UpdateCheck.BAD_DIGEST, UpdateCheck.sha256("sha256:" + HEX.substring(1)), "63 digits");
        eq(UpdateCheck.BAD_DIGEST, UpdateCheck.sha256("sha256:" + HEX.substring(1) + "g"), "not hex");

        // cache-busting of the releases list's URL (Updater.releases asks UpdateCheck.busted(source.api, <now>))
        eq(s.api + "&_=t", UpdateCheck.busted(s.api, "t"), "a URL with a query: & and the token");
        eq("https://example.test/releases?_=t", UpdateCheck.busted("https://example.test/releases", "t"), "a URL without a query: ?");
        eq("https://example.test/releases?_=t", UpdateCheck.busted("https://example.test/releases?", "t"), "a bare ? gets no &");
        eq("https://example.test/r?a=1&_=t#x", UpdateCheck.busted("https://example.test/r?a=1#x", "t"), "before a fragment");
        eq(null, UpdateCheck.busted(null, "t"), "null");

        // release notes (ReleaseNotes)
        notes();
        eq("115.7 MB", UpdateCheck.mb(121312436), "size text");

        System.out.println("ok " + n);
    }
}
