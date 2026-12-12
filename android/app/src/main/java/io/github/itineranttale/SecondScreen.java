package io.github.itineranttale;

import android.app.Activity;
import android.app.Presentation;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;

/**
 * The second screen (runtime/ui/second_screen.h) on a dual-screen handheld's
 * bottom screen (AYN Thor and the like): a Presentation on the second
 * display, showing the picture the runtime draws (status, map, weapon) scaled
 * to fit without filtering. A tap on it goes back to the runtime
 * (nativeTap), which swaps pages when the tap is on a tab.
 *
 * The display: the first presentation display DisplayManager lists, else any
 * display other than the default one. Hot-plug follows: a removed display
 * closes the Presentation; the runtime's next show() opens it on what is
 * there then. With no second display, displaySize() is 0 and the runtime
 * draws nothing.
 *
 * Called from the runtime's main thread (JNI); everything that touches views
 * runs on the UI thread.
 */
public final class SecondScreen {
    private static final String TAG = "ItinerantTale";

    private static native void nativeTap(float x, float y);

    private static Activity sActivity;
    private static DisplayManager sDisplays;
    private static final Handler sUi = new Handler(Looper.getMainLooper());

    private static Panel sPanel;          // the open Presentation (UI thread)
    private static Bitmap sPending;       // the newest picture not yet shown
    private static final Object sLock = new Object();
    private static boolean sPosted;

    private SecondScreen() {}

    /** From ItinerantActivity.onCreate. */
    static void init(Activity activity) {
        sActivity = activity;
        sDisplays = (DisplayManager) activity.getSystemService(Context.DISPLAY_SERVICE);
        if (sDisplays != null)
            sDisplays.registerDisplayListener(sListener, sUi);
    }

    /** From ItinerantActivity.onDestroy. */
    static void shutdown() {
        if (sDisplays != null)
            sDisplays.unregisterDisplayListener(sListener);
        sUi.post(SecondScreen::closePanel);
    }

    private static final DisplayManager.DisplayListener sListener =
            new DisplayManager.DisplayListener() {
                @Override public void onDisplayAdded(int id) {}
                @Override public void onDisplayChanged(int id) {}
                @Override public void onDisplayRemoved(int id) {
                    if (sPanel != null && sPanel.getDisplay().getDisplayId() == id)
                        closePanel();
                }
            };

    private static Display pickDisplay() {
        if (sDisplays == null)
            return null;
        Display[] p = sDisplays.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
        if (p.length > 0)
            return p[0];
        for (Display d : sDisplays.getDisplays())
            if (d.getDisplayId() != Display.DEFAULT_DISPLAY)
                return d;
        return null;
    }

    /** The second display's size, packed (w << 32 | h); 0 when there is none. */
    public static long displaySize() {
        Display d = pickDisplay();
        if (d == null)
            return 0;
        DisplayMetrics m = new DisplayMetrics();
        d.getRealMetrics(m);
        return ((long) m.widthPixels << 32) | (m.heightPixels & 0xFFFFFFFFL);
    }

    /** Shows an ARGB picture (w x h) on the second display. */
    public static void show(int[] argb, int w, int h) {
        Bitmap b = Bitmap.createBitmap(argb, w, h, Bitmap.Config.ARGB_8888);
        synchronized (sLock) {
            sPending = b;
            if (sPosted)
                return; // the UI thread takes the newest when it gets there
            sPosted = true;
        }
        sUi.post(() -> {
            Bitmap next;
            synchronized (sLock) {
                next = sPending;
                sPending = null;
                sPosted = false;
            }
            if (next == null || sActivity == null || sActivity.isFinishing())
                return;
            if (sPanel == null) {
                Display d = pickDisplay();
                if (d == null)
                    return;
                try {
                    sPanel = new Panel(sActivity, d);
                    sPanel.show();
                    Log.i(TAG, "second screen on display " + d.getDisplayId() + " ("
                            + d.getName() + ")");
                } catch (WindowManager.InvalidDisplayException e) {
                    Log.w(TAG, "second screen: display went away", e);
                    sPanel = null;
                    return;
                }
            }
            sPanel.view.setPicture(next);
        });
    }

    /** Closes the second screen (the setting was turned off). */
    public static void hide() {
        sUi.post(SecondScreen::closePanel);
    }

    private static void closePanel() {
        if (sPanel != null) {
            sPanel.dismiss();
            sPanel = null;
        }
    }

    private static final class Panel extends Presentation {
        final PictureView view;

        Panel(Context outer, Display display) {
            super(outer, display);
            view = new PictureView(getContext());
        }

        @Override protected void onCreate(Bundle savedInstanceState) {
            super.onCreate(savedInstanceState);
            setContentView(view);
        }
    }

    /** The picture, fitted and centred on black, pixels kept sharp. */
    private static final class PictureView extends View {
        private Bitmap mPicture;
        private final Paint mPaint = new Paint(); // no FILTER_BITMAP_FLAG: nearest
        private final Rect mSrc = new Rect(), mDst = new Rect();

        PictureView(Context c) {
            super(c);
            setBackgroundColor(Color.BLACK);
        }

        void setPicture(Bitmap b) {
            mPicture = b;
            invalidate();
        }

        private void layoutPicture() {
            final int vw = getWidth(), vh = getHeight();
            final int pw = mPicture.getWidth(), ph = mPicture.getHeight();
            mSrc.set(0, 0, pw, ph);
            // A whole multiple when one fits, else the largest fit.
            int k = Math.min(vw / pw, vh / ph);
            int w, h;
            if (k >= 1) {
                w = pw * k;
                h = ph * k;
            } else {
                final float s = Math.min(vw / (float) pw, vh / (float) ph);
                w = Math.round(pw * s);
                h = Math.round(ph * s);
            }
            final int x = (vw - w) / 2, y = (vh - h) / 2;
            mDst.set(x, y, x + w, y + h);
        }

        @Override protected void onDraw(Canvas c) {
            if (mPicture == null)
                return;
            layoutPicture();
            c.drawBitmap(mPicture, mSrc, mDst, mPaint);
        }

        @Override public boolean onTouchEvent(MotionEvent e) {
            if (e.getActionMasked() != MotionEvent.ACTION_DOWN || mPicture == null)
                return true;
            layoutPicture();
            if (mDst.width() <= 0 || mDst.height() <= 0)
                return true;
            final float x = (e.getX() - mDst.left) / mDst.width();
            final float y = (e.getY() - mDst.top) / mDst.height();
            if (x >= 0 && x < 1 && y >= 0 && y < 1)
                nativeTap(x, y);
            return true;
        }
    }
}
