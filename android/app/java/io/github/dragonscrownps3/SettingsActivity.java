package io.github.dragonscrownps3;

import android.app.Activity;
import android.os.Bundle;

/** Graphics options and runtime diagnostics for the emulated PS3 renderer.
 * Choices are stored in SharedPreferences and become settings.env on the next
 * game start. */
public class SettingsActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(new SettingsPanel(this, this::finish, false));
        Fullscreen.apply(this);
    }

    @Override
    protected void onResume() {
        super.onResume();
        Fullscreen.apply(this);
    }
}
