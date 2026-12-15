package dev.nxnative.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;

/**
 * The APK's text_patch rows in a pack's game_profile.tsv (Profile.textPatch; dm/games/README.md text_patch): a pack's profile is written once, when the game is prepared,
 * so a pack made before its profile had the rows would leave Advanced graphics' Shadows and Distant detail (DM_TEXT_PATCH) without words to write. At each start the
 * pack's TEXT_PATCH rows become the APK's (the host still writes a row only where the game holds the word it names, loader.c text_patch_apply), as PackMemoryUpdate
 * does for the memory policy. A profile without rows leaves the pack's file as it is
 */
final class PackTextPatch {
    static void apply(Pack pack, Profile prof) throws IOException {
        if (prof == null || prof.textPatch.isEmpty()) return;
        File file = new File(pack.dir, "game_profile.tsv");
        if (!file.isFile()) return;
        String old = new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
        List<String> lines = new ArrayList<>();
        for (String l : old.split("\n", -1)) if (!l.startsWith("TEXT_PATCH\t")) lines.add(l);
        while (!lines.isEmpty() && lines.get(lines.size() - 1).isEmpty()) lines.remove(lines.size() - 1);
        for (String r : prof.textPatch.split("\\|")) lines.add("TEXT_PATCH\t" + r.replace(':', '\t'));
        String updated = String.join("\n", lines) + "\n";
        if (updated.equals(old)) return;
        File backup = new File(pack.dir, "game_profile.before-text-patch.tsv");
        if (!backup.exists()) Files.copy(file.toPath(), backup.toPath());
        File temp = new File(pack.dir, "game_profile.text-patch.tmp");
        try {
            Files.write(temp.toPath(), updated.getBytes(StandardCharsets.UTF_8));
            Files.move(temp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING);
        } finally { Files.deleteIfExists(temp.toPath()); }
        android.util.Log.i("Swap2Native", "Pack profile: the APK's text_patch rows written for " + pack.titleId);
    }
}
