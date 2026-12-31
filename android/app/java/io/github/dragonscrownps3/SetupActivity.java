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
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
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
        return AppTheme.dp(this, v);
    }

    private LinearLayout.LayoutParams matchWrap(float topDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = (int) dp(topDp);
        return lp;
    }

    private TextView addItemRow(LinearLayout parent, String label, String actionLabel,
                                View.OnClickListener listener) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, (int) dp(9), 0, (int) dp(9));

        LinearLayout text = new LinearLayout(this);
        text.setOrientation(LinearLayout.VERTICAL);
        text.addView(AppTheme.rowLabel(this, label));
        TextView value = AppTheme.body(this, "");
        value.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14.5f);
        value.setPadding(0, (int) dp(2), 0, 0);
        text.addView(value);
        row.addView(text, new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button action = AppTheme.compactButton(this, actionLabel);
        action.setMinimumWidth((int) dp(96));
        action.setOnClickListener(listener);
        LinearLayout.LayoutParams actionLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        actionLp.leftMargin = (int) dp(12);
        row.addView(action, actionLp);

        parent.addView(row, matchWrap(0));
        return value;
    }

    private void addHairline(LinearLayout parent) {
        parent.addView(AppTheme.hairline(this), new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, Math.max(1, (int) dp(1))));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        prefs = getSharedPreferences("dcps3", MODE_PRIVATE);

        FrameLayout root = new FrameLayout(this);
        root.setBackground(AppTheme.backdrop(this));

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        scroll.setOverScrollMode(View.OVER_SCROLL_NEVER);

        LinearLayout ll = new LinearLayout(this);
        ll.setOrientation(LinearLayout.VERTICAL);
        ll.setGravity(Gravity.CENTER_HORIZONTAL);
        int screenW = getResources().getDisplayMetrics().widthPixels;
        boolean wide = screenW >= (int) dp(720);
        int side = Math.max((int) dp(20), (screenW - (int) dp(860)) / 2);
        ll.setPadding(side, (int) dp(14), side, (int) dp(16));

        TextView title = AppTheme.title(this, "DRAGON'S CROWN", 28f);
        ll.addView(title, matchWrap(0));

        TextView subtitle = AppTheme.subtitle(this, "PLAYSTATION 3  \u00B7  BLUS30767");
        ll.addView(subtitle, matchWrap(3));

        View ornament = AppTheme.divider(this);
        LinearLayout.LayoutParams ornamentLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, (int) dp(22));
        ornamentLp.topMargin = (int) dp(4);
        ll.addView(ornament, ornamentLp);

        LinearLayout gamePanel = new LinearLayout(this);
        gamePanel.setOrientation(LinearLayout.VERTICAL);
        AppTheme.applyPanel(gamePanel, this);
        gamePanel.addView(AppTheme.section(this, "GAME DATA"));

        discStatus = addItemRow(gamePanel, "GAME DISC", "Choose", v -> pickIso());
        addHairline(gamePanel);
        ebootStatus = addItemRow(gamePanel, "EXECUTABLE", "Choose", v -> pickEboot());
        addHairline(gamePanel);
        driverStatus = addItemRow(gamePanel, "GPU DRIVER", "Manage",
                v -> startActivity(new Intent(this, DriverActivity.class)));

        noticeView = new TextView(this);
        noticeView.setTextColor(Color.rgb(255, 190, 110));
        noticeView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        noticeView.setTypeface(android.graphics.Typeface.create(
                android.graphics.Typeface.SERIF, android.graphics.Typeface.NORMAL));
        noticeView.setLineSpacing(0, 1.12f);
        noticeView.setPadding((int) dp(12), (int) dp(8), (int) dp(12), (int) dp(8));
        noticeView.setBackground(AppTheme.noticeBackground(this));
        noticeView.setVisibility(View.GONE);
        gamePanel.addView(noticeView, matchWrap(10));

        LinearLayout actionPanel = new LinearLayout(this);
        actionPanel.setOrientation(LinearLayout.VERTICAL);
        AppTheme.applyPanel(actionPanel, this);
        actionPanel.addView(AppTheme.section(this, "SYSTEM"));

        LinearLayout actionRow = new LinearLayout(this);
        actionRow.setOrientation(LinearLayout.HORIZONTAL);
        Button tweaks = AppTheme.compactButton(this, "Graphics & tweaks");
        tweaks.setOnClickListener(v -> startActivity(new Intent(this, SettingsActivity.class)));
        LinearLayout.LayoutParams tweaksLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        tweaksLp.topMargin = (int) dp(6);
        tweaksLp.rightMargin = (int) dp(5);
        actionRow.addView(tweaks, tweaksLp);

        exportBtn = AppTheme.compactButton(this, "Export logs");
        exportBtn.setOnClickListener(v -> exportLogs());
        LinearLayout.LayoutParams logsLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        logsLp.topMargin = (int) dp(6);
        logsLp.leftMargin = (int) dp(5);
        actionRow.addView(exportBtn, logsLp);
        actionPanel.addView(actionRow);

        startBtn = AppTheme.primaryButton(this, "Start game");
        startBtn.setOnClickListener(v -> {
            if (!gameReady()) {
                Toast.makeText(this, "Select the game ISO and EBOOT.ELF first.",
                        Toast.LENGTH_SHORT).show();
                return;
            }
            startActivity(new Intent(this, DragonCrownActivity.class));
        });
        TextView footer = AppTheme.footer(this,
                "Unofficial Android port  \u00B7  Bring your own game disc and EBOOT.ELF\n"
                        + "Game files remain on this device.");

        if (wide) {
            LinearLayout columns = new LinearLayout(this);
            columns.setOrientation(LinearLayout.HORIZONTAL);
            columns.setGravity(Gravity.TOP);
            LinearLayout.LayoutParams leftLp = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            leftLp.topMargin = (int) dp(12);
            columns.addView(gamePanel, leftLp);

            LinearLayout rightCol = new LinearLayout(this);
            rightCol.setOrientation(LinearLayout.VERTICAL);
            rightCol.addView(actionPanel, matchWrap(0));
            LinearLayout.LayoutParams startLp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, (int) dp(54));
            startLp.topMargin = (int) dp(12);
            rightCol.addView(startBtn, startLp);
            rightCol.addView(footer, matchWrap(10));

            LinearLayout.LayoutParams rightLp = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            rightLp.topMargin = (int) dp(12);
            rightLp.leftMargin = (int) dp(12);
            columns.addView(rightCol, rightLp);
            ll.addView(columns, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        } else {
            ll.addView(gamePanel, matchWrap(12));
            ll.addView(actionPanel, matchWrap(12));
            LinearLayout.LayoutParams startLp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, (int) dp(54));
            startLp.topMargin = (int) dp(12);
            ll.addView(startBtn, startLp);
            ll.addView(footer, matchWrap(10));
        }

        scroll.addView(ll, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(scroll, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        setContentView(root);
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
            noticeView.setVisibility(View.GONE);
        } else {
            noticeView.setText(notice);
            noticeView.setVisibility(View.VISIBLE);
        }
        AppTheme.setStatus(discStatus,
                isoReady() ? "Selected" : "Not selected", isoReady());
        AppTheme.setStatus(ebootStatus,
                ebootReady() ? "Imported" : "Not selected", ebootReady());

        String id = DriverStore.selected(this);
        if (id.isEmpty()) {
            AppTheme.setStatus(driverStatus, "System default", true);
        } else {
            String label = id;
            boolean valid = true;
            for (DriverStore.Driver d : DriverStore.list(this)) {
                if (d.id.equals(id)) {
                    label = d.info.name + " [" + id + "]";
                    valid = d.info.valid;
                    break;
                }
            }
            AppTheme.setStatus(driverStatus,
                    label + (valid ? "" : "\nUnusable; falls back to system"), valid);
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
