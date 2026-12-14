package dev.nxnative.android;

import android.graphics.drawable.InsetDrawable;
import android.view.Gravity;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * The header's Discord button (the same one as the other Mamcjr ports' menus): Discord's blurple pill with its logo and the word "Discord", at the right end of
 * Home's header and of the Settings header. It opens the project's server invite (README.md's badge) with an ACTION_VIEW: the Discord app, or the browser.
 * A focusable, clickable view in the header row, so touch, a keyboard and a gamepad (the D-pad moves the focus, A presses it: PadNav) all reach it; the kit's
 * ripple and focus ring over the pill. The pill is 36 dp high (32 on a short window) inside a 48 dp target (40 on a short window, like Refresh beside it).
 * "Discord" is a name, not a translated text (s2_discord, translatable="false"); a narrow window keeps the logo alone, a round 36 dp button.
 */
final class Discord {
    private Discord() {}

    static final String INVITE = "https://discord.gg/XvfThEkx8S";
    private static final int BLURPLE = 0xFF5865F2;

    /** small: the short window's header (40 dp); label: the word beside the logo (left out on a narrow window) */
    static View button(MainActivity a, boolean small, boolean label) {
        int pill = Ui.dp(a, small ? 32 : 36), target = Ui.dp(a, small ? 40 : 48), inset = (target - pill) / 2;
        LinearLayout b = new LinearLayout(a) {
            @Override public CharSequence getAccessibilityClassName() { return android.widget.Button.class.getName(); }   // TalkBack: "Discord, button"
        };
        b.setOrientation(LinearLayout.HORIZONTAL);
        b.setGravity(Gravity.CENTER);
        b.setBackground(new InsetDrawable(Ui.ripple(a, Ui.round(BLURPLE, pill / 2f, 0, 0)), 0, inset, 0, inset));
        int side = Ui.dp(a, label ? 14 : 0);
        b.setPadding(side, 0, side, 0);
        b.setMinimumWidth(label ? 0 : pill);
        ImageView logo = new ImageView(a);
        logo.setImageResource(R.drawable.discord_logo);
        logo.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        b.addView(logo, new LinearLayout.LayoutParams(Ui.dp(a, small ? 20 : 22), Ui.dp(a, small ? 15.2f : 16.7f)));
        if (label) {
            TextView t = Ui.text(a, a.getString(R.string.s2_discord), small ? 14 : 15, R.color.bn_text, 600);
            t.setTextColor(0xFFFFFFFF);
            t.setSingleLine(true);
            t.setIncludeFontPadding(false);
            t.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            LinearLayout.LayoutParams tl = Ui.wrap();
            tl.leftMargin = Ui.dp(a, 8);
            b.addView(t, tl);
        }
        b.setContentDescription(a.getString(R.string.s2_discord));
        b.setClickable(true);
        b.setFocusable(true);
        b.setSoundEffectsEnabled(false);
        b.setOnClickListener(LauncherEffects.click(v -> a.openLink(INVITE)));
        b.setLayoutParams(new LinearLayout.LayoutParams(label ? LinearLayout.LayoutParams.WRAP_CONTENT : pill, target));
        return b;
    }
}
