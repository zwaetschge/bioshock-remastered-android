package ch.plum.bioshockremastered;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

/**
 * On-screen Xbox-style FPS gamepad overlay for BioShock Remastered:
 *   - left: floating analog stick (move), wherever the thumb drags in the lower-left area
 *   - right: dragging on free screen turns the camera (right stick); dragging while holding
 *     FIRE (RT) or PLASMID (LT) also steers the camera
 *   - smart menu tap-through: short taps anywhere on free screen (not on a button) are forwarded
 *     as Windows mouse clicks so menus can be tapped directly
 *   - BioShock Remastered XInput layout: FIRE (RT, weapon), PLASMID (LT, active plasmid),
 *     A (Interact/OK), B (Crouch/Back), X (Reload/Hack), Y (Jump), LB (Plasmid Wheel),
 *     RB (Weapon Wheel), L3 (Zoom), D-pad (First Aid / EVE / Map / Switch), BACK (Map), START (Pause)
 */
public class TouchPad extends View {
    public interface Listener {
        void onPad(int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
        void onTap(float nx, float ny);
    }

    static final int DUP = 0x0001, DDOWN = 0x0002, DLEFT = 0x0004, DRIGHT = 0x0008,
            START = 0x0010, BACK = 0x0020, L3 = 0x0040, R3 = 0x0080,
            LB = 0x0100, RB = 0x0200, A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000;
    static final int LT = -1, RT = -2;
    /* Keyboard keys on the touch pad: -(Windows virtual key). F8 / F9 are the game's QuickSave / QuickLoad.
     * They fire after a hold of KEY_HOLD_MS, so a stray touch neither overwrites the quick save nor loads it. */
    static final int KEY_HOLD_MS = 450;
    static final int KEY_GAME = 0x100;      /* runtime flag: a key for the game, not one of the F8..F12 diagnostics */
    static final int KEY_F8 = -0x77, KEY_F9 = -0x78;

    static final class Btn {
        String label; final int bit; final boolean right; final float fx, fy, fr; final int color;
        float cx, cy, r; int pointer = -1; boolean keyDown;
        Btn(String label, int bit, boolean right, float fx, float fy, float fr, int color) {
            this.label = label; this.bit = bit; this.right = right; this.fx = fx; this.fy = fy; this.fr = fr; this.color = color;
        }
    }

    private static final int GREEN = Color.rgb(96, 186, 70), RED = Color.rgb(220, 68, 56),
            BLUE = Color.rgb(78, 197, 212), YELLOW = Color.rgb(212, 163, 89),
            BRASS = Color.rgb(218, 158, 66), GREY = Color.rgb(200, 204, 212);

    private final Btn[] btns = {
            new Btn("A", A, true, 0.30f, 0.82f, 0.070f, GREEN),
            new Btn("B", B, true, 0.14f, 0.68f, 0.070f, RED),
            new Btn("X", X, true, 0.45f, 0.68f, 0.070f, BLUE),
            new Btn("Y", Y, true, 0.30f, 0.54f, 0.070f, YELLOW),
            new Btn(S.t(R.string.touch_strike), RT, true, 0.14f, 0.34f, 0.088f, BRASS),
            new Btn(S.t(R.string.touch_power), LT, true, 0.36f, 0.30f, 0.072f, BLUE),
            new Btn("RB", RB, true, 0.14f, 0.13f, 0.052f, GREY),
            new Btn("LB", LB, true, 0.36f, 0.11f, 0.052f, GREY),
            new Btn("☰", START, true, 0.62f, 0.08f, 0.046f, GREY),
            new Btn("◫", BACK, false, 0.62f, 0.08f, 0.046f, GREY),
            new Btn("Save", KEY_F8, false, 0.80f, 0.08f, 0.046f, GREY),
            new Btn("Load", KEY_F9, true, 0.80f, 0.08f, 0.046f, GREY),
            new Btn("L3", L3, false, 0.14f, 0.48f, 0.050f, GREY),
            new Btn("▲", DUP, false, 0.22f, 0.12f, 0.048f, GREY),
            new Btn("▼", DDOWN, false, 0.22f, 0.32f, 0.048f, GREY),
            new Btn("◀", DLEFT, false, 0.11f, 0.22f, 0.048f, GREY),
            new Btn("▶", DRIGHT, false, 0.33f, 0.22f, 0.048f, GREY),
    };

    void refreshLabels() {
        for (Btn b : btns) {
            if (b.bit == RT) b.label = S.t(R.string.touch_strike);
            else if (b.bit == LT) b.label = S.t(R.string.touch_power);
        }
        invalidate();
    }

    private final Listener listener;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), ring = new Paint(Paint.ANTI_ALIAS_FLAG), text = new Paint(Paint.ANTI_ALIAS_FLAG);

    private int stickPointer = -1, camPointer = -1;
    private int pendingPointer = -1;
    private float pendingX0, pendingY0;
    private long pendingDownAt;
    private int fireAimPointer = -1;
    private float fireAimX, fireAimY;
    private long fireAimLast;

    private float stickX0, stickY0, stickX, stickY, camX, camY;
    private float camDx, camDy;
    private long camLast;
    private int lastButtons, lastLt, lastRt, lastLx, lastLy, lastRx, lastRy;

    public TouchPad(Context c, Listener l) {
        super(c);
        listener = l;
        ring.setStyle(Paint.Style.STROKE);
        text.setTextAlign(Paint.Align.CENTER);
        text.setTypeface(Typeface.create(Typeface.DEFAULT_BOLD, Typeface.BOLD));
        setHapticFeedbackEnabled(true);
    }

    private float stickRadius() { return getHeight() * 0.13f; }
    private float tapSlop() { return Math.max(14f, getHeight() * 0.018f); }
    private boolean inStickZone(float x, float y) { return x < getWidth() * 0.42f && y > getHeight() * 0.42f; }

    @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
        for (Btn b : btns) { b.r = b.fr * h; b.cx = b.right ? w - b.fx * h : b.fx * h; b.cy = b.fy * h; }
        ring.setStrokeWidth(Math.max(2f, h * 0.004f));
    }

    private Btn hit(float x, float y) {
        for (Btn b : btns) {
            float dx = x - b.cx, dy = y - b.cy, rr = b.r * 1.22f;
            if (dx * dx + dy * dy <= rr * rr) return b;
        }
        return null;
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        int act = e.getActionMasked(), idx = e.getActionIndex(), id = e.getPointerId(idx);
        switch (act) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                float x = e.getX(idx), y = e.getY(idx);
                Btn b = hit(x, y);
                if (b != null && b.pointer < 0) {
                    b.pointer = id;
                    if ((b.bit == RT || b.bit == LT) && camPointer < 0 && fireAimPointer < 0) {
                        fireAimPointer = id; fireAimX = x; fireAimY = y; fireAimLast = e.getEventTime();
                    }
                    performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                } else if (b == null) {
                    if (pendingPointer < 0) {
                        pendingPointer = id;
                        pendingX0 = x; pendingY0 = y;
                        pendingDownAt = e.getEventTime();
                    } else if (stickPointer < 0 && inStickZone(x, y)) {
                        stickPointer = id; stickX0 = stickX = x; stickY0 = stickY = y;
                    } else if (camPointer < 0 && !inStickZone(x, y)) {
                        camPointer = id; camX = x; camY = y; camDx = camDy = 0; camLast = e.getEventTime();
                    }
                }
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                float slop = tapSlop();
                for (int i = 0; i < e.getPointerCount(); i++) {
                    int pid = e.getPointerId(i);
                    float x = e.getX(i), y = e.getY(i);
                    if (pid == pendingPointer) {
                        float dx = x - pendingX0, dy = y - pendingY0;
                        if (dx * dx + dy * dy >= slop * slop) {
                            pendingPointer = -1;
                            if (inStickZone(pendingX0, pendingY0) && stickPointer < 0) {
                                stickPointer = pid; stickX0 = pendingX0; stickY0 = pendingY0; stickX = x; stickY = y;
                            } else if (camPointer < 0) {
                                camPointer = pid; camX = x; camY = y; camDx = camDy = 0; camLast = e.getEventTime();
                                if (fireAimPointer >= 0) { fireAimPointer = -1; }
                            }
                        }
                    } else if (pid == stickPointer) {
                        stickX = x; stickY = y;
                    } else if (pid == camPointer) {
                        float dt = Math.max(6f, e.getEventTime() - camLast);
                        float vx = (x - camX) / dt, vy = (y - camY) / dt;
                        camDx = camDx * 0.45f + vx * 0.55f; camDy = camDy * 0.45f + vy * 0.55f;
                        camX = x; camY = y; camLast = e.getEventTime();
                    } else if (pid == fireAimPointer && camPointer < 0) {
                        float dt = Math.max(6f, e.getEventTime() - fireAimLast);
                        float vx = (x - fireAimX) / dt, vy = (y - fireAimY) / dt;
                        camDx = camDx * 0.45f + vx * 0.55f; camDy = camDy * 0.45f + vy * 0.55f;
                        fireAimX = x; fireAimY = y; fireAimLast = e.getEventTime();
                    }
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL:
                if (act == MotionEvent.ACTION_CANCEL) { reset(); break; }
                if (id == pendingPointer) {
                    pendingPointer = -1;
                    long held = e.getEventTime() - pendingDownAt;
                    if (held <= 260 && getWidth() > 0 && getHeight() > 0) {
                        listener.onTap(e.getX(idx) / getWidth(), e.getY(idx) / getHeight());
                    }
                }
                if (id == stickPointer) stickPointer = -1;
                if (id == camPointer) { camPointer = -1; camDx = camDy = 0; }
                if (id == fireAimPointer) { fireAimPointer = -1; if (camPointer < 0) { camDx = camDy = 0; } }
                for (Btn b : btns) if (b.pointer == id) b.pointer = -1;
                break;
        }
        report();
        invalidate();
        return true;
    }

    void reset() {
        stickPointer = camPointer = pendingPointer = fireAimPointer = -1;
        camDx = camDy = 0;
        for (Btn b : btns) b.pointer = -1;
        report();
        invalidate();
    }

    private static int clamp(float v) { return Math.max(-32767, Math.min(32767, Math.round(v))); }

    private void report() {
        int buttons = 0, lt = 0, rt = 0, lx = 0, ly = 0, rx = 0, ry = 0;
        for (Btn b : btns) {
            if (b.bit <= KEY_F8) {                      /* a keyboard key: sent on its own, not part of the pad state */
                boolean down = b.pointer >= 0;
                if (down && !b.keyDown) {
                    final Btn kb = b; final int held = b.pointer;
                    postDelayed(new Runnable() { @Override public void run() {
                        if (kb.pointer != held || !kb.keyDown) return;      /* released before the hold elapsed */
                        MainActivity.nativeKey(-kb.bit | KEY_GAME, true);
                        MainActivity.onQuickKey(kb.bit == KEY_F8);
                        postDelayed(new Runnable() { @Override public void run() { MainActivity.nativeKey(-kb.bit | KEY_GAME, false); } }, 150);
                    } }, KEY_HOLD_MS);
                }
                b.keyDown = down;
                continue;
            }
            if (b.pointer < 0) continue;
            if (b.bit == LT) lt = 255;
            else if (b.bit == RT) rt = 255;
            else buttons |= b.bit;
        }
        if (stickPointer >= 0) {
            float r = stickRadius(), dx = (stickX - stickX0) / r, dy = (stickY - stickY0) / r;
            float len = (float) Math.hypot(dx, dy);
            if (len > 1f) { dx /= len; dy /= len; }
            lx = clamp(dx * 32767f); ly = clamp(-dy * 32767f);
        }
        if (camPointer >= 0 || fireAimPointer >= 0) {
            rx = clamp(camDx / 0.85f * 32767f); ry = clamp(-camDy / 0.85f * 32767f);
        }
        if (buttons != lastButtons || lt != lastLt || rt != lastRt || lx != lastLx || ly != lastLy || rx != lastRx || ry != lastRy) {
            lastButtons = buttons; lastLt = lt; lastRt = rt; lastLx = lx; lastLy = ly; lastRx = rx; lastRy = ry;
            listener.onPad(buttons, lt, rt, lx, ly, rx, ry);
        }
        if ((camPointer >= 0 || fireAimPointer >= 0) && (camDx != 0 || camDy != 0)) {
            removeCallbacks(decay); postDelayed(decay, 35);
        }
    }

    private final Runnable decay = () -> {
        if (camPointer < 0 && fireAimPointer < 0) return;
        camDx *= 0.55f; camDy *= 0.55f;
        if (Math.abs(camDx) < 0.02f && Math.abs(camDy) < 0.02f) { camDx = camDy = 0; }
        report();
    };

    /* setAlpha() then blends each shape directly instead of going through an off-screen layer. */
    @Override public boolean hasOverlappingRendering() { return false; }

    @Override protected void onDraw(Canvas c) {
        float h = getHeight();
        for (Btn b : btns) {
            boolean on = b.pointer >= 0;
            fill.setColor(on ? Color.argb(165, Color.red(b.color), Color.green(b.color), Color.blue(b.color)) : Color.argb(46, 255, 255, 255));
            c.drawCircle(b.cx, b.cy, b.r, fill);
            ring.setColor(Color.argb(on ? 235 : 125, Color.red(b.color), Color.green(b.color), Color.blue(b.color)));
            c.drawCircle(b.cx, b.cy, b.r, ring);
            text.setColor(Color.argb(on ? 255 : 210, 255, 255, 255));
            text.setTextSize(h * (b.label.length() > 2 ? 0.022f : 0.038f));
            c.drawText(b.label, b.cx, b.cy + text.getTextSize() * 0.36f, text);
        }
        if (stickPointer >= 0) {
            float r = stickRadius();
            fill.setColor(Color.argb(40, 255, 255, 255)); c.drawCircle(stickX0, stickY0, r, fill);
            ring.setColor(Color.argb(140, 255, 255, 255)); c.drawCircle(stickX0, stickY0, r, ring);
            float dx = stickX - stickX0, dy = stickY - stickY0, len = (float) Math.hypot(dx, dy);
            if (len > r) { dx = dx / len * r; dy = dy / len * r; }
            fill.setColor(Color.argb(150, 255, 255, 255)); c.drawCircle(stickX0 + dx, stickY0 + dy, r * 0.42f, fill);
        } else {
            float r = stickRadius() * 0.85f, cx = h * 0.25f, cy = h * 0.78f;
            ring.setColor(Color.argb(55, 255, 255, 255)); c.drawCircle(cx, cy, r, ring);
            fill.setColor(Color.argb(45, 255, 255, 255)); c.drawCircle(cx, cy, r * 0.35f, fill);
        }
    }
}
