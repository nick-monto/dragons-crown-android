package io.github.dragonscrownps3;

import android.app.Activity;
import android.app.Presentation;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Display;
import android.view.WindowManager;

/** Puts the deck on a second screen when one is available and the game is in front.
 *
 * A Presentation is a window of the game's activity, not an activity on the second
 * display: on the AYN Thor an activity there makes the vendor Game Assistant treat the
 * whole app as a second-screen app and route its audio to the second screen's volume.
 * FLAG_NOT_FOCUSABLE keeps controller/key focus on the game's display while the deck
 * still takes touch.
 *
 * The display is found by capability (presentation category, non-default, on), never
 * by model, so single-screen devices get no deck. The display listener re-syncs when
 * the second screen is switched off/on, removed, or re-added. */
final class SecondScreen {
    private static final String TAG = "DCP3";

    private final Activity activity;
    private final DisplayManager displays;
    private final Handler main = new Handler(Looper.getMainLooper());
    private Presentation deck;
    private int deckDisplayId = Display.INVALID_DISPLAY;
    private boolean resumed;

    private final DisplayManager.DisplayListener listener = new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int displayId) { sync(); }
        @Override public void onDisplayRemoved(int displayId) { sync(); }
        @Override public void onDisplayChanged(int displayId) { sync(); }
    };

    SecondScreen(Activity activity) {
        this.activity = activity;
        this.displays = activity.getSystemService(DisplayManager.class);
    }

    /** The activity resumed: listen for displays and show the deck if there is one. */
    void resume() {
        resumed = true;
        if (displays != null) {
            displays.registerDisplayListener(listener, main);
        }
        sync();
    }

    /** The activity left the foreground: hide the deck and stop listening. */
    void pause() {
        resumed = false;
        if (displays != null) {
            displays.unregisterDisplayListener(listener);
        }
        dismiss();
    }

    private void sync() {
        if (!resumed || activity.isFinishing() || activity.isDestroyed()) {
            dismiss();
            return;
        }
        final Display display = displays == null ? null : findSecondaryDisplay(displays);
        if (display == null) {
            dismiss();
            return;
        }
        if (deck != null && deckDisplayId == display.getDisplayId()) {
            return;
        }
        dismiss();
        show(display);
    }

    private static Display findSecondaryDisplay(DisplayManager displays) {
        for (Display display : displays.getDisplays(
                DisplayManager.DISPLAY_CATEGORY_PRESENTATION)) {
            if (display.getDisplayId() != Display.DEFAULT_DISPLAY
                    && display.getState() == Display.STATE_ON) {
                return display;
            }
        }
        return null;
    }

    private void show(Display display) {
        Presentation shown = null;
        try {
            shown = new Presentation(activity, display);
            shown.getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                    | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            shown.setContentView(new DeckView(shown.getContext()));
            shown.show();
            deck = shown;
            deckDisplayId = display.getDisplayId();
            Log.i(TAG, "second screen: deck on display " + display.getDisplayId()
                    + " (" + display.getName() + ")");
        } catch (RuntimeException e) {
            // InvalidDisplayException/BadTokenException when the display goes between
            // discovery and show, or Presentation is refused on this display.
            Log.w(TAG, "second screen: could not show deck on display "
                    + display.getDisplayId(), e);
            if (shown != null) {
                try {
                    shown.dismiss();
                } catch (RuntimeException ignored) {
                    // Never shown.
                }
            }
        }
    }

    private void dismiss() {
        if (deck == null) {
            return;
        }
        final Presentation shown = deck;
        deck = null;
        deckDisplayId = Display.INVALID_DISPLAY;
        try {
            shown.dismiss();
        } catch (RuntimeException e) {
            Log.w(TAG, "second screen: could not dismiss deck", e);
        }
    }
}
