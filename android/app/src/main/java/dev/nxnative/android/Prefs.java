package dev.nxnative.android;

import android.content.Context;
import android.content.SharedPreferences;

/** The launcher's own settings (the on-screen controls keep theirs in TouchControls): the overlay over the game, frame generation. */
final class Prefs {
    static boolean adbControl(Context c) { return !BuildConfig.NX_PLAY || of(c).getBoolean("adb_control", false); }
    static void adbControl(Context c, boolean on) { of(c).edit().putBoolean("adb_control", on).commit(); }
    private Prefs() {}

    /**
     * A settings file, read again whenever another process has written it. The launcher and the game (GameActivity, in its own process :game) each keep the file in memory:
     * with MODE_PRIVATE a change made in the game's panel stayed unseen by the launcher, whose next write put its old copy back over it, so in-game settings came back
     * as they were. MODE_MULTI_PROCESS reloads the file on each getSharedPreferences when it changed on disk (deprecated, still honoured), so every access goes through
     * here, and writes use commit(): written before the call returns, so Stop (which ends the game's process) cannot drop one still queued by apply().
     */
    @SuppressWarnings("deprecation")
    static SharedPreferences open(Context c, String name) { return c.getSharedPreferences(name, Context.MODE_MULTI_PROCESS); }
    static SharedPreferences of(Context c) { return open(c, "launcher"); }

    /** The overlay over the game (master switch: the frame rate and the other items top right, Overlay; the build tag top left is always shown); on by default. DM_OVERLAY=0 / 1 in env.txt overrides it for a run. */
    static boolean overlay(Context c) { return of(c).getBoolean("overlay", true); }
    static void overlay(Context c, boolean on) { of(c).edit().putBoolean("overlay", on).commit(); }

    /** One item of the overlay (Overlay.ITEMS); on by default but the build name and the 1% Low, shown only while the overlay is on */
    static boolean overlayItem(Context c, String key) { return of(c).getBoolean("overlay_" + key, !"tag".equals(key) && !"low1".equals(key)); }   // the build name is off unless asked for (2026-11-08); the 1% Low too (2026-12-13: saved settings keep it off)
    static void overlayItem(Context c, String key, boolean on) { of(c).edit().putBoolean("overlay_" + key, on).commit(); }
    /**
     * The performance overlay's style (PerformanceOverlay): 0 compact (default), 1 detailed, 2 the frame rate alone. Kept as overlay_detail with overlay_fps_only over
     * it, so an install from before the third style keeps its choice.
     */
    static int overlayStyle(Context c) { return of(c).getBoolean("overlay_fps_only", false) ? 2 : of(c).getBoolean("overlay_detail", false) ? 1 : 0; }
    static void overlayStyle(Context c, int style) { of(c).edit().putBoolean("overlay_fps_only", style == 2).putBoolean("overlay_detail", style == 1).commit(); }
    /** The overlay's panels' share of their alpha, 0 to 1 (1 by default): the text keeps its own (PerformanceOverlay.fill); overlay_opacity still fades the whole view */
    static float overlayBackground(Context c) { float v = of(c).getFloat("overlay_bg", 1); return Float.isFinite(v) ? Math.max(0, Math.min(1, v)) : 1; }
    /** The overlay's frame rate in green / yellow / red against the frame rate cap in effect (off by default; PerformanceOverlay.fpsColor) */
    static boolean overlayFpsColor(Context c) { return of(c).getBoolean("overlay_fps_color", false); }
    static void overlayFpsColor(Context c, boolean on) { of(c).edit().putBoolean("overlay_fps_color", on).commit(); }

    /** The game's window size (Game resolution): DM_WINDOW_SIZE for the host (loader.c window_apply), 1080p (default), original, 720p or 540p. DM_WINDOW_SIZE in env.txt overrides it for a run.
     *  A game whose profile has graphics_scale rows gets the graphics scale and operation mode that give the size instead (Profile.resolutionEnv).
     *  The stored value is the size itself; new sizes go at the end so the list's first entries keep their places. */
    static final String[] WINDOWS = {"1920x1080", "original", "1280x720", "960x540"}, WINDOW_NAMES = {"Phone 1080p (1920x1080)", "Original (the game's own size)", "Phone 720p (1280x720)", "Phone 540p (960x540)"},
            WINDOW_SHORT = {"1080p", "Original", "720p", "540p"};
    /** A window size's name in the lists, its short name for a settings row (short); the value itself when it is none of WINDOWS (an env.txt-style size) */
    static String windowName(String v, boolean shortName) {
        int i = java.util.Arrays.asList(WINDOWS).indexOf(v);
        return i < 0 ? v : (shortName ? WINDOW_SHORT : WINDOW_NAMES)[i];
    }
    /** WINDOWS' names and short names in the user's language (WINDOW_NAMES and WINDOW_SHORT are their English) */
    private static final int[] WINDOW_NAME_TEXTS = {R.string.s2s_window_1080p, R.string.s2s_window_original, R.string.s2s_window_720p, R.string.s2s_window_540p},
            WINDOW_SHORT_TEXTS = {R.string.s2s_window_1080p_short, R.string.s2s_window_original_short, R.string.s2s_window_720p_short, R.string.s2s_window_540p_short};
    static String windowName(Context c, String v, boolean shortName) {
        int i = java.util.Arrays.asList(WINDOWS).indexOf(v);
        if (i < 0 && v != null && v.matches("[0-9]+x[0-9]+")) return shortName ? v.substring(v.indexOf('x') + 1) + "p" : v.substring(v.indexOf('x') + 1) + "p (" + v + ")";   // a profile's own size (Profile.windowChoices)
        return i < 0 ? v : c.getString((shortName ? WINDOW_SHORT_TEXTS : WINDOW_NAME_TEXTS)[i]);
    }
    static String windowName(Context c, int i) { return c.getString(WINDOW_NAME_TEXTS[i]); }
    static String window(Context c) { return of(c).getString("window", WINDOWS[0]); }
    static void window(Context c, String v) { of(c).edit().putString("window", v).commit(); }

    // ---- A game's own settings (its Manage sheet › Game settings, the in-game panel), stored per title ID as "<key>@<title ID>"; a game without its own value
    // takes the default (the main screen's Settings, global). DKB with nothing of its own set runs exactly as before ----
    static String gameKey(String key, String titleId) { return key + "@" + titleId; }

    /** The game's window size: its own choice, else the default (window(c)) */
    static String gameWindow(Context c, String titleId) { return supportedWindow(titleId, of(c).getString(gameKey("window", titleId), window(c))); }
    static String defaultWindow(Context c, String titleId) { return supportedWindow(titleId, window(c)); }
    private static String supportedWindow(String titleId, String requested) {
        Profile p = Profile.of(titleId);
        return p == null ? requested : p.windowChoice(requested);
    }
    /** null: back to the default */
    static void gameWindow(Context c, String titleId, String v) { put(c, gameKey("window", titleId), v); }
    static boolean ownWindow(Context c, String titleId) { return of(c).contains(gameKey("window", titleId)); }

    static boolean nativeSceneSize(Context c, String titleId) { return of(c).getBoolean(gameKey("native_scene_size", titleId), false); }
    static void nativeSceneSize(Context c, String titleId, boolean on) {
        String key = gameKey("native_scene_size", titleId);
        SharedPreferences.Editor edit = of(c).edit();
        if (on) edit.putBoolean(key, true); else edit.remove(key);
        edit.commit();
    }

    /**
     * The frame rate cap (the in-game panel): -1 = not set (the game profile's fps_target), 0 = the game's own, else 15, 20, 30 or 60. DM_FPS_TARGET for the host at
     * start, and Native.fpsCapSet while the game runs. A DM_FPS_TARGET line in env.txt overrides it for a run. 40 and 45 are no longer offered (they did not hold):
     * a stored 40 or 45 reads as the next lower cap (capOf), so an older install keeps a working choice.
     */
    static final int[] FPS_CAPS = {0, 60, 30, 20, 15};
    /** A stored cap as one of FPS_CAPS: -1 and 0 as they are, else the highest offered cap at or below it (45 → 30), the game's own when none is */
    static int capOf(int v) {
        if (v <= 0) return v;
        int best = 0;
        for (int k : FPS_CAPS) if (k > 0 && k <= v && k > best) best = k;
        return best;
    }
    static int fpsCap(Context c) { return capOf(of(c).getInt("fps_cap", -1)); }
    static void fpsCap(Context c, int v) { of(c).edit().putInt("fps_cap", v).commit(); }
    /** The game's cap: its own (set in its Game settings or its in-game panel), else the default */
    static int fpsCap(Context c, String titleId) { return capOf(of(c).getInt(gameKey("fps_cap", titleId), fpsCap(c))); }

    /**
     * Whether the host found that this game picks its own frame rate (its cap status reports no rate it can hold: Native.fpsCapStatus rates 0), as the last run
     * saw it: its Game settings and its in-game panel then show no cap choices, which would do nothing. Written by GameActivity and the panel while the game runs.
     */
    static boolean ownRate(Context c, String titleId) { return of(c).getBoolean(gameKey("own_rate", titleId), false); }
    static void ownRate(Context c, String titleId, boolean v) { if (ownRate(c, titleId) != v) of(c).edit().putBoolean(gameKey("own_rate", titleId), v).commit(); }
    /** null: back to the default */
    static void fpsCap(Context c, String titleId, Integer v) {
        if (v == null) of(c).edit().remove(gameKey("fps_cap", titleId)).commit();
        else of(c).edit().putInt(gameKey("fps_cap", titleId), v).commit();
    }
    static boolean ownFpsCap(Context c, String titleId) { return of(c).contains(gameKey("fps_cap", titleId)); }

    /**
     * The game's upscaler (its Game settings › Upscaler; only for a game whose shader map has agl's NDSR networks, Profile.hasNdsr): NDSR_NET (the game's own
     * network) or NDSR_FSR (FSR 1 EASU in its place: DM_VK_NDSR=fsr with the profile's input encoding, Profile.ndsrEnv). Without the player's choice, the profile's
     * default (Profile.ndsrDefault: its ndsr_default row, else the network); a choice equal to that default is not kept, so Restore defaults and a later change of the
     * profile's default both reach it. Lines of env.txt, the game's extra environment lines or env-&lt;title ID&gt;.txt win over it for a run
     */
    static final String NDSR_NET = "net", NDSR_FSR = "fsr";
    static String ndsr(Context c, String titleId) {
        String v = of(c).getString(gameKey("ndsr", titleId), null);
        if (NDSR_FSR.equals(v) || NDSR_NET.equals(v)) return v;
        Profile p = Profile.of(titleId);
        return p != null ? p.ndsrDefault() : NDSR_NET;
    }
    /** null: back to the profile's default */
    static void ndsr(Context c, String titleId, String v) {
        Profile p = Profile.of(titleId);
        String def = p != null ? p.ndsrDefault() : NDSR_NET;
        put(c, gameKey("ndsr", titleId), (NDSR_FSR.equals(v) || NDSR_NET.equals(v)) && !v.equals(def) ? v : null);
    }

    /**
     * The game's scene resolution (its Game settings › Scene resolution; only for a game whose profile has scene_scale_palette, Profile.hasScene): false, the
     * default (the game's own palette), or true: 720p, the RomFS overlay SceneOverlay makes from the player's own files (DM_ROMFS_OVERLAY)
     */
    static boolean scene720(Context c, String titleId) { return of(c).getBoolean(gameKey("scene_720p", titleId), false); }
    static void scene720(Context c, String titleId, boolean on) {
        if (on) of(c).edit().putBoolean(gameKey("scene_720p", titleId), true).commit();
        else of(c).edit().remove(gameKey("scene_720p", titleId)).commit();
    }

    /**
     * The scale of the game's Scene resolution choice (one of its profile's presets, Profile.scenePresets), null for the game's own palette. A choice made before
     * the presets (scene_720p on) is the profile's first preset; a scale the profile no longer offers falls back to the game's own
     */
    static String sceneScale(Context c, String titleId, Profile p) {
        if (p == null || !p.hasScene()) return null;
        java.util.Map<String, String> pre = p.scenePresets();
        String v = of(c).getString(gameKey("scene_scale", titleId), null);
        if (v != null) return pre.containsValue(v) ? v : null;
        return scene720(c, titleId) && !pre.isEmpty() ? pre.values().iterator().next() : null;
    }
    static void sceneScale(Context c, String titleId, String scale) {
        SharedPreferences.Editor e = of(c).edit().remove(gameKey("scene_720p", titleId));
        if (scale == null) e.remove(gameKey("scene_scale", titleId)); else e.putString(gameKey("scene_scale", titleId), scale);
        e.commit();
    }
    /**
     * The game's Ground foliage level (one of its profile's foliage_off levels, Profile.foliageLevels: reduced, lowest), null for the game's own (the default). A
     * level the profile no longer offers falls back to the game's own
     */
    static String foliage(Context c, String titleId, Profile p) {
        if (p == null || !p.hasFoliage()) return null;
        String v = of(c).getString(gameKey("foliage", titleId), null);
        return v != null && p.foliageLevels().containsKey(v) ? v : null;
    }
    static void foliage(Context c, String titleId, String level) {
        if (level == null) of(c).edit().remove(gameKey("foliage", titleId)).commit(); else of(c).edit().putString(gameKey("foliage", titleId), level).commit();
    }
    /**
     * The game's language (Game settings › Game language): what the host gives the game as the system's language (DM_LANG, hle_oe.c GetDesiredLanguage and the
     * region that fits it). "" is the host's default, US English, as before the setting; "device" is the phone's own language (deviceGameLang); else a Switch
     * language code, one of GAME_LANGS. A game shows it only where it has that language: the game itself falls back to its own default otherwise
     */
    static final String[] GAME_LANGS = {"en-US", "en-GB", "pt-BR", "pt", "es-419", "es", "fr", "fr-CA", "de", "it", "nl", "ru", "ja", "ko", "zh-Hans", "zh-Hant"};
    static String gameLang(Context c, String titleId) { return of(c).getString(gameKey("game_lang", titleId), ""); }
    static void gameLang(Context c, String titleId, String v) {
        if (v == null || v.isEmpty()) of(c).edit().remove(gameKey("game_lang", titleId)).commit(); else of(c).edit().putString(gameKey("game_lang", titleId), v).commit();
    }
    /** The Switch language code nearest the phone's language (the host's codes: nn::settings::Language, with zh-Hans / zh-Hant for Chinese); US English otherwise */
    static String deviceGameLang() {
        java.util.Locale l = java.util.Locale.getDefault();
        String lang = l.getLanguage(), country = l.getCountry(), script = l.getScript();
        switch (lang) {
            case "pt": return country.equals("BR") ? "pt-BR" : "pt";
            case "en": return java.util.Arrays.asList("GB", "IE", "AU", "NZ", "ZA", "IN").contains(country) ? "en-GB" : "en-US";
            case "es": return country.equals("ES") ? "es" : "es-419";
            case "fr": return country.equals("CA") ? "fr-CA" : "fr";
            case "zh": return script.equals("Hant") || java.util.Arrays.asList("TW", "HK", "MO").contains(country) ? "zh-Hant" : "zh-Hans";
            case "de": case "it": case "nl": case "ru": case "ja": case "ko": return lang;
            default: return "en-US";
        }
    }
    /** The code the host gets for a choice (gameLang), null for the host's default */
    static String gameLangCode(String choice) { return choice == null || choice.isEmpty() ? null : choice.equals("device") ? deviceGameLang() : choice; }
    /** A language code's name in the app's language (Locale's own names: "português (Brasil)", "espanhol (América Latina)") */
    static String langName(String code) {
        java.util.Locale l = java.util.Locale.forLanguageTag(code);
        String n = l.getDisplayName(java.util.Locale.getDefault());
        return n.isEmpty() ? code : Character.toUpperCase(n.charAt(0)) + n.substring(1);
    }
    /** The label of a preset's scale (Profile.scenePresets), the scale itself when the profile has no label for it */
    static String sceneLabel(Profile p, String scale) {
        for (java.util.Map.Entry<String, String> e : p.scenePresets().entrySet()) if (e.getValue().equals(scale)) return e.getKey();
        return scale;
    }

    /** Pause on return (per game, on by default): the game's screen coming back from the background shows it paused, suspended until a tap (GameActivity.onStart) */
    static boolean pauseOnReturn(Context c, String titleId) { return of(c).getBoolean(gameKey("pause_return", titleId), true); }
    static void pauseOnReturn(Context c, String titleId, boolean on) { of(c).edit().putBoolean(gameKey("pause_return", titleId), on).commit(); }

    /**
     * The game's own environment lines (KEY=VALUE, one a line; its Game settings), given to the host after the launcher's settings and env.txt, so they win for
     * this game; env-&lt;title ID&gt;.txt in the app's folder (adb) comes after them. "" = none
     */
    static String gameEnv(Context c, String titleId) { return of(c).getString(gameKey("env", titleId), ""); }
    static void gameEnv(Context c, String titleId, String text) { put(c, gameKey("env", titleId), text == null || text.trim().isEmpty() ? null : text.trim()); }

    private static void put(Context c, String key, String v) {
        if (v == null) of(c).edit().remove(key).commit();
        else of(c).edit().putString(key, v).commit();
    }

    /**
     * Folders the user picked (main screen, Folders…), as /storage paths; null = the default. Kept in the app's preferences, so an APK update keeps them (an
     * uninstall does not). "pack_<title ID>": the game's pack folder (pack.tsv and shaders/; default the app's packs/<id> when it holds one, else
     * <Switch2>/Work/<id>/android-pack or <game>/../<id>-work/android-pack, Pack.find; the older single-game "pack" key is still read when it holds a pack of that
     * title, Folders.packFor); the launcher's move of the Switch2 folder into its layout repoints them (Switch2Migration);
     * "save_<title ID>": the game's save folder, given to the host as DM_SAVE (default the app's saves/<id>, AppStorage.save).
     */
    static String folder(Context c, String key) { return of(c).getString("folder_" + key, null); }
    static void folder(Context c, String key, String path) { of(c).edit().putString("folder_" + key, path).commit(); }

    /**
     * The default save folder of versions up to 0.1.0, on shared storage: <Switch2 root>/saves/<id> for the play app, saves-test/<id> for the others, the root
     * being the folder that holds the game folder or the .nup, or the one above it for a game in Games/ (Switch2Layout.rootOf: the games were in the root then).
     * The default is now the app's own saves/<id> (AppStorage.save); a save found here is copied in once (SaveMigrate, GameActivity.saveDir), and this folder is never changed
     */
    static java.io.File oldSaveDefault(java.io.File game, String id) {
        return new java.io.File(Switch2Layout.rootOf(game), (BuildConfig.NX_PLAY ? "saves/" : "saves-test/") + id);
    }

    /** The old default save folder whose save was copied into app storage (SaveMigrate), null when none was. Written by the game's process (GameActivity) */
    static String migratedFrom(Context c, String titleId) { return of(c).getString(gameKey("save_migrated", titleId), null); }
    static void migratedFrom(Context c, String titleId, String path) { put(c, gameKey("save_migrated", titleId), path); }

    /** Where a game's save backups go (SaveStore): <Switch2 root>/save-backups/<id>, the root being the game folder's parent, or the one above Games/
     *  (Switch2Layout.rootOf), for the play and the test app alike (each backup's manifest says which save folder it came from) */
    static java.io.File backupsDir(java.io.File game, String id) {
        return new java.io.File(Switch2Layout.rootOf(game), "save-backups/" + id);
    }

    /**
     * Which build a log or a screenshot came from. Play app: "Swap2-Native 0.1 · 6a6448d · 2026-11-02" (the version up to its "-", the commit, the build date);
     * test app: "Swap2-Native beta · int@6a6448d · 11-02 19:51" (the branch without "android-", the commit, the build time). "+dirty" follows the commit when the
     * tree had changes. The play app adds " · official" when the release key signed the APK, else " · unofficial build" (Signer). The main screen shows it and it
     * is the first line of every game log ("[nxlaunch] build ...").
     */
    static String buildTag(Context ctx) { return Signer.tag(buildTag(), BuildConfig.NX_PLAY, signers(ctx)); }

    /** buildTag with its mark in the interface's language, for the launcher's chip only (logs and reports keep buildTag) */
    static String buildTagShown(Context ctx) {
        return Signer.tag(buildTag(), BuildConfig.NX_PLAY, signers(ctx), ctx.getString(R.string.s2m_build_official), ctx.getString(R.string.s2m_build_unofficial));
    }

    private static String[] signers;

    /** The SHA-256 of each certificate that signed this APK (its current signers, not past ones of a rotated key), read once; empty when it cannot be read */
    static synchronized String[] signers(Context ctx) {
        if (signers != null) return signers;
        try {
            android.content.pm.SigningInfo si = ctx.getPackageManager().getPackageInfo(ctx.getPackageName(), android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES).signingInfo;
            android.content.pm.Signature[] sig = si == null ? new android.content.pm.Signature[0] : si.getApkContentsSigners();
            String[] h = new String[sig.length];
            for (int i = 0; i < sig.length; i++) h[i] = Signer.sha256(sig[i].toByteArray());
            signers = h;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            signers = new String[0];
        }
        return signers;
    }

    /** Which key signed this APK, for logs and reports: the signer's SHA-256, first 16 hex digits */
    static String signerId(Context ctx) { return Signer.shortId(signers(ctx)); }

    private static String buildTag() {
        String c = BuildConfig.NX_COMMIT, t = BuildConfig.NX_BUILD_TIME;
        if (c.length() > 7 && !c.equals("unknown")) c = c.substring(0, 7);
        c += BuildConfig.NX_DIRTY;
        if (BuildConfig.NX_PLAY) {
            String v = BuildConfig.VERSION_NAME;
            int d = v.indexOf('-');
            return "Swap2-Native " + (d > 0 ? v.substring(0, d) : v) + " · " + c + " · " + (t.length() >= 10 ? t.substring(0, 10) : t);
        }
        String b = BuildConfig.NX_BRANCH.startsWith("android-") ? BuildConfig.NX_BRANCH.substring(8) : BuildConfig.NX_BRANCH;
        return "Swap2-Native beta · " + b + "@" + c + " · " + (t.length() == 16 ? t.substring(5) : t);
    }
}
