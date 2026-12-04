package dev.because.engine;

import android.app.NativeActivity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.util.Log;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * Android's NativeActivity, which runs the engine (libengine.so), plus the one
 * thing native code can't do on its own: show the system's file picker and
 * receive the file the user chose. The picker answers with a "content URI",
 * a handle to a file that may live in another app (Downloads, Drive), not a
 * path. So the file is copied into the app's cache folder, and native code
 * gets that copy's path (see android_main.c).
 */
public class EngineActivity extends NativeActivity {
    private static final String TAG = "engine";
    private static final int PICK_MODEL = 1;

    /** Implemented in android_main.c (registered by it): a copied file's path, or null if the copy failed. */
    private static native void nativeFileOpened(String path);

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

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != PICK_MODEL || resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        // Off the UI thread: a model can take a while to copy.
        new Thread(() -> nativeFileOpened(copyToCache(uri)), "engine-open").start();
    }

    /** The file's own name, as the picker reports it, made safe as a file name. */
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
            if (in == null) throw new IOException("The picker's app gave no data");
            byte[] buffer = new byte[1 << 16];
            for (int n; (n = in.read(buffer)) > 0;) out.write(buffer, 0, n);
        } catch (IOException | RuntimeException e) {
            Log.e(TAG, "Could not copy " + uri, e);
            return null;
        }
        return copy.getAbsolutePath();
    }
}
