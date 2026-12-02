package dev.peanuts.overlay;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.ReplacementSpan;
import java.util.Arrays;
import java.util.Locale;

final class SeasonsPill extends ReplacementSpan {
    private static final int WHITE = 0xFFF3F4F6;
    private static final int SILVER = 0xFFA4A8B0;
    private static final int AQUA = 0xFF75E1DF;
    private static final int GRAPHITE = 0xFF555961;

    private final String fps, output, ft, battery, temp, ram;
    private final int percent, scale;
    private final boolean charging, bypass;
    private final boolean showController;
    private final SeasonsControllerStatus.State controller;
    private final float[] history;
    private final Paint ink = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Rect bounds = new Rect();

    private SeasonsPill(float[] rate, boolean fresh, float[] frames,
                        int n, int percent, boolean charging,
                        boolean bypass, int temperature, long total,
                        long available, int scale, boolean showController) {
        this.fps = fresh ? fmt("%.0f", rate[0]) : "--";
        this.output = fresh && (rate[3] == 1 || rate[3] == 2)
            ? fmt("%.0f", rate[1]) : "";
        this.ft = fresh && Float.isFinite(rate[2]) && rate[2] > 0
            ? fmt("%.1f", rate[2]) : "--";
        this.percent = percent;
        this.charging = charging;
        this.bypass = bypass;
        this.showController = showController;
        this.controller = SeasonsControllerStatus.get();
        this.battery = percent >= 0 ? percent + "%" : "--";
        this.temp = temperature == SocZones.NONE ? "--" : temperature + "\u00b0";
        this.ram = total > 0
            ? fmt("%.1fG", (total - available) / 1073741824.0) : "--";
        this.scale = Math.max(25, scale);
        n = Math.max(0, Math.min(n, frames.length));
        this.history = Arrays.copyOfRange(frames, Math.max(0, n - 18), n);
        ink.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        ink.setStrokeCap(Paint.Cap.ROUND);
        ink.setStrokeJoin(Paint.Join.ROUND);
    }

    private static String fmt(String f, double v) {
        return String.format(Locale.ROOT, f, v);
    }

    static CharSequence build(float[] rate, boolean fresh, float[] frames,
                              int n, int percent, boolean charging,
                              boolean bypass, int temperature, long total,
                              long available, int scale, boolean showController) {
        SeasonsPill pill = new SeasonsPill(rate, fresh, frames, n,
            percent, charging, bypass, temperature, total, available, scale, showController);
        String key = "SEASONS:" + pill.fps + ":" + pill.output + ":" +
            pill.ft + ":" + pill.battery + ":" + pill.temp + ":" +
            pill.ram + ":" + charging + ":" + bypass + ":" + scale +
            ":" + Arrays.toString(pill.history) + ":" + (showController ? pill.controller.toString() : "hidden");
        SpannableStringBuilder s = new SpannableStringBuilder(key);
        s.setSpan(pill, 0, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        return s;
    }

    private float factor(Paint p) {
        return p.getTextSize() * scale / 1500f;
    }

    @Override public int getSize(Paint p, CharSequence text,
            int start, int end, Paint.FontMetricsInt fm) {
        float k = factor(p);
        if (fm != null) {
            fm.ascent = -(int)Math.ceil(22 * k);
            fm.descent = (int)Math.ceil(8 * k);
            fm.top = fm.ascent;
            fm.bottom = fm.descent;
        }
        return (int)Math.ceil(layout(null) * k);
    }

    @Override public void draw(Canvas c, CharSequence text,
            int start, int end, float x, int top, int y,
            int bottom, Paint p) {
        float k = factor(p);
        c.save();
        c.translate(x, y - 7 * k);
        c.scale(k, k);
        layout(c);
        c.restore();
    }

    private float word(Canvas c, float x, String value,
                       float size, int color) {
        ink.setStyle(Paint.Style.FILL);
        ink.setTextSize(size);
        ink.setColor(color);
        ink.getTextBounds("0123456789", 0, 10, bounds);
        if (c != null) c.drawText(value, x, -bounds.exactCenterY(), ink);
        return x + ink.measureText(value);
    }

    private float divider(Canvas c, float x) {
        x += 7;
        ink.setColor(GRAPHITE);
        ink.setStrokeWidth(1.2f);
        if (c != null) c.drawLine(x, -9, x, 9, ink);
        return x + 8;
    }

    private void icon(Canvas c, float x, int kind,
                      float size, int color) {
        if (c == null) return;
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setTypeface(ink.getTypeface());
        p.setTextSize(size / 1.1f);
        IconSpan span = new IconSpan(kind, color, percent, charging, bypass);
        c.save();
        c.translate(x, 0);
        c.translate(0, -(p.ascent() + p.descent()) / 2f);
        span.draw(c, "", 0, 0, 0, 0, 0, 0, p);
        c.restore();
    }

    private float measure(String value, float size) {
        ink.setTextSize(size);
        return ink.measureText(value);
    }

    private void fixedDivider(Canvas c, float x) {
        ink.setColor(GRAPHITE);
        ink.setStrokeWidth(1.2f);
        if (c != null)
            c.drawLine(x, -9, x, 9, ink);
    }

    private void batteryIcon(Canvas c, float x, int color) {
        if (c == null) return;

        c.save();
        c.translate(x, 0);

        ink.setColor(color);
        ink.setStyle(Paint.Style.STROKE);
        ink.setStrokeWidth(1.6f);

        c.drawRoundRect(1, -8, 26, 8, 3, 3, ink);

        ink.setStyle(Paint.Style.FILL);
        c.drawRoundRect(27.5f, -3, 30, 3, 1, 1, ink);

        if (bypass) {
            ink.setColor(WHITE);
            ink.setStyle(Paint.Style.STROKE);
            ink.setStrokeWidth(1.8f);

            Path infinity = new Path();
            infinity.moveTo(13.5f, 0);
            infinity.cubicTo(3, -12, 3, 12, 13.5f, 0);
            infinity.cubicTo(24, -12, 24, 12, 13.5f, 0);
            c.drawPath(infinity, ink);

        } else if (charging) {
            ink.setColor(color);
            ink.setStyle(Paint.Style.FILL);

            Path bolt = new Path();
            bolt.moveTo(15, -6);
            bolt.lineTo(8, 1);
            bolt.lineTo(13, 1);
            bolt.lineTo(11, 6);
            bolt.lineTo(20, -2);
            bolt.lineTo(14, -2);
            bolt.close();
            c.drawPath(bolt, ink);

        } else {
            float fillWidth = 19 * Math.max(0, Math.min(100, percent)) / 100f;
            if (fillWidth > 0)
                c.drawRoundRect(4, -5, 4 + fillWidth, 5, 1.5f, 1.5f, ink);
        }

        ink.setStyle(Paint.Style.FILL);
        c.restore();
    }

    // Seasons Obsidian: hardware-inspired controller silhouettes.
    private void joycon(Canvas c, float x, float y,
                        float scale, boolean upright, boolean right) {
        c.save();
        c.translate(x, y);
        c.scale(scale, scale);

        ink.setStyle(Paint.Style.STROKE);
        ink.setStrokeWidth(1.35f);

        if (upright) {
            c.drawRoundRect(0, -11, 10, 11, 4, 4, ink);
            c.drawLine(right ? 0 : 10, -7,
                       right ? 0 : 10, 7, ink);
            c.drawCircle(5, right ? 5 : -5, 2.5f, ink);

            float by = right ? -5 : 5;
            ink.setStyle(Paint.Style.FILL);
            c.drawCircle(5, by - 2, .8f, ink);
            c.drawCircle(3, by, .8f, ink);
            c.drawCircle(7, by, .8f, ink);
            c.drawCircle(5, by + 2, .8f, ink);
        } else {
            c.drawRoundRect(0, -6, 28, 6, 5, 5, ink);
            c.drawLine(5, -6, 23, -6, ink);
            c.drawCircle(7, 0, 2.7f, ink);

            ink.setStyle(Paint.Style.FILL);
            c.drawCircle(21, -2.8f, 1, ink);
            c.drawCircle(18.2f, 0, 1, ink);
            c.drawCircle(23.8f, 0, 1, ink);
            c.drawCircle(21, 2.8f, 1, ink);
        }

        c.restore();
    }

    private void seasonsSideways(Canvas c, float x, float scale) {
        c.save();
        c.translate(x, 0);
        c.scale(scale, scale);
        ink.setStyle(Paint.Style.STROKE);
        ink.setStrokeWidth(1.2f);
        c.drawRoundRect(0, -7, 30, 7, 6, 6, ink);
        c.drawLine(6, -5, 24, -5, ink);
        c.drawCircle(8, 1, 3.2f, ink);
        ink.setStyle(Paint.Style.FILL);
        c.drawCircle(22, -2, 1, ink);
        c.drawCircle(19, 1, 1, ink);
        c.drawCircle(25, 1, 1, ink);
        c.drawCircle(22, 4, 1, ink);
        c.restore();
    }

    private void seasonsUpright(Canvas c, float x, boolean right) {
        ink.setStyle(Paint.Style.STROKE);
        ink.setStrokeWidth(1.2f);
        c.drawRoundRect(x, -10, x + 10, 10, 3.5f, 3.5f, ink);
        float rail = right ? x + 2 : x + 8;
        c.drawLine(rail, -7, rail, 7, ink);
        float cx = right ? x + 6 : x + 4;
        float sy = right ? 4 : -4;
        c.drawCircle(cx, sy, 2.2f, ink);
        ink.setStyle(Paint.Style.FILL);
        c.drawCircle(cx, -sy - 2, .8f, ink);
        c.drawCircle(cx, -sy + 2, .8f, ink);
        c.drawCircle(cx - 2, -sy, .8f, ink);
        c.drawCircle(cx + 2, -sy, .8f, ink);
    }

    private void controllerIcon(Canvas c, float x) {
        if (c == null) return;
        c.save();
        c.translate(x, 0);
        int color = controller.motion == 1 ? AQUA :
                    controller.motion == 2 ? 0xFFE8B85C : SILVER;
        ink.setColor(color);
        ink.setStrokeWidth(1.4f);
        ink.setStyle(Paint.Style.STROKE);

        if (controller.count == 0) {
            c.drawRoundRect(3, -8, 27, 8, 3, 3, ink);
            c.drawLine(7, -3, 7, 3, ink);
            c.drawLine(4.5f, 0, 9.5f, 0, ink);
            c.drawCircle(23, 0, 1.3f, ink);
        } else if (controller.count == 1 && controller.profile == 3) {
            seasonsUpright(c, 4, false);
            seasonsUpright(c, 17, true);
        } else if (controller.count == 1 && controller.profile != 0) {
            seasonsSideways(c, 0, 1);
        } else if (controller.count > 1 && controller.profile != 0) {
            seasonsSideways(c, 0, .44f);
            seasonsSideways(c, 14, .44f);
        } else {
            Path pad = new Path();
            pad.moveTo(8, -7);
            pad.lineTo(22, -7);
            pad.cubicTo(26, -7, 28, -2, 29, 5);
            pad.cubicTo(30, 10, 25, 10, 22, 5);
            pad.lineTo(8, 5);
            pad.cubicTo(5, 10, 0, 10, 1, 5);
            pad.cubicTo(2, -2, 4, -7, 8, -7);
            pad.close();
            c.drawPath(pad, ink);
            c.drawLine(5, -1, 11, -1, ink);
            c.drawLine(8, -4, 8, 2, ink);
            ink.setStyle(Paint.Style.FILL);
            c.drawCircle(22, -3, 1.2f, ink);
            c.drawCircle(25, 0, 1.2f, ink);
        }

        ink.setStyle(Paint.Style.FILL);
        if (controller.count > 1)
            word(c, 29, Integer.toString(controller.count), 9, WHITE);
        c.restore();
    }

    private float layout(Canvas c) {
        final float padding = 10;
        final float fpsWidth = output.isEmpty() ? 58 : 100;
        final float graphWidth = 46;
        final float ftWidth = 58;
        final float batteryWidth = bypass ? 44 : 78;
        final float tempWidth = 44;
        final float ramWidth = 64;

        float left = padding;
        float width = measure(fps, 15) + 2 + measure("fps", 10);

        if (!output.isEmpty())
            width += 18 + measure(output, 15);

        float x = left + (fpsWidth - width) / 2;
        x = word(c, x, fps, 15, WHITE);

        if (!output.isEmpty()) {
            x += 4;
            ink.setColor(SILVER);
            ink.setStrokeWidth(1.5f);
            if (c != null) {
                c.drawLine(x, 0, x + 10, 0, ink);
                c.drawLine(x + 6, -4, x + 10, 0, ink);
                c.drawLine(x + 6, 4, x + 10, 0, ink);
            }
            x += 14;
            x = word(c, x, output, 15, AQUA);
        }

        word(c, x + 2, "fps", 10, WHITE);

        left += fpsWidth;
        x = left + 3;

        float average = 0;
        int count = 0;

        for (float v : history) {
            if (Float.isFinite(v) && v > 0) {
                average += v;
                count++;
            }
        }

        average = count > 0 ? average / count : 1;
        ink.setColor(SILVER);
        ink.setStyle(Paint.Style.FILL);

        for (int i = 0; i < 18; i++) {
            int j = i - (18 - history.length);
            float h = j >= 0 && Float.isFinite(history[j])
                ? Math.max(2, Math.min(16, history[j] / average * 8)) : 2;

            if (c != null)
                c.drawRoundRect(x + i * 2.2f, -h / 2,
                    x + i * 2.2f + 1.4f, h / 2, .5f, .5f, ink);
        }

        left += graphWidth;

        width = measure(ft, 15) + 2 + measure("ms", 10);
        x = left + (ftWidth - width) / 2;
        x = word(c, x, ft, 15, WHITE);
        word(c, x + 2, "ms", 10, SILVER);

        left += ftWidth;
        fixedDivider(c, left);

        int batteryColor = bypass ? WHITE : percent < 0 ? SILVER :
            percent < 10 ? 0xFFEF7777 :
            percent < 20 ? 0xFFE8B85C : AQUA;

        width = 30 + (bypass ? 0 : 5 + measure(battery, 12));
        x = left + (batteryWidth - width) / 2;

        batteryIcon(c, x, batteryColor);

        if (!bypass)
            word(c, x + 35, battery, 12, WHITE);

        left += batteryWidth;
        fixedDivider(c, left);

        width = 14 + measure(temp, 15);
        x = left + (tempWidth - width) / 2;
        if (c != null) {
            c.save();
            c.translate(0, -0.75f);
            icon(c, x - 1, IconSpan.TEMP, 17, WHITE);
            c.restore();
        }
        word(c, x + 14, temp, 15, WHITE);

        left += tempWidth;
        fixedDivider(c, left);

        width = 20 + measure(ram, 15);
        x = left + (ramWidth - width) / 2;
        icon(c, x, IconSpan.RAM, 18, AQUA);
        word(c, x + 20, ram, 15, WHITE);

        left += ramWidth;
        if (showController) {
            fixedDivider(c, left);
            controllerIcon(c, left + 4);
            left += 38;
        }
        return left + padding;
    }
}
