package io.github.dragonscrownps3;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.os.Build;
import android.util.TypedValue;
import android.view.MotionEvent;
import android.view.ViewGroup;

import java.util.Collections;

/** Left-edge swipe drawer over the game. There is no visible handle: swipe
 * right from the left edge to open the shared graphics/tweaks panel. While
 * open it dims the game, consumes touches, and suppresses/releases TouchPad so
 * no controls fire behind it. Tap the dimmed game area, Close or Back to close. */
final class TweaksDrawer extends ViewGroup {
    private final TouchPad touchPad;
    private final SettingsPanel panel;
    private final Paint scrimPaint = new Paint();
    private final Paint edgePaint = new Paint();
    private final float edgeZone, swipeThreshold;

    private boolean open;
    private boolean swallow;
    private int edgePointer = -1;
    private float downX, downY;
    private int panelWidth;

    TweaksDrawer(Context context, TouchPad touchPad) {
        super(context);
        this.touchPad = touchPad;
        edgeZone = dp(32);
        swipeThreshold = dp(42);
        panel = new SettingsPanel(context, this::close);
        panel.setVisibility(GONE);
        addView(panel, new LayoutParams(
                LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        edgePaint.setColor(Color.rgb(201, 162, 39));
    }

    private float dp(float v) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v,
                getResources().getDisplayMetrics());
    }

    private void open() {
        if (open) return;
        open = true;
        touchPad.setSuppressed(true);
        panel.setVisibility(VISIBLE);
        requestLayout();
        invalidate();
    }

    private void close() {
        if (!open) return;
        open = false;
        panel.setVisibility(GONE);
        touchPad.setSuppressed(false);
        requestLayout();
        invalidate();
    }

    /** Used by Activity.onBackPressed to close the drawer before leaving. */
    boolean closeIfOpen() {
        if (!open) return false;
        close();
        return true;
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent ev) {
        int action = ev.getActionMasked();
        if (swallow) {
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL)
                swallow = false;
            return true;
        }
        if (open) {
            if (action == MotionEvent.ACTION_DOWN) {
                if (ev.getX() >= panelWidth) {
                    swallow = true;
                    close();
                    return true;
                }
            }
            return super.dispatchTouchEvent(ev);
        }
        switch (action) {
            case MotionEvent.ACTION_DOWN: {
                float x = ev.getX(), y = ev.getY();
                if (x <= edgeZone) {
                    edgePointer = ev.getPointerId(ev.getActionIndex());
                    downX = x;
                    downY = y;
                    return true;
                }
                return false;
            }
            case MotionEvent.ACTION_POINTER_DOWN:
                return edgePointer >= 0;
            case MotionEvent.ACTION_MOVE: {
                if (edgePointer < 0) return false;
                int idx = ev.findPointerIndex(edgePointer);
                if (idx >= 0) {
                    float x = ev.getX(idx), y = ev.getY(idx);
                    float dx = x - downX, dy = Math.abs(y - downY);
                    if (dx >= swipeThreshold && dx > dy) {
                        edgePointer = -1;
                        swallow = true;
                        open();
                        return true;
                    }
                }
                return true;
            }
            case MotionEvent.ACTION_POINTER_UP:
                if (edgePointer >= 0
                        && ev.getPointerId(ev.getActionIndex()) == edgePointer)
                    edgePointer = -1;
                return true;
            case MotionEvent.ACTION_UP:
                if (edgePointer >= 0
                        && ev.getPointerId(ev.getActionIndex()) == edgePointer)
                    edgePointer = -1;
                return true;
            case MotionEvent.ACTION_CANCEL:
                edgePointer = -1;
                return true;
            default:
                return edgePointer >= 0;
        }
    }

    @Override
    protected void onMeasure(int widthSpec, int heightSpec) {
        int w = MeasureSpec.getSize(widthSpec);
        int h = MeasureSpec.getSize(heightSpec);
        panelWidth = Math.max(0, Math.min((int) dp(460), (int) (w * 0.62f)));
        if (panel.getVisibility() != GONE) {
            panel.measure(MeasureSpec.makeMeasureSpec(panelWidth, MeasureSpec.EXACTLY),
                    MeasureSpec.makeMeasureSpec(h, MeasureSpec.EXACTLY));
        }
        setMeasuredDimension(w, h);
    }

    @Override
    protected void onLayout(boolean changed, int l, int t, int r, int b) {
        int w = r - l, h = b - t;
        if (panel.getVisibility() != GONE && panelWidth > 0)
            panel.layout(0, 0, panelWidth, h);
        updateGestureExclusion(w, h);
    }

    private void updateGestureExclusion(int w, int h) {
        if (Build.VERSION.SDK_INT < 29 || w <= 0 || h <= 0) return;
        int right = (int) Math.min(w, edgeZone);
        setSystemGestureExclusionRects(Collections.singletonList(
                new Rect(0, 0, right, h)));
    }

    @Override
    protected void dispatchDraw(Canvas canvas) {
        if (open && panelWidth > 0) {
            scrimPaint.setColor(Color.argb(0x88, 0, 0, 0));
            canvas.drawRect(panelWidth, 0, getWidth(), getHeight(), scrimPaint);
        }
        super.dispatchDraw(canvas);
        if (open && panelWidth > 0) {
            canvas.drawRect(panelWidth, 0, panelWidth + dp(1.5f),
                    getHeight(), edgePaint);
        }
    }
}
