package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.List;

/** Removes layers with a file fingerprint known to be incompatible with this pack version. */
final class RomfsOverlayGuard {
    private static final String ENV = "DM_ROMFS_OVERLAY=";

    static List<String> filter(List<String> env, File cwd, String version, String rules) {
        if (rules.isEmpty()) return List.of();
        int index = env.size() - 1;
        while (index >= 0 && !env.get(index).startsWith(ENV)) index--;
        if (index < 0) return List.of();

        List<String> kept = new ArrayList<>(), removed = new ArrayList<>();
        for (String root : env.get(index).substring(ENV.length()).split(":")) {
            if (root.isEmpty()) continue;
            File layer = new File(root);
            if (!layer.isAbsolute()) layer = new File(cwd, root);
            if (incompatible(layer, version, rules)) removed.add(root);
            else kept.add(root);
        }
        if (!removed.isEmpty()) env.set(index, ENV + String.join(":", kept));
        return removed;
    }

    private static boolean incompatible(File root, String version, String rules) {
        for (String row : rules.split("\\|")) {
            String[] fields = row.split(":");
            if (fields.length != 4 || !version.equals(fields[0])) continue;
            File marker = new File(root, fields[1]);
            if (!marker.isFile() || !Long.toString(marker.length()).equals(fields[2])) continue;
            try {
                if (ShaderLibs.sha256(marker).equals(fields[3])) return true;
            } catch (IOException | NoSuchAlgorithmException e) {
                // An unreadable marker does not identify a known incompatible layer.
            }
        }
        return false;
    }
}
