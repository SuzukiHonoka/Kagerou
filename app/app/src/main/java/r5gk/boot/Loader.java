package r5gk.boot;

import android.content.Context;
import android.content.res.AssetManager;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;

/**
 * Staging for the bootless Magisk v31.1 runtime assets.
 * <p>
 * The APK's assets are unpacked into the app's external files directory so the
 * shell process (via Shizuku) can copy them into /data/local/tmp/r5gk without
 * reading /data/data/<pkg>.
 */
final class Loader {

    static final String[] ASSETS = {
            "r5g.bin",
            "ctxrun",
            "magisk",
            "magiskpolicy",
            "busybox",
            "util_functions.sh",
            "magisk_load.sh",
            // Official Magisk v31.1 Manager APK, installed via pm install -r.
            "manager.apk",
    };

    private Loader() {
    }

    /** files/bin — private to the app, holds the patched module. */
    static File appBin(Context ctx) throws IOException {
        return makeDir(new File(ctx.getFilesDir(), "bin"));
    }

    /** <external>/bin — the copy the shell side reads. */
    static File shellBin(Context ctx) throws IOException {
        File ext = ctx.getExternalFilesDir(null);
        if (ext == null) {
            throw new IOException("外部存储不可用");
        }
        return makeDir(new File(ext, "bin"));
    }

    /** Copies every asset into {@code dir}, overwriting what is there. */
    static void stage(AssetManager am, File dir) throws IOException {
        for (String name : ASSETS) {
            stageOne(am, dir, name);
        }
    }

    /** One asset only, for the module actions that need no full staging. */
    static void stageOne(AssetManager am, File dir, String name) throws IOException {
        try (InputStream in = am.open(name)) {
            Util.copy(in, new File(dir, name));
        }
    }

    private static File makeDir(File dir) throws IOException {
        if (!dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("Unable to create " + dir);
        }
        return dir;
    }
}
