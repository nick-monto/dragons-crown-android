package io.github.dragonscrownps3;

import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** One AdrenoTools-format driver package: meta.json and the driver's .so
 * files (plus any .so it depends on), flattened into one folder.
 *
 * Package import is user-supplied data: only meta.json and .so files are
 * copied, names are flattened to their basename, duplicates are rejected and
 * the unpacked size is bounded. */
final class DriverPackage {
    static final int MAX_ENTRIES = 128;
    static final long MAX_BYTES = 256L * 1024 * 1024;

    static final class Info {
        String name = "";
        String description = "";
        String author = "";
        String vendor = "";
        String version = "";
        String packageVersion = "";
        String library = "";
        int minApi;
        long bytes;
        boolean valid;
        String error = "";
    }

    private DriverPackage() {
    }

    private static String lower(String s) {
        return s.toLowerCase(Locale.US);
    }

    private static String readText(File f, int limit) {
        if (!f.isFile()) return "";
        try (InputStream in = new FileInputStream(f)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            int total = 0;
            int n;
            while (total < limit && (n = in.read(buf, 0, Math.min(buf.length, limit - total))) > 0) {
                out.write(buf, 0, n);
                total += n;
            }
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }

    private static boolean isElf(File f) {
        byte[] m = new byte[4];
        try (InputStream in = new FileInputStream(f)) {
            return in.read(m) == 4 && (m[0] & 0xff) == 0x7f && m[1] == 'E' && m[2] == 'L' && m[3] == 'F';
        } catch (IOException e) {
            return false;
        }
    }

    private static void parseMeta(File dir, Info info) {
        String text = readText(new File(dir, "meta.json"), 1 << 20);
        if (text.isEmpty()) return;
        try {
            JSONObject o = new JSONObject(text);
            info.name = o.optString("name", info.name);
            info.description = o.optString("description", info.description);
            info.author = o.optString("author", info.author);
            info.vendor = o.optString("vendor", info.vendor);
            info.version = o.optString("driverVersion", info.version);
            info.packageVersion = o.optString("packageVersion", info.packageVersion);
            info.library = o.optString("libraryName", info.library);
            info.minApi = o.optInt("minApi", info.minApi);
        } catch (Exception ignored) {
            // meta.json is optional metadata; the library itself decides validity.
        }
    }

    /** Reads an installed package folder (never writes to it). */
    static Info read(File dir) {
        Info info = new Info();
        parseMeta(dir, info);
        info.name = info.name == null ? "" : info.name.trim();
        if (info.library == null || info.library.trim().isEmpty()) {
            String text = readText(new File(dir, "driver.txt"), 512);
            int nl = text.indexOf('\n');
            if (nl >= 0) text = text.substring(0, nl);
            info.library = text.trim();
        }
        File[] files = dir.listFiles();
        String vulkan = null, any = null;
        long bytes = 0;
        if (files != null) {
            for (File f : files) {
                if (!f.isFile()) continue;
                bytes += f.length();
                String name = f.getName(), ln = lower(name);
                if (!ln.endsWith(".so")) continue;
                if (any == null) any = name;
                if (vulkan == null && ln.contains("vulkan")) vulkan = name;
            }
        }
        info.bytes = bytes;
        if (info.library == null || info.library.trim().isEmpty()) {
            info.library = vulkan != null ? vulkan : any;
        }
        info.library = info.library == null ? "" : info.library.trim();
        if (info.library.isEmpty()) {
            info.error = "no Vulkan driver library";
            return info;
        }
        if (info.library.contains("/") || info.library.contains("\\")) {
            info.error = "the package's library name has a folder in it";
            return info;
        }
        File lib = new File(dir, info.library);
        if (!lib.isFile()) {
            info.error = "the driver library is missing: " + info.library;
            return info;
        }
        if (!isElf(lib)) {
            info.error = info.library + " is not an ELF shared library";
            return info;
        }
        info.valid = true;
        return info;
    }

    /** Extracts a package .zip into an empty folder, writing driver.txt with
     * the resolved library name. Throws IOException with a user-readable
     * reason for invalid archives. */
    static Info extract(InputStream input, File dir) throws IOException {
        if (!dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("could not create a folder for the package");
        }
        File[] existing = dir.listFiles();
        if (existing != null && existing.length != 0) {
            throw new IOException("the package folder is not empty");
        }
        Set<String> seen = new HashSet<>();
        int entries = 0, soCount = 0;
        long total = 0;
        byte[] buf = new byte[65536];
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(input))) {
            ZipEntry e;
            while ((e = zip.getNextEntry()) != null) {
                if (++entries > MAX_ENTRIES) {
                    throw new IOException("driver package has too many files");
                }
                if (e.isDirectory()) continue;
                String raw = e.getName();
                if (raw == null) continue;
                int slash = Math.max(raw.lastIndexOf('/'), raw.lastIndexOf('\\'));
                String base = raw.substring(slash + 1);
                boolean meta = base.equalsIgnoreCase("meta.json");
                boolean so = lower(base).endsWith(".so");
                if (!meta && !so) {
                    // Drain skipped members too, so a huge ignored file still hits the cap.
                    int n;
                    while ((n = zip.read(buf)) > 0) {
                        total += n;
                        if (total > MAX_BYTES) throw new IOException("driver package is too large");
                    }
                    continue;
                }
                if (base.isEmpty() || base.startsWith(".") || base.length() > 255 || base.indexOf('\0') >= 0) {
                    throw new IOException("invalid driver filename: " + base);
                }
                if (!seen.add(base)) {
                    throw new IOException("duplicate driver filename: " + base);
                }
                File dest = new File(dir, base);
                try (OutputStream out = new FileOutputStream(dest)) {
                    int n;
                    while ((n = zip.read(buf)) > 0) {
                        total += n;
                        if (total > MAX_BYTES) throw new IOException("driver package is too large");
                        out.write(buf, 0, n);
                    }
                }
                if (so) {
                    if (!isElf(dest)) {
                        throw new IOException(base + " is not an ELF shared library");
                    }
                    soCount++;
                }
            }
        }
        if (soCount == 0) {
            throw new IOException("this .zip has no .so driver library in it");
        }
        Info info = read(dir);
        if (!info.valid) {
            throw new IOException(info.error);
        }
        if (info.name.isEmpty()) info.name = "Custom driver";
        try (Writer w = new OutputStreamWriter(new FileOutputStream(new File(dir, "driver.txt")),
                StandardCharsets.UTF_8)) {
            w.write(info.library + "\n");
        }
        return info;
    }
}
