package io.github.dragonscrownps3;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.util.Log;
import android.view.MotionEvent;
import android.view.View;

import java.io.File;
import java.io.IOException;
import java.util.Arrays;

/** The second screen's deck: a tab rail and the selected tab's panel.
 *
 * Save-backed values are polled from the newest SAVE0.DAT under the app's
 * PS3 virtual HDD; HP/MP/gold/stage also come from the native guest-memory
 * scanner (DeckLive) when it can locate the live hero. The panel is read-only
 * and touch-driven: tap a tab, drag the content area to scroll. */
class DeckView extends View {
    private static final String TAG = "DCP3";
    private static final String[] TABS = { "CHARACTER", "ITEMS", "QUESTS", "MAP", "SKILLS" };
    private static final String[] CLASS_NAMES = {
            "Fighter", "Amazon", "Elf", "Dwarf", "Sorceress", "Wizard"
    };
    private static final int[] AREA_THRESHOLDS = {
            0x1c, 0x15, 0x19, 0x04, 0x0f, 0x20, 0x0b, 0x24, 0x29
    };
    private static final long POLL_MS = 500;
    private static final int STORY_STABLE = 0x28;
    private static final int STORY_HALF = 0x2d;

    private final Context appContext;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF panel = new RectF();
    private final RectF barRect = new RectF();
    private final float density;
    private final float scaledDensity;
    private final int[] scroll = new int[TABS.length];
    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    private volatile Handler pollHandler;
    private HandlerThread pollThread;
    private SaveData saveData;
    private int[] live;
    private boolean nativeBroken;

    private int selected;
    private int maxScroll;
    private boolean touchActive;
    private boolean dragging;
    private float lastY;

    DeckView(Context context) {
        super(context);
        final Context app = context.getApplicationContext();
        appContext = app != null ? app : context;
        density = getResources().getDisplayMetrics().density;
        scaledDensity = getResources().getDisplayMetrics().scaledDensity;
        stroke.setStyle(Paint.Style.STROKE);
        fill.setStyle(Paint.Style.FILL);
        textPaint.setTypeface(Typeface.SERIF);
    }

    private final Runnable poll = new Runnable() {
        private File lastFile;
        private long lastModified;
        private long lastLength;
        private SaveData cached;
        private int[] postedLive;
        private boolean havePostedLive;
        private boolean configured;

        @Override
        public void run() {
            final Handler self = pollHandler;
            if (self == null) {
                return;
            }
            final File file = SaveStore.findLatest(appContext);
            final long modified = file == null ? 0 : file.lastModified();
            final long length = file == null ? 0 : file.length();
            final boolean changed = (file == null ? lastFile != null : !file.equals(lastFile))
                    || modified != lastModified || length != lastLength;
            if (changed) {
                SaveData data = null;
                if (file != null) {
                    try {
                        data = SaveData.read(file);
                    } catch (IOException | RuntimeException e) {
                        Log.w(TAG, "deck save: " + file + ": " + e.getMessage());
                    }
                }
                // A save written in place can be caught mid-write; keep the
                // previous deck and retry on the next poll instead of showing
                // "No save data" for half a second (or forever if the length
                // happened to stay the same).
                if (file == null || data != null) {
                    lastFile = file;
                    lastModified = modified;
                    lastLength = length;
                    cached = data;
                    configured = false;
                    final SaveData post = data;
                    mainHandler.post(() -> setSaveData(post));
                    if (data != null && !nativeBroken) {
                        final SaveData.Slot slot = currentSlot(data, null);
                        final SaveData.Character ch = currentCharacter(slot, null);
                        if (ch != null) {
                            try {
                                DeckLive.configure(ch.name, ch.uid, ch.classId, data.version);
                                configured = true;
                            } catch (Throwable t) {
                                nativeBroken = true;
                            }
                        }
                    }
                }
            }

            int[] snapshot = null;
            if (cached != null && configured && !nativeBroken) {
                try {
                    snapshot = DeckLive.snapshot();
                } catch (Throwable t) {
                    nativeBroken = true;
                }
            }
            if (!havePostedLive || !Arrays.equals(postedLive, snapshot)) {
                postedLive = snapshot;
                havePostedLive = true;
                final int[] post = snapshot;
                mainHandler.post(() -> setLive(post));
            }
            if (pollHandler == self) {
                self.postDelayed(this, POLL_MS);
            }
        }
    };

    private void setSaveData(SaveData data) {
        saveData = data;
        live = null;
        invalidate();
    }

    private void setLive(int[] snapshot) {
        live = snapshot;
        invalidate();
    }

    private SaveData.Slot currentSlot() {
        return currentSlot(saveData, live);
    }

    private static SaveData.Slot currentSlot(SaveData data, int[] liveSnapshot) {
        if (data == null) return null;
        if (liveSnapshot != null
                && (liveSnapshot[DeckLive.IDX_FLAGS] & DeckLive.FLAG_HERO) != 0) {
            final int uid = liveSnapshot[DeckLive.IDX_UID];
            for (SaveData.Slot slot : data.slots) {
                if (!slot.present) continue;
                for (SaveData.Character ch : slot.characters) {
                    if (ch != null && ch.uid == uid) return slot;
                }
            }
        }
        SaveData.Slot best = null;
        for (SaveData.Slot slot : data.slots) {
            if (slot.present && (best == null || slot.playTime > best.playTime)) {
                best = slot;
            }
        }
        return best;
    }

    private SaveData.Character currentCharacter(SaveData.Slot slot) {
        return currentCharacter(slot, live);
    }

    private static SaveData.Character currentCharacter(SaveData.Slot slot, int[] liveSnapshot) {
        if (slot == null) return null;
        if (liveSnapshot != null
                && (liveSnapshot[DeckLive.IDX_FLAGS] & DeckLive.FLAG_HERO) != 0) {
            final int uid = liveSnapshot[DeckLive.IDX_UID];
            for (SaveData.Character ch : slot.characters) {
                if (ch != null && ch.uid == uid) return ch;
            }
        }
        return slot.activeCharacter();
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        if (pollThread == null) {
            pollThread = new HandlerThread("deck-data");
            pollThread.start();
            pollHandler = new Handler(pollThread.getLooper());
            pollHandler.post(poll);
        }
    }

    @Override
    protected void onDetachedFromWindow() {
        final Handler handler = pollHandler;
        if (handler != null) {
            handler.removeCallbacksAndMessages(null);
        }
        pollHandler = null;
        if (pollThread != null) {
            pollThread.quitSafely();
            pollThread = null;
        }
        super.onDetachedFromWindow();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        final float w = getWidth();
        final float h = getHeight();
        canvas.drawColor(DeckTheme.BACKGROUND);

        final float margin = dp(16);
        final float railTop = dp(14);
        final float railHeight = dp(50);
        final float railLeft = margin;
        final float railWidth = w - 2 * margin;
        final float panelLeft = margin;
        final float panelTop = railTop + railHeight + dp(14);
        final float panelRight = w - margin;
        final float panelBottom = h - dp(16);
        // Content panel.
        panel.set(panelLeft, panelTop, panelRight, panelBottom);
        fill.setColor(DeckTheme.PANEL);
        canvas.drawRoundRect(panel, dp(10), dp(10), fill);
        stroke.setStrokeWidth(dp(1));
        stroke.setColor(DeckTheme.PANEL_EDGE);
        canvas.drawRoundRect(panel, dp(10), dp(10), stroke);

        // Tabs.
        final float tabLeft = railLeft + dp(18);
        final float tabRight = railLeft + railWidth - dp(55);
        final float tabWidth = (tabRight - tabLeft) / TABS.length;
        final float labelSize = sp(11.5f);
        final float labelBaseline = railTop + railHeight / 2f + labelSize * 0.36f;
        for (int i = 0; i < TABS.length; i++) {
            final float cx = tabLeft + (i + 0.5f) * tabWidth;
            drawText(canvas, TABS[i], cx, labelBaseline, labelSize,
                    i == selected ? DeckTheme.GOLD_BRIGHT : DeckTheme.MUTED,
                    Paint.Align.CENTER);
        }

        // Selected tab heading and divider.
        final float headX = panelLeft + dp(26);
        final float headTop = panelTop + dp(28);
        final float headSize = sp(19);
        drawText(canvas, TABS[selected], headX, headTop + headSize, headSize,
                DeckTheme.GOLD_BRIGHT, Paint.Align.LEFT);
        final float dividerY = headTop + headSize + dp(9);

        final float contentLeft = panelLeft + dp(26);
        final float contentRight = panelRight - dp(26);
        final float contentTop = dividerY + dp(14);
        final float contentBottom = panelBottom - dp(20);
        final float viewport = contentBottom - contentTop;
        final SaveData.Slot slot = currentSlot();
        final SaveData.Character ch = currentCharacter(slot);
        final boolean hasContent = slot != null && (selected == 1 || ch != null);
        maxScroll = hasContent
                ? Math.max(0, Math.round(contentHeight(slot, ch) - viewport))
                : 0;
        if (scroll[selected] > maxScroll) {
            scroll[selected] = maxScroll;
        }

        canvas.save();
        canvas.clipRect(contentLeft, contentTop, contentRight, contentBottom);
        final float offset = scroll[selected];
        if (saveData == null) {
            centered(canvas, "No save data yet", contentLeft, contentRight, contentTop, contentBottom);
        } else if (selected == 0) {
            if (ch == null) {
                centered(canvas, "No character yet", contentLeft, contentRight, contentTop, contentBottom);
            } else {
                drawCharacter(canvas, contentLeft, contentRight, contentTop, offset, slot, ch);
            }
        } else if (selected == 1) {
            if (slot == null) {
                centered(canvas, "No save data yet", contentLeft, contentRight, contentTop, contentBottom);
            } else {
                drawItems(canvas, contentLeft, contentRight, contentTop, offset, slot, ch);
            }
        } else if (ch == null) {
            centered(canvas, "No character yet", contentLeft, contentRight, contentTop, contentBottom);
        } else if (selected == 2) {
            drawQuests(canvas, contentLeft, contentRight, contentTop, offset, ch);
        } else if (selected == 3) {
            drawMap(canvas, contentLeft, contentRight, contentTop, offset, ch);
        } else {
            drawSkills(canvas, contentLeft, contentRight, contentTop, offset, ch);
        }
        canvas.restore();
        drawScrollbar(canvas, contentRight, contentTop, contentBottom);
    }

    private float contentHeight(SaveData.Slot slot, SaveData.Character ch) {
        if (selected == 0) {
            return dp(30) + dp(12) + dp(24) * 7 + dp(10) + dp(24) * 3 + dp(6);
        }
        if (selected == 1) {
            int equipped = 0;
            int sets = 0;
            if (ch != null) {
                for (SaveData.Item[] set : ch.equipment) {
                    int n = 0;
                    for (SaveData.Item item : set) if (item != null) n++;
                    if (n > 0) { equipped += n; sets++; }
                }
            }
            final float equipHeight = sets == 0
                    ? dp(22) + dp(23)
                    : sets * dp(22) + equipped * dp(23);
            final int box = slot.storage.size();
            return dp(28) + equipHeight + dp(4)
                    + dp(22) + Math.max(1, box) * dp(23) + dp(4);
        }
        if (selected == 2) {
            return dp(28) * 2 + dp(22) + 50 * dp(23) + dp(4);
        }
        if (selected == 3) {
            return dp(24) * 4 + dp(8) + dp(22) + 9 * dp(23) + dp(4);
        }
        int learned = 0;
        for (int level : ch.skillLevels) {
            if (level > 0) learned++;
        }
        return dp(24) * 2 + dp(22) + Math.max(1, learned) * dp(23) + dp(4);
    }

    private void drawCharacter(Canvas canvas, float left, float right, float top, float offset,
                               SaveData.Slot slot, SaveData.Character ch) {
        float y = top - offset;
        final float titleSize = sp(18);
        drawText(canvas, ch.name + "  -  " + className(ch.classId) + "  Lv " + level(ch),
                left, baselineFor(y, dp(30), titleSize), titleSize, DeckTheme.GOLD_BRIGHT,
                Paint.Align.LEFT);
        y += dp(30) + dp(12);

        final int hpCur = hpCur(ch);
        final int hpMax = hpMax(ch);
        drawLabelValue(canvas, left, y, dp(24), "HP", hpMax > 0 ? hpCur + " / " + hpMax : "--");
        if (hpMax > 0) {
            drawBar(canvas, left + dp(230), right, y + dp(12), hpCur / (float) hpMax,
                    DeckTheme.HP_BAR);
        }
        y += dp(24);
        if (liveHero()) {
            final int mpCur = live[DeckLive.IDX_MP_CUR];
            final int mpMax = live[DeckLive.IDX_MP_MAX];
            drawLabelValue(canvas, left, y, dp(24), "MP",
                    mpMax > 0 ? mpCur + " / " + mpMax : "--");
            if (mpMax > 0) {
                drawBar(canvas, left + dp(230), right, y + dp(12), mpCur / (float) mpMax,
                        DeckTheme.MP_BAR);
            }
        } else {
            drawLabelValue(canvas, left, y, dp(24), "MP", "--");
        }
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Gold", Integer.toString(gold(slot)));
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Play time", playTime(slot.playTime));
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Skill points", Integer.toString(skillPoints(ch)));
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Story progress", Integer.toString(story(ch)));
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Last stage", stageLabel(stage(ch)));
        y += dp(24) + dp(10);

        drawText(canvas, "Attributes", left, baselineFor(y, dp(24), sp(12.5f)), sp(12.5f),
                DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(24);
        drawStats(canvas, left, right, y,
                new String[] { "STR", "INT", "DEX" },
                new int[] { ch.strength, ch.intelligence, ch.dexterity });
        y += dp(24);
        drawStats(canvas, left, right, y,
                new String[] { "LUK", "CON", "MGR" },
                new int[] { ch.luck, ch.constitution, ch.magicResistance });
    }

    private void drawItems(Canvas canvas, float left, float right, float top, float offset,
                           SaveData.Slot slot, SaveData.Character ch) {
        float y = top - offset;
        drawText(canvas, "Item box: " + slot.storage.size() + " items", left,
                baselineFor(y, dp(28), sp(15)), sp(15), DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(28);

        boolean anyEquipped = false;
        if (ch != null) {
            for (int set = 0; set < ch.equipment.length; set++) {
                boolean hasItems = false;
                for (SaveData.Item item : ch.equipment[set]) {
                    if (item != null) { hasItems = true; break; }
                }
                if (!hasItems) continue;
                anyEquipped = true;
                drawText(canvas, "Equipped - set " + (set + 1), left,
                        baselineFor(y, dp(22), sp(12.5f)), sp(12.5f), DeckTheme.GOLD,
                        Paint.Align.LEFT);
                y += dp(22);
                for (SaveData.Item item : ch.equipment[set]) {
                    if (item == null) continue;
                    drawItemRow(canvas, left, right, y, item);
                    y += dp(23);
                }
            }
        }
        if (!anyEquipped) {
            drawText(canvas, "Equipped", left, baselineFor(y, dp(22), sp(12.5f)),
                    sp(12.5f), DeckTheme.GOLD, Paint.Align.LEFT);
            y += dp(22);
            drawListText(canvas, left, y, "Nothing equipped", DeckTheme.MUTED);
            y += dp(23);
        }
        y += dp(4);

        drawText(canvas, "Item box", left, baselineFor(y, dp(22), sp(12.5f)),
                sp(12.5f), DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(22);
        if (slot.storage.isEmpty()) {
            drawListText(canvas, left, y, "Empty", DeckTheme.MUTED);
            y += dp(23);
        } else {
            for (SaveData.Item item : slot.storage) {
                drawItemRow(canvas, left, right, y, item);
                y += dp(23);
            }
        }
    }

    private void drawItemRow(Canvas canvas, float left, float right, float top,
                             SaveData.Item item) {
        String name = "Item #" + item.definition;
        String detail = "Lv " + item.level;
        if (item.attackMax > 0) {
            detail = "ATK " + item.attackMin + "-" + item.attackMax + "  " + detail;
        }
        if (!item.effects.isEmpty()) {
            detail += "  +" + item.effects.size();
        }
        final float size = sp(11.5f);
        final float baseline = baselineFor(top, dp(23), size);
        drawText(canvas, name, left, baseline, size, DeckTheme.TEXT, Paint.Align.LEFT);
        drawText(canvas, detail, right, baseline, size, DeckTheme.MUTED, Paint.Align.RIGHT);
    }

    private void drawQuests(Canvas canvas, float left, float right, float top, float offset,
                            SaveData.Character ch) {
        float y = top - offset;
        drawText(canvas, "Story progress: " + story(ch), left,
                baselineFor(y, dp(28), sp(15)), sp(15), DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(28);
        drawText(canvas, "Challenges completed: " + ch.completedChallengeCount() + " / 50",
                left, baselineFor(y, dp(28), sp(15)), sp(15), DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(28);
        drawText(canvas, "Challenge requests", left, baselineFor(y, dp(22), sp(12.5f)),
                sp(12.5f), DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(22);
        final float size = sp(11.5f);
        for (int i = 0; i < 50; i++) {
            final boolean done = ch.challengeCompleted(i);
            final float baseline = baselineFor(y, dp(23), size);
            final float box = dp(7);
            final float bx = left;
            final float by = y + dp(23) / 2f - box / 2f;
            if (done) {
                fill.setColor(DeckTheme.GOLD);
                canvas.drawRect(bx, by, bx + box, by + box, fill);
            } else {
                stroke.setStrokeWidth(dp(1));
                stroke.setColor(DeckTheme.BRASS_DIM);
                canvas.drawRect(bx, by, bx + box, by + box, stroke);
            }
            String name = "Challenge " + (i + 1);
            drawText(canvas, name, left + dp(16), baseline, size,
                    done ? DeckTheme.TEXT : DeckTheme.MUTED, Paint.Align.LEFT);
            y += dp(23);
        }
    }

    private void drawMap(Canvas canvas, float left, float right, float top, float offset,
                         SaveData.Character ch) {
        float y = top - offset;
        final int story = story(ch);
        final int stage = stage(ch);
        drawLabelValue(canvas, left, y, dp(24), "Story progress", Integer.toString(story));
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Last stage", stageLabel(stage));
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Endgame area",
                story > STORY_STABLE ? "Unlocked" : "Locked");
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "First half",
                story >= STORY_HALF ? "Complete" : "In progress");
        y += dp(24) + dp(8);
        drawText(canvas, "Area milestones", left, baselineFor(y, dp(22), sp(12.5f)),
                sp(12.5f), DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(22);
        final float size = sp(11.5f);
        for (int area = 0; area < AREA_THRESHOLDS.length; area++) {
            final boolean reached = story >= AREA_THRESHOLDS[area];
            final float baseline = baselineFor(y, dp(23), size);
            final float box = dp(7);
            final float bx = left;
            final float by = y + dp(23) / 2f - box / 2f;
            if (reached) {
                fill.setColor(DeckTheme.GOLD);
                canvas.drawRect(bx, by, bx + box, by + box, fill);
            } else {
                stroke.setStrokeWidth(dp(1));
                stroke.setColor(DeckTheme.BRASS_DIM);
                canvas.drawRect(bx, by, bx + box, by + box, stroke);
            }
            final String text = "Area " + (area + 1)
                    + (reached ? "  unlocked" : "  locked (story " + AREA_THRESHOLDS[area] + ")");
            drawText(canvas, text, left + dp(16), baseline, size,
                    reached ? DeckTheme.TEXT : DeckTheme.MUTED, Paint.Align.LEFT);
            y += dp(23);
        }
    }

    private void drawSkills(Canvas canvas, float left, float right, float top, float offset,
                            SaveData.Character ch) {
        float y = top - offset;
        int learned = 0;
        for (int level : ch.skillLevels) {
            if (level > 0) learned++;
        }
        drawLabelValue(canvas, left, y, dp(24), "Skill points", Integer.toString(skillPoints(ch)));
        y += dp(24);
        drawLabelValue(canvas, left, y, dp(24), "Learned", learned + " / 86");
        y += dp(24);
        drawText(canvas, "Learned skills", left, baselineFor(y, dp(22), sp(12.5f)),
                sp(12.5f), DeckTheme.GOLD, Paint.Align.LEFT);
        y += dp(22);
        final float size = sp(11.5f);
        if (learned == 0) {
            drawListText(canvas, left, y, "Nothing learned yet", DeckTheme.MUTED);
            return;
        }
        for (int i = 0; i < ch.skillLevels.length; i++) {
            final int level = ch.skillLevels[i];
            if (level <= 0) continue;
            String name = "Skill #" + i;
            final float baseline = baselineFor(y, dp(23), size);
            drawText(canvas, name, left, baseline, size, DeckTheme.TEXT,
                    Paint.Align.LEFT);
            drawText(canvas, "Lv " + level, right, baseline, size, DeckTheme.GOLD,
                    Paint.Align.RIGHT);
            y += dp(23);
        }
    }

    private void drawLabelValue(Canvas canvas, float left, float top, float rowHeight,
                                String label, String value) {
        final float size = sp(12.5f);
        final float baseline = baselineFor(top, rowHeight, size);
        drawText(canvas, label, left, baseline, size, DeckTheme.MUTED, Paint.Align.LEFT);
        drawText(canvas, value, left + dp(120), baseline, size, DeckTheme.TEXT,
                Paint.Align.LEFT);
    }

    private void drawListText(Canvas canvas, float left, float top, String text, int color) {
        drawText(canvas, text, left, baselineFor(top, dp(23), sp(11.5f)), sp(11.5f),
                color, Paint.Align.LEFT);
    }

    private void drawStats(Canvas canvas, float left, float right, float top,
                           String[] labels, int[] values) {
        final float size = sp(12.5f);
        final float baseline = baselineFor(top, dp(24), size);
        final float column = (right - left) / labels.length;
        for (int i = 0; i < labels.length; i++) {
            drawText(canvas, labels[i] + " " + values[i], left + i * column, baseline,
                    size, DeckTheme.TEXT, Paint.Align.LEFT);
        }
    }

    private void drawBar(Canvas canvas, float left, float right, float centerY, float fraction,
                         int color) {
        final float barLeft = Math.min(left, right - dp(60));
        if (right - barLeft <= dp(8)) {
            return;
        }
        final float height = dp(8);
        barRect.set(barLeft, centerY - height / 2f, right, centerY + height / 2f);
        fill.setColor(DeckTheme.BAR_BACK);
        canvas.drawRoundRect(barRect, height / 2f, height / 2f, fill);
        if (fraction > 0f) {
            if (fraction > 1f) fraction = 1f;
            barRect.right = barLeft + (right - barLeft) * fraction;
            fill.setColor(color);
            canvas.drawRoundRect(barRect, height / 2f, height / 2f, fill);
        }
    }

    private void drawText(Canvas canvas, String text, float x, float baseline, float sizePx,
                          int color, Paint.Align align) {
        if (text == null || text.isEmpty()) return;
        textPaint.setColor(color);
        textPaint.setTextSize(sizePx);
        textPaint.setTextAlign(align);
        canvas.drawText(text, x, baseline, textPaint);
    }

    private void centered(Canvas canvas, String text, float left, float right, float top,
                          float bottom) {
        final float size = sp(15);
        final float baseline = (top + bottom) / 2f + size * 0.31f;
        drawText(canvas, text, (left + right) / 2f, baseline, size, DeckTheme.MUTED,
                Paint.Align.CENTER);
    }

    private void drawScrollbar(Canvas canvas, float contentRight, float top, float bottom) {
        if (maxScroll <= 0) {
            return;
        }
        final float track = bottom - top;
        final float thumb = Math.max(dp(28), track * track / (track + maxScroll));
        final float progress = scroll[selected] / (float) maxScroll;
        final float y = top + (track - thumb) * progress;
        fill.setColor(DeckTheme.BRASS_DIM);
        barRect.set(contentRight + dp(8), y, contentRight + dp(11), y + thumb);
        canvas.drawRoundRect(barRect, dp(1.5f), dp(1.5f), fill);
    }

    private float baselineFor(float rowTop, float rowHeight, float sizePx) {
        return rowTop + rowHeight / 2f + sizePx * 0.31f;
    }

    private boolean liveHero() {
        return live != null && (live[DeckLive.IDX_FLAGS] & DeckLive.FLAG_HERO) != 0;
    }

    private boolean liveGold() {
        return live != null && (live[DeckLive.IDX_FLAGS] & DeckLive.FLAG_GOLD) != 0;
    }

    private int hpCur(SaveData.Character ch) {
        return liveHero() ? live[DeckLive.IDX_HP_CUR] : ch.hpCurrent;
    }

    private int hpMax(SaveData.Character ch) {
        return liveHero() ? live[DeckLive.IDX_HP_MAX] : ch.hpMax;
    }

    private int gold(SaveData.Slot slot) {
        return liveGold() ? live[DeckLive.IDX_GOLD] : slot.gold;
    }

    private int level(SaveData.Character ch) {
        return liveHero() ? live[DeckLive.IDX_LEVEL] : ch.level;
    }

    private int skillPoints(SaveData.Character ch) {
        return liveHero() ? live[DeckLive.IDX_SKILL_POINTS] : ch.skillPoints;
    }

    private int story(SaveData.Character ch) {
        return liveHero() ? live[DeckLive.IDX_STORY] : ch.storyProgress;
    }

    private int stage(SaveData.Character ch) {
        return liveHero() ? live[DeckLive.IDX_STAGE] : ch.lastStageId;
    }

    private String className(int classId) {
        return classId >= 0 && classId < CLASS_NAMES.length ? CLASS_NAMES[classId] : "Unknown";
    }

    private static String stageLabel(int stage) {
        return stage >= 0 ? "Stage " + stage : "None";
    }

    private static String playTime(int seconds) {
        final int h = seconds / 3600;
        final int m = (seconds % 3600) / 60;
        return h + ":" + (m < 10 ? "0" : "") + m;
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            final int tab = tabAt(event.getX(), event.getY());
            if (tab >= 0) {
                if (tab != selected) {
                    selected = tab;
                    invalidate();
                }
                touchActive = true;
                dragging = false;
                return true;
            }
            if (inContent(event.getX(), event.getY())) {
                touchActive = true;
                dragging = true;
                lastY = event.getY();
                return true;
            }
            touchActive = false;
            return super.onTouchEvent(event);
        }
        if (!touchActive) {
            return super.onTouchEvent(event);
        }
        if (action == MotionEvent.ACTION_MOVE && dragging) {
            final float dy = lastY - event.getY();
            lastY = event.getY();
            if (dy != 0f && maxScroll > 0) {
                int next = scroll[selected] + Math.round(dy);
                if (next < 0) next = 0;
                if (next > maxScroll) next = maxScroll;
                if (next != scroll[selected]) {
                    scroll[selected] = next;
                    invalidate();
                }
            }
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            touchActive = false;
            dragging = false;
        }
        return true;
    }

    private int tabAt(float x, float y) {
        final float margin = dp(16);
        final float railTop = dp(14);
        final float railHeight = dp(50);
        if (y < railTop || y >= railTop + railHeight) {
            return -1;
        }
        final float tabLeft = margin + dp(18);
        final float tabRight = getWidth() - margin - dp(55);
        if (x < tabLeft || x >= tabRight) {
            return -1;
        }
        final int index = (int) ((x - tabLeft) * TABS.length / (tabRight - tabLeft));
        return Math.min(index, TABS.length - 1);
    }

    private boolean inContent(float x, float y) {
        final float margin = dp(16);
        final float railTop = dp(14);
        final float panelTop = railTop + dp(50) + dp(14);
        final float panelBottom = getHeight() - dp(16);
        final float contentTop = panelTop + dp(28) + sp(19) + dp(9) + dp(14);
        final float contentBottom = panelBottom - dp(20);
        return x >= margin && x <= getWidth() - margin
                && y >= contentTop && y < contentBottom;
    }

    private float dp(float value) {
        return value * density;
    }

    private float sp(float value) {
        return value * scaledDensity;
    }
}
