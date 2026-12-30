package io.github.dragonscrownps3;

import android.app.Activity;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

/** Edge-to-edge immersive mode: draw under and hide both system bars so the
 * game/render window gets the full display instead of the window minus the
 * status and navigation bars. */
final class Fullscreen {
    private Fullscreen() {
    }

    static void apply(Activity activity) {
        final Window window = activity.getWindow();
        if (window == null) return;
        window.setDecorFitsSystemWindows(false);
        final WindowInsetsController controller = window.getInsetsController();
        if (controller != null) {
            controller.setSystemBarsBehavior(
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
        }
        final WindowManager.LayoutParams lp = window.getAttributes();
        if (lp.layoutInDisplayCutoutMode !=
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS) {
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
            window.setAttributes(lp);
        }
    }
}
