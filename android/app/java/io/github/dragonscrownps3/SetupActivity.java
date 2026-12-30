package io.github.dragonscrownps3;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

/** Home screen: pick the game ISO and decrypted EBOOT.ELF, choose a custom GPU
 * driver, then start. Staying reachable from the app icon also lets the user
 * change drivers after a failed custom-driver boot (DriverStore clears it
 * automatically). */
public class SetupActivity extends Activity {
    private static final int REQ_ISO = 0x51;
    private static final int REQ_EBOOT = 0x52;
    private static final String EBOOT_NAME = "EBOOT.ELF";
    private SharedPreferences prefs;
    private TextView discStatus;
    private TextView ebootStatus;
    private TextView driverStatus;
    private TextView noticeView;
    private Button startBtn;
    private Button exportBtn;

    private float dp(float v) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    private LinearLayout.LayoutParams rowParams() {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = (int) dp(10);
        return lp;
    }

    private TextView statusText() {
        TextView tv = new TextView(this);
        tv.setTextColor(Color.LTGRAY);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
        tv.setGravity(Gravity.CENTER);
        return tv;
    }

    private Button button(String label) {
        Button b = new Button(this);
        b.setText(label);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17);
        return b;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        prefs = getSharedPreferences("dcps3", MODE_PRIVATE);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.BLACK);
        scroll.setFillViewport(true);
        LinearLayout ll = new LinearLayout(this);
        ll.setOrientation(LinearLayout.VERTICAL);
        ll.setGravity(Gravity.CENTER);
        int pad = (int) dp(32);
        ll.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("Dragon's Crown (PS3)");
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 26);
        title.setGravity(Gravity.CENTER);
        ll.addView(title);

        TextView hint = new TextView(this);
        hint.setText("Setup");
        hint.setTextColor(Color.rgb(201, 162, 39));
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        hint.setGravity(Gravity.CENTER);
        hint.setPadding(0, (int) dp(4), 0, (int) dp(12));
        ll.addView(hint);

        discStatus = statusText();
        ll.addView(discStatus, rowParams());

        Button iso = button("Select / change game ISO");
        iso.setOnClickListener(v -> pickIso());
        ll.addView(iso, rowParams());

        ebootStatus = statusText();
        ll.addView(ebootStatus, rowParams());

        Button eboot = button("Select / change EBOOT.ELF");
        eboot.setOnClickListener(v -> pickEboot());
        ll.addView(eboot, rowParams());

        driverStatus = statusText();
        ll.addView(driverStatus, rowParams());

        noticeView = new TextView(this);
        noticeView.setTextColor(Color.rgb(255, 180, 90));
        noticeView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        noticeView.setGravity(Gravity.CENTER);
        noticeView.setPadding(0, (int) dp(8), 0, (int) dp(8));
        noticeView.setVisibility(android.view.View.GONE);
        ll.addView(noticeView);

        Button driver = button("GPU driver\u2026");
        driver.setOnClickListener(v -> startActivity(new Intent(this, DriverActivity.class)));
        ll.addView(driver, rowParams());

        Button settings = button("Graphics & tweaks\u2026");
        settings.setOnClickListener(v -> startActivity(new Intent(this, SettingsActivity.class)));
        ll.addView(settings, rowParams());

        exportBtn = button("Export logs");
        exportBtn.setOnClickListener(v -> exportLogs());
        ll.addView(exportBtn, rowParams());

        startBtn = button("Start game");
        startBtn.setOnClickListener(v -> {
            if (!gameReady()) {
                Toast.makeText(this, "Select the game ISO and EBOOT.ELF first.", Toast.LENGTH_SHORT).show();
                return;
            }
            startActivity(new Intent(this, DragonCrownActivity.class));
        });
        ll.addView(startBtn, rowParams());

        scroll.addView(ll, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        setContentView(scroll);
        Fullscreen.apply(this);
        refresh();
    }

    @Override
    protected void onResume() {
        super.onResume();
        Fullscreen.apply(this);
        refresh();
    }

    private boolean isoReady() {
        return prefs.getString("iso_uri", null) != null;
    }

    private boolean ebootReady() {
        File f = new File(getFilesDir(), EBOOT_NAME);
        return f.isFile() && f.length() >= 64;
    }

    private boolean gameReady() {
        return isoReady() && ebootReady();
    }

    private void refresh() {
        String notice = DriverStore.checkBoot(this);
        if (notice == null || notice.isEmpty()) {
            noticeView.setVisibility(android.view.View.GONE);
        } else {
            noticeView.setText(notice);
            noticeView.setVisibility(android.view.View.VISIBLE);
        }
        discStatus.setText(isoReady() ? "Game disc: ISO selected" : "Game disc: not selected");
        ebootStatus.setText(ebootReady() ? "Executable: EBOOT.ELF imported" : "Executable: EBOOT.ELF not selected");

        String id = DriverStore.selected(this);
        if (id.isEmpty()) {
            driverStatus.setText("GPU driver: System default");
        } else {
            String label = id;
            boolean valid = true;
            for (DriverStore.Driver d : DriverStore.list(this)) {
                if (d.id.equals(id)) {
                    label = d.info.name + " [" + d.id + "]";
                    valid = d.info.valid;
                    break;
                }
            }
            driverStatus.setText("GPU driver: " + label
                    + (valid ? "" : " (unusable; falls back to system)"));
        }
        startBtn.setEnabled(gameReady());
    }

    private void exportLogs() {
        exportBtn.setEnabled(false);
        final Context app = getApplicationContext();
        new Thread(() -> {
            String result;
            try {
                String name = LogExporter.export(app);
                result = "Logs exported to Downloads/DragonCrownLogs/" + name;
            } catch (Exception e) {
                result = "Export failed: " + e.getMessage();
            }
            final String message = result;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                exportBtn.setEnabled(true);
                Toast.makeText(this, message, Toast.LENGTH_LONG).show();
            });
        }, "log-export").start();
    }

    private void pickIso() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {
                "application/octet-stream", "application/x-iso9660-image", "*/*"
        });
        startActivityForResult(i, REQ_ISO);
    }

    private void pickEboot() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, REQ_EBOOT);
    }

    /** Validate the decrypted PS3 PPU main executable before replacing the
     * currently imported one. */
    private static String validateEboot(File f) {
        byte[] h = new byte[64];
        try (InputStream in = new FileInputStream(f)) {
            int off = 0;
            while (off < h.length) {
                int n = in.read(h, off, h.length - off);
                if (n < 0) break;
                off += n;
            }
            if (off < h.length) return "file is too small to be an ELF executable";
        } catch (IOException e) {
            return "cannot read file: " + e.getMessage();
        }
        if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F')
            return "not an ELF file (select decrypted EBOOT.ELF, not EBOOT.BIN/SELF)";
        if (h[4] != 2) return "not a 64-bit ELF file";
        if (h[5] != 2) return "not a big-endian ELF file";
        int type = ((h[16] & 0xff) << 8) | (h[17] & 0xff);
        if (type != 2) return "not a PS3 executable ELF (ET_EXEC expected)";
        int machine = ((h[18] & 0xff) << 8) | (h[19] & 0xff);
        if (machine != 21) return "not a PowerPC64 ELF (machine " + machine + ")";
        return null;
    }

    private void importEboot(Uri uri) {
        final File tmp = new File(getFilesDir(), EBOOT_NAME + ".tmp");
        final File dst = new File(getFilesDir(), EBOOT_NAME);
        try (InputStream in = getContentResolver().openInputStream(uri);
             OutputStream out = new FileOutputStream(tmp)) {
            if (in == null) throw new IOException("cannot open selected file");
            byte[] buf = new byte[65536];
            int n;
            long total = 0;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
                total += n;
                if (total > 256L * 1024 * 1024) throw new IOException("file is too large");
            }
            if (total == 0) throw new IOException("selected file is empty");
        } catch (Exception e) {
            tmp.delete();
            Toast.makeText(this, "Could not import EBOOT.ELF: " + e.getMessage(),
                    Toast.LENGTH_LONG).show();
            return;
        }
        String error = validateEboot(tmp);
        if (error != null) {
            tmp.delete();
            Toast.makeText(this, "Invalid EBOOT.ELF: " + error, Toast.LENGTH_LONG).show();
            return;
        }
        try {
            try {
                Files.move(tmp.toPath(), dst.toPath(),
                        StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            } catch (IOException e) {
                Files.move(tmp.toPath(), dst.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
        } catch (Exception e) {
            tmp.delete();
            Toast.makeText(this, "Could not save EBOOT.ELF: " + e.getMessage(),
                    Toast.LENGTH_LONG).show();
            return;
        }
        refresh();
        Toast.makeText(this, "EBOOT.ELF imported.", Toast.LENGTH_SHORT).show();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null) return;
        Uri uri = data.getData();
        if (uri == null) return;
        if (requestCode == REQ_EBOOT) {
            importEboot(uri);
            return;
        }
        if (requestCode != REQ_ISO) return;
        try {
            getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (Exception ignored) {
            // Some providers do not offer persistable grants; the URI still works this run.
        }
        prefs.edit().putString("iso_uri", uri.toString()).apply();
        refresh();
        Toast.makeText(this, "ISO saved. Press Start game.", Toast.LENGTH_SHORT).show();
    }
}
