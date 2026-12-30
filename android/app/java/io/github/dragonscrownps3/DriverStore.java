package io.github.dragonscrownps3;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/** Installed custom Vulkan driver packages under files/drivers/<id> and the
 * selected one (SharedPreferences "dcps3"/"gpu_driver", empty = system). */
final class DriverStore {
    private static final String PREFS = "dcps3";
    private static final String KEY = "gpu_driver";
    private static final String KEY_PENDING = "gpu_driver_pending";
    private static final String KEY_NOTICE = "gpu_driver_notice";
    /** Written by native after the first guest frame was presented with the
     * selected custom driver; read and cleared here on the next home screen. */
    static final String MARKER_OK = ".driver-boot-ok";
    static final String MARKER_FAILED = ".driver-boot-failed";

    static final class Driver {
        String id;
        String dir;
        DriverPackage.Info info;
    }

    private DriverStore() {
    }

    static File root(Context c) {
        return new File(c.getFilesDir(), "drivers");
    }

    static List<Driver> list(Context c) {
        List<Driver> out = new ArrayList<>();
        File[] dirs = root(c).listFiles();
        if (dirs == null) return out;
        for (File dir : dirs) {
            if (!dir.isDirectory()) continue;
            String id = dir.getName();
            if (id.isEmpty() || id.startsWith(".")) continue;
            Driver d = new Driver();
            d.id = id;
            d.dir = dir.getAbsolutePath();
            d.info = DriverPackage.read(dir);
            if (d.info.name.isEmpty()) d.info.name = id;
            out.add(d);
        }
        Collections.sort(out, (a, b) -> {
            if (a.info.valid != b.info.valid) return a.info.valid ? -1 : 1;
            return a.info.name.compareToIgnoreCase(b.info.name);
        });
        return out;
    }

    /** The selected package id, or "" for the system driver. */
    static String selected(Context c) {
        SharedPreferences p = c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        String id = p.getString(KEY, "");
        if (id == null || id.isEmpty() || id.startsWith(".")
                || id.contains("/") || id.contains("\\")) {
            return "";
        }
        return new File(root(c), id).isDirectory() ? id : "";
    }

    static void select(Context c, String id) {
        c.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit()
                .putString(KEY, id == null ? "" : id)
                .remove(KEY_PENDING)
                .remove(KEY_NOTICE)
                .apply();
        deleteMarkers(c);
    }

    /** Called by DragonCrownActivity before the native game starts. Records
     * the selected custom driver as pending and validates the package; an
     * unusable package falls back to the system driver immediately. */
    static void beginGame(Context c) {
        Context app = c.getApplicationContext();
        SharedPreferences p = app.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        deleteMarkers(app);
        String id = selected(app);
        if (id.isEmpty()) {
            p.edit().remove(KEY_PENDING).remove(KEY_NOTICE).apply();
            return;
        }
        Driver d = null;
        for (Driver candidate : list(app)) {
            if (candidate.id.equals(id)) { d = candidate; break; }
        }
        if (d == null || !d.info.valid) {
            p.edit().putString(KEY, "").remove(KEY_PENDING)
                    .putString(KEY_NOTICE, "GPU driver \"" + id
                            + "\" is unusable; started with the System driver.")
                    .apply();
            return;
        }
        p.edit().putString(KEY_PENDING, id).remove(KEY_NOTICE).apply();
    }

    /** Called when the home screen resumes. A pending custom driver that did
     * not reach its first presented frame (write of MARKER_OK) is cleared and
     * remembered as a failure notice, giving an automatic safe-mode fallback
     * after a crash, hang-kill or Vulkan init failure. */
    static String checkBoot(Context c) {
        SharedPreferences p = c.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        String pending = p.getString(KEY_PENDING, "");
        if (pending == null || pending.isEmpty()) {
            deleteMarkers(c);
            return p.getString(KEY_NOTICE, "");
        }
        boolean ok = markerExists(c, MARKER_OK);
        boolean failed = markerExists(c, MARKER_FAILED);
        deleteMarkers(c);
        if (ok && !failed) {
            p.edit().remove(KEY_PENDING).apply();
            return "";
        }
        String notice = "GPU driver \"" + pending
                + "\" failed to start; switched to the System driver.";
        p.edit().putString(KEY, "").remove(KEY_PENDING)
                .putString(KEY_NOTICE, notice).apply();
        return notice;
    }

    private static boolean markerExists(Context c, String name) {
        return new File(c.getFilesDir(), name).isFile();
    }

    private static void deleteMarkers(Context c) {
        new File(c.getFilesDir(), MARKER_OK).delete();
        new File(c.getFilesDir(), MARKER_FAILED).delete();
    }

    static Driver importZip(Context c, Uri uri) throws IOException {
        Context app = c.getApplicationContext();
        File root = root(app);
        if (!root.isDirectory() && !root.mkdirs()) {
            throw new IOException("could not create the drivers folder");
        }
        File stage = new File(root, ".import-" + System.currentTimeMillis() + "-"
                + (int) (Math.random() * 100000));
        try {
            InputStream in = app.getContentResolver().openInputStream(uri);
            if (in == null) throw new IOException("could not open the selected file");
            DriverPackage.Info info;
            try (InputStream stream = in) {
                info = DriverPackage.extract(stream, stage);
            }
            File finalDir = uniqueDir(root, folderName(info.name));
            if (!stage.renameTo(finalDir)) {
                throw new IOException("could not store the driver package");
            }
            Driver d = new Driver();
            d.id = finalDir.getName();
            d.dir = finalDir.getAbsolutePath();
            d.info = DriverPackage.read(finalDir);
            if (d.info.name.isEmpty()) d.info.name = d.id;
            return d;
        } finally {
            deleteRecursive(stage);
        }
    }

    static void remove(Context c, Driver d) throws IOException {
        if (d == null || d.id == null || d.id.isEmpty() || d.id.startsWith(".")
                || d.id.contains("/") || d.id.contains("\\")) {
            throw new IOException("not a driver package");
        }
        final boolean wasSelected = d.id.equals(selected(c));
        File dir = new File(root(c), d.id);
        if (!deleteRecursive(dir)) {
            throw new IOException("could not remove the driver package");
        }
        if (wasSelected) select(c, "");
    }

    private static String folderName(String name) {
        String s = name == null ? "" : name;
        StringBuilder out = new StringBuilder();
        boolean dash = false;
        for (int i = 0; i < s.length() && out.length() < 48; i++) {
            char ch = s.charAt(i);
            if (ch < 0x80 && Character.isLetterOrDigit(ch)) {
                out.append(Character.toLowerCase(ch));
                dash = false;
            } else if (out.length() > 0 && !dash) {
                out.append('-');
                dash = true;
            }
        }
        while (out.length() > 0 && out.charAt(out.length() - 1) == '-') {
            out.setLength(out.length() - 1);
        }
        return out.length() == 0 ? "driver" : out.toString();
    }

    private static File uniqueDir(File root, String base) {
        File dir = new File(root, base);
        for (int n = 2; dir.exists(); n++) {
            dir = new File(root, base + "-" + n);
        }
        return dir;
    }

    private static boolean deleteRecursive(File f) {
        if (f == null || !f.exists()) return true;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children == null) return false;
            for (File child : children) {
                if (!deleteRecursive(child)) return false;
            }
        }
        return f.delete() || !f.exists();
    }
}
