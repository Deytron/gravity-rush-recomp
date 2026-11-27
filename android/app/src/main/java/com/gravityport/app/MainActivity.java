package com.gravityport.app;

import android.app.NativeActivity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.hardware.display.DisplayManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.util.TypedValue;
import android.view.Display;
import android.view.Gravity;
import android.view.Surface;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.PopupWindow;
import android.widget.TextView;
import android.widget.Toast;
import android.app.AlertDialog;

import androidx.core.content.FileProvider;

import java.io.File;

/** Base game activity. The concrete subclasses (Game30Activity / Game60Activity) load the matching native library
 *  (they differ only in the generated game code: stock 30 fps or the 60 fps patch set); the JNI methods below are
 *  bound to this class. Runs in the ":game" process. */
public class MainActivity extends NativeActivity {

    private static final String LOG_FILE_NAME = "gravityport.log";

    private PopupWindow shareOverlayPopup;
    private PopupWindow fpsPopup;
    private TextView fpsText;
    private final Handler fpsHandler = new Handler(Looper.getMainLooper());
    private long fpsLastCount;
    private long fpsLastMs;
    private AlertDialog menuDialog;
    private DisplayManager displayManager;
    private DisplayManager.DisplayListener displayListener;

    /** Called from native code (any thread): short on-screen message, e.g. missing game data. */
    public void showToast(final String msg) {
        runOnUiThread(() -> Toast.makeText(this, msg, Toast.LENGTH_LONG).show());
    }

    private native void nativeFlushLog();
    private native String nativeGetLogPath();
    private native void nativeSetDisplayRotation(int rotation);
    private native void nativeRecenterMotion();
    private native boolean nativeShouldShowRecenterButton();
    private native long nativeGetPresentCount();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        applyImmersiveMode();
        registerDisplayRotationListener();
        pushDisplayRotation();
        scheduleOverlayControls();
    }

    @Override
    protected void onResume() {
        super.onResume();
        applyImmersiveMode();
        pushDisplayRotation();
        scheduleOverlayControls();
        updateFpsOverlay();
    }

    @Override
    protected void onPause() {
        fpsHandler.removeCallbacksAndMessages(null);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        fpsHandler.removeCallbacksAndMessages(null);
        if (fpsPopup != null) {
            try { fpsPopup.dismiss(); } catch (IllegalArgumentException ignored) { }
            fpsPopup = null;
        }
        unregisterDisplayRotationListener();
        if (shareOverlayPopup != null) {
            try {
                shareOverlayPopup.dismiss();
            } catch (IllegalArgumentException ignored) {
            }
            shareOverlayPopup = null;
        }
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
            pushDisplayRotation();
        }
    }

    private void registerDisplayRotationListener() {
        displayManager = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
        if (displayManager == null) {
            return;
        }
        displayListener = new DisplayManager.DisplayListener() {
            @Override
            public void onDisplayAdded(int displayId) {
            }

            @Override
            public void onDisplayRemoved(int displayId) {
            }

            @Override
            public void onDisplayChanged(int displayId) {
                Display d = getCurrentDisplay();
                if (d == null || d.getDisplayId() == displayId) {
                    pushDisplayRotation();
                }
            }
        };
        displayManager.registerDisplayListener(displayListener, new Handler(Looper.getMainLooper()));
    }

    private void unregisterDisplayRotationListener() {
        if (displayManager != null && displayListener != null) {
            try {
                displayManager.unregisterDisplayListener(displayListener);
            } catch (Exception ignored) {
            }
            displayListener = null;
        }
    }

    @SuppressWarnings("deprecation")
    private Display getCurrentDisplay() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                Display d = getDisplay();
                if (d != null) {
                    return d;
                }
            } catch (UnsupportedOperationException ignored) {
            }
        }
        WindowManager wm = getWindowManager();
        return wm != null ? wm.getDefaultDisplay() : null;
    }

    private void pushDisplayRotation() {
        Display d = getCurrentDisplay();
        int rot = (d != null) ? d.getRotation() : Surface.ROTATION_90;
        try {
            nativeSetDisplayRotation(rot);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    @SuppressWarnings("deprecation")
    private void applyImmersiveMode() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            View decorView = getWindow().getDecorView();
            decorView.setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_FULLSCREEN);
        }
    }

    private void scheduleOverlayControls() {
        final View decorView = getWindow().getDecorView();
        decorView.post(this::showOverlayControls);
    }

    private Button makeOverlayButton(int textResId) {
        Button btn = new Button(this);
        btn.setText(textResId);
        btn.setTextColor(Color.WHITE);
        btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        btn.setAllCaps(false);
        btn.setFocusable(false);
        btn.setFocusableInTouchMode(false);

        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xCC182436);
        bg.setCornerRadius(dpToPx(8));
        bg.setStroke(dpToPx(1), 0xE656B6F7);
        btn.setBackground(bg);

        int padH = dpToPx(12);
        int padV = dpToPx(6);
        btn.setPadding(padH, padV, padH, padV);
        btn.setMinimumHeight(0);
        btn.setMinimumWidth(0);
        return btn;
    }

    private void showOverlayControls() {
        if (isFinishing() || isDestroyed()) {
            return;
        }
        View decorView = getWindow().getDecorView();
        if (decorView.getWindowToken() == null) {
            decorView.post(this::showOverlayControls);
            return;
        }
        if (shareOverlayPopup != null && shareOverlayPopup.isShowing()) {
            return;
        }

        // NativeActivity calls getWindow().takeSurface(this), so Views inside DecorView
        // are not drawn; a non-focusable PopupWindow renders reliably on top.
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);

        boolean showRecenter = true;
        try {
            showRecenter = nativeShouldShowRecenterButton();
        } catch (UnsatisfiedLinkError ignored) {
        }

        if (showRecenter) {
            Button recenterButton = makeOverlayButton(R.string.recenter_gyro);
            recenterButton.setOnClickListener(v -> recenterGyro());
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.setMarginEnd(dpToPx(8));
            row.addView(recenterButton, lp);
        }

        Button shareButton = makeOverlayButton(R.string.share_log);
        shareButton.setOnClickListener(v -> shareLogFile());
        shareButton.setOnLongClickListener(v -> {
            recenterGyro();
            return true;
        });
        row.addView(shareButton);

        PopupWindow popup = new PopupWindow(
                row,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                false);
        popup.setTouchable(true);
        popup.setOutsideTouchable(false);
        popup.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        popup.setElevation(dpToPx(4));

        int margin = dpToPx(16);
        popup.showAtLocation(decorView, Gravity.TOP | Gravity.END, margin, margin);
        shareOverlayPopup = popup;
    }

    private void recenterGyro() {
        try {
            nativeRecenterMotion();
        } catch (UnsatisfiedLinkError ignored) {
        }
        Toast.makeText(this, "Gyro recentered", Toast.LENGTH_SHORT).show();
    }

    private void shareLogFile() {
        try {
            nativeFlushLog();
        } catch (UnsatisfiedLinkError ignored) {
        }

        File logFile = null;
        try {
            String nativePath = nativeGetLogPath();
            if (nativePath != null && !nativePath.isEmpty()) {
                logFile = new File(nativePath);
            }
        } catch (UnsatisfiedLinkError ignored) {
        }

        if (logFile == null) {
            File extDir = getExternalFilesDir(null);
            if (extDir != null) {
                logFile = new File(extDir, LOG_FILE_NAME);
            }
        }

        if (logFile == null || !logFile.exists() || logFile.length() == 0) {
            Toast.makeText(this, "Log file not available yet", Toast.LENGTH_SHORT).show();
            return;
        }

        try {
            Uri uri = FileProvider.getUriForFile(
                    this, getPackageName() + ".fileprovider", logFile);
            Intent sendIntent = new Intent(Intent.ACTION_SEND);
            sendIntent.setType("text/plain");
            sendIntent.putExtra(Intent.EXTRA_STREAM, uri);
            sendIntent.putExtra(Intent.EXTRA_SUBJECT, "Gravity Rush Log");
            sendIntent.putExtra(Intent.EXTRA_TEXT, "Gravity Rush diagnostic log");
            sendIntent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivity(Intent.createChooser(sendIntent, getString(R.string.share_log)));
        } catch (IllegalArgumentException | ActivityNotFoundException e) {
            Toast.makeText(this, "Unable to share log: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    // ---------------------------------------------------------------- FPS overlay
    private boolean fpsOverlayWanted() {
        return getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).getBoolean(LauncherActivity.P_FPS, false);
    }

    private void setFpsOverlayWanted(boolean on) {
        getSharedPreferences(LauncherActivity.PREFS, MODE_PRIVATE).edit().putBoolean(LauncherActivity.P_FPS, on).apply();
        updateFpsOverlay();
    }

    private void updateFpsOverlay() {
        fpsHandler.removeCallbacksAndMessages(null);
        if (!fpsOverlayWanted()) {
            if (fpsPopup != null) {
                try { fpsPopup.dismiss(); } catch (IllegalArgumentException ignored) { }
                fpsPopup = null;
            }
            return;
        }
        final View decorView = getWindow().getDecorView();
        if (decorView.getWindowToken() == null) {
            fpsHandler.postDelayed(this::updateFpsOverlay, 200);
            return;
        }
        if (fpsPopup == null) {
            fpsText = new TextView(this);
            fpsText.setTextColor(Color.WHITE);
            fpsText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
            fpsText.setTypeface(android.graphics.Typeface.MONOSPACE);
            fpsText.setBackgroundColor(0x99000000);
            fpsText.setPadding(dpToPx(8), dpToPx(2), dpToPx(8), dpToPx(2));
            fpsText.setText("-- fps");
            fpsPopup = new PopupWindow(fpsText, ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, false);
            fpsPopup.setTouchable(false);
            fpsPopup.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            fpsPopup.showAtLocation(decorView, Gravity.TOP | Gravity.START, dpToPx(16), dpToPx(16));
            fpsLastCount = safePresentCount();
            fpsLastMs = SystemClock.elapsedRealtime();
        }
        fpsHandler.postDelayed(this::tickFps, 500);
    }

    private long safePresentCount() {
        try {
            return nativeGetPresentCount();
        } catch (UnsatisfiedLinkError e) {
            return 0;
        }
    }

    private void tickFps() {
        if (fpsPopup == null || fpsText == null) {
            return;
        }
        long now = SystemClock.elapsedRealtime();
        long c = safePresentCount();
        long dt = Math.max(1, now - fpsLastMs);
        double fps = (c - fpsLastCount) * 1000.0 / dt;
        fpsLastCount = c;
        fpsLastMs = now;
        fpsText.setText(String.format(java.util.Locale.US, "%.1f fps  %.1f ms", fps, fps > 0.5 ? 1000.0 / fps : 0.0));
        fpsHandler.postDelayed(this::tickFps, 500);
    }

    // ---------------------------------------------------------------- game menu (back long-press) and exit
    /** Called from native code (any thread) when Back is held. */
    public void showGameMenu() {
        runOnUiThread(this::showGameMenuUi);
    }

    private void showGameMenuUi() {
        if (isFinishing() || isDestroyed() || (menuDialog != null && menuDialog.isShowing())) {
            return;
        }
        final boolean fps = fpsOverlayWanted();
        String[] items = {
                getString(R.string.menu_resume),
                getString(fps ? R.string.menu_fps_off : R.string.menu_fps_on),
                getString(R.string.recenter_gyro),
                getString(R.string.share_log),
                getString(R.string.menu_settings),
                getString(R.string.menu_quit)
        };
        menuDialog = new AlertDialog.Builder(this)
                .setTitle(R.string.app_name)
                .setItems(items, (d, which) -> {
                    switch (which) {
                        case 1: setFpsOverlayWanted(!fps); break;
                        case 2: recenterGyro(); break;
                        case 3: shareLogFile(); break;
                        case 4: openSettings(); break;
                        case 5: confirmQuit(); break;
                        default: break;
                    }
                })
                .setOnDismissListener(d -> applyImmersiveMode())
                .create();
        menuDialog.show();
    }

    private void confirmQuit() {
        new AlertDialog.Builder(this)
                .setTitle(R.string.menu_quit)
                .setMessage(R.string.menu_quit_confirm)
                .setPositiveButton(R.string.menu_quit, (d, w) -> quitGame(false))
                .setNegativeButton(R.string.menu_cancel, null)
                .setOnDismissListener(d -> applyImmersiveMode())
                .show();
    }

    private void openSettings() {
        new AlertDialog.Builder(this)
                .setTitle(R.string.menu_settings)
                .setMessage(R.string.menu_settings_confirm)
                .setPositiveButton(R.string.menu_settings, (d, w) -> quitGame(true))
                .setNegativeButton(R.string.menu_cancel, null)
                .setOnDismissListener(d -> applyImmersiveMode())
                .show();
    }

    /** Ends the game process (the guest threads cannot be unwound). Optionally returns to the settings screen. */
    private void quitGame(boolean toSettings) {
        try {
            nativeFlushLog();
        } catch (UnsatisfiedLinkError ignored) {
        }
        if (toSettings) {
            Intent i = new Intent(this, LauncherActivity.class);
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            i.putExtra(LauncherActivity.EXTRA_SHOW_SETTINGS, true);
            startActivity(i);
        } else {
            finishAndRemoveTask();
        }
        new Handler(Looper.getMainLooper()).postDelayed(() -> Process.killProcess(Process.myPid()), 350);
    }

    private int dpToPx(int dp) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, dp, getResources().getDisplayMetrics()));
    }
}
