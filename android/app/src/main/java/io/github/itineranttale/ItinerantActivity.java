package io.github.itineranttale;

import android.content.Intent;
import android.content.SharedPreferences;
import android.content.UriPermission;
import android.content.pm.PackageInfo;
import android.content.res.AssetManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import android.util.Log;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Arrays;

/**
 * SDL's activity plus what the game needs from Android (docs/android.md):
 *
 *  - unpacks the runtime's text files (APK assets/data/) into the app's
 *    external files folder, which the native side makes its working folder;
 *  - the disc image: the player picks it with the system file picker
 *    (ACTION_OPEN_DOCUMENT); the URI permission is persisted, and each
 *    launch opens it again and hands the descriptor to the game as
 *    PS1_DISC=/proc/self/fd/N.
 *
 * Testing extras (adb shell am start ... --es KEY VALUE):
 *   disc  a file path for PS1_DISC (e.g. an image pushed to the files folder)
 *   env   "NAME=value;NAME2=value": extra environment for the runtime
 *   args  extra command-line arguments, space separated
 */
public class ItinerantActivity extends SDLActivity {
    private static final String TAG = "ItinerantTale";
    private static final int REQUEST_DISC = 4101;
    private static final String PREFS = "itinerant";
    private static final String PREF_DISC_URI = "disc_uri";
    private static final String PREF_ASSETS_STAMP = "assets_stamp";

    // Descriptors handed to native code: kept open for the life of the process.
    private static final ArrayList<ParcelFileDescriptor> sOpenDiscs = new ArrayList<>();

    /** Native: the picker's answer, a readable path or null (cancelled). */
    private static native void nativeDiscPicked(String path);

    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL2", "ItinerantTale"};
    }

    @Override
    protected String[] getArguments() {
        ArrayList<String> args = new ArrayList<>(Arrays.asList("--config", "configs/vagrant_story.toml"));
        String extra = getIntent() != null ? getIntent().getStringExtra("args") : null;
        if (extra != null && !extra.trim().isEmpty())
            args.addAll(Arrays.asList(extra.trim().split("\\s+")));
        return args.toArray(new String[0]);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        File home = getExternalFilesDir(null);
        if (home == null)
            home = getFilesDir();
        unpackAssets(home);
        setupEnvironment();
        super.onCreate(savedInstanceState);
    }

    // --- Runtime files ------------------------------------------------------

    /** Copies assets/data/** into `home` once per installed APK. */
    private void unpackAssets(File home) {
        long stamp = 0;
        try {
            PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
            stamp = pi.lastUpdateTime;
        } catch (Exception ignored) {
        }
        SharedPreferences prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        if (stamp != 0 && prefs.getLong(PREF_ASSETS_STAMP, -1) == stamp
                && new File(home, "configs/vagrant_story.toml").exists())
            return;
        try {
            copyAssetTree(getAssets(), "data", home);
            prefs.edit().putLong(PREF_ASSETS_STAMP, stamp).apply();
            Log.i(TAG, "unpacked runtime files to " + home);
        } catch (IOException e) {
            Log.e(TAG, "unpacking runtime files failed", e);
        }
    }

    private static void copyAssetTree(AssetManager am, String path, File dest) throws IOException {
        String[] children = am.list(path);
        if (children == null || children.length == 0) { // a file
            dest.getParentFile().mkdirs();
            try (InputStream in = am.open(path); OutputStream out = new FileOutputStream(dest)) {
                byte[] buf = new byte[65536];
                int n;
                while ((n = in.read(buf)) > 0)
                    out.write(buf, 0, n);
            }
            return;
        }
        dest.mkdirs();
        for (String c : children)
            copyAssetTree(am, path + "/" + c, new File(dest, c));
    }

    private void setupEnvironment() {
        // Landscape only (SDL would otherwise follow the window's shape and
        // let a portrait-first device turn the game sideways).
        setenv("SDL_IOS_ORIENTATIONS", "LandscapeLeft LandscapeRight");
        // No windows on Android (a saved "windowed" choice would shrink the
        // picture; applyWindowMode forces full screen for later switches too).
        setenv("PS1_DISPLAY_MODE", "fullscreen");
        Intent intent = getIntent();
        String env = intent != null ? intent.getStringExtra("env") : null;
        if (env != null) {
            for (String kv : env.split(";")) {
                int eq = kv.indexOf('=');
                if (eq > 0)
                    setenv(kv.substring(0, eq).trim(), kv.substring(eq + 1));
            }
        }
        String disc = intent != null ? intent.getStringExtra("disc") : null;
        if (disc == null)
            disc = openSavedDisc();
        if (disc != null)
            setenv("PS1_DISC", disc);
    }

    private static void setenv(String name, String value) {
        try {
            Os.setenv(name, value, true);
        } catch (Exception e) {
            Log.e(TAG, "setenv " + name, e);
        }
    }

    // --- The disc image -----------------------------------------------------

    /** The image the player chose last time, opened again: its fd path, or null. */
    private String openSavedDisc() {
        String saved = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_DISC_URI, null);
        if (saved == null)
            return null;
        Uri uri = Uri.parse(saved);
        boolean granted = false;
        for (UriPermission p : getContentResolver().getPersistedUriPermissions())
            if (p.getUri().equals(uri) && p.isReadPermission())
                granted = true;
        if (!granted) {
            Log.w(TAG, "the saved disc image is no longer accessible: " + saved);
            return null;
        }
        return openDisc(uri);
    }

    private String openDisc(Uri uri) {
        try {
            ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
            if (pfd == null)
                return null;
            synchronized (sOpenDiscs) {
                sOpenDiscs.add(pfd);
            }
            String path = "/proc/self/fd/" + pfd.getFd();
            Log.i(TAG, "disc image " + uri + " -> " + path);
            return path;
        } catch (Exception e) {
            Log.e(TAG, "can't open " + uri, e);
            return null;
        }
    }

    private boolean mPickPending;

    @Override
    protected void onDestroy() {
        // A pick that will never answer: let the waiting native thread go,
        // or SDL's shutdown waits on it forever.
        if (mPickPending) {
            mPickPending = false;
            nativeDiscPicked(null);
        }
        super.onDestroy();
    }

    /** Called from native code (the game-files page's "Choose disc image..."). */
    public void pickDiscImage() {
        runOnUiThread(() -> {
            mPickPending = true;
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                    | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            try {
                startActivityForResult(i, REQUEST_DISC);
            } catch (Exception e) {
                Log.e(TAG, "no file picker", e);
                mPickPending = false;
                nativeDiscPicked(null);
            }
        });
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode != REQUEST_DISC) {
            super.onActivityResult(requestCode, resultCode, data);
            return;
        }
        mPickPending = false;
        String path = null;
        if (resultCode == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            try {
                getContentResolver().takePersistableUriPermission(uri,
                        Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException e) {
                Log.w(TAG, "no persistable permission for " + uri);
            }
            getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .putString(PREF_DISC_URI, uri.toString()).apply();
            path = openDisc(uri);
        }
        nativeDiscPicked(path);
    }
}
