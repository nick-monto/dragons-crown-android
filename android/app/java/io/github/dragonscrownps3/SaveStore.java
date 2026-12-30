package io.github.dragonscrownps3;

import android.content.Context;
import java.io.File;

/** Finds the newest SAVE0.DAT under the app's PS3 virtual HDD.
 *
 * The native side stores saves under files/gamedata/dev_hdd0/home/00000001/savedata/
 * (PS3_GAMEDATA_ROOT set in ps3_android.cpp); the folder names are title-id
 * prefixed, e.g. BLUS30767-AUTO_0-. */
final class SaveStore {
    private SaveStore() {
    }

    /** The newest SAVE0.DAT under the app's virtual HDD, or null. */
    static File findLatest(Context context) {
        final File root = new File(context.getFilesDir(),
                "gamedata/dev_hdd0/home/00000001/savedata");
        return newestSave(root);
    }

    private static File newestSave(File root) {
        final File[] dirs = root.listFiles();
        if (dirs == null) {
            return null;
        }
        File best = null;
        for (File dir : dirs) {
            if (!dir.isDirectory()) {
                continue;
            }
            final File save = new File(dir, "SAVE0.DAT");
            if (!save.isFile()) {
                continue;
            }
            if (best == null || save.lastModified() > best.lastModified()) {
                best = save;
            }
        }
        return best;
    }
}
