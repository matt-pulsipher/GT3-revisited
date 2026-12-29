package org.gt3revisited.gt3r;

import android.Manifest;
import android.app.ActivityManager;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.storage.StorageManager;
import android.os.storage.StorageVolume;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.MotionEvent;
import android.view.RoundedCorner;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

import java.io.File;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;

/** Hosts the native engine. SDL is statically linked into libmain.so. */
public class GT3Activity extends SDLActivity {
    public String achievementDirectory() {
        return getNoBackupFilesDir().getAbsolutePath();
    }

    // Called by the RetroAchievements worker. Leave the response in UTF-8 for rcheevos.
    public byte[] achievementRequest(String agent, String body, int[] status) throws java.io.IOException {
        java.net.URL api = new java.net.URL("https://retroachievements.org/dorequest.php");
        javax.net.ssl.HttpsURLConnection http = (javax.net.ssl.HttpsURLConnection) api.openConnection();
        try {
            http.setConnectTimeout(5000);
            http.setReadTimeout(10000);
            http.setInstanceFollowRedirects(false);
            http.setUseCaches(false);
            http.setRequestMethod("POST");
            http.setRequestProperty("User-Agent", agent);
            http.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
            http.setDoOutput(true);
            try (java.io.OutputStream out = http.getOutputStream()) {
                out.write(body.getBytes(java.nio.charset.StandardCharsets.US_ASCII));
            }
            status[0] = http.getResponseCode();
            try (java.io.InputStream in = status[0] < 400 ? http.getInputStream() : http.getErrorStream()) {
                if (in == null) return new byte[0];
                java.io.ByteArrayOutputStream data = new java.io.ByteArrayOutputStream();
                byte[] buf = new byte[16384];
                for (int n; (n = in.read(buf)) != -1; ) {
                    if (data.size() + n > 32 * 1024 * 1024) return null;
                    data.write(buf, 0, n);
                }
                return data.toByteArray();
            }
        } finally {
            http.disconnect();
        }
    }

    @Override
    protected String[] getLibraries() {
        return new String[] { "main" };
    }

    @Override
    protected SDLSurface createSDLSurface(Context context) {
        return new SDLSurface(context) {
            @Override
            public boolean onTouch(View view, MotionEvent event) {
                // SDL 3.4 reports the last motion position on finger-up. Android can
                // deliver the end of a swipe in UP alone, especially on a busy frame.
                // Send that final sample for the lifted finger only, in SDL's units.
                final int action = event.getActionMasked();
                if ((action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP)
                        && mWidth > 1 && mHeight > 1) {
                    final int i = event.getActionIndex();
                    final int tool = event.getToolType(i);
                    if (tool == MotionEvent.TOOL_TYPE_FINGER || tool == MotionEvent.TOOL_TYPE_UNKNOWN) {
                        SDLActivity.onNativeTouch(event.getDeviceId(), event.getPointerId(i), MotionEvent.ACTION_MOVE,
                                event.getX(i) / (mWidth - 1), event.getY(i) / (mHeight - 1),
                                Math.min(1.0f, event.getPressure(i)));
                    }
                }
                return super.onTouch(view, event);
            }
        };
    }

    // Join links (gt3r://join/<code>, src/net/join_link.h) from the browser or Discord: at launch
    // (onCreate) or while the game runs (onNewIntent, the activity being singleTask). The
    // game asks for them with takeJoinLink. SDL would hand a launch intent's path to the game as
    // a dropped file, so the link's intent is replaced before SDL reads it.
    private static volatile String joinLink;

    /** The scheme of the game's join links (net::set_join_link_config); a game built on this one overrides it. */
    protected String joinLinkScheme() {
        return "gt3r";
    }

    private boolean keepJoinLink(Intent intent) {
        Uri data = intent != null && Intent.ACTION_VIEW.equals(intent.getAction()) ? intent.getData() : null;
        if (data == null || !joinLinkScheme().equalsIgnoreCase(data.getScheme())) return false;
        joinLink = data.toString();
        return true;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        if (keepJoinLink(getIntent())) setIntent(new Intent(Intent.ACTION_MAIN));
        super.onCreate(savedInstanceState);
    }

    // The display's refresh rate ([video] frame_rate_target; not in the headset build, which never asks): the mode asked
    // for, and SDL told when the rate changes. SDL reads it only when the surface changes, which a switch of the rate
    // alone does not do.
    private DisplayManager.DisplayListener refreshListener;
    private float refreshRate; // the last SDL was told

    /**
     * Called from native code (src/platform/display_rate.cpp): asks for the display's 60 Hz mode (`limit60`; none: the
     * system's choice) or its fastest, at its current size. Without a wish of its own a game is held at the system's
     * default rate for games (60 on many phones whose screens run at 90 or 120 Hz).
     */
    public boolean preferRefreshRate(boolean limit60) {
        runOnUiThread(() -> {
            Display d = getWindowManager().getDefaultDisplay();
            if (d == null || isDestroyed()) return;
            followRefreshRate();
            Display.Mode now = d.getMode(), best = null;
            for (Display.Mode m : d.getSupportedModes()) {
                if (m.getPhysicalWidth() != now.getPhysicalWidth() || m.getPhysicalHeight() != now.getPhysicalHeight()) continue;
                float hz = m.getRefreshRate();
                if (limit60 && Math.abs(hz - 60) > 1) continue; // (59.94 too)
                if (best == null || (limit60 ? Math.abs(hz - 60) < Math.abs(best.getRefreshRate() - 60) : hz > best.getRefreshRate()))
                    best = m;
            }
            WindowManager.LayoutParams p = getWindow().getAttributes();
            p.preferredDisplayModeId = best != null ? best.getModeId() : 0;
            p.preferredRefreshRate = best != null ? best.getRefreshRate() : 0;
            getWindow().setAttributes(p);
            Log.i("GT3R", "Display mode asked: " + (best != null ? best.getRefreshRate() + " Hz" : "the system's choice")
                  + " (" + d.getRefreshRate() + " Hz now)");
        });
        return true;
    }

    /**
     * Called from native code (src/platform/display_rate.cpp, the thermal governor): the display's refresh rates at its
     * current size, the fastest first.
     */
    public float[] refreshRates() {
        Display d = getWindowManager().getDefaultDisplay();
        if (d == null) return null;
        Display.Mode now = d.getMode();
        java.util.TreeSet<Float> rates = new java.util.TreeSet<>(java.util.Collections.reverseOrder());
        for (Display.Mode m : d.getSupportedModes())
            if (m.getPhysicalWidth() == now.getPhysicalWidth() && m.getPhysicalHeight() == now.getPhysicalHeight())
                rates.add(m.getRefreshRate());
        float[] out = new float[rates.size()];
        int i = 0;
        for (Float r : rates) out[i++] = r;
        return out;
    }

    /**
     * Called from native code (src/platform/display_rate.cpp, the thermal governor): asks for the display mode at
     * {@code hz} at its current size (0: the system's choice), and tells SDL when the rate changes, as preferRefreshRate.
     */
    public void preferRefreshRateHz(float hz) {
        runOnUiThread(() -> {
            Display d = getWindowManager().getDefaultDisplay();
            if (d == null || isDestroyed()) return;
            followRefreshRate();
            // Keep the choice of mode with Android. A forced mode ID could require a visible switch in mid-race.
            WindowManager.LayoutParams p = getWindow().getAttributes();
            if (p.preferredDisplayModeId == 0 && p.preferredRefreshRate == hz) return;
            p.preferredDisplayModeId = 0;
            p.preferredRefreshRate = hz;
            getWindow().setAttributes(p);
            Log.i("GT3R", "Display refresh asked: " + (hz > 0 ? hz + " Hz" : "the system's choice")
                  + " (" + d.getRefreshRate() + " Hz now)");
        });
    }

    private void followRefreshRate() {
        if (refreshListener != null) return;
        refreshListener = new DisplayManager.DisplayListener() {
            @Override public void onDisplayAdded(int id) {}
            @Override public void onDisplayRemoved(int id) {}
            @Override public void onDisplayChanged(int id) {
                if (id == Display.DEFAULT_DISPLAY) tellRefreshRate();
            }
        };
        getSystemService(DisplayManager.class).registerDisplayListener(refreshListener, null);
        tellRefreshRate(); // (it may have changed since the surface did)
    }

    private void tellRefreshRate() {
        Display d = getWindowManager().getDefaultDisplay();
        if (d == null || mSurface == null || d.getRefreshRate() == refreshRate) return;
        Rect surface = mSurface.getHolder().getSurfaceFrame();
        if (surface.width() <= 0 || surface.height() <= 0) return; // (no surface: SDL reads the rate with the next one)
        refreshRate = d.getRefreshRate();
        DisplayMetrics real = new DisplayMetrics(); // (the rest as SDLSurface.surfaceChanged gives it)
        d.getRealMetrics(real);
        nativeSetScreenResolution(surface.width(), surface.height(), real.widthPixels, real.heightPixels,
                                  real.densityDpi / 160.0f, refreshRate);
        onNativeResize();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        if (keepJoinLink(intent)) return;
        super.onNewIntent(intent);
    }

    /** Called from native code (src/app/presence.cpp): a join link opened since the last call, or null. */
    public String takeJoinLink() {
        String link = joinLink;
        joinLink = null;
        return link;
    }

    // The device test (src/platform/device_test_process.h): DeviceTestActivity in a process of its own, so a driver
    // that crashes or hangs on some setting takes only that process down. The game follows it through its result file.
    private static final String DEVICE_TEST_PROCESS = ":devicetest";
    private long deviceTestStarted;
    private boolean deviceTestSeen;

    /** The test's activity: one that runs this game (a game built on this engine names its own). */
    protected Class<?> deviceTestActivity() {
        return DeviceTestActivity.class;
    }

    /** Called from native code: starts the test's activity with these arguments. */
    public boolean startDeviceTest(String[] args) {
        try {
            Intent intent = new Intent(this, deviceTestActivity());
            intent.putExtra(DeviceTestActivity.EXTRA_ARGS, args);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
            deviceTestStarted = android.os.SystemClock.elapsedRealtime();
            deviceTestSeen = false;
            startActivity(intent);
            return true;
        } catch (RuntimeException e) {
            Log.w("GT3R", "Device test: cannot start", e);
            return false;
        }
    }

    private int deviceTestPid() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        List<ActivityManager.RunningAppProcessInfo> list = am != null ? am.getRunningAppProcesses() : null;
        if (list == null) return 0;
        String name = getPackageName() + DEVICE_TEST_PROCESS;
        for (ActivityManager.RunningAppProcessInfo p : list)
            if (name.equals(p.processName)) return p.pid;
        return 0;
    }

    /** Called from native code: whether the test's process runs (or, for its first 10 s, has not started yet). */
    public boolean deviceTestRunning() {
        if (deviceTestPid() != 0) {
            deviceTestSeen = true;
            return true;
        }
        return !deviceTestSeen && android.os.SystemClock.elapsedRealtime() - deviceTestStarted < 10000;
    }

    /** Called from native code: ends a test that stopped answering. */
    public void stopDeviceTest() {
        int pid = deviceTestPid();
        if (pid != 0) android.os.Process.killProcess(pid);
        deviceTestSeen = true;
    }

    // The game's Quit (SDL's main returned): SDL finishes the activity but keeps the process, which
    // cannot run the game again (SDL exits it inside the next onCreate and relies on the system
    // restarting it). Leave nothing to restart: the task leaves Recents and the process ends
    // once the activity is gone (the game has saved and shut down by then).
    @Override
    public void finish() {
        if (mSDLMainFinished) finishAndRemoveTask();
        else super.finish();
    }

    @Override
    protected void onDestroy() {
        if (refreshListener != null) getSystemService(DisplayManager.class).unregisterDisplayListener(refreshListener);
        refreshListener = null;
        super.onDestroy();
        if (mSDLMainFinished) android.os.Process.killProcess(android.os.Process.myPid());
    }

    // Android can reclaim the game while Files is open. A fixed request code lets the new
    // activity accept the answer even when SDL's original dialog callback is gone.
    private static final int REQUEST_DISC = 0x6736;
    private final AtomicReference<String> discPick = new AtomicReference<>();

    /** Called on the game thread. ISO and CHD files can have no known MIME type. */
    public boolean pickDisc() {
        runOnUiThread(() -> {
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT)
                    .addCategory(Intent.CATEGORY_OPENABLE)
                    .setType("*/*")
                    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            try {
                startActivityForResult(intent, REQUEST_DISC);
            } catch (ActivityNotFoundException | SecurityException e) {
                Log.w("GT3R", "Cannot open the disc picker", e);
                discPick.set("unavailable");
            }
        });
        return true;
    }

    private void onDiscPicked(int resultCode, Intent data) {
        if (resultCode == RESULT_CANCELED) {
            discPick.set("");
            return;
        }
        Uri uri = resultCode == RESULT_OK && data != null ? data.getData() : null;
        if (resultCode == RESULT_OK && data != null && uri == null) {
            ClipData clip = data.getClipData();
            if (clip != null && clip.getItemCount() == 1) uri = clip.getItemAt(0).getUri();
        }
        if (uri == null || !"content".equals(uri.getScheme())) {
            discPick.set("missing");
            return;
        }
        keepReadAccess(data, uri);
        discPick.set(uri.toString());
    }

    /** Called at startup and while a pick is pending. Null means no answer, empty means canceled. */
    public String takeDiscPick() {
        return discPick.getAndSet(null);
    }

    // Keep the chosen image and recent discs readable on subsequent launches.
    private void keepReadAccess(Intent data, Uri uri) {
        if ((data.getFlags() & Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION) == 0) return;
        try {
            getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException e) {
            Log.w("GT3R", "Could not keep access to " + uri, e);
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == REQUEST_DISC) {
            onDiscPicked(resultCode, data);
            return;
        }
        if (requestCode == REQUEST_MUSIC_FOLDER) {
            Uri tree = resultCode == RESULT_OK && data != null ? data.getData() : null;
            String path = tree != null ? treePath(tree) : null;
            folderPick = tree == null ? "C" : path != null ? "P" + path : "E";
            return;
        }
        if (requestCode == REQUEST_SAVE_FOLDER) {
            Uri tree = resultCode == RESULT_OK && data != null ? data.getData() : null;
            // This app's own folder by its path (no documents API needed there); any other by
            // its tree, which the game keeps the access to.
            String own = tree != null && GT3DocumentsProvider.authority(this).equals(tree.getAuthority()) ? treePath(tree) : null;
            folderPick = tree == null ? "C" : own != null ? "P" + own : documents().keep(tree) ? "T" + tree : "K";
            return;
        }
        if (resultCode == RESULT_OK && data != null && data.getData() != null) keepReadAccess(data, data.getData());
        super.onActivityResult(requestCode, resultCode, data);
    }

    // The music folder (src/platform/music_folder.h): the scan reads it by its path, so the
    // game needs the permission to read audio files outside its own storage, and a folder the
    // system's picker can name a path for.
    private static final int REQUEST_MUSIC_FOLDER = 0x6733;
    private static final int REQUEST_MUSIC_ACCESS = 0x6734;
    private static final String EXTERNAL_STORAGE = "com.android.externalstorage.documents";
    private volatile String folderPick; // the picker's answer for takeFolderPick

    private static String musicPermission() {
        return Build.VERSION.SDK_INT >= 33 ? Manifest.permission.READ_MEDIA_AUDIO : Manifest.permission.READ_EXTERNAL_STORAGE;
    }

    /** Called from native code: whether the game may read audio files outside its own storage. */
    public boolean hasMusicAccess() {
        return checkSelfPermission(musicPermission()) == PackageManager.PERMISSION_GRANTED;
    }

    /**
     * Called from native code: asks for the permission to read audio files when the game doesn't
     * have it, then shows the system's folder picker (at Music). The answer comes from
     * takeFolderPick.
     */
    public boolean pickMusicFolder() {
        folderPick = null;
        runOnUiThread(() -> {
            if (hasMusicAccess()) showFolderPicker();
            else requestPermissions(new String[] {musicPermission()}, REQUEST_MUSIC_ACCESS);
        });
        return true;
    }

    /**
     * Called from native code while the picker is open: null until it is answered, then "P" and
     * the folder's path, "C" (cancelled), "A" (reading audio files not allowed), "E" (a folder
     * with no path: another app's provider) or "F" (no picker on this device).
     */
    public String takeFolderPick() {
        String a = folderPick;
        if (a != null) folderPick = null;
        return a;
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        if (requestCode != REQUEST_MUSIC_ACCESS) {
            super.onRequestPermissionsResult(requestCode, permissions, grantResults);
            return;
        }
        if (grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED) showFolderPicker();
        else folderPick = "A";
    }

    // The save folder (src/game/save_folder.h): any folder the system's picker offers, kept
    // across runs (a persisted read and write permission) and used through its provider
    // (DocumentTree).
    private static final int REQUEST_SAVE_FOLDER = 0x6735;
    private DocumentTree documentTree;

    private synchronized DocumentTree documents() {
        if (documentTree == null) documentTree = new DocumentTree(getContentResolver());
        return documentTree;
    }

    /**
     * Called from native code: shows the system's folder picker for the save folder, at `start`
     * (a folder picked before) when it is one. The answer comes from takeFolderPick: "T" and the
     * folder's tree URI, "P" and a path (a folder of this app's own storage), "C" (cancelled),
     * "K" (its provider doesn't let the game keep using it) or "F" (no picker).
     */
    public boolean pickSaveFolder(String start) {
        folderPick = null;
        runOnUiThread(() -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                       | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            if (Build.VERSION.SDK_INT >= 26 && start != null && start.startsWith("content://")) {
                try {
                    Uri tree = Uri.parse(start);
                    i.putExtra(DocumentsContract.EXTRA_INITIAL_URI,
                               DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree)));
                } catch (IllegalArgumentException e) {
                    Log.i("GT3R", "Not a folder: " + start);
                }
            }
            try {
                startActivityForResult(i, REQUEST_SAVE_FOLDER);
            } catch (ActivityNotFoundException | SecurityException e) {
                Log.i("GT3R", "No folder picker: " + e);
                folderPick = "F";
            }
        });
        return true;
    }

    // Called from native code (src/platform/document_tree.cpp): the picked folder's files by
    // their paths (DocumentTree).
    public String docUri(String path) { return documents().uri(path); }
    public String docInfo(String path) { return documents().info(path); }
    public String[] docList(String dir) { return documents().list(dir); }
    public String[] docWalk(String dir, int depth) { return documents().walk(dir, depth); }
    public String docCreate(String path, boolean dir) { return documents().create(path, dir); }
    public boolean docRemove(String path) { return documents().remove(path); }
    public boolean docRename(String from, String to) { return documents().rename(from, to); }
    public String docTreeName(String tree) { return documents().treeName(tree); }
    public boolean docTreeAccess(String tree) { return documents().hasAccess(tree); }
    public boolean docForgetTree(String tree) {
        documents().release(tree);
        return true;
    }

    private void showFolderPicker() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        if (Build.VERSION.SDK_INT >= 26)
            i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri(EXTERNAL_STORAGE, "primary:Music"));
        try {
            startActivityForResult(i, REQUEST_MUSIC_FOLDER);
        } catch (ActivityNotFoundException | SecurityException e) {
            Log.i("GT3R", "No folder picker: " + e);
            folderPick = "F";
        }
    }

    // The path of a folder from the system's picker: the device's storage or a memory card
    // (document ids "primary:Music/Rock", "1234-ABCD:Music"), a Downloads folder ("raw:" ids),
    // or this app's own folder (GT3DocumentsProvider); null for other providers.
    private String treePath(Uri tree) {
        String id;
        try {
            id = DocumentsContract.getTreeDocumentId(tree);
        } catch (IllegalArgumentException e) {
            return null;
        }
        String authority = tree.getAuthority();
        if (EXTERNAL_STORAGE.equals(authority)) {
            int colon = id.indexOf(':');
            if (colon < 0) return null;
            String volume = id.substring(0, colon), rel = id.substring(colon + 1);
            File base = null;
            if (volume.equals("primary")) base = Environment.getExternalStorageDirectory();
            else if (volume.equals("home")) base = new File(Environment.getExternalStorageDirectory(), Environment.DIRECTORY_DOCUMENTS);
            else {
                if (Build.VERSION.SDK_INT >= 30) {
                    StorageManager sm = getSystemService(StorageManager.class);
                    for (StorageVolume v : sm.getStorageVolumes())
                        if (volume.equalsIgnoreCase(v.getUuid()) && v.getDirectory() != null) base = v.getDirectory();
                }
                if (base == null) base = new File("/storage/" + volume);
            }
            return rel.isEmpty() ? base.getPath() : new File(base, rel).getPath();
        }
        if (id.startsWith("raw:")) return id.substring(4);
        if (GT3DocumentsProvider.authority(this).equals(authority)) {
            String root = GT3DocumentsProvider.ROOT_ID;
            if (id.equals(root)) return getFilesDir().getPath();
            if (id.startsWith(root + "/")) return new File(getFilesDir(), id.substring(root.length() + 1)).getPath();
        }
        return null;
    }

    /** Called from native code: the game's page in Android's settings (its permissions). */
    public boolean openAppSettings() {
        Intent i = new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", getPackageName(), null));
        try {
            startActivity(i);
            return true;
        } catch (ActivityNotFoundException | SecurityException e) {
            Log.i("GT3R", "No app settings: " + e);
            return false;
        }
    }

    /**
     * Called from native code (src/platform/display_insets.cpp): the display
     * cutout per edge and the largest rounded-corner radius, in pixels, as
     * {left, top, right, bottom, radius}; null when not known yet. Unlike
     * SDL's safe area this leaves out the system-gesture zones.
     */
    public int[] displayInsets() {
        if (Build.VERSION.SDK_INT < 28) return null;
        View decor = getWindow() != null ? getWindow().getDecorView() : null;
        WindowInsets insets = decor != null ? decor.getRootWindowInsets() : null;
        if (insets == null) return null;
        int[] out = new int[5];
        DisplayCutout cut = insets.getDisplayCutout();
        if (cut != null) {
            out[0] = cut.getSafeInsetLeft();
            out[1] = cut.getSafeInsetTop();
            out[2] = cut.getSafeInsetRight();
            out[3] = cut.getSafeInsetBottom();
        }
        if (Build.VERSION.SDK_INT >= 31) {
            int[] positions = {RoundedCorner.POSITION_TOP_LEFT, RoundedCorner.POSITION_TOP_RIGHT,
                               RoundedCorner.POSITION_BOTTOM_LEFT, RoundedCorner.POSITION_BOTTOM_RIGHT};
            for (int p : positions) {
                RoundedCorner c = insets.getRoundedCorner(p);
                if (c != null) out[4] = Math.max(out[4], c.getRadius());
            }
        }
        return out;
    }

    /**
     * Called from native code (src/platform/user_files.cpp): shows the user data folder in the
     * system Files app through GT3DocumentsProvider, at the folder `relPath` inside it ("" for
     * the folder itself) on Android 8 and later (the Files app finds it with findDocumentPath),
     * else at its GT3 Revisited entry. False when no app could open it.
     */
    public boolean openUserFolder(String relPath) {
        String authority = GT3DocumentsProvider.authority(this);
        String root = GT3DocumentsProvider.ROOT_ID;
        Intent folder = new Intent(Intent.ACTION_VIEW);
        folder.setDataAndType(DocumentsContract.buildDocumentUri(authority, relPath.isEmpty() ? root : root + "/" + relPath),
                              DocumentsContract.Document.MIME_TYPE_DIR);
        Intent top = new Intent(Intent.ACTION_VIEW);
        top.setDataAndType(DocumentsContract.buildRootUri(authority, root), DocumentsContract.Root.MIME_TYPE_ITEM);
        Intent[] tries = Build.VERSION.SDK_INT >= 26 ? new Intent[] {folder, top} : new Intent[] {top};
        for (Intent i : tries) {
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            try {
                startActivity(i);
                return true;
            } catch (ActivityNotFoundException | SecurityException e) {
                Log.i("GT3R", "No app opens " + i.getData() + ": " + e);
            }
        }
        return false;
    }

    /**
     * Called from native code (src/platform/user_files.cpp): the name of a file picked in the
     * file dialog (a content:// URI, which itself often holds only a document number); null
     * when its provider does not say.
     */
    public String uriDisplayName(String uri) {
        try (Cursor c = getContentResolver().query(Uri.parse(uri), new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) return c.getString(0);
        } catch (RuntimeException e) {
            Log.w("GT3R", "No name for " + uri, e);
        }
        return null;
    }
}
