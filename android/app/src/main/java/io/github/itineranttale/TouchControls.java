package io.github.itineranttale;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

/**
 * The on-screen touch buttons (docs/android.md, "Touch controls"): a View
 * over the game's surface that draws a d-pad, the four face buttons,
 * L1/L2/R1/R2, Select, Start and a fast-forward button, and hands the
 * buttons the fingers hold to the runtime (nativeTouchButtons, PS1 pad bits).
 *
 * Original art only: plain shapes and the system font. They are drawn into a
 * small bitmap at the game's pixel size (the screen height over 240, as the
 * game's own picture is scaled) and blown up without filtering, so they look
 * like the game's pixels rather than smooth phone widgets.
 *
 * In landscape the picture (4:3, or the widescreen one) leaves a column on
 * each side: the buttons live there (d-pad and L buttons left, face and R
 * buttons right), shrunk to fit a narrow column. Only when there is hardly a
 * column (a squarer screen, or a picture as wide as the screen) do they
 * overlap the picture's edges.
 *
 * Multi-touch: every finger presses what it is over, and can slide from one
 * button to another; the d-pad takes diagonals, and a finger between two
 * face buttons presses both.
 */
public class TouchControls extends View {
    // PS1 pad bits (runtime/input/input.h BTN_*), and the host's fast forward
    // (runtime/platform/android.h kTouchFastForward).
    static final int SELECT = 1 << 0, START = 1 << 3, UP = 1 << 4, RIGHT = 1 << 5,
            DOWN = 1 << 6, LEFT = 1 << 7, L2 = 1 << 8, R2 = 1 << 9, L1 = 1 << 10,
            R1 = 1 << 11, TRIANGLE = 1 << 12, CIRCLE = 1 << 13, CROSS = 1 << 14,
            SQUARE = 1 << 15, FAST_FORWARD = 1 << 16;

    /** Native: the buttons held now (runtime/platform/android.h touchButtons()). */
    static native void nativeTouchButtons(int mask);
    /**
     * Native: a finger dragged over no button moved up by this fraction of
     * the view's height (negative: down); the Settings menu's help text
     * scrolls by it (runtime/platform/android.h takeTouchSwipe()).
     */
    static native void nativeTouchSwipe(float dy);

    private static final class Button {
        final int bit;
        final String label; // shoulder and pill buttons
        final RectF rect = new RectF(); // low-res pixels; a circle uses its centre and width
        final boolean round;

        Button(int bit, String label, boolean round) {
            this.bit = bit;
            this.label = label;
            this.round = round;
        }
    }

    private final Button[] mButtons = {
        new Button(L1, "L1", false), new Button(L2, "L2", false),
        new Button(R1, "R1", false), new Button(R2, "R2", false),
        new Button(SELECT, "SELECT", false), new Button(START, "START", false),
        new Button(FAST_FORWARD, ">>", false),
        new Button(TRIANGLE, null, true), new Button(CIRCLE, null, true),
        new Button(CROSS, null, true), new Button(SQUARE, null, true),
    };
    // The d-pad: centre and arm length/width, low-res pixels.
    private float mPadX, mPadY, mPadArm, mPadHalf;

    private int mScale = 1; // screen pixels per low-res pixel
    private int mOffX, mOffY; // where the low-res image starts on screen
    private Bitmap mBitmap;
    private Canvas mCanvas;
    private final Paint mFill = new Paint();
    private final Paint mLine = new Paint();
    private final Paint mText = new Paint();
    private final Paint mBlit = new Paint(); // no filtering: hard pixels
    private int mHeld; // what the fingers hold now
    // The finger that went down on no button (a swipe), and where it was.
    private int mSwipeId = -1;
    private float mSwipeY;
    private int mDrawn = -1; // mHeld when the bitmap was last drawn

    public TouchControls(Context context) {
        super(context);
        mFill.setAntiAlias(false);
        mFill.setStyle(Paint.Style.FILL);
        mLine.setAntiAlias(false);
        mLine.setStyle(Paint.Style.STROKE);
        mLine.setStrokeWidth(1);
        mText.setAntiAlias(false);
        mText.setTypeface(Typeface.create(Typeface.MONOSPACE, Typeface.BOLD));
        mText.setTextAlign(Paint.Align.CENTER);
        mBlit.setFilterBitmap(false);
        mBlit.setAntiAlias(false);
        setHapticFeedbackEnabled(true);
    }

    /** Lets go of everything (the view hides, the app pauses). */
    void releaseAll() {
        if (mHeld != 0) {
            mHeld = 0;
            nativeTouchButtons(0);
            invalidate();
        }
    }

    // --- Layout -------------------------------------------------------------

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        if (w <= 0 || h <= 0)
            return;
        // The game's pixel: the screen height over 240 lines, whole pixels.
        mScale = Math.max(1, Math.min(w, h) / 240);
        final int lw = w / mScale, lh = h / mScale;
        mOffX = (w - lw * mScale) / 2;
        mOffY = (h - lh * mScale) / 2;
        mBitmap = Bitmap.createBitmap(lw, lh, Bitmap.Config.ARGB_8888);
        mCanvas = new Canvas(mBitmap);
        mText.setTextSize(Math.max(7, lh / 30f));
        arrange(lw, lh);
        mDrawn = -1;
    }

    /** The picture's aspect (width over height; 4/3 unless widescreen is on). */
    void setPictureAspect(float aspect) {
        if (aspect < 1f)
            aspect = 4f / 3f;
        if (aspect == mAspect)
            return;
        mAspect = aspect;
        if (mBitmap != null) {
            arrange(mBitmap.getWidth(), mBitmap.getHeight());
            mDrawn = -1;
            invalidate();
        }
    }

    private float mAspect = 4f / 3f;

    private void arrange(int lw, int lh) {
        final float u0 = lh / 240f; // one PS1 line
        // The side columns the picture (4:3, or the wide one) leaves. The
        // controls are drawn in whole at 78 lines wide (the face buttons'
        // cluster); in a narrower column they shrink to fit it, so they never
        // cover the picture. Only when the picture leaves (almost) no column
        // (e.g. 21:9 on a 20:9 phone) do they sit at their smallest size at
        // the screen's edges, over the picture: the last resort.
        final float picW = Math.min(lw, lh * mAspect);
        final float margin = Math.max(0, (lw - picW) / 2f);
        final float fullW = 78 * u0, minK = 0.55f;
        final float k = Math.max(minK, Math.min(1f, margin / fullW));
        final float u = u0 * k; // one line of a control
        final float colHalf = margin >= fullW * minK ? margin / 2f : 39 * u;
        final float leftX = colHalf, rightX = lw - colHalf;

        final float shW = 40 * u, shH = 15 * u, gap = 4 * u, top = 8 * u0;
        place(L2, leftX - shW / 2, top, shW, shH);
        place(L1, leftX - shW / 2, top + shH + gap, shW, shH);
        place(R2, rightX - shW / 2, top, shW, shH);
        place(R1, rightX - shW / 2, top + shH + gap, shW, shH);
        final float ffW = 26 * u, ffH = 13 * u;
        place(FAST_FORWARD, rightX - ffW / 2, top + 2 * (shH + gap) + 2 * u, ffW, ffH);

        final float midY = lh * 0.6f;
        mPadX = leftX;
        mPadY = midY;
        mPadArm = 33 * u;
        mPadHalf = 11 * u;

        final float r = 12 * u, d = 25 * u; // face button radius, distance from the centre
        placeRound(TRIANGLE, rightX, midY - d, r);
        placeRound(CIRCLE, rightX + d, midY, r);
        placeRound(CROSS, rightX, midY + d, r);
        placeRound(SQUARE, rightX - d, midY, r);

        final float pillW = 40 * u, pillH = 12 * u, bottom = lh - 8 * u0 - pillH;
        place(SELECT, leftX - pillW / 2, bottom, pillW, pillH);
        place(START, rightX - pillW / 2, bottom, pillW, pillH);
    }

    private Button button(int bit) {
        for (Button b : mButtons)
            if (b.bit == bit)
                return b;
        throw new IllegalArgumentException();
    }

    private void place(int bit, float x, float y, float w, float h) {
        button(bit).rect.set(Math.round(x), Math.round(y), Math.round(x + w), Math.round(y + h));
    }

    private void placeRound(int bit, float cx, float cy, float r) {
        button(bit).rect.set(Math.round(cx - r), Math.round(cy - r), Math.round(cx + r),
                Math.round(cy + r));
    }

    // --- Touch --------------------------------------------------------------

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        final int action = e.getActionMasked();
        trackSwipe(e, action);
        int held = 0;
        if (action != MotionEvent.ACTION_CANCEL) {
            final int lifted = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP
                    ? e.getActionIndex() : -1;
            for (int i = 0; i < e.getPointerCount(); ++i)
                if (i != lifted)
                    held |= hit((e.getX(i) - mOffX) / mScale, (e.getY(i) - mOffY) / mScale);
        }
        if (held != mHeld) {
            if ((held & ~mHeld) != 0)
                performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
            mHeld = held;
            nativeTouchButtons(held);
            invalidate();
        }
        return true; // the overlay takes every touch while it is shown
    }

    /** A finger that went down on no button: hand its vertical travel over. */
    private void trackSwipe(MotionEvent e, int action) {
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            final int i = e.getActionIndex();
            if (mSwipeId < 0 && hit((e.getX(i) - mOffX) / mScale, (e.getY(i) - mOffY) / mScale) == 0) {
                mSwipeId = e.getPointerId(i);
                mSwipeY = e.getY(i);
            }
            return;
        }
        if (mSwipeId < 0)
            return;
        final int i = e.findPointerIndex(mSwipeId);
        if (i < 0 || action == MotionEvent.ACTION_CANCEL) {
            mSwipeId = -1;
            return;
        }
        if (action == MotionEvent.ACTION_MOVE && getHeight() > 0) {
            final float y = e.getY(i);
            nativeTouchSwipe((mSwipeY - y) / getHeight());
            mSwipeY = y;
        }
        if (action == MotionEvent.ACTION_UP
                || (action == MotionEvent.ACTION_POINTER_UP && e.getActionIndex() == i))
            mSwipeId = -1;
    }

    /** The buttons under a finger at low-res (x, y). */
    private int hit(float x, float y) {
        int bits = 0;
        // The d-pad: a circle around the cross, split into eight directions.
        final float dx = x - mPadX, dy = y - mPadY;
        final float reach = mPadArm * 1.5f;
        if (dx * dx + dy * dy <= reach * reach) {
            if (dx * dx + dy * dy < (mPadHalf * 0.5f) * (mPadHalf * 0.5f))
                return 0; // the centre: no direction
            final double a = Math.toDegrees(Math.atan2(dy, dx)); // 0 right, 90 down
            if (a > -67.5 && a < 67.5) bits |= RIGHT;
            if (a > 22.5 && a < 157.5) bits |= DOWN;
            if (a > 112.5 || a < -112.5) bits |= LEFT;
            if (a > -157.5 && a < -22.5) bits |= UP;
            return bits;
        }
        for (Button b : mButtons) {
            if (b.round) {
                final float r = b.rect.width() / 2f * 1.4f;
                final float bx = x - b.rect.centerX(), by = y - b.rect.centerY();
                if (bx * bx + by * by <= r * r)
                    bits |= b.bit; // between two: both
            } else {
                final float pad = b.rect.height() * 0.35f;
                if (x >= b.rect.left - pad && x <= b.rect.right + pad && y >= b.rect.top - pad
                        && y <= b.rect.bottom + pad)
                    bits |= b.bit;
            }
        }
        return bits;
    }

    // --- Drawing ------------------------------------------------------------

    private static final int BODY = Color.argb(150, 24, 24, 32);
    private static final int BODY_DOWN = Color.argb(210, 110, 110, 130);
    private static final int EDGE = Color.argb(230, 200, 200, 212);
    private static final int GLYPH = Color.argb(240, 228, 228, 236);

    @Override
    protected void onDraw(Canvas canvas) {
        if (mBitmap == null)
            return;
        if (mDrawn != mHeld) {
            redraw();
            mDrawn = mHeld;
        }
        canvas.drawBitmap(mBitmap, null, new Rect(mOffX, mOffY,
                mOffX + mBitmap.getWidth() * mScale, mOffY + mBitmap.getHeight() * mScale), mBlit);
    }

    private void redraw() {
        mBitmap.eraseColor(Color.TRANSPARENT);
        final Canvas c = mCanvas;
        drawPad(c);
        for (Button b : mButtons) {
            final boolean down = (mHeld & b.bit) != 0;
            mFill.setColor(down ? BODY_DOWN : BODY);
            mLine.setColor(EDGE);
            if (b.round) {
                final float cx = b.rect.centerX(), cy = b.rect.centerY(), r = b.rect.width() / 2f;
                c.drawCircle(cx, cy, r, mFill);
                c.drawCircle(cx, cy, r, mLine);
                drawSymbol(c, b.bit, cx, cy, r * 0.5f);
            } else {
                final float rad = b.rect.height() / 2f;
                c.drawRoundRect(b.rect, rad, rad, mFill);
                c.drawRoundRect(b.rect, rad, rad, mLine);
                mText.setColor(GLYPH);
                final Paint.FontMetrics fm = mText.getFontMetrics();
                c.drawText(b.label, b.rect.centerX(),
                        b.rect.centerY() - (fm.ascent + fm.descent) / 2f, mText);
            }
        }
    }

    private void drawPad(Canvas c) {
        final float x = mPadX, y = mPadY, a = mPadArm, h = mPadHalf;
        final Path cross = new Path();
        cross.moveTo(x - h, y - a);
        cross.lineTo(x + h, y - a);
        cross.lineTo(x + h, y - h);
        cross.lineTo(x + a, y - h);
        cross.lineTo(x + a, y + h);
        cross.lineTo(x + h, y + h);
        cross.lineTo(x + h, y + a);
        cross.lineTo(x - h, y + a);
        cross.lineTo(x - h, y + h);
        cross.lineTo(x - a, y + h);
        cross.lineTo(x - a, y - h);
        cross.lineTo(x - h, y - h);
        cross.close();
        mFill.setColor(BODY);
        c.drawPath(cross, mFill);
        // Pressed arms lit.
        mFill.setColor(BODY_DOWN);
        if ((mHeld & UP) != 0) c.drawRect(x - h, y - a, x + h, y - h, mFill);
        if ((mHeld & DOWN) != 0) c.drawRect(x - h, y + h, x + h, y + a, mFill);
        if ((mHeld & LEFT) != 0) c.drawRect(x - a, y - h, x - h, y + h, mFill);
        if ((mHeld & RIGHT) != 0) c.drawRect(x + h, y - h, x + a, y + h, mFill);
        mLine.setColor(EDGE);
        c.drawPath(cross, mLine);
        // A small arrow on each arm.
        mFill.setColor(GLYPH);
        final float t = h * 0.55f, m = (a + h) / 2f;
        arrow(c, x, y - m, 0, -1, t);
        arrow(c, x, y + m, 0, 1, t);
        arrow(c, x - m, y, -1, 0, t);
        arrow(c, x + m, y, 1, 0, t);
    }

    private void arrow(Canvas c, float x, float y, int dx, int dy, float t) {
        final Path p = new Path();
        p.moveTo(x + dx * t, y + dy * t);
        p.lineTo(x - dx * t * 0.6f + dy * t, y - dy * t * 0.6f + dx * t);
        p.lineTo(x - dx * t * 0.6f - dy * t, y - dy * t * 0.6f - dx * t);
        p.close();
        c.drawPath(p, mFill);
    }

    private void drawSymbol(Canvas c, int bit, float x, float y, float s) {
        final Paint p = mLine;
        final float width = p.getStrokeWidth();
        p.setStrokeWidth(Math.max(1, Math.round(s / 4f)));
        switch (bit) {
        case TRIANGLE: {
            p.setColor(Color.rgb(96, 208, 168));
            final Path t = new Path();
            t.moveTo(x, y - s);
            t.lineTo(x + s * 0.95f, y + s * 0.65f);
            t.lineTo(x - s * 0.95f, y + s * 0.65f);
            t.close();
            c.drawPath(t, p);
            break;
        }
        case CIRCLE:
            p.setColor(Color.rgb(240, 104, 104));
            c.drawCircle(x, y, s * 0.85f, p);
            break;
        case CROSS:
            p.setColor(Color.rgb(120, 160, 248));
            c.drawLine(x - s * 0.8f, y - s * 0.8f, x + s * 0.8f, y + s * 0.8f, p);
            c.drawLine(x + s * 0.8f, y - s * 0.8f, x - s * 0.8f, y + s * 0.8f, p);
            break;
        case SQUARE:
            p.setColor(Color.rgb(232, 150, 208));
            c.drawRect(x - s * 0.75f, y - s * 0.75f, x + s * 0.75f, y + s * 0.75f, p);
            break;
        default:
            break;
        }
        p.setStrokeWidth(width);
    }
}
