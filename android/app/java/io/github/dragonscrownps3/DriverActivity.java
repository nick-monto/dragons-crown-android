package io.github.dragonscrownps3;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;

/** Lists installed custom Vulkan drivers, imports AdrenoTools .zip packages
 * and selects which driver the next game start uses. */
public class DriverActivity extends Activity {
    private static final int REQ_ZIP = 0x52;

    private final List<DriverStore.Driver> drivers = new ArrayList<>();
    private ArrayAdapter<String> adapter;
    private TextView status;
    private Button importBtn;
    private boolean busy;

    private float dp(float v) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics());
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.BLACK);
        int pad = (int) dp(20);
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("GPU driver");
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 24);
        root.addView(title);

        TextView help = new TextView(this);
        help.setText("Tap a package to use it. Touch and hold a package to remove it. "
                + "Custom drivers apply the next time the game starts. "
                + "If a driver fails to start, the app automatically falls back to "
                + "System driver on the next launch and shows a notice.");
        help.setTextColor(Color.LTGRAY);
        help.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        help.setPadding(0, (int) dp(8), 0, 0);
        root.addView(help);

        status = new TextView(this);
        status.setTextColor(Color.rgb(220, 220, 160));
        status.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        status.setPadding(0, (int) dp(12), 0, (int) dp(12));
        root.addView(status);

        ListView list = new ListView(this);
        list.setBackgroundColor(Color.BLACK);
        adapter = new ArrayAdapter<String>(this, android.R.layout.simple_list_item_1,
                new ArrayList<String>()) {
            @Override
            public View getView(int position, View convertView, ViewGroup parent) {
                TextView tv = (TextView) super.getView(position, convertView, parent);
                tv.setTextColor(Color.WHITE);
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16);
                tv.setPadding(0, (int) dp(12), 0, (int) dp(12));
                return tv;
            }
        };
        list.setAdapter(adapter);
        root.addView(list, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        list.setOnItemClickListener((parent, view, position, id) -> {
            if (busy) return;
            if (position == 0) DriverStore.select(this, "");
            else DriverStore.select(this, drivers.get(position - 1).id);
            refresh();
            Toast.makeText(this, "Selected. Applies next time the game starts.",
                    Toast.LENGTH_SHORT).show();
        });
        list.setOnItemLongClickListener((parent, view, position, id) -> {
            if (busy || position == 0) return true;
            DriverStore.Driver d = drivers.get(position - 1);
            new AlertDialog.Builder(this)
                    .setTitle("Remove " + d.info.name + "?")
                    .setMessage("The package files will be deleted.")
                    .setPositiveButton("Remove", (dialog, which) -> {
                        try {
                            DriverStore.remove(this, d);
                            refresh();
                        } catch (Exception e) {
                            Toast.makeText(this, "Remove failed: " + e.getMessage(),
                                    Toast.LENGTH_LONG).show();
                        }
                    })
                    .setNegativeButton("Cancel", null)
                    .show();
            return true;
        });

        importBtn = new Button(this);
        importBtn.setText("Import driver (.zip)");
        importBtn.setOnClickListener(v -> pickZip());
        root.addView(importBtn);

        setContentView(root);
        Fullscreen.apply(this);
    }

    @Override
    protected void onResume() {
        super.onResume();
        Fullscreen.apply(this);
        refresh();
    }

    private void refresh() {
        String sel = DriverStore.selected(this);
        drivers.clear();
        drivers.addAll(DriverStore.list(this));
        List<String> labels = new ArrayList<>();
        labels.add((sel.isEmpty() ? "\u2713 " : "    ") + "System driver (default)");
        String selName = "System driver (default)";
        for (DriverStore.Driver d : drivers) {
            boolean current = d.id.equals(sel);
            if (current) selName = d.info.name + " [" + d.id + "]";
            StringBuilder sb = new StringBuilder();
            sb.append(current ? "\u2713 " : "    ").append(d.info.name)
                    .append(" [").append(d.id).append("]");
            if (!d.info.version.isEmpty()) sb.append(" \u00b7 ").append(d.info.version);
            if (d.info.minApi > 0) sb.append(" \u00b7 min API ").append(d.info.minApi);
            if (!d.info.valid) sb.append("\n    not usable: ").append(d.info.error);
            labels.add(sb.toString());
        }
        adapter.clear();
        adapter.addAll(labels);
        adapter.notifyDataSetChanged();
        status.setText("Current: " + selName);
        importBtn.setEnabled(!busy);
    }

    private void pickZip() {
        if (busy) return;
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {
                "application/zip", "application/x-zip-compressed", "application/octet-stream", "*/*"
        });
        startActivityForResult(i, REQ_ZIP);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_ZIP || resultCode != RESULT_OK || data == null) return;
        Uri uri = data.getData();
        if (uri == null) return;
        busy = true;
        importBtn.setEnabled(false);
        status.setText("Importing driver\u2026");
        final Context app = getApplicationContext();
        Thread t = new Thread(() -> {
            String message;
            boolean ok = false;
            try {
                DriverStore.Driver d = DriverStore.importZip(app, uri);
                message = "Imported " + d.info.name + " \u2014 tap it to select.";
                ok = true;
            } catch (Exception e) {
                message = "Import failed: " + e.getMessage();
            }
            final boolean okf = ok;
            final String msg = message;
            runOnUiThread(() -> {
                busy = false;
                if (isFinishing() || isDestroyed()) return;
                refresh();
                if (!okf) status.setText(msg);
                Toast.makeText(this, msg, Toast.LENGTH_LONG).show();
            });
        }, "driver-import");
        t.start();
    }
}
