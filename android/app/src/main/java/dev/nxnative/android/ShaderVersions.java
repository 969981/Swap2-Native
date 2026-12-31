package dev.nxnative.android;

/**
 * The app versions each shader library version (DMSH_VK_CHAIN, a hash such as b103fbe53956) came with, so the launcher can say which app a library is for
 * ("0.2.1-beta – 0.2.3-beta", "0.2.4.1-beta or later") instead of the hash, which tells a player nothing. One row per release that changed the shader chain, oldest
 * first: its version, the first release that made it and the last one before the next row's (null for the newest: this and later apps until the chain changes
 * again). A release that changes DMSH_VK_CHAIN adds its row (dm/tools/tests/test_android_shader_versions.py checks that dmsh_chain_vk.h's version is here).
 */
final class ShaderVersions {
    private ShaderVersions() {}

    private static final String[][] KNOWN = {
        {"e3d2789e93f6", "0.1.8.7-beta", "0.1.9.3-beta"},
        {"706d0c7262fa", "0.2.0-beta", "0.2.0.2-beta"},
        {"b103fbe53956", "0.2.1-beta", "0.2.3-beta"},
        {"e6fc460985c3", "0.2.4-beta", "0.2.4-beta"},
        {"223b4be0c856", "0.2.4.1-beta", "0.2.5-beta"},
        {"ae007b6c56ae", "0.2.6-beta", "0.2.7-beta"},
        {"9a3aedfd1cf0", "0.2.8-beta", "0.2.8.1-beta"},
        {"42a1aa8ccc80", "0.2.9-beta", null},
    };

    /**
     * The app versions a library version is for, in the user's language: "first – last", the version for one release, "first or later" for the newest; the hash
     * itself when it is no release's
     */
    static String label(android.content.Context c, String v) {
        if (v == null) return "";
        for (String[] r : KNOWN) {
            if (!r[0].equals(v)) continue;
            if (r[2] == null) return c.getString(R.string.s2_shaders_app_or_later, r[1]);
            return r[1].equals(r[2]) ? r[1] : r[1] + " – " + r[2];
        }
        if (v.equals(BuildConfig.NX_DMSH_VK_CHAIN)) return c.getString(R.string.s2_shaders_app_or_later, BuildConfig.VERSION_NAME);   // a build between releases
        return v;
    }

    /** The label of this app's own library version */
    static String current(android.content.Context c) { return label(c, BuildConfig.NX_DMSH_VK_CHAIN); }
}
