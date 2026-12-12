package io.github.itineranttale;

import android.content.Intent;
import android.content.SharedPreferences;
import android.content.UriPermission;
import android.content.pm.PackageInfo;
import android.content.res.AssetManager;
import android.database.Cursor;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.system.Os;
import android.util.Log;
import android.view.InputDevice;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Toast;

import org.libsdl.app.SDLActivity;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * SDL's activity plus what the game needs from Android (docs/android.md):
 *
 *  - unpacks the runtime's text files (APK assets/data/) into the app's
 *    external files folder, which the native side makes its working folder;
 *  - the disc image: the player picks it with the system file picker
 *    (ACTION_OPEN_DOCUMENT); the URI permission is persisted, and each
 *    launch opens it again and hands the descriptor to the game as
 *    PS1_DISC=/proc/self/fd/N. A .cue sheet names other files: the player
 *    then grants its folder (ACTION_OPEN_DOCUMENT_TREE), the track files are
 *    opened from there, and the game gets a copy of the sheet (in the files
 *    folder) whose FILE lines name their descriptors;
 *  - the touch buttons (TouchControls), shown while no gamepad is connected
 *    and the Settings menu has them on.
 *
 * Testing extras (adb shell am start ... --es KEY VALUE):
 *   disc  a file path for PS1_DISC (e.g. an image pushed to the files folder)
 *   env   "NAME=value;NAME2=value": extra environment for the runtime
 *   args  extra command-line arguments, space separated
 */
public class ItinerantActivity extends SDLActivity {
    private static final String TAG = "ItinerantTale";
    private static final int REQUEST_DISC = 4101;
    private static final int REQUEST_TREE = 4102;
    private static final String PREFS = "itinerant";
    private static final String PREF_DISC_URI = "disc_uri";
    private static final String PREF_TREE_URI = "disc_tree_uri"; // a .cue's folder
    private static final String PREF_ASSETS_STAMP = "assets_stamp";
    /** The game's copy of a picked .cue sheet (files folder). */
    private static final String CUE_COPY = "picked_disc.cue";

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
        if (mBrokenLibraries || mLayout == null)
            return;
        mTouch = new TouchControls(this);
        mLayout.addView(mTouch, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
        mInput = (InputManager) getSystemService(INPUT_SERVICE);
        if (mInput != null)
            mInput.registerInputDeviceListener(mPads, null);
        updateTouchVisibility();
        SecondScreen.init(this);
    }

    // --- Touch buttons --------------------------------------------------------

    private TouchControls mTouch;
    private InputManager mInput;
    private boolean mTouchEnabled = true; // the Settings menu's "Touch buttons"
    private int mTouchOpacity = 60;

    private final InputManager.InputDeviceListener mPads = new InputManager.InputDeviceListener() {
        @Override public void onInputDeviceAdded(int id) { updateTouchVisibility(); }
        @Override public void onInputDeviceRemoved(int id) { updateTouchVisibility(); }
        @Override public void onInputDeviceChanged(int id) { updateTouchVisibility(); }
    };

    /** A gamepad or joystick is connected (not the device's own keys). */
    private static boolean gamepadConnected() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (d == null || d.isVirtual())
                continue;
            final int s = d.getSources();
            if ((s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)
                return true;
        }
        return false;
    }

    private void updateTouchVisibility() {
        if (mTouch == null)
            return;
        final boolean show = mTouchEnabled && !gamepadConnected();
        if (!show)
            mTouch.releaseAll();
        mTouch.setAlpha(mTouchOpacity / 100f);
        mTouch.setVisibility(show ? View.VISIBLE : View.GONE);
    }

    /** Called from native code (the Settings menu; at start-up). */
    public void setTouchControls(boolean enabled, int opacityPercent, int pictureAspectX100) {
        runOnUiThread(() -> {
            if (mTouch != null)
                mTouch.setPictureAspect(pictureAspectX100 / 100f);
            mTouchEnabled = enabled;
            mTouchOpacity = Math.max(10, Math.min(100, opacityPercent));
            updateTouchVisibility();
        });
    }

    @Override
    protected void onPause() {
        // Fingers on the buttons as the app leaves: let go (no UP comes).
        if (mTouch != null)
            mTouch.releaseAll();
        super.onPause();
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
        // Back (button or gesture) reaches the game's menus as a key instead
        // of closing the app; touches are the touch buttons', not a mouse.
        setenv("SDL_ANDROID_TRAP_BACK_BUTTON", "1");
        setenv("SDL_TOUCH_MOUSE_EVENTS", "0");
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
        SharedPreferences prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        String saved = prefs.getString(PREF_DISC_URI, null);
        if (saved == null)
            return null;
        Uri uri = Uri.parse(saved);
        if (!granted(uri)) {
            Log.w(TAG, "the saved disc image is no longer accessible: " + saved);
            return null;
        }
        if (!isCue(uri))
            return openDisc(uri);
        String tree = prefs.getString(PREF_TREE_URI, null);
        if (tree == null || !granted(Uri.parse(tree))) {
            Log.w(TAG, "the saved cue sheet's folder is no longer accessible");
            return null;
        }
        return resolveCue(uri, Uri.parse(tree), null);
    }

    private boolean granted(Uri uri) {
        for (UriPermission p : getContentResolver().getPersistedUriPermissions())
            if (p.getUri().equals(uri) && p.isReadPermission())
                return true;
        return false;
    }

    private String displayName(Uri uri) {
        try (Cursor c = getContentResolver().query(uri,
                new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst())
                return c.getString(0);
        } catch (Exception e) {
            Log.w(TAG, "no name for " + uri, e);
        }
        return uri.getLastPathSegment();
    }

    private boolean isCue(Uri uri) {
        String name = displayName(uri);
        return name != null && name.toLowerCase(Locale.ROOT).endsWith(".cue");
    }

    // FILE "name" TYPE, or FILE name TYPE.
    private static final Pattern CUE_FILE =
            Pattern.compile("^(\\s*FILE\\s+)(\"([^\"]+)\"|(\\S+))(\\s+.*)$", Pattern.CASE_INSENSITIVE);

    /**
     * A picked .cue sheet, made readable: each FILE it names is looked up (by
     * name, ignoring case and any folders in it) in the granted folder `tree`
     * and opened; the sheet is copied to the files folder with those FILE
     * lines naming /proc/self/fd/N. Returns the copy's path, or null (with a
     * message to the player when `missing` is non-null and a file is not
     * there).
     */
    private String resolveCue(Uri cue, Uri tree, String[] missing) {
        ArrayList<String> lines = new ArrayList<>();
        try (InputStream in = getContentResolver().openInputStream(cue)) {
            if (in == null)
                return null;
            BufferedReader r = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8));
            String line;
            while ((line = r.readLine()) != null && lines.size() < 10000)
                lines.add(line);
        } catch (Exception e) {
            Log.e(TAG, "can't read " + cue, e);
            return null;
        }
        // The folder's files, by lower-case name.
        Map<String, String> docs = new HashMap<>();
        try {
            Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree,
                    DocumentsContract.getTreeDocumentId(tree));
            try (Cursor c = getContentResolver().query(children, new String[] {
                    DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                    DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
                while (c != null && c.moveToNext())
                    docs.put(c.getString(1).toLowerCase(Locale.ROOT), c.getString(0));
            }
        } catch (Exception e) {
            Log.e(TAG, "can't list " + tree, e);
            return null;
        }
        StringBuilder out = new StringBuilder();
        for (String line : lines) {
            Matcher m = CUE_FILE.matcher(line);
            if (m.matches()) {
                String name = m.group(3) != null ? m.group(3) : m.group(4);
                String base = name.replace('\\', '/');
                base = base.substring(base.lastIndexOf('/') + 1);
                String id = docs.get(base.toLowerCase(Locale.ROOT));
                if (id == null) {
                    Log.w(TAG, "the cue sheet's " + name + " is not in the granted folder");
                    if (missing != null)
                        missing[0] = base;
                    return null;
                }
                String path = openDisc(DocumentsContract.buildDocumentUriUsingTree(tree, id));
                if (path == null)
                    return null;
                line = m.group(1) + "\"" + path + "\"" + m.group(5);
            }
            out.append(line).append('\n');
        }
        File home = getExternalFilesDir(null);
        if (home == null)
            home = getFilesDir();
        File copy = new File(home, CUE_COPY);
        try (Writer w = new OutputStreamWriter(new FileOutputStream(copy), StandardCharsets.UTF_8)) {
            w.write(out.toString());
        } catch (IOException e) {
            Log.e(TAG, "can't write " + copy, e);
            return null;
        }
        Log.i(TAG, "cue sheet " + cue + " -> " + copy);
        return copy.getAbsolutePath();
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
        SecondScreen.shutdown();
        // A pick that will never answer: let the waiting native thread go,
        // or SDL's shutdown waits on it forever.
        if (mPickPending) {
            mPickPending = false;
            nativeDiscPicked(null);
        }
        if (mInput != null)
            mInput.unregisterInputDeviceListener(mPads);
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

    private Uri mPendingCue; // a picked .cue waiting for its folder

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode != REQUEST_DISC && requestCode != REQUEST_TREE) {
            super.onActivityResult(requestCode, resultCode, data);
            return;
        }
        if (!mPickPending)
            return; // answered already (onDestroy): a late result
        Uri uri = resultCode == RESULT_OK && data != null ? data.getData() : null;
        if (uri != null) {
            try {
                getContentResolver().takePersistableUriPermission(uri,
                        Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException e) {
                Log.w(TAG, "no persistable permission for " + uri);
            }
        }
        if (requestCode == REQUEST_TREE) {
            Uri cue = mPendingCue;
            mPendingCue = null;
            String path = null;
            if (uri != null && cue != null) {
                String[] missing = new String[1];
                path = resolveCue(cue, uri, missing);
                if (path != null) {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString(PREF_DISC_URI, cue.toString())
                            .putString(PREF_TREE_URI, uri.toString()).apply();
                } else if (missing[0] != null) {
                    Toast.makeText(this, getString(R.string.cue_file_missing, missing[0]),
                            Toast.LENGTH_LONG).show();
                }
            }
            mPickPending = false;
            nativeDiscPicked(path);
            return;
        }
        String path = null;
        if (uri != null && isCue(uri)) {
            // Its track files: from the folder granted for an earlier cue, if
            // they are there; else ask for the folder.
            String tree = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_TREE_URI, null);
            if (tree != null && granted(Uri.parse(tree)))
                path = resolveCue(uri, Uri.parse(tree), null);
            if (path == null) {
                mPendingCue = uri;
                Toast.makeText(this, R.string.cue_grant_folder, Toast.LENGTH_LONG).show();
                Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
                i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, uri);
                i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                        | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
                try {
                    startActivityForResult(i, REQUEST_TREE);
                    return; // still pending: the answer comes with the folder
                } catch (Exception e) {
                    Log.e(TAG, "no folder picker", e);
                    mPendingCue = null;
                }
            } else {
                getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                        .putString(PREF_DISC_URI, uri.toString()).apply();
            }
        } else if (uri != null) {
            getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .putString(PREF_DISC_URI, uri.toString()).apply();
            path = openDisc(uri);
        }
        mPickPending = false;
        nativeDiscPicked(path);
    }
}
