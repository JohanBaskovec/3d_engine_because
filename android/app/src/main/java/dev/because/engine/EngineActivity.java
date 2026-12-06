package dev.because.engine;

import android.app.NativeActivity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.util.Log;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Android's NativeActivity, which runs the engine (libengine.so), plus the few
 * things native code can't do on its own (see android_main.c):
 *
 * - Files. The system's file picker, and other apps' "Open with" and "Share",
 *   hand over a "content URI", a handle to a file that may live in another app
 *   (Downloads, Drive), not a path. So the file is copied into the app's cache
 *   folder, and native code gets that copy's path.
 * - The back gesture while the engine's menu is open. From Android 13 on, back
 *   is a system gesture an app asks for with a callback, not a key event that
 *   reaches native code.
 * - Which way up the screen is, for the gyroscope.
 */
public class EngineActivity extends NativeActivity {
    private static final String TAG = "engine";
    private static final int PICK_MODEL = 1;

    /** Implemented in android_main.c (registered by it): a copied file's path, or null if the copy failed. */
    private static native void nativeFileOpened(String path);

    /** Implemented in android_main.c: the user went back while the menu was open. */
    private static native void nativeBack();

    /** Whether native code has registered the functions above, and a file opened before it had. */
    private boolean nativeReady;
    private String pendingPath;
    private boolean pendingFailed;

    /** The menu's hold on the back gesture (Android 13 and up); null while it's closed. */
    private Object backCallback;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // A restored activity's intent is the one already opened.
        if (savedInstanceState == null) openFromIntent(getIntent());
    }

    /** Another file opened with the engine while it runs (launchMode singleTask keeps one engine). */
    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        openFromIntent(intent);
    }

    /** "Open with" (VIEW) gives the file as the intent's data, "Share" (SEND) as an extra. */
    private void openFromIntent(Intent intent) {
        if (intent == null) return;
        Uri uri = null;
        if (Intent.ACTION_VIEW.equals(intent.getAction())) uri = intent.getData();
        else if (Intent.ACTION_SEND.equals(intent.getAction())) uri = streamExtra(intent);
        if (uri == null) return;
        Uri file = uri;
        new Thread(() -> deliver(copyToCache(file)), "engine-open").start();
    }

    @SuppressWarnings("deprecation") // the typed getParcelableExtra is Android 13+
    private static Uri streamExtra(Intent intent) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            return intent.getParcelableExtra(Intent.EXTRA_STREAM, Uri.class);
        }
        return intent.getParcelableExtra(Intent.EXTRA_STREAM);
    }

    /** Hands a copied file to native code, or holds it until native code is ready for it. */
    private synchronized void deliver(String path) {
        if (nativeReady) {
            nativeFileOpened(path);
        } else {
            pendingPath = path;
            pendingFailed = path == null;
        }
    }

    /** Called by native code, from its own thread, once nativeFileOpened is registered. */
    @SuppressWarnings("unused")
    public synchronized void nativeReady() {
        nativeReady = true;
        if (pendingPath != null || pendingFailed) nativeFileOpened(pendingPath);
        pendingPath = null;
        pendingFailed = false;
    }

    /** Called by native code, from its own thread. */
    @SuppressWarnings("unused")
    public void openModelFile() {
        runOnUiThread(() -> {
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            intent.addCategory(Intent.CATEGORY_OPENABLE); // files that can be read as a stream
            intent.setType("*/*"); // .glb files have no MIME type most file managers know
            try {
                startActivityForResult(intent, PICK_MODEL);
            } catch (ActivityNotFoundException e) {
                Log.e(TAG, "No file picker on this device", e);
                nativeFileOpened(null);
            }
        });
    }

    /**
     * Called by native code, from its own thread, when the engine's menu opens
     * or closes: while it's open, back closes it instead of leaving the app.
     * Before Android 13 back still arrives as a key, which native code reads.
     */
    @SuppressWarnings("unused")
    public void setMenuOpen(boolean open) {
        runOnUiThread(() -> holdBack(open));
    }

    private void holdBack(boolean open) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) return;
        OnBackInvokedDispatcher dispatcher = getOnBackInvokedDispatcher();
        if (open && backCallback == null) {
            OnBackInvokedCallback callback = EngineActivity::nativeBack;
            dispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback);
            backCallback = callback;
        } else if (!open && backCallback != null) {
            dispatcher.unregisterOnBackInvokedCallback((OnBackInvokedCallback)backCallback);
            backCallback = null;
        }
    }

    /** Called by native code: how the screen is turned from the device's natural way up (Surface.ROTATION_*). */
    @SuppressWarnings({"unused", "deprecation"}) // getDefaultDisplay is the way before Android 11
    public int displayRotation() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            android.view.Display display = getDisplay();
            return display != null ? display.getRotation() : 0;
        }
        return getWindowManager().getDefaultDisplay().getRotation();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != PICK_MODEL || resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        // Off the UI thread: a model can take a while to copy.
        new Thread(() -> deliver(copyToCache(uri)), "engine-open").start();
    }

    /** The file's own name, as the other app reports it, made safe as a file name. */
    private String displayName(Uri uri) {
        String name = null;
        try (Cursor cursor = getContentResolver().query(uri, new String[] {OpenableColumns.DISPLAY_NAME},
                                                        null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) name = cursor.getString(0);
        } catch (RuntimeException e) {
            Log.w(TAG, "No name for " + uri, e);
        }
        if (name == null || name.isEmpty()) name = "model.glb";
        return name.replaceAll("[^A-Za-z0-9._ -]", "_");
    }

    private String copyToCache(Uri uri) {
        File folder = new File(getCacheDir(), "opened");
        if (!folder.isDirectory() && !folder.mkdirs()) return null;
        File copy = new File(folder, displayName(uri));
        try (InputStream in = getContentResolver().openInputStream(uri);
             OutputStream out = new FileOutputStream(copy)) {
            if (in == null) throw new IOException("The other app gave no data");
            byte[] buffer = new byte[1 << 16];
            for (int n; (n = in.read(buffer)) > 0;) out.write(buffer, 0, n);
        } catch (IOException | RuntimeException e) {
            Log.e(TAG, "Could not copy " + uri, e);
            return null;
        }
        return copy.getAbsolutePath();
    }
}
