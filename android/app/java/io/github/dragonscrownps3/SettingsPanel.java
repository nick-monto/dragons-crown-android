package io.github.dragonscrownps3;

import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Color;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

/** Graphics, diagnostics and tweaks controls shared by the Settings activity
 * and the in-game left-edge drawer. */
final class SettingsPanel extends ScrollView {
    private final Context context;
    private final Runnable onClose;
    private LinearLayout list;

    SettingsPanel(Context context, Runnable onClose) {
        super(context);
        this.context = context;
        this.onClose = onClose;
        setBackgroundColor(Color.BLACK);
        setFillViewport(true);
        rebuild();
    }

    private float dp(float v) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v,
                context.getResources().getDisplayMetrics());
    }

    private void rebuild() {
        removeAllViews();
        list = new LinearLayout(context);
        list.setOrientation(LinearLayout.VERTICAL);
        int pad = (int) dp(24);
        list.setPadding(pad, pad, pad, pad);

        LinearLayout headerRow = new LinearLayout(context);
        headerRow.setOrientation(LinearLayout.HORIZONTAL);
        headerRow.setGravity(Gravity.CENTER_VERTICAL);
        TextView header = new TextView(context);
        header.setText("Graphics & tweaks");
        header.setTextColor(Color.WHITE);
        header.setTextSize(TypedValue.COMPLEX_UNIT_SP, 24);
        header.setGravity(Gravity.CENTER);
        if (onClose != null) {
            headerRow.addView(header, new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
            Button close = new Button(context);
            close.setText("Close");
            close.setAllCaps(false);
            close.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
            close.setOnClickListener(v -> onClose.run());
            headerRow.addView(close, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        } else {
            headerRow.addView(header, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }
        list.addView(headerRow);

        TextView hint = new TextView(context);
        hint.setText("Changes take effect the next time you start the game. "
                + "A manual files/env.txt overrides these values. "
                + "Frame interpolation needs a 120 Hz display, uses FSR 3.1, and disables dynamic resolution.");
        hint.setTextColor(Color.LTGRAY);
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        hint.setPadding(0, (int) dp(8), 0, 0);
        list.addView(hint);

        section("Graphics");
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

        section("Diagnostics");
        toggle("Vulkan frame stats in boot log", GameSettings.FPS_LOG, false);
        toggle("Detailed boot / job timings", GameSettings.BOOT_STATS, false);
        toggle("Verbose runtime logging", GameSettings.VERBOSE, false);
        toggle("JIT selftest at startup", GameSettings.JIT_SELFTEST, false);

        section("Tweaks");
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

        addView(list, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
    }

    private void section(String text) {
        TextView tv = new TextView(context);
        tv.setText(text);
        tv.setTextColor(Color.rgb(201, 162, 39));
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        tv.setPadding(0, (int) dp(16), 0, (int) dp(4));
        list.addView(tv);
    }

    private Button row(String label) {
        Button b = new Button(context);
        b.setText(label);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        b.setAllCaps(false);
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

    private static void updateChoice(Button b, String title, String[] labels,
                                     String[] values, String current) {
        b.setText(title + ": " + labels[GameSettings.indexOf(values, current)]);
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

    private static void updateToggle(Button b, String title, boolean on) {
        b.setText(title + ": " + (on ? "On" : "Off"));
    }
}
