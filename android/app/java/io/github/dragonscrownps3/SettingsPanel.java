package io.github.dragonscrownps3;

import android.app.AlertDialog;
import android.content.Context;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

/** Graphics, diagnostics and tweaks controls shared by the Settings activity
 * and the in-game left-edge drawer. */
final class SettingsPanel extends ScrollView {
    private final Context context;
    private final Runnable onClose;
    private final boolean embedded;
    private LinearLayout list;

    SettingsPanel(Context context, Runnable onClose, boolean embedded) {
        super(context);
        this.context = context;
        this.onClose = onClose;
        this.embedded = embedded;
        setBackground(embedded ? AppTheme.solid(DeckTheme.BACKGROUND)
                : AppTheme.backdrop(context));
        setFillViewport(true);
        setVerticalScrollBarEnabled(false);
        setOverScrollMode(OVER_SCROLL_NEVER);
        rebuild();
    }

    private float dp(float v) {
        return AppTheme.dp(context, v);
    }

    private void rebuild() {
        removeAllViews();
        FrameLayout holder = new FrameLayout(context);
        list = new LinearLayout(context);
        list.setOrientation(LinearLayout.VERTICAL);

        if (embedded) {
            list.setPadding((int) dp(20), (int) dp(16), (int) dp(20), (int) dp(22));
            holder.addView(list, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        } else {
            AppTheme.applyPanel(list, context);
            list.setPadding((int) dp(22), (int) dp(18), (int) dp(22), (int) dp(24));
            int screenW = context.getResources().getDisplayMetrics().widthPixels;
            int width = Math.min(screenW - (int) dp(32), (int) dp(760));
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                    width, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL);
            lp.topMargin = (int) dp(10);
            lp.bottomMargin = (int) dp(20);
            holder.addView(list, lp);
        }

        LinearLayout headerRow = new LinearLayout(context);
        headerRow.setOrientation(LinearLayout.HORIZONTAL);
        headerRow.setGravity(Gravity.CENTER_VERTICAL);
        TextView header = AppTheme.title(context, "Graphics & tweaks",
                embedded ? 21f : 24f);
        header.setGravity(Gravity.START);
        headerRow.addView(header, new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        if (onClose != null) {
            Button close = AppTheme.compactButton(context, "Close");
            close.setOnClickListener(v -> onClose.run());
            LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            clp.leftMargin = (int) dp(10);
            headerRow.addView(close, clp);
        }
        list.addView(headerRow);

        View ornament = AppTheme.divider(context);
        LinearLayout.LayoutParams ornamentLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, (int) dp(22));
        ornamentLp.topMargin = (int) dp(4);
        list.addView(ornament, ornamentLp);

        TextView hint = AppTheme.body(context,
                "Changes take effect the next time you start the game. "
                        + "A manual files/env.txt overrides these values. "
                        + "Frame interpolation needs a 120 Hz display, uses FSR 3.1, "
                        + "and disables dynamic resolution.");
        hint.setTextColor(DeckTheme.MUTED);
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        hint.setPadding(0, (int) dp(6), 0, 0);
        list.addView(hint);

        section("GRAPHICS");
        choice("Render resolution", GameSettings.SCALE_LABELS, GameSettings.SCALE_VALUES,
                GameSettings.SCALE, "");
        choice("Frame interpolation", GameSettings.FRAMEGEN_LABELS, GameSettings.FRAMEGEN_VALUES,
                GameSettings.FRAMEGEN, "");
        choice("Upscaler", GameSettings.UPSCALE_LABELS, GameSettings.UPSCALE_VALUES,
                GameSettings.UPSCALE, "");
        choice("Upscale quality", GameSettings.QUALITY_LABELS, GameSettings.QUALITY_VALUES,
                GameSettings.QUALITY, "");
        choice("Texture filtering", GameSettings.ANISO_LABELS, GameSettings.ANISO_VALUES,
                GameSettings.ANISO, "16");
        toggle("V-Sync", GameSettings.VSYNC, true);
        toggle("Dynamic resolution", GameSettings.DYNRES, false);
        toggle("Adreno Turbo Mode", GameSettings.ADRENO_TURBO, false);

        section("DIAGNOSTICS");
        toggle("Vulkan frame stats in boot log", GameSettings.FPS_LOG, false);
        toggle("Detailed boot / job timings", GameSettings.BOOT_STATS, false);
        toggle("Verbose runtime logging", GameSettings.VERBOSE, false);
        toggle("JIT selftest at startup", GameSettings.JIT_SELFTEST, false);

        section("TWEAKS");
        Button resetTouch = row("Reset touch-control layout");
        resetTouch.setOnClickListener(v -> {
            context.getSharedPreferences("touchpad", Context.MODE_PRIVATE).edit().clear().apply();
            Toast.makeText(context, "Touch-control layout reset on next game start.",
                    Toast.LENGTH_SHORT).show();
        });
        Button reset = row("Reset graphics & diagnostics");
        reset.setOnClickListener(v -> {
            GameSettings.reset(context);
            post(this::rebuild);
            Toast.makeText(context, "Graphics & diagnostics reset.",
                    Toast.LENGTH_SHORT).show();
        });

        addView(holder, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
    }

    private void section(String text) {
        TextView tv = AppTheme.section(context, text);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = (int) dp(16);
        lp.bottomMargin = (int) dp(2);
        list.addView(tv, lp);
    }

    private Button row(String label) {
        Button b = AppTheme.secondaryButton(context, label);
        b.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        b.setPadding((int) dp(16), (int) dp(10), (int) dp(16), (int) dp(10));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = (int) dp(6);
        list.addView(b, lp);
        return b;
    }

    private Button choice(final String title, final String[] labels, final String[] values,
                          final String key, final String def) {
        final Button b = row("");
        updateChoice(b, title, labels, values, GameSettings.get(context, key, def));
        b.setOnClickListener(v -> {
            final int checked = GameSettings.indexOf(values, GameSettings.get(context, key, def));
            new AlertDialog.Builder(context)
                    .setTitle(title)
                    .setSingleChoiceItems(labels, checked, (dialog, which) -> {
                        GameSettings.set(context, key, values[which]);
                        updateChoice(b, title, labels, values, values[which]);
                        dialog.dismiss();
                    })
                    .setNegativeButton("Cancel", null)
                    .show();
        });
        return b;
    }

    private void updateChoice(Button b, String title, String[] labels,
                              String[] values, String current) {
        int idx = GameSettings.indexOf(values, current);
        String value = (idx >= 0 && idx < labels.length) ? labels[idx] : current;
        b.setText(AppTheme.twoTone(title, value));
    }

    private Button toggle(final String title, final String key, final boolean def) {
        final Button b = row("");
        updateToggle(b, title, GameSettings.getBool(context, key, def));
        b.setOnClickListener(v -> {
            boolean next = !GameSettings.getBool(context, key, def);
            GameSettings.setBool(context, key, next);
            updateToggle(b, title, next);
        });
        return b;
    }

    private void updateToggle(Button b, String title, boolean on) {
        b.setText(AppTheme.twoTone(title, on ? "On" : "Off"));
    }
}
