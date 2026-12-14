package dev.nxnative.android;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.GestureDetector;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import java.util.Locale;

/**
 * Movable performance panel. Charts contain 500ms aggregate samples, not individual frame timings. Three styles (Prefs.overlayStyle; a double tap goes detailed >
 * compact > frame rate only): the detailed panel, the compact line (the items switched off leave it: Overlay.ITEMS' fps, memory and battery), and the frame rate
 * alone. The 1% Low (its own item, off by default): a sixth field after the frame time in the compact line, the FPS chart's top right in the detailed panel. The panels' alpha follows Prefs.overlayBackground (the text keeps its own; below 35 % the text is outlined in black to read over the game), and the frame
 * rate can be coloured against the frame rate cap in effect (Prefs.overlayFpsColor). Ported from BOTWRecompAndroid's perf_overlay.mm (2026-12-11, a Discord ask:
 * too many numbers, a transparent background or the frame rate alone).
 */
final class PerformanceOverlay extends View {
    private final Paint paint = new Paint(3);
    private final Path path = new Path();
    private final float dp;
    private final GestureDetector gestures;
    private final float[][] history = new float[3][96];
    private int count, next;
    private long lastSample;
    private int style;   // Prefs.overlayStyle: 0 compact, 1 detailed, 2 the frame rate alone
    private boolean dragging, outline;   // outline: the text in a black outline, the panels being mostly see-through (bg < .35)
    private float bg = 1;   // the panels' share of their alpha (Prefs.overlayBackground)
    private float scale = .75f;
    private final android.content.SharedPreferences.OnSharedPreferenceChangeListener styleListener = (prefs, key) -> {
        if ("overlay_scale".equals(key) || "overlay_opacity".equals(key) || "overlay_bg".equals(key)) post(this::applyStyle);
    };
    private float downX, downY, startX, startY;
    private Overlay.Sample data = new Overlay.Sample();
    private String gpu = "GPU", driver = "", brand = "GPU", custom = "";
    // A driver other than the phone's own (a custom driver loaded, or Turnip, Mesa's open driver, VK_DRIVER_ID_MESA_TURNIP = 18, in place of Qualcomm's): marked on the
    // overlay, as it changes what runs (native mesh on some builds, other compile times and frame rates), so a screenshot or video says which driver it came from.
    // badgeLabel: the short name by its VkDriverId (TURNIP, PANVK, RADV...; null = the phone's own driver), driverFull the detailed view's name
    private String badgeLabel, driverFull = "";
    // The compact line's fields, each as wide as its text or its template (digits as 0, so the panel does not change width with the numbers), a gap between them
    private static final String[] COMPACT_TEMPLATE = {"00.0 FPS", "00.0 ms", "1% LOW 00.0", "RAM 0000 MB", "SoC 00.0°", "BAT 00.0°"};
    private static final float[] COMPACT_SIZE = {15, 13, 13, 13, 13, 13};
    // Each field's item (Overlay.ITEMS): a field whose item is off leaves the line, which shrinks, where the detailed panel shows --. The 1% Low (off by default, 2026-12-13)
    // is the sixth, after the frame time
    private static final String[] COMPACT_ITEM = {"fps", "fps", "low1", "memory", "battery", "battery"};
    private static final int LOW1_COLOR = 0xFFFFCE78;
    private final boolean[] compactOn = new boolean[COMPACT_TEMPLATE.length];
    private boolean compactEmpty;   // no field and no driver badge: nothing is drawn
    private static final float COMPACT_GAP = 12, COMPACT_PAD = 12, BADGE_TEXT = 10;
    private static final Typeface FACE = Typeface.create("sans-serif-medium", Typeface.NORMAL);
    private final float[] compactX = new float[COMPACT_TEMPLATE.length + 1];
    private float compactW = 320, fpsW = 100;
    private final OnLayoutChangeListener parentLayout = (v,l,t,r,b,ol,ot,or,ob) -> { if (r-l != or-ol || b-t != ob-ot) { requestLayout(); post(this::place); } };

    PerformanceOverlay(Context c) {
        super(c); dp = getResources().getDisplayMetrics().density;
        style = Prefs.overlayStyle(c);
        applyStyle();
        setContentDescription(c.getString(R.string.s2_overlay_gesture));
        gestures = new GestureDetector(c, new GestureDetector.SimpleOnGestureListener() {
            @Override public boolean onDown(MotionEvent e) { return true; }
            @Override public boolean onDoubleTapEvent(MotionEvent e) {
                if (e.getActionMasked() == MotionEvent.ACTION_UP && !dragging) {
                    style = style == 1 ? 0 : style == 0 ? 2 : 1; Prefs.overlayStyle(c, style); requestLayout(); invalidate();
                }
                return true;
            }
        });
    }

    void gpu(String name, String driverName, String driverId, String customName) {
        gpu = name == null ? "GPU" : name; driver = driverName == null ? "" : driverName; custom = customName == null ? "" : customName;
        boolean turnip = driver.toLowerCase(Locale.ROOT).contains("turnip") || "18".equals(driverId) || custom.toLowerCase(Locale.ROOT).contains("turnip");
        String[] names = turnip ? new String[] {"TURNIP", "Turnip (Mesa)"} : custom.isEmpty() ? null : driverNames(driverId, driver);
        badgeLabel = names == null ? null : names[0];
        driverFull = names == null ? "" : custom.isEmpty() ? names[1] : custom;
        compactW = layoutCompact(); requestLayout();
        String n = gpu.toLowerCase(Locale.ROOT);
        brand = n.contains("adreno") ? "QUALCOMM" : n.contains("mali") || n.contains("immortalis") ? "ARM" : n.contains("nvidia") ? "NVIDIA" : n.contains("xclipse") ? "SAMSUNG" : "GPU";
        invalidate();
    }

    void update(Overlay.Sample value) {
        applyStyle();
        long now = android.os.SystemClock.elapsedRealtime();
        if (lastSample != 0 && now - lastSample > 2000) { count = 0; next = 0; }
        lastSample = now;
        data = value;
        int mode = Prefs.overlayStyle(getContext());
        if (style != mode) { style = mode; requestLayout(); }
        history[0][next] = data.fps; history[1][next] = data.ms; history[2][next] = data.rss < 0 ? Float.NaN : data.rss / 1048576f;
        next = (next + 1) % 96; count = Math.min(count + 1, 96);
        float w = layoutCompact();
        if (Math.abs(w - compactW) > .5f) { compactW = w; requestLayout(); }
        float f = fpsWidth();
        if (Math.abs(f - fpsW) > .5f) { fpsW = f; requestLayout(); }
        invalidate();
    }

    private void applyStyle() {
        android.content.SharedPreferences prefs = Prefs.of(getContext());
        float requested = prefs.getFloat("overlay_scale", .75f);
        float opacity = prefs.getFloat("overlay_opacity", 1);
        requested = Float.isFinite(requested) ? Math.max(.4f, Math.min(1.5f, requested)) : .75f;
        opacity = Float.isFinite(opacity) ? Math.max(.2f, Math.min(1, opacity)) : 1;
        if (requested != scale) { scale = requested; requestLayout(); }
        setAlpha(opacity);
        float b = Prefs.overlayBackground(getContext());
        if (b != bg) { bg = b; outline = b < .35f; invalidate(); }
    }
    @Override protected void onAttachedToWindow() { super.onAttachedToWindow(); Prefs.of(getContext()).registerOnSharedPreferenceChangeListener(styleListener); applyStyle(); if (getParent() instanceof View) ((View)getParent()).addOnLayoutChangeListener(parentLayout); post(this::place); }
    @Override protected void onDetachedFromWindow() { Prefs.of(getContext()).unregisterOnSharedPreferenceChangeListener(styleListener); if (getParent() instanceof View) ((View)getParent()).removeOnLayoutChangeListener(parentLayout); super.onDetachedFromWindow(); }
    @Override protected void onMeasure(int w, int h) {
        int maxW = getParent() instanceof View ? ((View)getParent()).getWidth() : 0;
        int maxH = getParent() instanceof View ? ((View)getParent()).getHeight() : 0;
        float fit = Math.min(scale, Math.min((maxW > 0 ? maxW : MeasureSpec.getSize(w)) / (panelW() * dp), (maxH > 0 ? maxH : MeasureSpec.getSize(h)) / (panelH() * dp)));
        setMeasuredDimension(Math.max(1, Math.round(panelW()*dp*fit)), Math.max(1, Math.round(panelH()*dp*fit)));
    }
    @Override protected void onSizeChanged(int w,int h,int ow,int oh) { post(this::place); }
    @Override public android.view.WindowInsets onApplyWindowInsets(android.view.WindowInsets insets) { requestLayout(); post(this::place); return super.onApplyWindowInsets(insets); }

    private float[] bounds() {
        View p = (View)getParent(); float l=0,t=0,r=p.getWidth()-getWidth(),b=p.getHeight()-getHeight();
        return new float[] {l,t,Math.max(l,r),Math.max(t,b)};
    }
    /** At the user's position (overlay_x / overlay_y, a fraction of the free space), moved sideways off the on-screen controls (TouchControls.freeX, 2026-11-08) */
    void place() {
        if (!(getParent() instanceof View)) return;
        float[] b=bounds(); float x=b[0]+(b[2]-b[0])*Prefs.of(getContext()).getFloat("overlay_x",1), y=b[1]+(b[3]-b[1])*Prefs.of(getContext()).getFloat("overlay_y",0);
        if (getParent() instanceof android.view.ViewGroup) {
            android.view.ViewGroup p=(android.view.ViewGroup)getParent();
            for (int i=0;i<p.getChildCount();i++) if (p.getChildAt(i) instanceof TouchControls) { x=((TouchControls)p.getChildAt(i)).freeX(x,getWidth(),y,y+getHeight(),b[2]); break; }
        }
        setX(x); setY(y);
    }
    @Override public boolean onTouchEvent(MotionEvent e) {
        if (style == 0 && compactEmpty) return false;   // nothing drawn: the game's touches pass
        if (e.getActionMasked()==MotionEvent.ACTION_DOWN) { dragging=false;downX=e.getRawX();downY=e.getRawY();startX=getX();startY=getY(); }
        if (e.getActionMasked()==MotionEvent.ACTION_MOVE) {
            float dx=e.getRawX()-downX,dy=e.getRawY()-downY;
            if (Math.hypot(dx,dy)>ViewConfiguration.get(getContext()).getScaledTouchSlop()) dragging=true;
            if (dragging) { float[] b=bounds();setX(Math.max(b[0],Math.min(b[2],startX+dx)));setY(Math.max(b[1],Math.min(b[3],startY+dy))); }
        }
        gestures.onTouchEvent(e);
        if (e.getActionMasked()==MotionEvent.ACTION_UP && dragging) {
            float[] b=bounds(); Prefs.of(getContext()).edit().putFloat("overlay_x",(getX()-b[0])/Math.max(1,b[2]-b[0])).putFloat("overlay_y",(getY()-b[1])/Math.max(1,b[3]-b[1])).commit();
        }
        return true;
    }
    /** The panel's size in its own units (dp at scale 1) for the style shown */
    private float panelW() { return style == 1 ? 270 : style == 2 ? fpsW : compactW; }
    private float panelH() { return style == 1 ? 286 : style == 2 ? 30 : 34; }
    /** The frame-rate-only panel: as wide as its text, at least "88.8 FPS" (so it does not change width with the numbers) */
    private float fpsWidth() { return Math.max(measure(fps()+" FPS", 17), measure("88.8 FPS", 17)) + 20; }
    private String[] compactTexts() {
        return new String[] {fps()+" FPS", number(data.ms)+" ms", low1(), "RAM "+(data.rss<0?"--":String.format(Locale.ROOT,"%.0f MB",data.rss/1048576f)), "SoC "+number(data.soc)+"°", "BAT "+number(data.battery)+"°"};
    }
    private float measure(String s, float size) { paint.setTextSize(size); paint.setTypeface(FACE); return paint.measureText(s); }
    /** The badge's short and long names by VkDriverId (Vulkan's numbering), else the driver name's first word in capitals (at most 10 letters) */
    static String[] driverNames(String driverId, String driverName) {
        int id; try { id = Integer.parseInt(driverId == null ? "" : driverId.trim()); } catch (NumberFormatException e) { id = -1; }
        switch (id) {
            case 3: return new String[] {"RADV", "RADV (Mesa)"};
            case 8: return new String[] {"ADRENO", "Qualcomm (custom)"};
            case 9: return new String[] {"MALI", "Arm (custom)"};
            case 13: return new String[] {"LAVAPIPE", "Lavapipe (Mesa)"};
            case 18: return new String[] {"TURNIP", "Turnip (Mesa)"};
            case 19: return new String[] {"V3DV", "V3DV (Mesa)"};
            case 20: return new String[] {"PANVK", "PanVK (Mesa)"};
            case 22: return new String[] {"VENUS", "Venus (Mesa)"};
            case 24: return new String[] {"NVK", "NVK (Mesa)"};
            default:
                String w = driverName == null ? "" : driverName.trim().split("[ (]+")[0].replaceAll("[^A-Za-z0-9]", "").toUpperCase(Locale.ROOT);
                if (w.length() > 10) w = w.substring(0, 10);
                return new String[] {w.isEmpty() ? "CUSTOM" : w, driverName == null || driverName.isEmpty() ? "Custom driver" : driverName};
        }
    }
    private float badgeWidth() { return Math.max(66, measure(badgeLabel, BADGE_TEXT) + 12); }
    /** The compact line's field positions into compactX (the driver badge last) and its width */
    private float layoutCompact() {
        String[] t = compactTexts(); float x = COMPACT_PAD; boolean any = false;
        for (int i = 0; i < t.length; i++) {
            compactX[i] = x; compactOn[i] = Prefs.overlayItem(getContext(), COMPACT_ITEM[i]);
            if (!compactOn[i]) continue;
            any = true; x += Math.max(measure(COMPACT_TEMPLATE[i], COMPACT_SIZE[i]), measure(t[i], COMPACT_SIZE[i])) + COMPACT_GAP;
        }
        compactX[t.length] = x; compactEmpty = !any && badgeLabel == null;
        return badgeLabel != null ? x + badgeWidth() + COMPACT_PAD : any ? x - COMPACT_GAP + COMPACT_PAD : 2 * COMPACT_PAD;
    }
    private void badge(Canvas c,String label,float x,float y,float w,int fill,int color) { fill(c,x,y,x+w,y+20,5,fill);text(c,label,x+6,y+14,10,color); }
    /** A panel (the background, the side bar, a badge, a chart's ground) at the background's share of its alpha (Prefs.overlayBackground); at 0 nothing */
    private void fill(Canvas c,float l,float t,float r,float b,float radius,int color) {
        int a = Math.round((color >>> 24) * bg);
        if (a <= 0) return;
        paint.setColor((a << 24) | (color & 0xFFFFFF)); c.drawRoundRect(new RectF(l,t,r,b),radius,radius,paint);
    }
    /** Text, in a black outline (0.14 of its size) while the panels are mostly see-through, so it still reads over the game */
    private void text(Canvas c,String value,float x,float y,float size,int color) {
        paint.setTextSize(size);paint.setTypeface(FACE);
        if (outline) { paint.setStyle(Paint.Style.STROKE);paint.setStrokeJoin(Paint.Join.ROUND);paint.setStrokeWidth(size*.14f);paint.setColor(0xC8000000);c.drawText(value,x,y,paint);paint.setStyle(Paint.Style.FILL); }
        paint.setColor(color);c.drawText(value,x,y,paint);
    }
    /** The frame rate's colour (Prefs.overlayFpsColor): green at 95 % of the cap in effect or more, yellow at 80 % or more, red below; plain without a cap. With frame
     *  generation the game's own rate is the one compared */
    private int fpsColor(int plain) {
        int t = data.target; float f = data.fps;
        if (t <= 0 || !Float.isFinite(f)) return plain;
        return f >= t * .95f ? 0xFF5BE37D : f >= t * .8f ? 0xFFFFD25A : 0xFFFF6B6B;
    }
    private static String number(float n) { return Float.isFinite(n) ? String.format(Locale.ROOT,"%.1f",n) : "--"; }
    /** The 1% Low (Overlay.Sample.low1): "--" until the window has 100 frames */
    private String low1() { return "1% LOW "+number(data.low1); }
    private String fps() { return number(data.fps)+(Float.isFinite(data.presented) && data.presented > data.fps+1 ? " > "+number(data.presented) : ""); }
    @Override protected void onDraw(Canvas raw) {
        super.onDraw(raw);
        if (style == 0) layoutCompact();
        if (style == 0 && compactEmpty) return;
        raw.save(); raw.scale(getWidth() / panelW(),getHeight() / panelH());
        Canvas c=raw; boolean detail = style == 1;
        fill(c,0,0,panelW(),panelH(),10,0xE6101829);
        if (style == 2) {   // the frame rate alone: no side bar, no driver badge
            text(c,fps()+" FPS",10,21,17,fpsColor(0xFF6DE6EF));
            raw.restore(); return;
        }
        fill(c,0,8,3,detail?278:26,2,0xFF50DBEB);
        if (!detail) {
            String[] t=compactTexts();
            int[] colors={fpsColor(0xFF6DE6EF),0xFFFFFFFF,LOW1_COLOR,0xFFE3EAF5,0xFFFFD477,0xFFFFD477};
            for (int i=0;i<t.length;i++) if (compactOn[i]) text(c,t[i],compactX[i],23,COMPACT_SIZE[i],colors[i]);
            if (badgeLabel != null) badge(c,badgeLabel,compactX[t.length],7,badgeWidth(),0xFF4A2A12,0xFFFF9F43);
        } else {
            // Manufacturer wordmark badge, not an unofficial recreation of a corporate logo.
            if (badgeLabel != null) { float bw = Math.max(82, measure(badgeLabel, BADGE_TEXT) + 12); badge(c,badgeLabel,260-bw,9,bw,0xFF4A2A12,0xFFFF9F43); }
            else { fill(c,178,9,260,29,5,0xFF203A50);text(c,brand,184,23,10,0xFF6DE6EF); }
            text(c,"SWAP2 / MONITOR",12,23,10,0xFF92A5BC);
            String title=gpu; paint.setTextSize(12);while(title.length()>1 && paint.measureText(title)>245) title=title.substring(0,title.length()-1);
            text(c,title,12,47,12,0xFFFFFFFF);
            text(c,fps()+" FPS",12,72,19,fpsColor(0xFF6DE6EF));text(c,number(data.ms)+" ms",175,72,15,0xFFFFFFFF);
            chart(c,0,82,0xFF50DBEB,"FPS");
            if (data.low1On) { String l = low1(); text(c,l,253-measure(l,9),82+11,9,LOW1_COLOR); }   // the 1% Low: the FPS chart's top right
            chart(c,1,123,0xFFFFCE78,"ms"); chart(c,2,164,0xFFA699FF,"RAM MB");
            text(c,"GPU "+number(data.gpuMs)+" ms"+(data.gpuLoad>=0?" "+data.gpuLoad+"%":"")+(data.gpuMHz>0?" "+data.gpuMHz+" MHz":"")+"  |  RAM "+(data.rss<0?"--":String.format(Locale.ROOT,"%.0f MB",data.rss/1048576f)),12,212,11,0xFFE3EAF5);
            text(c,getContext().getString(R.string.s2g_pov_cpu_cap,data.cpu+(badgeLabel != null ? "  |  "+(driverFull.length() > 26 ? driverFull.substring(0,25)+"…" : driverFull) : "")),12,229,10,badgeLabel != null ? 0xFFFF9F43 : 0xFFE3EAF5);
            text(c,"SoC "+number(data.soc)+"°  BAT "+number(data.battery)+"°  "+(data.batteryLevel<0?"--":data.batteryLevel+"%"),12,246,11,0xFFFFD477);
            text(c,getContext().getString(R.string.s2g_pov_free_ram,data.total<=0?"--":String.format(Locale.ROOT,"%.1f / %.1f GB",data.available/1073741824f,data.total/1073741824f))+"  T:"+(data.thermal<0?"--":data.thermal),12,263,10,0xFFE3EAF5);
            text(c,getContext().getString(R.string.s2_overlay_sample_note),12,279,9,0xFF92A5BC);
        }
        raw.restore();
    }
    /** A chart: its labels (the name at the left, the 1% Low at the right of the FPS one) take the top band to y+13, and the line is drawn below it (y+15 at the
     *  highest value to y+32), so it never runs through them */
    private void chart(Canvas c,int metric,int y,int color,String label) {
        fill(c,12,y,258,y+34,4,0xFF1B293D);
        float max=1;for(int i=0;i<count;i++) {float v=history[metric][i];if(Float.isFinite(v))max=Math.max(max,v);}
        path.reset(); boolean connected=false;
        for(int i=0;i<count;i++) {float v=history[metric][(next-count+i+96)%96];if(!Float.isFinite(v)){connected=false;continue;}float x=14+242*i/95f, py=y+32-17*v/max;if(connected)path.lineTo(x,py);else path.moveTo(x,py);connected=true;}
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(1.3f);paint.setColor(color);c.drawPath(path,paint);paint.setStyle(Paint.Style.FILL);text(c,label,17,y+11,8,0xFFAFC0D6);
    }
}
