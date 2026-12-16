package ch.plum.bioshockremastered;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.OpenableColumns;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.util.Locale;

/**
 * Host activity for BioShock Remastered (PC DX11, Unreal Engine 2.5) on Android arm64-v8a.
 * Renders D3D11 -> DXVK Native -> Vulkan into a fullscreen SurfaceView, routes physical/BT
 * controllers, optional on-screen TouchPad, and optional Gyro Aiming (Sensor.TYPE_GYROSCOPE),
 * and manages SAF import, DD-Turnip-Emu / custom Vulkan drivers, accessible saves, and GitHub log export.
 */
public class MainActivity extends Activity implements SurfaceHolder.Callback, SensorEventListener {
    static final String TAG = "BioShockRemastered";
    static { System.loadLibrary("bioshockremastered"); }

    static native void nativeStart(String exePath, String gameDir, String userDir, String tempDir);
    static native String nativeStatus();
    static native String nativeLogTail();
    static native void nativeSetSurface(Surface surface);
    static native int nativePresentCount();
    static native int nativeSavesWritten();
    static native void nativePad(int index, boolean connected, int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
    static native void nativeKey(int vk, boolean down);
    static native void nativeMouse(float nx, float ny, int buttons, int wheel);
    static native void nativeLookDelta(float dx, float dy);
    static native void nativeSetMaxFps(int fps);
    static native void nativeSetEnv(String key, String value);
    static native void nativePause(boolean paused);
    static native boolean nativeIsLazyJit();
    static native long[] nativeJitStats();
    static native int nativeClearJitCache(String dir);
    static native String nativeVulkanDriverSummary();

    private FrameLayout rootFrame;
    private TextView status, log;
    private SurfaceView gameView;
    Surface surfaceHolderSurface() { return gameView != null ? gameView.getHolder().getSurface() : null; }
    private View overlay;
    private Launcher launcher;
    private SharedPreferences prefs;
    private CustomDriverManager customDrivers;
    private volatile GameImporter importer;
    static final int REQ_TREE = 11, REQ_ZIP = 12, REQ_DRIVER = 15, REQ_EXPORT_LOG = 16;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private static boolean started;
    private boolean surfaceReady, startPending, overlayPinned, resumed;
    private int surfaceW = 1280, surfaceH = 720;
    private int containerW = 0, containerH = 0;
    private int activeRenderW = 0, activeRenderH = 0;
    private String activeAspect = "auto";

    private float touchX, touchY;
    private boolean touchDown, touchUpPending;
    private long touchDownAt;
    private final Runnable touchRelease = () -> { touchDown = false; touchUpPending = false; nativeMouse(touchX, touchY, 0, 0); };
    private final Runnable touchPress = () -> {
        touchDown = true; touchDownAt = SystemClock.uptimeMillis();
        nativeMouse(touchX, touchY, 1, 0);
        if (touchUpPending) ui.postDelayed(touchRelease, 70);
    };

    private final int[] touchState = new int[8];
    private final android.util.SparseArray<int[]> physPads = new android.util.SparseArray<>();
    private final android.util.SparseArray<int[]> physDigTrig = new android.util.SparseArray<>();
    private boolean touchOverlayOverride;
    private boolean touchOverlayUserState;
    private TouchPad touchPad;
    private TextSink textSink;
    private TextView kbdButton, padToggleButton, saveNote;
    private static MainActivity current;
    private SensorManager sensorMgr;
    private Sensor gyroSensor;
    private long lastGyroNs;
    private volatile int mergedLt;
    private static final float GYRO_DEADZONE_RAD_S = 0.03f;
    private static final float GYRO_BASE_GAIN = 260.0f;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        try { startService(new Intent(this, GameTaskService.class)); } catch (Exception ignored) { }
        sensorMgr = (SensorManager) getSystemService(SENSOR_SERVICE);
        if (sensorMgr != null) gyroSensor = sensorMgr.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
        prefs = getSharedPreferences("launcher", MODE_PRIVATE);
        S.apply(this, Launcher.get(prefs, "lang"));
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        FrameLayout frame = new FrameLayout(this);
        rootFrame = frame;
        frame.setBackgroundColor(Color.BLACK);
        frame.addOnLayoutChangeListener((v, left, top, right, bottom, ol, ot, or, ob) -> {
            int cw = right - left, ch = bottom - top;
            if (cw > 0 && ch > 0 && (cw != containerW || ch != containerH)) {
                containerW = cw;
                containerH = ch;
                if (started && activeRenderW > 0 && activeRenderH > 0) {
                    applySurfaceAspectLayout(activeRenderW, activeRenderH, activeAspect);
                } else if (launcher != null) {
                    launcher.refreshResolutionPreview();
                }
            }
        });
        SurfaceView sv = new SurfaceView(this);
        gameView = sv;
        sv.getHolder().addCallback(this);
        sv.setOnTouchListener((v, e) -> {
            if (!started || v.getWidth() <= 0 || v.getHeight() <= 0) return false;
            float nx = Math.max(0f, Math.min(1f, e.getX() / v.getWidth()));
            float ny = Math.max(0f, Math.min(1f, e.getY() / v.getHeight()));
            boolean mouse = (e.getSource() & InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE;
            int act = e.getActionMasked();
            if (mouse) {
                int bs = e.getButtonState();
                int buttons = ((bs & MotionEvent.BUTTON_PRIMARY) != 0 ? 1 : 0)
                        | ((bs & MotionEvent.BUTTON_SECONDARY) != 0 ? 2 : 0)
                        | ((bs & MotionEvent.BUTTON_TERTIARY) != 0 ? 4 : 0);
                nativeMouse(nx, ny, buttons, 0);
                return true;
            }
            touchX = nx; touchY = ny;
            if (act == MotionEvent.ACTION_DOWN) {
                ui.removeCallbacks(touchPress); ui.removeCallbacks(touchRelease);
                touchDown = false; touchUpPending = false;
                nativeMouse(nx, ny, 0, 0);
                ui.postDelayed(touchPress, 70);
            } else if (act == MotionEvent.ACTION_MOVE) {
                nativeMouse(nx, ny, touchDown ? 1 : 0, 0);
            } else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) {
                if (touchDown && SystemClock.uptimeMillis() - touchDownAt >= 70) nativeMouse(nx, ny, 0, 0);
                else { touchUpPending = true; if (touchDown) ui.postDelayed(touchRelease, 70); }
            }
            return true;
        });
        sv.setOnGenericMotionListener((v, e) -> {
            if (!started || (e.getSource() & InputDevice.SOURCE_MOUSE) != InputDevice.SOURCE_MOUSE || v.getWidth() <= 0) return false;
            float nx = e.getX() / v.getWidth(), ny = e.getY() / v.getHeight();
            int act = e.getActionMasked();
            if (act == MotionEvent.ACTION_HOVER_MOVE || act == MotionEvent.ACTION_HOVER_ENTER) { nativeMouse(nx, ny, 0, 0); return true; }
            if (act == MotionEvent.ACTION_SCROLL) {
                int w = Math.round(e.getAxisValue(MotionEvent.AXIS_VSCROLL));
                if (w != 0) nativeMouse(nx, ny, 0, w);
                return true;
            }
            return false;
        });
        frame.addView(sv, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER));

        touchPad = new TouchPad(this, new TouchPad.Listener() {
            @Override public void onPad(int buttons, int lt, int rt, int lx, int ly, int rx, int ry) {
                touchState[0] = buttons; touchState[1] = 0; touchState[2] = lt; touchState[3] = rt;
                touchState[4] = lx; touchState[5] = ly; touchState[6] = rx; touchState[7] = ry;
                sendMergedPad();
            }
            @Override public void onTap(float nx, float ny) {
                if (!started) return;
                float gx = nx, gy = ny;
                if (touchPad != null && gameView != null && gameView.getWidth() > 0 && gameView.getHeight() > 0) {
                    float px = nx * touchPad.getWidth();
                    float py = ny * touchPad.getHeight();
                    if (px < gameView.getLeft() || px > gameView.getRight()
                            || py < gameView.getTop() || py > gameView.getBottom()) {
                        return;
                    }
                    gx = (px - gameView.getLeft()) / (float) gameView.getWidth();
                    gy = (py - gameView.getTop()) / (float) gameView.getHeight();
                }
                gx = Math.max(0f, Math.min(1f, gx));
                gy = Math.max(0f, Math.min(1f, gy));
                ui.removeCallbacks(touchPress); ui.removeCallbacks(touchRelease);
                touchX = gx; touchY = gy;
                touchDown = false; touchUpPending = true;
                nativeMouse(gx, gy, 0, 0);
                ui.postDelayed(touchPress, 55);
            }
        });
        touchPad.setVisibility(View.GONE);
        frame.addView(touchPad, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        textSink = new TextSink(this, MainActivity::nativeKey);
        frame.addView(textSink, new FrameLayout.LayoutParams(1, 1));
        LinearLayout topTools = new LinearLayout(this);
        topTools.setOrientation(LinearLayout.HORIZONTAL);
        padToggleButton = new TextView(this);
        padToggleButton.setText("\uD83C\uDFAE");
        padToggleButton.setTextSize(20);
        padToggleButton.setTextColor(Color.argb(175, 255, 255, 255));
        padToggleButton.setPadding(22, 12, 16, 12);
        padToggleButton.setOnClickListener(v -> {
            touchOverlayOverride = true;
            touchOverlayUserState = touchPad.getVisibility() != View.VISIBLE;
            updateTouchPad();
        });
        padToggleButton.setVisibility(View.GONE);
        topTools.addView(padToggleButton);
        kbdButton = new TextView(this);
        kbdButton.setText("\u2328");
        kbdButton.setTextSize(22);
        kbdButton.setTextColor(Color.argb(170, 255, 255, 255));
        kbdButton.setPadding(16, 12, 26, 12);
        kbdButton.setOnClickListener(v -> textSink.toggle());
        kbdButton.setVisibility(View.GONE);
        topTools.addView(kbdButton);
        frame.addView(topTools, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END));

        saveNote = new TextView(this);
        saveNote.setTextSize(16);
        saveNote.setTextColor(Color.WHITE);
        saveNote.setShadowLayer(6f, 0f, 1f, Color.BLACK);
        saveNote.setBackgroundColor(Color.argb(120, 0, 0, 0));
        saveNote.setPadding(34, 12, 34, 12);
        saveNote.setVisibility(View.GONE);
        FrameLayout.LayoutParams np = new FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        np.topMargin = 28;
        frame.addView(saveNote, np);

        current = this;
        ((android.hardware.input.InputManager) getSystemService(INPUT_SERVICE)).registerInputDeviceListener(
                new android.hardware.input.InputManager.InputDeviceListener() {
                    @Override public void onInputDeviceAdded(int id) {
                        if (isGamepad(InputDevice.getDevice(id))) {
                            updateTouchPad();
                            if (started) sendMergedPad();
                        }
                    }
                    @Override public void onInputDeviceRemoved(int id) {
                        physPads.remove(id);
                        physDigTrig.remove(id);
                        updateTouchPad();
                        if (started) sendMergedPad();
                    }
                    @Override public void onInputDeviceChanged(int id) { }
                }, ui);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.rgb(6, 8, 12));
        root.setPadding(48, 36, 48, 24);
        TextView title = new TextView(this);
        title.setText("BIOSHOCK REMASTERED");
        title.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        title.setTextColor(Launcher.ACCENT);
        title.setTextSize(22);
        root.addView(title);
        status = new TextView(this);
        status.setTextColor(Color.rgb(200, 206, 216));
        status.setTextSize(15);
        status.setPadding(0, 12, 0, 12);
        root.addView(status);
        ScrollView scroll = new ScrollView(this);
        log = new TextView(this);
        log.setTextColor(Color.rgb(170, 220, 170));
        log.setTypeface(Typeface.MONOSPACE);
        log.setTextSize(11);
        scroll.addView(log);
        root.addView(scroll, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));
        overlay = root;
        overlay.setVisibility(started ? View.VISIBLE : View.GONE);
        frame.addView(root, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        android.os.PowerManager pm = (android.os.PowerManager) getSystemService(POWER_SERVICE);
        if (pm != null) {
            pm.addThermalStatusListener(getMainExecutor(), this::onThermal);
            onThermal(pm.getCurrentThermalStatus());
        }
        customDrivers = new CustomDriverManager(this, prefs);
        launcher = new Launcher(this, prefs, new Launcher.Actions() {
            @Override public void play() { startGame(); }
            @Override public void importFolder() { pickFolder(); }
            @Override public void importZip() { pickZip(); }
            @Override public void cancelImport() { GameImporter im = importer; if (im != null) im.cancel(); }
            @Override public void onLanguageChanged(String lang) {
                S.apply(MainActivity.this, lang);
                touchPad.refreshLabels();
                launcher.refreshTexts();
                refreshLauncher();
            }
            @Override public String previewResolution() {
                int[] r = targetResolution();
                return r[0] + "×" + r[1];
            }
            @Override public void clearJitCache() {
                File dir = new File(userDir(), "jit-cache");
                int n = nativeClearJitCache(dir.getAbsolutePath());
                launcher.setStatusNotice(S.f(R.string.jit_cleared, n));
            }
            @Override public String jitCacheInfo() {
                File dir = new File(userDir(), "jit-cache");
                long bytes = dir.isDirectory() ? dirSize(dir) : 0;
                return bytes > 0 ? String.format(Locale.US, "%.1f MB", bytes / 1e6) : "";
            }
            @Override public void downloadDdTurnip() {
                launcher.setStatusNotice(S.t(R.string.drv_downloading));
                new Thread(() -> {
                    CustomDriverManager.Result r = customDrivers.downloadLatestDroidDeckTurnip(
                            (msg, pct) -> ui.post(() -> launcher.setStatusNotice(msg)));
                    ui.post(() -> {
                        launcher.setStatusNotice(r.message);
                        launcher.refreshPage();
                    });
                }, "dd-turnip").start();
            }
            @Override public void removeDdTurnip() {
                customDrivers.removeDdTurnip();
                launcher.setStatusNotice(S.t(R.string.drv_dd_removed));
            }
            @Override public String ddTurnipVersion() { return customDrivers.getDdVersion(); }
            @Override public void importCustomDriver() { pickCustomDriver(); }
            @Override public void removeCustomDriver() {
                customDrivers.removeCustom();
                launcher.setStatusNotice(S.t(R.string.drv_removed));
            }
            @Override public String customDriverName() { return customDrivers.getName(); }
            @Override public void copyLog() {
                String tail = buildDiagnosticHeader() + LogExporter.readFilteredTail(new File(userDir(), "bioshockremastered.log"), 100);
                android.content.ClipboardManager cm = (android.content.ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
                if (cm != null) cm.setPrimaryClip(android.content.ClipData.newPlainText("BioShockRemastered log", tail));
                launcher.setStatusNotice(S.t(R.string.log_copied));
            }
            @Override public void exportLog() { pickExportLog(); }
            @Override public void quit() { finishAndRemoveTask(); android.os.Process.killProcess(android.os.Process.myPid()); }
        });
        frame.addView(launcher.root, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        launcher.root.setVisibility(started ? View.GONE : View.VISIBLE);
        setContentView(frame);
        immersive();
        refreshLauncher();

        if (getIntent().getBooleanExtra("unlock", false)) {
            setShowWhenLocked(true);
            setTurnScreenOn(true);
            android.app.KeyguardManager km = (android.app.KeyguardManager) getSystemService(KEYGUARD_SERVICE);
            if (km != null) km.requestDismissKeyguard(this, null);
        }
        String envs = getIntent().getStringExtra("env");
        if (envs != null) for (String kv : envs.split(";")) {
            int eq = kv.indexOf('=');
            if (eq > 0) nativeSetEnv(kv.substring(0, eq).trim(), kv.substring(eq + 1).trim());
        }
        String dxvkConf = getIntent().getStringExtra("dxvk_conf");
        if (dxvkConf != null) {
            try {
                File user = userDir();
                user.mkdirs();
                File conf = new File(user, "dxvk.conf");
                try (FileOutputStream fo = new FileOutputStream(conf)) { fo.write(dxvkConf.replace(';', '\n').getBytes("UTF-8")); }
                nativeSetEnv("DXVK_CONFIG_FILE", conf.getAbsolutePath());
            } catch (Exception e) { Log.e(TAG, "dxvk_conf", e); }
        }
        boolean autostart = getIntent().getBooleanExtra("autostart", false);
        overlayPinned = getIntent().getBooleanExtra("show_log", false) || "1".equals(Launcher.get(prefs, "log"));
        String zipPath = getIntent().getStringExtra("import_zip");
        if (zipPath != null) {
            File zf = new File(zipPath);
            launcher.importStarted();
            GameImporter im = new GameImporter(getContentResolver(), gameDir(),
                    (file, done, total, bps) -> ui.post(() -> launcher.importProgress(file, done, total, bps)));
            importer = im;
            new Thread(() -> {
                GameImporter.Result r = im.importZip(Uri.fromFile(zf), zf.length());
                importer = null;
                ui.post(() -> { launcher.importFinished(r.ok, r.message); if (r.ok) refreshLauncher(); });
            }, "import").start();
        } else if (autostart && gameReady()) startGame();
        poll();
    }

    void immersive() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }
    @Override public void onWindowFocusChanged(boolean f) { super.onWindowFocusChanged(f); if (f) immersive(); }

    @Override public void surfaceCreated(SurfaceHolder h) { }
    int targetFps() {
        String envs = getIntent().getStringExtra("env");
        if (envs != null) for (String kv : envs.split(";")) if (kv.trim().startsWith("TM_MAX_FPS=")) {
            try { return Integer.parseInt(kv.trim().substring(11).trim()); } catch (Exception ignored) { }
        }
        try { return Integer.parseInt(Launcher.get(prefs, "fps")); } catch (Exception e) { return 60; }
    }

    private int thermalCapFps;
    void onThermal(int status) {
        int cap = status >= android.os.PowerManager.THERMAL_STATUS_MODERATE && targetFps() > 60 ? 60 : 0;
        if (cap == thermalCapFps) return;
        thermalCapFps = cap;
        if (started) { nativeSetMaxFps(cap); requestRefreshRate(surfaceHolderSurface()); }
    }

    void requestRefreshRate(Surface surface) {
        int fps = targetFps();
        if (fps <= 0) fps = 60;
        if (thermalCapFps > 0) fps = Math.min(fps, thermalCapFps);
        try {
            android.view.Display d = getWindowManager().getDefaultDisplay();
            android.view.Display.Mode cur = d.getMode(), best = null;
            for (android.view.Display.Mode m : d.getSupportedModes()) {
                if (m.getPhysicalWidth() != cur.getPhysicalWidth() || m.getPhysicalHeight() != cur.getPhysicalHeight()) continue;
                float r = m.getRefreshRate();
                if (r + 1f < fps) continue;
                if (best == null || r < best.getRefreshRate()) best = m;
            }
            if (best != null) {
                WindowManager.LayoutParams lp = getWindow().getAttributes();
                if (lp.preferredDisplayModeId != best.getModeId()) {
                    lp.preferredDisplayModeId = best.getModeId();
                    getWindow().setAttributes(lp);
                }
            }
            if (surface != null && android.os.Build.VERSION.SDK_INT >= 30)
                surface.setFrameRate((float) fps, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
        } catch (Exception e) { Log.w(TAG, "refresh rate", e); }
    }

    @Override public void surfaceChanged(SurfaceHolder h, int fmt, int w, int ht) {
        if (w > 0 && ht > 0) { surfaceW = w; surfaceH = ht; }
        if (started) requestRefreshRate(h.getSurface());
        Log.i(TAG, "surfaceChanged " + w + "x" + ht);
        nativeSetSurface(h.getSurface());
        surfaceReady = true;
        if (startPending) { startPending = false; startGame(); }
        if (started && resumed) nativePause(false);
    }
    @Override public void surfaceDestroyed(SurfaceHolder h) {
        surfaceReady = false;
        if (started && getIntent().getBooleanExtra("exit_on_background", false)) {
            android.os.Process.killProcess(android.os.Process.myPid());
        }
        if (started) nativePause(true);
        nativeSetSurface(null);
    }
    @Override protected void onPause() {
        resumed = false;
        if (sensorMgr != null) sensorMgr.unregisterListener(this);
        if (started) nativePause(true);
        super.onPause();
    }
    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        immersive();
        if (sensorMgr != null && gyroSensor != null && !"off".equals(Launcher.get(prefs, "gyro"))) {
            lastGyroNs = 0L;
            sensorMgr.registerListener(this, gyroSensor, SensorManager.SENSOR_DELAY_GAME);
        }
        if (started && surfaceReady) nativePause(false);
    }

    @Override public void onAccuracyChanged(Sensor sensor, int accuracy) { }
    @Override public void onSensorChanged(SensorEvent ev) {
        if (!started || ev == null || ev.sensor == null || ev.sensor.getType() != Sensor.TYPE_GYROSCOPE) return;
        String mode = Launcher.get(prefs, "gyro");
        if ("off".equals(mode)) return;
        if ("aim".equals(mode) && mergedLt < 40) {
            lastGyroNs = ev.timestamp;
            return;
        }
        long ts = ev.timestamp;
        if (lastGyroNs == 0L) { lastGyroNs = ts; return; }
        float dt = (ts - lastGyroNs) * 1e-9f;
        lastGyroNs = ts;
        if (dt <= 0f || dt > 0.1f) return;

        int rot = Surface.ROTATION_90;
        try {
            if (getDisplay() != null) rot = getDisplay().getRotation();
            else rot = getWindowManager().getDefaultDisplay().getRotation();
        } catch (Throwable ignored) { }

        float gx = ev.values[0], gy = ev.values[1], gz = ev.values[2];
        float yawRate = (rot == Surface.ROTATION_270) ? -gx : gx;
        float pitchRate = (rot == Surface.ROTATION_270) ? gy : -gy;
        yawRate += ((rot == Surface.ROTATION_270) ? -gz : gz) * 0.35f;
        if (Math.abs(yawRate) < GYRO_DEADZONE_RAD_S) yawRate = 0f;
        if (Math.abs(pitchRate) < GYRO_DEADZONE_RAD_S) pitchRate = 0f;
        if (yawRate == 0f && pitchRate == 0f) return;

        float sens = 1.0f;
        try { sens = Float.parseFloat(Launcher.get(prefs, "gyro_sens")); } catch (Exception ignored) { }
        float invY = "1".equals(Launcher.get(prefs, "gyro_inv")) ? -1.0f : 1.0f;
        float scale = GYRO_BASE_GAIN * sens * dt;
        nativeLookDelta(-yawRate * scale, pitchRate * invY * scale);
    }

    // ---- game files & accessible saves -----------------------------------------
    File gameDir() {
        String name = getIntent().getStringExtra("game_dir");
        String folder = (name != null && name.matches("[A-Za-z0-9_-]+")) ? name : "BioShockRemastered";
        File[] dirs = getExternalFilesDirs(null);
        if (dirs != null) {
            for (File root : dirs) {
                if (root == null) continue;
                File cand = new File(root, folder);
                if (GameImporter.installed(cand)) return cand;
            }
            File best = null; long bestFree = -1;
            for (File root : dirs) {
                if (root == null) continue;
                try {
                    long f = GameImporter.freeBytes(root);
                    if (f > bestFree) { bestFree = f; best = new File(root, folder); }
                } catch (Exception ignored) { }
            }
            if (best != null) return best;
        }
        return new File(getExternalFilesDir(null), folder);
    }
    File savesDir() {
        File[] media = getExternalMediaDirs();
        if (media != null && media.length > 0 && media[0] != null) {
            File sd = new File(media[0], "saves");
            sd.mkdirs();
            try { new File(media[0], ".nomedia").createNewFile(); } catch (Exception ignored) { }
            return sd;
        }
        File sd = new File(userDir(), "saves");
        sd.mkdirs();
        return sd;
    }
    File userDir() {
        String name = getIntent().getStringExtra("user");
        return new File(getExternalFilesDir(null), name != null && name.matches("[A-Za-z0-9_-]+") ? name : "user");
    }
    boolean gameReady() { return GameImporter.installed(gameDir()); }

    void refreshLauncher() {
        File fb = new File(userDir(), ".vk_boot_fallback");
        if (fb.isFile()) {
            fb.delete();
            launcher.setStatusNotice(S.t(R.string.drv_crash_fallback));
        }
        File g = gameDir();
        if (!gameReady()) {
            launcher.setReady(false, S.t(R.string.need_game));
            return;
        }
        launcher.setReady(true, S.t(R.string.checking));
        new Thread(() -> {
            try {
                String fd = S.f(R.string.ready_detail, dirSize(g) / 1e9);
                ui.post(() -> launcher.setReady(true, fd));
            } catch (Exception e) {
                ui.post(() -> launcher.setReady(true, S.t(R.string.data_present)));
            }
        }).start();
    }

    static long dirSize(File f) {
        if (f.isFile()) return f.length();
        long n = 0; File[] l = f.listFiles();
        if (l != null) for (File c : l) n += dirSize(c);
        return n;
    }

    // ---- SAF pickers -----------------------------------------------------------
    void pickFolder() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try { startActivityForResult(i, REQ_TREE); } catch (Exception e) { launcher.importFinished(false, S.f(R.string.no_picker, e.getMessage())); }
    }
    void pickZip() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] { "application/zip", "application/x-zip-compressed", "application/octet-stream" });
        try { startActivityForResult(i, REQ_ZIP); } catch (Exception e) { launcher.importFinished(false, S.f(R.string.no_picker, e.getMessage())); }
    }
    void pickCustomDriver() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        try { startActivityForResult(i, REQ_DRIVER); } catch (Exception e) { launcher.setStatusNotice(S.f(R.string.no_picker, e.getMessage())); }
    }
    void pickExportLog() {
        Intent i = LogExporter.createExportIntent("bioshock-remastered");
        try { startActivityForResult(i, REQ_EXPORT_LOG); } catch (Exception e) { launcher.setStatusNotice(S.f(R.string.no_picker, e.getMessage())); }
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_EXPORT_LOG) {
            if (res != RESULT_OK || data == null || data.getData() == null) return;
            final Uri dst = data.getData();
            final String hdr = buildDiagnosticHeader();
            final File udir = userDir();
            launcher.setStatusNotice(S.t(R.string.log_exporting));
            new Thread(() -> {
                try {
                    String content = LogExporter.buildFullExport(hdr, udir, "bioshockremastered.log");
                    long n = LogExporter.writeToUri(getContentResolver(), dst, content);
                    ui.post(() -> launcher.setStatusNotice(S.f(R.string.log_exported, Math.max(1L, (n + 1023L) / 1024L))));
                } catch (Exception e) {
                    ui.post(() -> launcher.setStatusNotice(S.f(R.string.log_export_failed, String.valueOf(e.getMessage()))));
                }
            }, "log-export").start();
            return;
        }
        if (req == REQ_DRIVER) {
            if (res != RESULT_OK || data == null || data.getData() == null) return;
            final Uri drvUri = data.getData();
            launcher.setStatusNotice(S.t(R.string.drv_importing));
            new Thread(() -> {
                CustomDriverManager.Result r = customDrivers.importUri(drvUri);
                ui.post(() -> {
                    launcher.setStatusNotice(r.message);
                    launcher.refreshPage();
                });
            }, "drv-import").start();
            return;
        }
        if (res != RESULT_OK || data == null || data.getData() == null) { launcher.showImport(); return; }
        Uri uri = data.getData();
        long zipSize = -1;
        if (req == REQ_ZIP) {
            try (Cursor c = getContentResolver().query(uri, new String[] { OpenableColumns.SIZE }, null, null, null)) {
                if (c != null && c.moveToFirst() && !c.isNull(0)) zipSize = c.getLong(0);
            } catch (Exception ignored) { }
        }
        final long zs = zipSize;
        launcher.importStarted();
        GameImporter im = new GameImporter(getContentResolver(), gameDir(),
                (file, done, total, bps) -> ui.post(() -> launcher.importProgress(file, done, total, bps)));
        importer = im;
        new Thread(() -> {
            GameImporter.Result r = req == REQ_TREE ? im.importTree(uri) : im.importZip(uri, zs);
            importer = null;
            ui.post(() -> { launcher.importFinished(r.ok, r.message); if (r.ok) refreshLauncher(); });
        }, "import").start();
    }

    private void patchBioshockIni(File user, int w, int h) {
        try {
            File dir = new File(user, "Users/Player/AppData/Roaming/BioshockHD/Bioshock");
            File running = new File(dir, "Running.ini");
            if (running.isFile()) running.delete();
            File ini = new File(dir, "Bioshock.ini");
            if (ini.isFile()) {
                String text = new String(java.nio.file.Files.readAllBytes(ini.toPath()), java.nio.charset.StandardCharsets.UTF_8);
                text = text.replaceAll("(?m)^FullscreenViewportX=\\d+", "FullscreenViewportX=" + w);
                text = text.replaceAll("(?m)^FullscreenViewportY=\\d+", "FullscreenViewportY=" + h);
                text = text.replaceAll("(?m)^WindowedViewportX=\\d+", "WindowedViewportX=" + w);
                text = text.replaceAll("(?m)^WindowedViewportY=\\d+", "WindowedViewportY=" + h);
                java.nio.file.Files.write(ini.toPath(), text.getBytes(java.nio.charset.StandardCharsets.UTF_8));
            }
            File shared = new File(dir, "Shared.ini");
            if (shared.isFile()) {
                String text = new String(java.nio.file.Files.readAllBytes(shared.toPath()), java.nio.charset.StandardCharsets.UTF_8);
                text = text.replaceAll("(?m)^ViewportX=\\d+", "ViewportX=" + w);
                text = text.replaceAll("(?m)^ViewportY=\\d+", "ViewportY=" + h);
                java.nio.file.Files.write(shared.toPath(), text.getBytes(java.nio.charset.StandardCharsets.UTF_8));
            }
        } catch (Exception ignored) { }
    }

    static int[] computeResolution(String resPref, String aspectPref, int dispW, int dispH) {
        int dw = Math.max(dispW, dispH);
        int dh = Math.min(dispW, dispH);
        if (dw <= 0 || dh <= 0) { dw = 1280; dh = 720; }
        double devRatio = (double) dw / (double) dh;
        double targetRatio;
        if ("4_3".equals(aspectPref)) targetRatio = 4.0 / 3.0;
        else if ("16_10".equals(aspectPref)) targetRatio = 16.0 / 10.0;
        else if ("16_9".equals(aspectPref)) targetRatio = 16.0 / 9.0;
        else targetRatio = devRatio;

        if ("native".equals(resPref)) {
            if ("auto".equals(aspectPref) || "stretch".equals(aspectPref)) {
                return new int[] { Math.max(320, dw & ~1), Math.max(240, dh & ~1) };
            }
            int nw, nh;
            if (devRatio >= targetRatio) {
                nh = dh;
                nw = (int) Math.round(dh * targetRatio);
            } else {
                nw = dw;
                nh = (int) Math.round(dw / targetRatio);
            }
            return new int[] {
                    Math.max(320, Math.min(dw, nw) & ~1),
                    Math.max(240, Math.min(dh, nh) & ~1)
            };
        }

        int th;
        if ("1080p".equals(resPref)) th = 1080;
        else if ("900p".equals(resPref)) th = 900;
        else if ("540p".equals(resPref)) th = 540;
        else th = 720;
        int tw = Math.max(320, ((int) Math.round(th * targetRatio)) & ~1);
        return new int[] { tw, th };
    }

    private int[] displaySize() {
        int w = containerW > 0 ? containerW : surfaceW;
        int h = containerH > 0 ? containerH : surfaceH;
        if (w <= 0 || h <= 0) {
            android.util.DisplayMetrics dm = getResources().getDisplayMetrics();
            w = dm.widthPixels;
            h = dm.heightPixels;
        }
        return new int[] { Math.max(w, h), Math.min(w, h) };
    }

    private int[] targetResolution() {
        int[] disp = displaySize();
        return computeResolution(Launcher.get(prefs, "res"), Launcher.get(prefs, "aspect"), disp[0], disp[1]);
    }

    private void applySurfaceAspectLayout(int renderW, int renderH, String aspectPref) {
        if (gameView == null || renderW <= 0 || renderH <= 0) return;
        int[] disp = displaySize();
        int cw = disp[0], ch = disp[1];
        int viewW, viewH;
        if ("stretch".equals(aspectPref)) {
            viewW = FrameLayout.LayoutParams.MATCH_PARENT;
            viewH = FrameLayout.LayoutParams.MATCH_PARENT;
        } else {
            double targetRatio = (double) renderW / (double) renderH;
            double dispRatio = (double) cw / (double) ch;
            if (Math.abs(dispRatio - targetRatio) < 0.005) {
                viewW = FrameLayout.LayoutParams.MATCH_PARENT;
                viewH = FrameLayout.LayoutParams.MATCH_PARENT;
            } else if (dispRatio > targetRatio) {
                viewH = ch;
                viewW = Math.max(1, Math.min(cw, (int) Math.round(ch * targetRatio)));
            } else {
                viewW = cw;
                viewH = Math.max(1, Math.min(ch, (int) Math.round(cw / targetRatio)));
            }
        }
        FrameLayout.LayoutParams cur = (FrameLayout.LayoutParams) gameView.getLayoutParams();
        if (cur == null || cur.width != viewW || cur.height != viewH || cur.gravity != Gravity.CENTER) {
            gameView.setLayoutParams(new FrameLayout.LayoutParams(viewW, viewH, Gravity.CENTER));
        }
        gameView.getHolder().setFixedSize(renderW, renderH);
    }

    void startGame() {
        if (started || !gameReady() || importer != null) return;
        if (!surfaceReady) { startPending = true; return; }
        started = true;
        launcher.root.setVisibility(View.GONE);
        kbdButton.setVisibility(View.VISIBLE);
        padToggleButton.setVisibility(View.VISIBLE);
        overlay.setVisibility(View.VISIBLE);
        overlayPinned = overlayPinned || "1".equals(Launcher.get(prefs, "log"));

        String envs = getIntent().getStringExtra("env");
        envs = envs == null ? "" : ";" + envs + ";";
        if (!envs.contains(";TM_MAX_FPS=")) nativeSetEnv("TM_MAX_FPS", Launcher.get(prefs, "fps"));
        requestRefreshRate(surfaceHolderSurface());
        if (thermalCapFps > 0) nativeSetMaxFps(thermalCapFps);

        String uiLang = Launcher.get(prefs, "lang");
        if (!envs.contains(";BSR_LANG=")) {
            nativeSetEnv("BSR_LANG", "German".equals(uiLang) ? "german" : "english");
        }
        String aspectPref = Launcher.get(prefs, "aspect");
        int[] res = targetResolution();
        activeRenderW = res[0];
        activeRenderH = res[1];
        activeAspect = aspectPref;
        if (!envs.contains(";BSR_RES=")) {
            nativeSetEnv("BSR_RES", res[0] + "x" + res[1]);
        }
        applySurfaceAspectLayout(res[0], res[1], aspectPref);
        nativeSetEnv("BSR_PRESET", Launcher.get(prefs, "preset"));
        patchBioshockIni(userDir(), res[0], res[1]);

        String drvMode = Launcher.get(prefs, "driver");
        if (!envs.contains(";BSR_VK_DRIVER=")) nativeSetEnv("BSR_VK_DRIVER", drvMode);
        if (customDrivers.hasDdTurnip()) {
            if (!envs.contains(";BSR_VK_DD_DIR=")) nativeSetEnv("BSR_VK_DD_DIR", customDrivers.getDdDir());
            if (!envs.contains(";BSR_VK_DD_LIB=")) nativeSetEnv("BSR_VK_DD_LIB", customDrivers.getDdLib());
            if (!envs.contains(";BSR_VK_DD_NAME=")) nativeSetEnv("BSR_VK_DD_NAME", customDrivers.getDdName());
            if (!envs.contains(";BSR_VK_DD_DESC=")) nativeSetEnv("BSR_VK_DD_DESC", customDrivers.getDdDescription());
        }
        if ("custom".equals(drvMode) && customDrivers.hasInstalled()) {
            if (!envs.contains(";BSR_VK_DRIVER_DIR=")) nativeSetEnv("BSR_VK_DRIVER_DIR", customDrivers.getDir());
            if (!envs.contains(";BSR_VK_DRIVER_LIB=")) nativeSetEnv("BSR_VK_DRIVER_LIB", customDrivers.getLib());
            if (!envs.contains(";BSR_VK_DRIVER_NAME=")) nativeSetEnv("BSR_VK_DRIVER_NAME", customDrivers.getName());
        }
        File user = userDir();
        File temp = new File(getCacheDir(), "temp");
        File saves = savesDir();
        user.mkdirs(); temp.mkdirs(); saves.mkdirs();
        if (!envs.contains(";BSR_SAVES_DIR=")) nativeSetEnv("BSR_SAVES_DIR", saves.getAbsolutePath());
        if (sensorMgr != null && gyroSensor != null && !"off".equals(Launcher.get(prefs, "gyro"))) {
            lastGyroNs = 0L;
            sensorMgr.registerListener(this, gyroSensor, SensorManager.SENSOR_DELAY_GAME);
        }
        status.setText(S.t(R.string.starting_game));
        assignPads();
        File gdir = gameDir();
        nativeStart(GameImporter.exeFile(gdir).getAbsolutePath(), gdir.getAbsolutePath(),
                user.getAbsolutePath(), temp.getAbsolutePath());
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        if (started && !isChangingConfigurations()) {
            android.os.Process.killProcess(android.os.Process.myPid());
        }
    }

    void poll() {
        ui.postDelayed(() -> {
            if (started) {
                pollSaves();
                String s = nativeStatus();
                if (nativeIsLazyJit() && nativePresentCount() == 0) {
                    long[] st = nativeJitStats();
                    if (st != null && st.length == 2 && (st[0] > 0 || st[1] > 0)) {
                        String jitLine = String.format(Locale.US, "Lazy JIT: %,d compiled · %,d cached", st[0], st[1]);
                        s = (s != null && !s.isEmpty()) ? (s + "\n" + jitLine) : jitLine;
                    }
                }
                if (s != null && !s.isEmpty()) status.setText(s);
                boolean stopped = s != null && (s.startsWith("Stopped") || s.startsWith("signal") || s.startsWith("Guest entry returned"));
                boolean show = overlayPinned || stopped || nativePresentCount() == 0;
                overlay.setVisibility(show ? View.VISIBLE : View.GONE);
                if (show) { String t = nativeLogTail(); if (t != null) log.setText(t); }
            }
            poll();
        }, 300);
    }

    private String buildDiagnosticHeader() {
        String ver = "?";
        long code = 0;
        try {
            android.content.pm.PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
            ver = pi.versionName;
            code = pi.getLongVersionCode();
        } catch (Exception ignored) { }
        String drvMode = Launcher.get(prefs, "driver");
        String ddInfo = customDrivers.hasDdTurnip()
                ? (customDrivers.getDdName() + " " + customDrivers.getDdVersion() + " (" + customDrivers.getDdDescription() + ")")
                : "not installed";
        String customInfo = customDrivers.hasInstalled()
                ? (customDrivers.getName() + " (" + customDrivers.getPath() + ")")
                : "none";
        String nativeDrv = "";
        try { nativeDrv = nativeVulkanDriverSummary(); } catch (Throwable ignored) { }
        String abi = android.os.Build.SUPPORTED_ABIS.length > 0 ? android.os.Build.SUPPORTED_ABIS[0] : "?";
        int[] res = targetResolution();
        return "=== BioShockRemastered Diagnostics ===\n"
                + "App: " + ver + " (versionCode=" + code + ", mode=" + (nativeIsLazyJit() ? "Lazy JIT" : "AOT + Lazy JIT") + ")\n"
                + "Device: " + android.os.Build.MANUFACTURER + " " + android.os.Build.MODEL
                + " (Android " + android.os.Build.VERSION.RELEASE + ", SDK " + android.os.Build.VERSION.SDK_INT + ", ABI " + abi + ")\n"
                + "Settings: res=" + Launcher.get(prefs, "res") + " (" + res[0] + "x" + res[1] + ") | aspect=" + Launcher.get(prefs, "aspect")
                + " | preset=" + Launcher.get(prefs, "preset")
                + " | fps=" + Launcher.get(prefs, "fps") + " | gyro=" + Launcher.get(prefs, "gyro") + " | lang=" + Launcher.get(prefs, "lang") + "\n"
                + "Vulkan Driver Config: " + drvMode + " | DD-Turnip: " + ddInfo + " | Custom: " + customInfo + "\n"
                + "Vulkan Driver Native: " + (nativeDrv != null && !nativeDrv.isEmpty() ? nativeDrv : "(not started)") + "\n"
                + "==========================================\n";
    }

    // ---- input: gamepad -> XInput slot 0, keyboard -> Windows keys --------------
    static int xinputBit(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_DPAD_UP: return 0x0001;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 0x0002;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 0x0004;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x0008;
            case KeyEvent.KEYCODE_BUTTON_START: return 0x0010;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return 0x0020;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return 0x0040;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return 0x0080;
            case KeyEvent.KEYCODE_BUTTON_L1: return 0x0100;
            case KeyEvent.KEYCODE_BUTTON_R1: return 0x0200;
            case KeyEvent.KEYCODE_BUTTON_A: return 0x1000;
            case KeyEvent.KEYCODE_BUTTON_B: return 0x2000;
            case KeyEvent.KEYCODE_BUTTON_X: return 0x4000;
            case KeyEvent.KEYCODE_BUTTON_Y: return 0x8000;
        }
        return 0;
    }
    static int windowsKey(int keyCode) {
        if (keyCode >= KeyEvent.KEYCODE_A && keyCode <= KeyEvent.KEYCODE_Z) return 'A' + (keyCode - KeyEvent.KEYCODE_A);
        if (keyCode >= KeyEvent.KEYCODE_0 && keyCode <= KeyEvent.KEYCODE_9) return '0' + (keyCode - KeyEvent.KEYCODE_0);
        if (keyCode >= KeyEvent.KEYCODE_F1 && keyCode <= KeyEvent.KEYCODE_F12) return 0x70 + (keyCode - KeyEvent.KEYCODE_F1);
        switch (keyCode) {
            case KeyEvent.KEYCODE_ENTER: return 0x0D;
            case KeyEvent.KEYCODE_ESCAPE: return 0x1B;
            case KeyEvent.KEYCODE_SPACE: return 0x20;
            case KeyEvent.KEYCODE_DEL: return 0x08;
            case KeyEvent.KEYCODE_FORWARD_DEL: return 0x2E;
            case KeyEvent.KEYCODE_TAB: return 0x09;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 0x25;
            case KeyEvent.KEYCODE_DPAD_UP: return 0x26;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x27;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 0x28;
        }
        return 0;
    }
    private int[] physPadFor(int devId) {
        int[] st = physPads.get(devId);
        if (st == null) { st = new int[8]; physPads.put(devId, st); }
        return st;
    }
    private int[] physTrigFor(int devId) {
        int[] t = physDigTrig.get(devId);
        if (t == null) { t = new int[2]; physDigTrig.put(devId, t); }
        return t;
    }
    void sendMergedPad() {
        int buttons = touchState[0] | touchState[1];
        int lt = touchState[2], rt = touchState[3];
        int lx = touchState[4], ly = touchState[5], rx = touchState[6], ry = touchState[7];
        long lMag = (long) lx * lx + (long) ly * ly;
        long rMag = (long) rx * rx + (long) ry * ry;
        for (int i = 0; i < physPads.size(); i++) {
            int[] st = physPads.valueAt(i);
            buttons |= st[0] | st[1];
            if (st[2] > lt) lt = st[2];
            if (st[3] > rt) rt = st[3];
            long lm = (long) st[4] * st[4] + (long) st[5] * st[5];
            if (lm > lMag) { lMag = lm; lx = st[4]; ly = st[5]; }
            long rm = (long) st[6] * st[6] + (long) st[7] * st[7];
            if (rm > rMag) { rMag = rm; rx = st[6]; ry = st[7]; }
        }
        mergedLt = lt;
        nativePad(0, true, buttons, lt, rt, lx, ly, rx, ry);
    }

    static boolean isGamepad(InputDevice d) {
        if (d == null || d.isVirtual()) return false;
        String name = d.getName();
        if (name != null) {
            String low = name.toLowerCase(Locale.ROOT);
            if (low.contains("fingerprint") || low.contains("fpc") || low.contains("goodix") || low.contains("uinput")
                    || low.contains("touchscreen") || low.contains("gpio") || low.contains("pwrkey")
                    || low.contains("hall") || low.contains("headset") || low.contains("virtual")
                    || low.contains("sensor")) {
                return false;
            }
        }
        int src = d.getSources();
        boolean isGp = (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD;
        boolean isJoy = (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        if (!isGp && !isJoy) return false;
        boolean hasAxes = d.getMotionRange(MotionEvent.AXIS_X) != null && d.getMotionRange(MotionEvent.AXIS_Y) != null;
        boolean[] has = d.hasKeys(KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B,
                KeyEvent.KEYCODE_BUTTON_X, KeyEvent.KEYCODE_BUTTON_Y, KeyEvent.KEYCODE_BUTTON_START);
        int keyCount = 0;
        for (boolean b : has) if (b) keyCount++;
        return keyCount >= 2 && (hasAxes || isGp);
    }
    boolean anyGamepad() {
        for (int id : InputDevice.getDeviceIds()) if (isGamepad(InputDevice.getDevice(id))) return true;
        return false;
    }
    void assignPads() {
        touchOverlayOverride = false;
        updateTouchPad();
        sendMergedPad();
    }
    void updateTouchPad() {
        String mode = Launcher.get(prefs, "touch");
        boolean show = started && (touchOverlayOverride
                ? touchOverlayUserState
                : (mode.equals("on") || (mode.equals("auto") && !anyGamepad())));
        if (show && touchPad.getVisibility() != View.VISIBLE) {
            touchPad.setVisibility(View.VISIBLE);
        } else if (!show && touchPad.getVisibility() == View.VISIBLE) {
            touchPad.reset();
            touchPad.setVisibility(View.GONE);
            java.util.Arrays.fill(touchState, 0);
            if (started) sendMergedPad();
        }
        float alpha = touchAlpha();
        touchPad.setAlpha(alpha);
        if (kbdButton != null) kbdButton.setAlpha(alpha);
        if (padToggleButton != null) padToggleButton.setAlpha((show ? 1.0f : 0.45f) * alpha);
    }

    /* Message at the top of the screen: "Saved" once the game has written and closed the file (quick save,
     * menu or automatic save), "not saved" when a press on Save produced none within SAVE_WAIT_MS. */
    private static final int SAVE_WAIT_MS = 15000;
    private static int savesSeen;        /* static like the native count: both survive a new activity */
    private long savePressedAt;
    private String noteLang;
    private final Runnable hideNote = () -> { if (saveNote != null) saveNote.setVisibility(View.GONE); };
    private void note(String en, String fr, String de, int ms) {
        if (noteLang == null) {
            noteLang = "";
            try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new File(userDir(), "env.txt")))) {
                String line;
                while ((line = r.readLine()) != null) {
                    line = line.trim();
                    if (line.startsWith("BSR_LANG=")) noteLang = line.substring(9).trim().toLowerCase(Locale.ROOT);
                }
            } catch (Exception ignored) { }
        }
        saveNote.setText(noteLang.equals("french") ? fr : noteLang.equals("german") ? de : en);
        saveNote.setVisibility(View.VISIBLE);
        ui.removeCallbacks(hideNote);
        ui.postDelayed(hideNote, ms);
    }
    static void onQuickKey(boolean save) {
        MainActivity a = current;
        if (a == null || !a.started) return;
        if (save) {
            a.savePressedAt = android.os.SystemClock.uptimeMillis();
            a.note("Saving\u2026", "Sauvegarde\u2026", "Speichern\u2026", SAVE_WAIT_MS + 1000);
        } else a.note("Loading\u2026", "Chargement\u2026", "Laden\u2026", 3000);
    }
    private void pollSaves() {
        int n = nativeSavesWritten();
        if (n != savesSeen) {
            savesSeen = n;
            savePressedAt = 0;
            note("\u2713 Game saved", "\u2713 Partie sauvegard\u00e9e", "\u2713 Spiel gespeichert", 2500);
        } else if (savePressedAt != 0 && android.os.SystemClock.uptimeMillis() - savePressedAt > SAVE_WAIT_MS) {
            savePressedAt = 0;
            note("Not saved", "Aucune sauvegarde faite", "Nicht gespeichert", 4000);
        }
    }

    /* Opacity of the touch controls: BSR_TOUCH_ALPHA=<10..100> (percent) in <user dir>/env.txt. */
    private float touchAlphaCached = -1f;
    private float touchAlpha() {
        if (touchAlphaCached >= 0f) return touchAlphaCached;
        float a = 1.0f;
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(new File(userDir(), "env.txt")))) {
            String line;
            while ((line = r.readLine()) != null) {
                line = line.trim();
                if (line.startsWith("BSR_TOUCH_ALPHA=")) a = Integer.parseInt(line.substring(16).trim()) / 100.0f;
            }
        } catch (Exception ignored) { }
        touchAlphaCached = Math.max(0.1f, Math.min(1.0f, a));
        return touchAlphaCached;
    }

    @SuppressWarnings("deprecation")
    static void onRumble(int slot, int low, int high) {
        MainActivity a = current;
        if (a == null || slot != 0) return;
        int amp = Math.min(255, Math.max(low, high) * 255 / 65535);
        android.os.Vibrator v = null;
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (isGamepad(d) && d.getVibrator().hasVibrator()) { v = d.getVibrator(); break; }
        }
        if (v == null) v = (android.os.Vibrator) a.getSystemService(VIBRATOR_SERVICE);
        if (v == null || !v.hasVibrator()) return;
        if (amp <= 0) { v.cancel(); return; }
        try { v.vibrate(android.os.VibrationEffect.createOneShot(1500, Math.max(1, amp))); }
        catch (Exception e) { Log.w(TAG, "vibrate", e); }
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        int code = e.getKeyCode();
        if (code == KeyEvent.KEYCODE_VOLUME_UP || code == KeyEvent.KEYCODE_VOLUME_DOWN) return super.dispatchKeyEvent(e);
        if (!started) {
            boolean down0 = e.getAction() == KeyEvent.ACTION_DOWN;
            if (code == KeyEvent.KEYCODE_BUTTON_A || code == KeyEvent.KEYCODE_BUTTON_START) {
                if (down0 && e.getRepeatCount() == 0) { View f = getCurrentFocus(); if (f != null) f.performClick(); }
                return true;
            }
            if (code == KeyEvent.KEYCODE_BUTTON_B || code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_ESCAPE) {
                if (down0 && e.getRepeatCount() == 0 && !launcher.back() && code == KeyEvent.KEYCODE_BACK) moveTaskToBack(true);
                return true;
            }
            return super.dispatchKeyEvent(e);
        }
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN;
        if (code == KeyEvent.KEYCODE_BACK) {
            if (e.getRepeatCount() == 0 || !down) nativeKey(0x1B, down);
            return true;
        }
        InputDevice dev = e.getDevice();
        int devSrc = (dev != null ? dev.getSources() : 0) | e.getSource();
        boolean fromPad = KeyEvent.isGamepadButton(code)
                || (devSrc & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (devSrc & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (devSrc & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
        if (fromPad) {
            int devId = e.getDeviceId();
            int[] st = physPadFor(devId);
            int[] dt = physTrigFor(devId);
            if (code == KeyEvent.KEYCODE_BUTTON_L2) {
                dt[0] = down ? 255 : 0; st[2] = dt[0]; sendMergedPad(); return true;
            }
            if (code == KeyEvent.KEYCODE_BUTTON_R2) {
                dt[1] = down ? 255 : 0; st[3] = dt[1]; sendMergedPad(); return true;
            }
            int bit = xinputBit(code);
            if (code == KeyEvent.KEYCODE_DPAD_CENTER) bit = 0x1000;
            if (bit != 0) {
                if (down) st[0] |= bit; else st[0] &= ~bit;
                sendMergedPad();
                return true;
            }
        }
        int vk = windowsKey(code);
        if (vk != 0) {
            if (e.getRepeatCount() == 0 || !down) nativeKey(vk, down);
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    static int axis(float v) {
        if (Math.abs(v) < 0.12f) return 0;
        return Math.max(-32767, Math.min(32767, Math.round(v * 32767f)));
    }
    static float normTrigger(InputDevice d, MotionEvent e, int axisId) {
        InputDevice.MotionRange r = d != null ? d.getMotionRange(axisId) : null;
        if (r == null) return 0f;
        float v = e.getAxisValue(axisId);
        if (r.getMin() < -0.5f) return Math.max(0f, Math.min(1f, (v + 1f) * 0.5f));
        return Math.max(0f, Math.min(1f, v));
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (!started) return super.dispatchGenericMotionEvent(e);
        int src = e.getSource();
        boolean isJoy = (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                || (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (src & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
        if (isJoy && e.getAction() == MotionEvent.ACTION_MOVE) {
            InputDevice dev = e.getDevice();
            int devId = e.getDeviceId();
            int[] st = physPadFor(devId);
            int[] dt = physTrigFor(devId);
            st[4] = axis(e.getAxisValue(MotionEvent.AXIS_X));
            st[5] = axis(-e.getAxisValue(MotionEvent.AXIS_Y));

            boolean hasZ = dev != null && dev.getMotionRange(MotionEvent.AXIS_Z) != null;
            boolean hasRZ = dev != null && dev.getMotionRange(MotionEvent.AXIS_RZ) != null;
            boolean hasRX = dev != null && dev.getMotionRange(MotionEvent.AXIS_RX) != null;
            boolean hasRY = dev != null && dev.getMotionRange(MotionEvent.AXIS_RY) != null;
            boolean hasStdTrig = dev != null && (dev.getMotionRange(MotionEvent.AXIS_LTRIGGER) != null
                    || dev.getMotionRange(MotionEvent.AXIS_RTRIGGER) != null
                    || dev.getMotionRange(MotionEvent.AXIS_BRAKE) != null
                    || dev.getMotionRange(MotionEvent.AXIS_GAS) != null);

            float rxVal, ryVal, ltVal, rtVal;
            if ((hasRX || hasRY) && (!(hasZ && hasRZ) || !hasStdTrig)) {
                rxVal = e.getAxisValue(MotionEvent.AXIS_RX);
                ryVal = e.getAxisValue(MotionEvent.AXIS_RY);
                ltVal = hasStdTrig ? Math.max(normTrigger(dev, e, MotionEvent.AXIS_LTRIGGER), normTrigger(dev, e, MotionEvent.AXIS_BRAKE))
                        : normTrigger(dev, e, MotionEvent.AXIS_Z);
                rtVal = hasStdTrig ? Math.max(normTrigger(dev, e, MotionEvent.AXIS_RTRIGGER), normTrigger(dev, e, MotionEvent.AXIS_GAS))
                        : normTrigger(dev, e, MotionEvent.AXIS_RZ);
            } else {
                rxVal = e.getAxisValue(MotionEvent.AXIS_Z);
                ryVal = e.getAxisValue(MotionEvent.AXIS_RZ);
                ltVal = Math.max(normTrigger(dev, e, MotionEvent.AXIS_LTRIGGER), normTrigger(dev, e, MotionEvent.AXIS_BRAKE));
                rtVal = Math.max(normTrigger(dev, e, MotionEvent.AXIS_RTRIGGER), normTrigger(dev, e, MotionEvent.AXIS_GAS));
            }
            st[6] = axis(rxVal);
            st[7] = axis(-ryVal);
            st[2] = Math.max(dt[0], Math.round(ltVal * 255f));
            st[3] = Math.max(dt[1], Math.round(rtVal * 255f));

            float hx = e.getAxisValue(MotionEvent.AXIS_HAT_X), hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
            st[1] = (hy < -0.5f ? 0x0001 : 0) | (hy > 0.5f ? 0x0002 : 0) | (hx < -0.5f ? 0x0004 : 0) | (hx > 0.5f ? 0x0008 : 0);
            sendMergedPad();
            return true;
        }
        return super.dispatchGenericMotionEvent(e);
    }
}
