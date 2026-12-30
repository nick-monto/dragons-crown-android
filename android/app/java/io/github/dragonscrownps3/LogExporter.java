package io.github.dragonscrownps3;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.net.Uri;
import android.os.Environment;
import android.provider.MediaStore;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/** Exports the app's native boot logs as a zip in the public Downloads
 * folder so they can be inspected without adb. */
final class LogExporter {
    private LogExporter() {
    }

    /** Returns the exported zip's file name. */
    static String export(Context c) throws IOException {
        File logDir = new File(c.getFilesDir(), "log");
        File[] logs = logDir.listFiles((dir, name) -> name.endsWith(".log"));
        if (logs == null || logs.length == 0) {
            throw new IOException("no boot logs found; start the game once first");
        }
        Arrays.sort(logs, Comparator.comparing(File::getName));
        String name = "dcps3-logs-"
                + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date()) + ".zip";
        ContentValues values = new ContentValues();
        values.put(MediaStore.Downloads.DISPLAY_NAME, name);
        values.put(MediaStore.Downloads.MIME_TYPE, "application/zip");
        values.put(MediaStore.Downloads.RELATIVE_PATH,
                Environment.DIRECTORY_DOWNLOADS + "/DragonCrownLogs");
        ContentResolver resolver = c.getContentResolver();
        Uri uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
        if (uri == null) {
            throw new IOException("could not create an export file in Downloads");
        }
        OutputStream raw = resolver.openOutputStream(uri);
        if (raw == null) {
            resolver.delete(uri, null, null);
            throw new IOException("could not open the export file");
        }
        try (ZipOutputStream zip = new ZipOutputStream(raw)) {
            byte[] buf = new byte[8192];
            for (File log : logs) {
                zip.putNextEntry(new ZipEntry(log.getName()));
                try (InputStream in = new FileInputStream(log)) {
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        zip.write(buf, 0, n);
                    }
                }
                zip.closeEntry();
            }
            byte[] exitSummary = writeExitInfo(c, zip, buf);
            zip.putNextEntry(new ZipEntry("exit-reasons.txt"));
            zip.write(exitSummary);
            zip.closeEntry();
        } catch (IOException e) {
            resolver.delete(uri, null, null);
            throw e;
        }
        return name;
    }

    /** Writes recent Android process-exit traces (native crash tombstone,
     * ANR trace) into the zip and returns a plain-text summary. */
    private static byte[] writeExitInfo(Context c, ZipOutputStream zip, byte[] buf)
            throws IOException {
        StringBuilder summary = new StringBuilder();
        List<byte[]> traces = new ArrayList<>();
        try {
            Object service = c.getSystemService(Context.ACTIVITY_SERVICE);
            if (!(service instanceof ActivityManager)) {
                summary.append("ActivityManager unavailable\n");
            } else {
                ActivityManager am = (ActivityManager) service;
                List<ApplicationExitInfo> exits =
                        am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 10);
                summary.append("exit records: ").append(exits == null ? 0 : exits.size()).append('\n');
                if (exits != null) {
                    int n = 0;
                    for (ApplicationExitInfo info : exits) {
                        summary.append("reason=").append(info.getReason())
                                .append(" status=").append(info.getStatus())
                                .append(" time=").append(info.getTimestamp())
                                .append(" importance=").append(info.getImportance())
                                .append(" pss=").append(info.getPss())
                                .append(" rss=").append(info.getRss());
                        String desc = info.getDescription();
                        if (desc != null && !desc.isEmpty()) {
                            summary.append(" description=").append(desc);
                        }
                        try (InputStream trace = info.getTraceInputStream()) {
                            if (trace != null) {
                                ByteArrayOutputStream out = new ByteArrayOutputStream();
                                int total = 0, r;
                                while (total < 4 * 1024 * 1024
                                        && (r = trace.read(buf, 0, Math.min(buf.length,
                                                4 * 1024 * 1024 - total))) > 0) {
                                    out.write(buf, 0, r);
                                    total += r;
                                }
                                String entry = "exit-trace-" + n + ".txt";
                                traces.add(out.toByteArray());
                                summary.append(" trace=").append(entry);
                            }
                        } catch (Exception e) {
                            summary.append(" trace-error=").append(e.getMessage());
                        }
                        summary.append('\n');
                        n++;
                    }
                }
            }
        } catch (Exception e) {
            summary.append("exit info unavailable: ").append(e).append('\n');
        }
        for (int i = 0; i < traces.size(); i++) {
            zip.putNextEntry(new ZipEntry("exit-trace-" + i + ".txt"));
            zip.write(traces.get(i));
            zip.closeEntry();
        }
        return summary.toString().getBytes(StandardCharsets.UTF_8);
    }
}
