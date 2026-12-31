package io.github.dragonscrownps3;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;
import android.text.style.StyleSpan;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.TextView;

/** Shared palette, type and control styling for the app menus. The palette is
 * the same warm parchment/antique-gold set used by the companion deck. */
final class AppTheme {
    private AppTheme() {
    }

    static float dp(Context context, float value) {
        return TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value,
                context.getResources().getDisplayMetrics());
    }

    private static int dpi(Context context, float value) {
        return Math.round(dp(context, value));
    }

    static Drawable backdrop(Context context) {
        return new BackdropDrawable(context);
    }

    static Drawable panelBackground(Context context) {
        GradientDrawable g = new GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                new int[] { 0xFF211912, 0xFF16110D });
        g.setShape(GradientDrawable.RECTANGLE);
        g.setCornerRadius(dp(context, 12));
        g.setStroke(Math.max(1, dpi(context, 1)), DeckTheme.BRASS_DIM);
        return g;
    }

    static void applyPanel(View view, Context context) {
        view.setBackground(panelBackground(context));
        view.setPadding(dpi(context, 18), dpi(context, 14),
                dpi(context, 18), dpi(context, 14));
        view.setElevation(dp(context, 4));
        view.setClipToOutline(true);
    }

    static View divider(Context context) {
        return new OrnamentDivider(context);
    }

    static View hairline(Context context) {
        View v = new View(context);
        v.setBackgroundColor(DeckTheme.PANEL_EDGE);
        return v;
    }

    static Drawable noticeBackground(Context context) {
        GradientDrawable g = new GradientDrawable();
        g.setShape(GradientDrawable.RECTANGLE);
        g.setColor(0xFF2B1B11);
        g.setCornerRadius(dp(context, 8));
        g.setStroke(Math.max(1, dpi(context, 1)), 0xFF8A5A24);
        return g;
    }

    static TextView title(Context context, String text, float sizeSp) {
        TextView tv = new TextView(context);
        tv.setText(text);
        tv.setTextColor(DeckTheme.GOLD_BRIGHT);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, sizeSp);
        tv.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        tv.setLetterSpacing(0.10f);
        tv.setGravity(Gravity.CENTER);
        tv.setShadowLayer(dp(context, 2), 0, dp(context, 2), 0xCC000000);
        return tv;
    }

    static TextView subtitle(Context context, String text) {
        TextView tv = new TextView(context);
        tv.setText(text);
        tv.setTextColor(DeckTheme.MUTED);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        tv.setTypeface(Typeface.create(Typeface.SERIF, Typeface.NORMAL));
        tv.setLetterSpacing(0.16f);
        tv.setGravity(Gravity.CENTER);
        return tv;
    }

    static TextView section(Context context, String text) {
        TextView tv = new TextView(context);
        tv.setText(text);
        tv.setTextColor(DeckTheme.GOLD);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        tv.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        tv.setLetterSpacing(0.14f);
        return tv;
    }

    static TextView rowLabel(Context context, String text) {
        TextView tv = new TextView(context);
        tv.setText(text);
        tv.setTextColor(DeckTheme.BRASS);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        tv.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        tv.setLetterSpacing(0.12f);
        return tv;
    }

    static TextView body(Context context, String text) {
        TextView tv = new TextView(context);
        tv.setText(text);
        tv.setTextColor(DeckTheme.TEXT);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        tv.setTypeface(Typeface.create(Typeface.SERIF, Typeface.NORMAL));
        tv.setLineSpacing(0, 1.12f);
        return tv;
    }

    static TextView footer(Context context, String text) {
        TextView tv = new TextView(context);
        tv.setText(text);
        tv.setTextColor(DeckTheme.MUTED);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        tv.setTypeface(Typeface.create(Typeface.SERIF, Typeface.NORMAL));
        tv.setGravity(Gravity.CENTER);
        tv.setLineSpacing(0, 1.12f);
        return tv;
    }

    static CharSequence twoTone(String label, String value) {
        SpannableStringBuilder sb = new SpannableStringBuilder();
        int start = sb.length();
        sb.append(label);
        sb.setSpan(new ForegroundColorSpan(DeckTheme.TEXT), start, sb.length(),
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        sb.append("   ");
        start = sb.length();
        sb.append(value);
        sb.setSpan(new ForegroundColorSpan(DeckTheme.GOLD_BRIGHT), start, sb.length(),
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        sb.setSpan(new StyleSpan(Typeface.BOLD), start, sb.length(),
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        return sb;
    }

    static void setStatus(TextView view, String text, boolean ready) {
        view.setText(text);
        view.setTextColor(ready ? DeckTheme.GOLD_BRIGHT : DeckTheme.MUTED);
    }

    static Button primaryButton(Context context, String text) {
        return styledButton(context, text, true, false);
    }

    static Button secondaryButton(Context context, String text) {
        return styledButton(context, text, false, false);
    }

    static Button compactButton(Context context, String text) {
        return styledButton(context, text, false, true);
    }

    private static Button styledButton(Context context, String text,
                                       boolean primary, boolean compact) {
        Button b = new Button(context);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, compact ? 13.5f : 15f);
        b.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        b.setLetterSpacing(compact ? 0.03f : 0.04f);
        b.setGravity(Gravity.CENTER);
        b.setMinHeight(dpi(context, compact ? 42 : 50));
        b.setMinimumHeight(dpi(context, compact ? 42 : 50));
        b.setPadding(dpi(context, compact ? 12 : 16), dpi(context, compact ? 8 : 10),
                dpi(context, compact ? 12 : 16), dpi(context, compact ? 8 : 10));
        b.setTextColor(buttonTextColors(primary));
        b.setBackground(buttonBackground(context, primary));
        b.setStateListAnimator(null);
        return b;
    }

    private static Drawable buttonBackground(Context context, boolean primary) {
        StateListDrawable states = new StateListDrawable();
        int radius = 10;
        if (primary) {
            states.addState(new int[] { -android.R.attr.state_enabled },
                    rounded(context, 0xFF2A231B, 0xFF3A3024, radius));
            states.addState(new int[] { android.R.attr.state_pressed },
                    rounded(context, DeckTheme.GOLD_BRIGHT, DeckTheme.GOLD_BRIGHT, radius));
            states.addState(new int[] { android.R.attr.state_focused },
                    rounded(context, 0xFFD8B43A, DeckTheme.GOLD_BRIGHT, radius));
            states.addState(new int[] { },
                    rounded(context, DeckTheme.GOLD, DeckTheme.GOLD_BRIGHT, radius));
        } else {
            states.addState(new int[] { -android.R.attr.state_enabled },
                    rounded(context, 0xFF15110D, 0xFF2B241B, radius));
            states.addState(new int[] { android.R.attr.state_pressed },
                    rounded(context, 0xFF2A2014, DeckTheme.GOLD, radius));
            states.addState(new int[] { android.R.attr.state_focused },
                    rounded(context, 0xFF211A12, DeckTheme.GOLD, radius));
            states.addState(new int[] { },
                    rounded(context, 0xFF1A1410, 0xFF5A481F, radius));
        }
        GradientDrawable mask = new GradientDrawable();
        mask.setShape(GradientDrawable.RECTANGLE);
        mask.setColor(Color.WHITE);
        mask.setCornerRadius(dp(context, radius));
        int ripple = primary ? 0x33000000 : 0x33E8C95A;
        return new RippleDrawable(ColorStateList.valueOf(ripple), states, mask);
    }

    private static ColorStateList buttonTextColors(boolean primary) {
        if (primary) {
            return new ColorStateList(
                    new int[][] {
                            new int[] { -android.R.attr.state_enabled },
                            new int[] { android.R.attr.state_pressed },
                            new int[] { }
                    },
                    new int[] { DeckTheme.MUTED, 0xFF1A1208, 0xFF1A1208 });
        }
        return new ColorStateList(
                new int[][] {
                        new int[] { -android.R.attr.state_enabled },
                        new int[] { android.R.attr.state_pressed },
                        new int[] { }
                },
                new int[] { DeckTheme.MUTED, DeckTheme.GOLD_BRIGHT, DeckTheme.TEXT });
    }

    private static GradientDrawable rounded(Context context, int fill, int stroke,
                                            float radiusDp) {
        GradientDrawable g = new GradientDrawable();
        g.setShape(GradientDrawable.RECTANGLE);
        g.setColor(fill);
        g.setCornerRadius(dp(context, radiusDp));
        g.setStroke(Math.max(1, dpi(context, 1)), stroke);
        return g;
    }

    private static final class BackdropDrawable extends Drawable {
        private final float density;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private LinearGradient gradient;
        private Rect cachedBounds = new Rect();

        BackdropDrawable(Context context) {
            density = context.getResources().getDisplayMetrics().density;
        }

        @Override
        public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.isEmpty()) return;
            if (!b.equals(cachedBounds) || gradient == null) {
                cachedBounds.set(b);
                gradient = new LinearGradient(0, b.top, 0, b.bottom,
                        new int[] { 0xFF1B140F, 0xFF0E0B09, 0xFF070504 },
                        new float[] { 0f, 0.55f, 1f }, Shader.TileMode.CLAMP);
            }
            paint.setShader(gradient);
            paint.setStyle(Paint.Style.FILL);
            canvas.drawRect(b, paint);

            paint.setShader(null);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1f, density * 0.8f));
            paint.setColor(Color.argb(9, 201, 162, 39));
            float step = Math.max(48f, density * 64f);
            float height = b.height();
            for (float x = b.left - height; x < b.right; x += step) {
                canvas.drawLine(x, b.bottom, x + height, b.top, paint);
                canvas.drawLine(x, b.top, x + height, b.bottom, paint);
            }
        }

        @Override
        public void setAlpha(int alpha) {
        }

        @Override
        public void setColorFilter(ColorFilter colorFilter) {
            paint.setColorFilter(colorFilter);
        }

        @Override
        public int getOpacity() {
            return PixelFormat.OPAQUE;
        }
    }

    private static final class OrnamentDivider extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float density;

        OrnamentDivider(Context context) {
            super(context);
            density = context.getResources().getDisplayMetrics().density;
            setWillNotDraw(false);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float w = getWidth();
            float h = getHeight();
            if (w <= 0 || h <= 0) return;
            float cy = h / 2f;
            float cx = w / 2f;
            float gap = Math.max(14f, density * 22f);
            float diamond = Math.max(3f, density * 4.5f);

            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1f, density));
            paint.setColor(DeckTheme.BRASS_DIM);
            canvas.drawLine(0, cy, cx - gap, cy, paint);
            canvas.drawLine(cx + gap, cy, w, cy, paint);

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(DeckTheme.GOLD);
            Path p = new Path();
            p.moveTo(cx, cy - diamond);
            p.lineTo(cx + diamond, cy);
            p.lineTo(cx, cy + diamond);
            p.lineTo(cx - diamond, cy);
            p.close();
            canvas.drawPath(p, paint);

            paint.setColor(DeckTheme.BRASS);
            canvas.drawCircle(cx - gap, cy, Math.max(1.2f, density * 1.6f), paint);
            canvas.drawCircle(cx + gap, cy, Math.max(1.2f, density * 1.6f), paint);
        }
    }

    static ColorDrawable solid(int color) {
        return new ColorDrawable(color);
    }
}
