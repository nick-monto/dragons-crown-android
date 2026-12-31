package io.github.dragonscrownps3;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.text.TextUtils;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.FrameLayout;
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
        return AppTheme.dp(this, v);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        FrameLayout root = new FrameLayout(this);
        root.setBackground(AppTheme.backdrop(this));

        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        int screenW = getResources().getDisplayMetrics().widthPixels;
        int width = Math.min(screenW - (int) dp(32), (int) dp(760));
        content.setPadding(0, (int) dp(16), 0, (int) dp(14));

        TextView title = AppTheme.title(this, "GPU DRIVER", 26f);
        title.setGravity(Gravity.START);
        content.addView(title);

        View ornament = AppTheme.divider(this);
        LinearLayout.LayoutParams ornamentLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, (int) dp(22));
        ornamentLp.topMargin = (int) dp(4);
        content.addView(ornament, ornamentLp);

        TextView help = AppTheme.body(this,
                "Tap a package to use it. Touch and hold a package to remove it. "
                        + "Custom drivers apply the next time the game starts. "
                        + "If a driver fails to start, the app automatically falls back to "
                        + "System driver on the next launch and shows a notice.");
        help.setTextColor(DeckTheme.MUTED);
        help.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        help.setPadding(0, (int) dp(2), 0, 0);
        content.addView(help);

        status = AppTheme.body(this, "");
        status.setTextColor(DeckTheme.GOLD_BRIGHT);
        status.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        status.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        status.setPadding(0, (int) dp(10), 0, (int) dp(8));
        status.setMaxLines(2);
        status.setEllipsize(TextUtils.TruncateAt.END);
        content.addView(status);

        ListView list = new ListView(this);
        AppTheme.applyPanel(list, this);
        list.setPadding((int) dp(10), (int) dp(6), (int) dp(10), (int) dp(6));
        list.setClipToPadding(false);
        list.setCacheColorHint(Color.TRANSPARENT);
        list.setDivider(new ColorDrawable(DeckTheme.PANEL_EDGE));
        list.setDividerHeight(Math.max(1, (int) dp(1)));
        StateListDrawable selector = new StateListDrawable();
        selector.addState(new int[] { android.R.attr.state_pressed },
                new ColorDrawable(0xFF2A2014));
        selector.addState(new int[] { },
                new ColorDrawable(Color.TRANSPARENT));
        list.setSelector(selector);
        list.setDrawSelectorOnTop(false);

        adapter = new ArrayAdapter<String>(this, android.R.layout.simple_list_item_1,
                new ArrayList<String>()) {
            @Override
            public View getView(int position, View convertView, ViewGroup parent) {
                TextView tv = (TextView) super.getView(position, convertView, parent);
                String text = tv.getText() == null ? "" : tv.getText().toString();
                if (text.contains("not usable")) {
                    tv.setTextColor(0xFFE09A66);
                } else if (text.startsWith("\u2713")) {
                    tv.setTextColor(DeckTheme.GOLD_BRIGHT);
                } else {
                    tv.setTextColor(DeckTheme.TEXT);
                }
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
                tv.setTypeface(Typeface.create(Typeface.SERIF, Typeface.NORMAL));
                tv.setPadding(0, (int) dp(11), 0, (int) dp(11));
                tv.setLineSpacing(0, 1.12f);
                return tv;
            }
        };
        list.setAdapter(adapter);
        LinearLayout.LayoutParams listLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        listLp.topMargin = (int) dp(2);
        content.addView(list, listLp);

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

        importBtn = AppTheme.primaryButton(this, "Import driver package (.zip)");
        importBtn.setOnClickListener(v -> pickZip());
        LinearLayout.LayoutParams importLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, (int) dp(50));
        importLp.topMargin = (int) dp(10);
        content.addView(importBtn, importLp);

        FrameLayout.LayoutParams contentLp = new FrameLayout.LayoutParams(
                width, FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER);
        root.addView(content, contentLp);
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
        status.setText(busy ? "Importing driver\u2026" : "Current: " + selName);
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
