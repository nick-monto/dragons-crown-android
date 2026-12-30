package io.github.dragonscrownps3;

import android.content.Context;
import android.content.SharedPreferences;
import android.hardware.display.DisplayManager;
import android.util.Log;
import android.view.Display;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** User-visible graphics and diagnostic settings. Written to files/settings.env
 * and loaded by ps3_android.cpp before the native runtime starts; a manually
 * authored files/env.txt is read afterwards and wins for any key it names. */
final class GameSettings {
    private static final String TAG = "DCP3";
    private static final String PREFS = "dcps3";

    static final String SCALE = "gfx_scale";
    static final String UPSCALE = "gfx_upscale";
    static final String QUALITY = "gfx_upscale_quality";
    static final String ANISO = "gfx_aniso";
    static final String FRAMEGEN = "gfx_framegen";
    static final String VSYNC = "gfx_vsync";
    static final String DYNRES = "gfx_dynres";
    static final String ADRENO_TURBO = "gfx_adreno_turbo";
    static final String FPS_LOG = "gfx_fps_log";
    static final String BOOT_STATS = "gfx_boot_stats";
    static final String VERBOSE = "gfx_verbose";
    static final String JIT_SELFTEST = "dbg_jit_selftest";

    static final String[] SCALE_VALUES = { "", "1.5", "2.0", "0.75" };
    static final String[] SCALE_LABELS = {
            "Native 720p (default)", "1080p render (1.5x)",
            "1440p supersample (2x)", "540p (0.75x, fastest)"
    };
    static final String[] UPSCALE_VALUES = { "", "fsr", "fsr3", "sgsr2", "taa" };
    static final String[] UPSCALE_LABELS = {
            "Off (default)", "FSR 1.0", "FSR 3.1", "Snapdragon SGSR2", "Temporal AA (TAA)"
    };
    static final String[] QUALITY_VALUES = { "", "quality", "balanced", "performance" };
    static final String[] QUALITY_LABELS = {
            "Native (default)", "Quality", "Balanced", "Performance"
    };
    static final String[] ANISO_VALUES = { "16", "8", "4", "2", "1" };
    static final String[] ANISO_LABELS = {
            "16x (default)", "8x", "4x", "2x", "Off (trilinear)"
    };
    static final String[] FRAMEGEN_VALUES = { "", "fsr" };
    static final String[] FRAMEGEN_LABELS = {
            "Off (60 fps)", "FSR 2x (experimental)"
    };

    private GameSettings() {
    }

    private static SharedPreferences prefs(Context c) {
        return c.getApplicationContext().getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    static String get(Context c, String key, String def) {
        String v = prefs(c).getString(key, def);
        return v == null ? def : v;
    }

    static boolean getBool(Context c, String key, boolean def) {
        return prefs(c).getBoolean(key, def);
    }

    static void set(Context c, String key, String value) {
        prefs(c).edit().putString(key, value == null ? "" : value).apply();
    }

    static void setBool(Context c, String key, boolean value) {
        prefs(c).edit().putBoolean(key, value).apply();
    }

    static void reset(Context c) {
        prefs(c).edit()
                .remove(SCALE).remove(UPSCALE).remove(QUALITY).remove(ANISO)
                .remove(FRAMEGEN).remove(VSYNC).remove(DYNRES).remove(ADRENO_TURBO)
                .remove(FPS_LOG).remove(BOOT_STATS).remove(VERBOSE)
                .remove(JIT_SELFTEST).apply();
    }

    /** Whether the display offers a mode near 120 Hz for frame interpolation. */
    private static boolean supportsHighRefresh(Context c) {
        DisplayManager dm = (DisplayManager) c.getApplicationContext()
                .getSystemService(Context.DISPLAY_SERVICE);
        Display d = dm != null ? dm.getDisplay(Display.DEFAULT_DISPLAY) : null;
        if (d == null) return false;
        for (Display.Mode m : d.getSupportedModes()) {
            if (m.getRefreshRate() >= 100f) return true;
        }
        return false;
    }

    /** FSR frame interpolation is opt-in and only active on a 120 Hz display. */
    static boolean frameInterpolationActive(Context c) {
        return "fsr".equals(get(c, FRAMEGEN, "")) && supportsHighRefresh(c);
    }

    /** 0 for the default mode, or 120 when frame interpolation needs it. */
    static int refreshRate(Context c) {
        return frameInterpolationActive(c) ? 120 : 0;
    }

    static int indexOf(String[] values, String current) {
        for (int i = 0; i < values.length; i++) {
            if (values[i].equals(current)) return i;
        }
        return 0;
    }

    /** Writes the selected options as KEY=VALUE lines before native startup. */
    static void apply(Context c) {
        final String scale = get(c, SCALE, "");
        final String upscale = get(c, UPSCALE, "");
        final String quality = get(c, QUALITY, "");
        final String aniso = get(c, ANISO, "16");
        final boolean fg = frameInterpolationActive(c);
        final StringBuilder out = new StringBuilder();
        if (!scale.isEmpty()) out.append("RSX_SCALE=").append(scale).append('\n');
        if (!upscale.isEmpty()) {
            /* Frame interpolation needs FSR 3.1 (or no upscaler); FSR 1.0,
             * SGSR2 and TAA do not feed it. */
            final String mode = fg && !"fsr3".equals(upscale) ? "fsr3" : upscale;
            out.append("RSX_UPSCALE=").append(mode).append('\n');
        }
        if (!quality.isEmpty()) out.append("RSX_UPSCALE_QUALITY=").append(quality).append('\n');
        if (!aniso.isEmpty()) out.append("RSX_ANISO=").append(aniso).append('\n');
        if (fg) {
            out.append("RSX_FRAMEGEN=fsr\n");
            out.append("DCP3_DISPLAY_HZ=120\n");
        }
        out.append("RSX_VSYNC=").append(getBool(c, VSYNC, true) ? "1" : "0").append('\n');
        if (getBool(c, DYNRES, false) && !fg) {
            out.append("RSX_DYNRES=1\n");
            out.append("RSX_DYNRES_FPS=60\n");
        }
        out.append("DCP3_ADRENO_TURBO=")
                .append(getBool(c, ADRENO_TURBO, false) ? "1" : "0").append('\n');
        if (getBool(c, FPS_LOG, false)) out.append("RSX_VK_STATS=1\n");
        if (getBool(c, BOOT_STATS, false)) {
            out.append("PPU_WAITPROF=1\nSPURS_JOB_STATS=1\n");
        }
        if (getBool(c, VERBOSE, false)) out.append("PS3_VERBOSE=1\n");
        out.append("DCP3_JIT_SELFTEST=")
                .append(getBool(c, JIT_SELFTEST, false) ? "1" : "0").append('\n');

        final File file = new File(c.getFilesDir(), "settings.env");
        try (FileOutputStream fos = new FileOutputStream(file)) {
            fos.write(out.toString().getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.w(TAG, "could not write " + file, e);
        }
    }
}
