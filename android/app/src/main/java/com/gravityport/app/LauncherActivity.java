package com.gravityport.app;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;

import java.io.File;
import java.io.FileWriter;
import java.io.IOException;
import java.util.Locale;

/**
 * Launcher + settings screen ("Gravity Rush"). Settings live in SharedPreferences and are written to
 * <files>/gr_settings.txt (KEY=VALUE, read by the native layer at start-up; gr_env.txt still wins).
 * Play starts Game30Activity (30 fps, libgravityport.so) or Game60Activity (60 fps patch set, libgravityport60.so),
 * both in the ":game" process.
 */
public class LauncherActivity extends Activity {
    static final String PREFS = "gr_settings";
    static final String P_FPS = "fps_overlay";
    static final String P_RATE = "framerate";
    static final String P_SCALE = "scale";
    static final String P_STICK = "stick_x100";
    static final String P_PS4 = "ps4_controls";
    static final String P_PERF = "verbose_perf";
    static final String P_SKIP = "skip_launcher";
    static final String EXTRA_SHOW_SETTINGS = "show_settings";

    private static final float[] SCALES = {0.75f, 1.0f, 1.5f, 2.0f, 3.0f};
    private static final String[] SCALE_NAMES = {
            "0.75x  (720 x 408)", "1x  (960 x 544, Vita native)", "1.5x  (1440 x 816)", "2x  (1920 x 1088, default)", "3x  (2880 x 1632)"};

    private SharedPreferences prefs;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        boolean forceSettings = getIntent() != null && getIntent().getBooleanExtra(EXTRA_SHOW_SETTINGS, false);
        if (prefs.getBoolean(P_SKIP, false) && !forceSettings) {
            writeSettingsFile();
            startGame();
            return;
        }
        buildUi();
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private TextView label(String text, int sp, int color) {
        TextView t = new TextView(this);
        t.setText(text);
        t.setTextColor(color);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        return t;
    }

    private void buildUi() {
        final int fg = Color.WHITE, dim = 0xFFA0AEC0;
        ScrollView sv = new ScrollView(this);
        sv.setBackgroundColor(0xFF101820);
        sv.setFillViewport(true);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(24), dp(24), dp(24), dp(24));
        sv.addView(col, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        col.addView(label("Gravity Rush", 28, fg));
        TextView sub = label("Settings take effect the next time the game starts.", 13, dim);
        sub.setPadding(0, 0, 0, dp(12));
        col.addView(sub);

        Button play = new Button(this);
        play.setText("Play");
        play.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20);
        play.setAllCaps(false);
        play.setOnClickListener(v -> {
            writeSettingsFile();
            startGame();
        });
        col.addView(play, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(64)));

        // --- frame rate
        col.addView(section("Frame rate"));
        RadioGroup rate = new RadioGroup(this);
        rate.setOrientation(RadioGroup.HORIZONTAL);
        RadioButton r30 = radio("30 fps (stock)", 30);
        RadioButton r60 = radio("60 fps (patched game code)", 60);
        rate.addView(r30);
        rate.addView(r60);
        rate.check(prefs.getInt(P_RATE, 30) == 60 ? r60.getId() : r30.getId());
        rate.setOnCheckedChangeListener((g, id) -> prefs.edit().putInt(P_RATE, id == r60.getId() ? 60 : 30).apply());
        col.addView(rate);

        // --- resolution
        col.addView(section("Internal resolution"));
        RadioGroup res = new RadioGroup(this);
        res.setOrientation(RadioGroup.VERTICAL);
        float cur = prefs.getFloat(P_SCALE, 2.0f);
        final int[] ids = new int[SCALES.length];
        for (int i = 0; i < SCALES.length; i++) {
            RadioButton rb = radio(SCALE_NAMES[i], i);
            ids[i] = rb.getId();
            res.addView(rb);
            if (Math.abs(SCALES[i] - cur) < 0.01f) {
                res.check(rb.getId());
            }
        }
        res.setOnCheckedChangeListener((g, id) -> {
            for (int i = 0; i < ids.length; i++) {
                if (ids[i] == id) {
                    prefs.edit().putFloat(P_SCALE, SCALES[i]).apply();
                }
            }
        });
        col.addView(res);

        // --- controls
        col.addView(section("Controls"));
        col.addView(toggle("PS4-style triggers: L2 + R2 = Gravity Slide, R2 = dodge swipe (no touch needed)", P_PS4, true));
        final TextView stickLabel = label("", 14, fg);
        SeekBar stick = new SeekBar(this);
        stick.setMax(100);   // 1.00x .. 2.00x
        int sv100 = prefs.getInt(P_STICK, 140);
        stick.setProgress(Math.max(0, Math.min(100, sv100 - 100)));
        stickLabel.setText(String.format(Locale.US, "Left stick multiplier: %.2fx", stick.getProgress() / 100f + 1f));
        stick.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int p, boolean user) {
                stickLabel.setText(String.format(Locale.US, "Left stick multiplier: %.2fx", p / 100f + 1f));
                prefs.edit().putInt(P_STICK, 100 + p).apply();
            }

            @Override
            public void onStartTrackingTouch(SeekBar s) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar s) {
            }
        });
        stickLabel.setPadding(0, dp(8), 0, 0);
        col.addView(stickLabel);
        col.addView(stick);

        // --- misc
        col.addView(section("Other"));
        col.addView(toggle("FPS overlay", P_FPS, false));
        col.addView(toggle("Verbose performance log (GPU profile, bigger log)", P_PERF, false));
        col.addView(toggle("Skip this screen next time (hold Back in the game, then Settings, to come back)", P_SKIP, false));

        TextView help = label("In game: hold Back for the menu (resume, FPS overlay, recenter gyro, share log, settings, quit). "
                + "Shoulders: L1/R1 = Vita L/R (R1 = float). Game data and support files must be copied to the app's files folder (see the tester guide).", 12, dim);
        help.setPadding(0, dp(16), 0, 0);
        col.addView(help);

        setContentView(sv);
    }

    private int nextId = 1000;

    private RadioButton radio(String text, int tag) {
        RadioButton r = new RadioButton(this);
        r.setText(text);
        r.setTextColor(Color.WHITE);
        r.setId(nextId++);
        r.setPadding(dp(4), dp(6), dp(16), dp(6));
        return r;
    }

    private TextView section(String name) {
        TextView t = label(name.toUpperCase(Locale.ROOT), 12, 0xFF56B6F7);
        t.setPadding(0, dp(20), 0, dp(4));
        return t;
    }

    private Switch toggle(String text, final String key, boolean def) {
        Switch s = new Switch(this);
        s.setText(text);
        s.setTextColor(Color.WHITE);
        s.setChecked(prefs.getBoolean(key, def));
        s.setPadding(0, dp(8), 0, dp(8));
        s.setOnCheckedChangeListener((CompoundButton v, boolean on) -> prefs.edit().putBoolean(key, on).apply());
        return s;
    }

    private void writeSettingsFile() {
        File dir = getExternalFilesDir(null);
        if (dir == null) {
            return;
        }
        StringBuilder sb = new StringBuilder("# written by the launcher settings screen; gr_env.txt overrides these\n");
        sb.append(String.format(Locale.US, "GR_SCALE=%.2f\n", prefs.getFloat(P_SCALE, 2.0f)));
        sb.append(String.format(Locale.US, "GR_STICK_MULT=%.2f\n", prefs.getInt(P_STICK, 140) / 100f));
        sb.append("GR_PS4_CONTROLS=").append(prefs.getBoolean(P_PS4, true) ? 1 : 0).append('\n');
        sb.append("GR_FRAMERATE=").append(prefs.getInt(P_RATE, 30)).append('\n');
        if (prefs.getBoolean(P_PERF, false)) {
            sb.append("GXM_PROFILE=1\n");
        }
        try (FileWriter w = new FileWriter(new File(dir, "gr_settings.txt"))) {
            w.write(sb.toString());
        } catch (IOException ignored) {
        }
    }

    private void startGame() {
        Class<?> cls = prefs.getInt(P_RATE, 30) == 60 ? Game60Activity.class : Game30Activity.class;
        Intent i = new Intent(this, cls);
        i.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP);
        startActivity(i);
        finish();
    }
}
