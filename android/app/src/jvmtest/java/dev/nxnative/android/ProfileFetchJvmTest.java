package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.List;

/**
 * ProfileFetch on the JVM, driven by dm/tools/tests/test_android_profile_fetch.py (a stub BuildConfig gives the APK's profiles). The "server" is a folder: a URL
 * srv:/&lt;path&gt; reads &lt;server&gt;/&lt;path&gt;. Commands, one per run:
 * <pre>
 * fetch &lt;cache&gt; &lt;server&gt; &lt;chain&gt;   → "fetch &lt;files changed&gt;" or "fetch error &lt;message&gt;"
 * apply &lt;cache&gt; &lt;chain&gt;            → its log lines, then "p &lt;title ID&gt; delta=&lt;rows&gt; stamp=&lt;rows&gt; fps=&lt;fps_hold&gt; file=&lt;yes|no&gt;" per profile
 * use &lt;game dir&gt; &lt;file or -&gt;        → "use &lt;downloaded | the APK's&gt;"
 * </pre>
 */
public final class ProfileFetchJvmTest {
    public static void main(String[] a) throws IOException {
        List<Profile> ps = Profile.parse(BuildConfig.NX_PROFILES);
        switch (a[0]) {
            case "fetch": {
                File srv = new File(a[2]);
                ProfileFetch.Getter get = (url, max) -> {
                    if (!url.startsWith("srv:/")) throw new IOException("not the test server: " + url);
                    File f = new File(srv, url.substring(5));
                    if (!f.isFile()) throw new IOException(url + ": HTTP 404");
                    byte[] b = Files.readAllBytes(f.toPath());
                    if (b.length > max) throw new IOException(url + ": more than " + max + " bytes");
                    return b;
                };
                try { System.out.println("fetch " + ProfileFetch.fetch(new File(a[1]), "srv:/", ps, a[3], get)); }
                catch (IOException e) { System.out.println("fetch error " + e.getMessage()); }
                break;
            }
            case "apply": {
                for (String l : ProfileFetch.apply(new File(a[1]), ps, a[2])) System.out.println(l);
                for (Profile p : ps) System.out.println("p " + p.titleId + " delta=" + p.delta + " stamp=" + p.stamp + " fps=" + p.fpsHold + " file=" + (p.deltaFile.isEmpty() ? "no" : "yes"));
                break;
            }
            case "use":
                System.out.println("use " + ProfileFetch.useDelta(new File(a[1]), a[2].equals("-") ? "" : a[2]));
                break;
            case "reject-url":
                try { ProfileFetch.HTTPS.get(a[1], 1); throw new AssertionError("invalid URL accepted"); }
                catch (IOException e) { System.out.println("reject " + e.getMessage()); }
                break;
            default:
                throw new IllegalArgumentException(a[0]);
        }
    }
}
