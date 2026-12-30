package io.github.dragonscrownps3;

import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import android.view.Display;
import android.view.Surface;
import android.view.ViewGroup;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

/** SDL's activity with this port's libraries. libmain.so is the PS3 runner. */
public class DragonCrownActivity extends SDLActivity {
    private static final String TAG = "DCP3";
    private static int sIsoFd = -1;
    private SecondScreen secondScreen;
    private TweaksDrawer tweaksDrawer;

    /** Called by native ps3_android_setup via JNI. */
    public static int getIsoFd() {
        return sIsoFd;
    }

    /** Called by native ps3_android_setup via JNI; empty means the system driver. */
    public String getGpuDriver() {
        return DriverStore.selected(this);
    }

    /** Ask the display for 120 Hz when FSR frame interpolation is enabled.
     * The game clock stays 60 Hz; an empty setting keeps the system mode. */
    private void applyDisplayMode() {
        final int fps = GameSettings.refreshRate(this);
        final WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.preferredRefreshRate = fps > 0 ? (float) fps : 0f;
        lp.preferredDisplayModeId = 0;
        if (fps > 0) {
            final Display d = getDisplay();
            if (d != null) {
                Display.Mode best = null;
                long bestArea = -1;
                for (Display.Mode m : d.getSupportedModes()) {
                    if (Math.abs(m.getRefreshRate() - fps) > 1.0f) continue;
                    final long area = (long) m.getPhysicalWidth() * m.getPhysicalHeight();
                    if (area > bestArea) {
                        bestArea = area;
                        best = m;
                    }
                }
                if (best != null) lp.preferredDisplayModeId = best.getModeId();
            }
        }
        getWindow().setAttributes(lp);
    }

    private void applySurfaceFrameRate() {
        if (mSurface == null) return;
        final int fps = GameSettings.refreshRate(this);
        final Surface s = mSurface.getHolder().getSurface();
        if (s != null && s.isValid())
            s.setFrameRate(fps > 0 ? fps : 0f, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    }

    private void openIso() {
        if (sIsoFd >= 0) return;
        SharedPreferences sp = getSharedPreferences("dcps3", MODE_PRIVATE);
        String uri = sp.getString("iso_uri", null);
        if (uri == null) return;
        try {
            ParcelFileDescriptor p = getContentResolver().openFileDescriptor(Uri.parse(uri), "r");
            if (p != null) {
                sIsoFd = p.detachFd();
                Log.i(TAG, "ISO fd opened: " + sIsoFd);
            }
        } catch (Exception e) {
            Log.e(TAG, "could not open saved ISO URI", e);
        }
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "c++_shared", "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // Must happen before SDLActivity.onCreate starts the native SDL thread.
        GameSettings.apply(this);
        DriverStore.beginGame(this);
        openIso();
        super.onCreate(savedInstanceState);
        Fullscreen.apply(this);
        applyDisplayMode();
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().getDecorView().post(() -> Fullscreen.apply(this));
        if (!mBrokenLibraries && mLayout != null) {
            TouchPad touchPad = new TouchPad(this);
            mLayout.addView(touchPad, new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
            tweaksDrawer = new TweaksDrawer(this, touchPad);
            mLayout.addView(tweaksDrawer, new ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        }
        secondScreen = new SecondScreen(this);
    }

    @Override
    protected void onResume() {
        applyDisplayMode();
        super.onResume();
        Fullscreen.apply(this);
        applySurfaceFrameRate();
        secondScreen.resume();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) Fullscreen.apply(this);
    }

    @Override
    protected void onPause() {
        secondScreen.pause();
        super.onPause();
    }

    @Override
    public void onBackPressed() {
        if (tweaksDrawer != null && tweaksDrawer.closeIfOpen()) return;
        super.onBackPressed();
    }
}
