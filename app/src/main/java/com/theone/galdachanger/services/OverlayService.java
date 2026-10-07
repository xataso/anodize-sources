package com.theone.galdachanger.services;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Intent;
import android.content.res.Configuration;
import android.graphics.PixelFormat;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.CornerPathEffect;
import android.graphics.Paint;
import android.graphics.Path;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.FileObserver;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.LayoutInflater;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.SeekBar;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;

import androidx.core.app.NotificationCompat;

import com.theone.galdachanger.R;
import com.theone.galdachanger.utils.RootEngine;
import com.theone.galdachanger.utils.EspEngine;
import com.theone.galdachanger.utils.EspFrame;
import com.theone.galdachanger.utils.SkinConfig;
import com.theone.galdachanger.utils.ClientSkins;

import java.util.ArrayList;
import java.util.ArrayDeque;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;

public class OverlayService extends Service {
    private static final String CHANNEL_ID = "galda_engine";
    private static final int NOTIF_ID = 1;
    private static final String TARGET_PACKAGE = "com.axlebolt.standoff2";

    private final RootEngine engine = new RootEngine();
    private final EspEngine espEngine = new EspEngine();
    private final Handler ui = new Handler(Looper.getMainLooper());

    private WindowManager windowManager;
    private View overlayView;
    private EspView espView;
    private CheckBox espBoxes, espSkeleton, espChams, espTracers, espSteps;
    private CheckBox aimEnabled, aimRandom, sprayEnabled;
    private SeekBar aimRadius, aimSmooth, sprayStrength;
    private Spinner aimBone;
    private final Runnable featureLease = new Runnable() {
        @Override public void run() {
            if (overlayView == null || !featuresActive()) return;
            if (!saveFeatures()) { setStatus("Не удалось обновить настройки"); resetEsp(); return; }
            ui.postDelayed(this,500);
        }
    };
    private boolean espResetting;
    private WindowManager.LayoutParams params;
    private Spinner spinnerWeapon;
    private Spinner spinnerFromWeapon;
    private Spinner spinnerFrom;
    private Spinner spinnerSkin;
    private EditText editSearch;
    private Button btnApply;
    private Button btnCfgRun;
    private CheckBox strict;
    private CheckBox onlyOwned;
    private TextView status;
    private SeekBar seekVmFov;
    private SeekBar seekVmCam;
    private SeekBar seekVmX, seekVmY, seekVmZ;
    private TextView txtVmX, txtVmY, txtVmZ;
    private TextView txtVmFov;
    private TextView txtVmCam;
    // One injection per game session. After that the payload polls its cfg, so the
    // slider only rewrites a file and nothing is injected again.
    private boolean vmInjected;

    // Optional context displayed above the operation log.
    private String hint = "";

    /**
     * The last few engine lines, not just the newest one. A tester who cannot read
     * logcat sends a photo of his screen, and the line that says which mappings the
     * write landed in is printed one line before the final "wrote ... once" - a panel
     * showing only the newest line throws away the only diagnosis we get back.
     */
    private static final int STATUS_LINES = 4;
    private final ArrayDeque<String> recent = new ArrayDeque<>();

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        startForegroundWithNotification();
        addOverlay();
    }

    private void addOverlay() {
        try { ClientSkins.load(this); } catch (Exception e) { android.util.Log.e("ANODIZE", "client skin catalog", e); }
        windowManager = (WindowManager) getSystemService(WINDOW_SERVICE);
        addEspOverlay();
        overlayView = LayoutInflater.from(new android.view.ContextThemeWrapper(this,
                R.style.Theme_GaldaChanger)).inflate(R.layout.overlay_menu, null);

        WindowManager.LayoutParams params = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.WRAP_CONTENT,
                WindowManager.LayoutParams.WRAP_CONTENT,
                Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                        ? WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY
                        : WindowManager.LayoutParams.TYPE_PHONE,
                // NOT_TOUCH_MODAL is implied while NOT_FOCUSABLE is set and it is not
                // implied once the search box takes focus, so it has to be spelled
                // out - without it a focused overlay swallows every touch meant for
                // the game behind it.
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
                PixelFormat.TRANSLUCENT);
        params.gravity = Gravity.TOP | Gravity.START;
        params.width = dp(48);
        params.x = dp(12);
        params.y = dp(12);
        params.softInputMode = WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE;
        this.params = params;
        overlayView.addOnLayoutChangeListener((v, left, top, right, bottom,
                oldLeft, oldTop, oldRight, oldBottom) -> keepOnScreen());
        windowManager.addView(overlayView, params);

        spinnerWeapon = overlayView.findViewById(R.id.spinnerWeapon);
        spinnerFromWeapon = overlayView.findViewById(R.id.spinnerFromWeapon);
        spinnerFrom = overlayView.findViewById(R.id.spinnerFrom);
        spinnerSkin = overlayView.findViewById(R.id.spinnerSkin);
        editSearch = overlayView.findViewById(R.id.editSearch);
        btnApply = overlayView.findViewById(R.id.btnApplyOverlay);
        strict = overlayView.findViewById(R.id.checkStrict);
        onlyOwned = overlayView.findViewById(R.id.checkOwned);
        espBoxes = overlayView.findViewById(R.id.checkEspBoxes);
        espSkeleton = overlayView.findViewById(R.id.checkEspSkeleton);
        espChams = overlayView.findViewById(R.id.checkEspChams);
        espTracers = overlayView.findViewById(R.id.checkEspTracers);
        espSteps = overlayView.findViewById(R.id.checkEspSteps);
        status = overlayView.findViewById(R.id.txtStatus);

        wireSearch();

        spinnerWeapon.setAdapter(adapter(ClientSkins.weapons()));
        spinnerWeapon.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override
            public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                loadSkinsFor((String) parent.getItemAtPosition(position));
            }

            @Override
            public void onNothingSelected(AdapterView<?> parent) {
            }
        });

        spinnerFromWeapon.setAdapter(adapter(ClientSkins.weapons()));
        spinnerFromWeapon.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override
            public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                // No search box on the source: one weapon's list is short, and what he
                // is looking for there is something he already owns rather than a name
                // out of two thousand.
                reloadSourceSkins();
            }

            @Override
            public void onNothingSelected(AdapterView<?> parent) {
            }
        });
        onlyOwned.setVisibility(View.GONE);
        strict.setVisibility(View.GONE);
        spinnerFrom.setVisibility(View.GONE);
        espBoxes.setOnCheckedChangeListener((box, on) -> updateEsp());
        espSkeleton.setOnCheckedChangeListener((box, on) -> updateEsp());
        espChams.setOnCheckedChangeListener((box, on) -> updateEsp());
        espTracers.setOnCheckedChangeListener((box, on) -> updateEsp());
        espSteps.setOnCheckedChangeListener((box, on) -> updateEsp());
        overlayView.findViewById(R.id.btnGfx).setOnClickListener(v -> onProbeWorld());

        btnApply.setOnClickListener(v -> onApply());
        btnCfgRun = overlayView.findViewById(R.id.btnCfgRun);
        btnCfgRun.setOnClickListener(v -> onCfgRun());
        overlayView.findViewById(R.id.btnCfgAdd).setOnClickListener(v -> onCfgAdd());
        overlayView.findViewById(R.id.btnCfgDel).setOnClickListener(v -> onCfgDel());
        refreshCfg(SkinConfig.count(this));
        overlayView.findViewById(R.id.btnCloseOverlay).setOnClickListener(v -> stopSelf());
        wireTitle(overlayView.findViewById(R.id.txtTitle), overlayView.findViewById(R.id.panelBody));
        wireTitle(overlayView.findViewById(R.id.btnMenuBubble), overlayView.findViewById(R.id.panelBody));
        wireViewModel();
        wireAim();
        wireTabs();
        overlayView.post(this::fitPanel);
        setStatus(getString(R.string.status_idle));
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private void keepOnScreen() {
        if (overlayView == null) return;
        int x = Math.max(0, Math.min(params.x,
                getResources().getDisplayMetrics().widthPixels - overlayView.getWidth()));
        int y = Math.max(0, Math.min(params.y,
                getResources().getDisplayMetrics().heightPixels - overlayView.getHeight()));
        if (x == params.x && y == params.y) return;
        params.x = x;
        params.y = y;
        windowManager.updateViewLayout(overlayView, params);
    }

    private void wireTabs() {
        int[] tabs = {R.id.tabSkins, R.id.tabVisuals, R.id.tabAim, R.id.tabCamera};
        int[] pages = {R.id.pageSkins, R.id.pageVisuals, R.id.pageAim, R.id.pageCamera};
        for (int i = 0; i < tabs.length; i++) {
            final int selected = i;
            overlayView.findViewById(tabs[i]).setOnClickListener(v -> {
                closeSearch();
                for (int j = 0; j < tabs.length; j++) {
                    overlayView.findViewById(tabs[j]).setSelected(j == selected);
                    overlayView.findViewById(pages[j]).setVisibility(j == selected ? View.VISIBLE : View.GONE);
                }
                ((ScrollView) overlayView.findViewById(R.id.panelScroll)).scrollTo(0, 0);
            });
        }
        overlayView.findViewById(tabs[0]).setSelected(true);
    }

    private void fitPanel() {
        if (overlayView == null) return;
        int width = getResources().getDisplayMetrics().widthPixels;
        int height = getResources().getDisplayMetrics().heightPixels;
        boolean expanded = overlayView.findViewById(R.id.panelBody).getVisibility() == View.VISIBLE;
        params.width = expanded ? Math.min(dp(280), width - dp(16)) : dp(48);
        if (expanded) {
            View scroll = overlayView.findViewById(R.id.panelScroll);
            // Measure at the new width so a collapsed icon or a rotation cannot
            // leave us using the old header/footer height to size the content.
            overlayView.measure(View.MeasureSpec.makeMeasureSpec(params.width, View.MeasureSpec.EXACTLY),
                    View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
            int chrome = overlayView.getMeasuredHeight() - scroll.getMeasuredHeight();
            android.view.ViewGroup.LayoutParams layout = scroll.getLayoutParams();
            layout.height = Math.max(dp(48), Math.min(dp(260), (int) (height * .78f) - chrome));
            scroll.setLayoutParams(layout);
        }
        params.x = Math.max(0, Math.min(params.x, width - params.width));
        params.y = Math.max(0, Math.min(params.y, height - overlayView.getMeasuredHeight()));
        windowManager.updateViewLayout(overlayView, params);
    }

    @Override public void onConfigurationChanged(Configuration config) {
        super.onConfigurationChanged(config);
        if (overlayView != null) overlayView.post(this::fitPanel);
    }

    /**
     * The view model row. Both sliders only repaint their label while being dragged and
     * push to the game when the finger lifts: the payload rereads the cfg on a two second
     * clock, so a write per pixel would be thrown away anyway.
     */
    private void wireViewModel() {
        txtVmFov = overlayView.findViewById(R.id.txtVmFov);
        txtVmCam = overlayView.findViewById(R.id.txtVmCam);
        seekVmFov = overlayView.findViewById(R.id.seekVmFov);
        seekVmCam = overlayView.findViewById(R.id.seekVmCam);
        seekVmX = overlayView.findViewById(R.id.seekVmX);
        seekVmY = overlayView.findViewById(R.id.seekVmY);
        seekVmZ = overlayView.findViewById(R.id.seekVmZ);
        txtVmX = overlayView.findViewById(R.id.txtVmX);
        txtVmY = overlayView.findViewById(R.id.txtVmY);
        txtVmZ = overlayView.findViewById(R.id.txtVmZ);
        CheckBox allowInjection = overlayView.findViewById(R.id.checkAllowInjection);
        seekVmFov.setEnabled(false);
        seekVmCam.setEnabled(false);
        seekVmX.setEnabled(false); seekVmY.setEnabled(false); seekVmZ.setEnabled(false);
        overlayView.findViewById(R.id.btnVmOn).setEnabled(false);
        allowInjection.setOnCheckedChangeListener((button, allowed) -> {
            engine.setVmInjectionAllowed(allowed);
            seekVmFov.setEnabled(allowed);
            seekVmCam.setEnabled(allowed);
            seekVmX.setEnabled(allowed); seekVmY.setEnabled(allowed); seekVmZ.setEnabled(allowed);
            overlayView.findViewById(R.id.btnVmOn).setEnabled(allowed);
            if (!allowed) setStatus("Инъекция FOV отключена.");
        });
        SeekBar.OnSeekBarChangeListener l = new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar bar, int progress, boolean fromUser) {
                renderVmLabels();
            }

            @Override
            public void onStartTrackingTouch(SeekBar bar) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar bar) {
                if (vmInjected) onVmTune(vmFov());
            }
        };
        seekVmFov.setOnSeekBarChangeListener(l);
        seekVmCam.setOnSeekBarChangeListener(l);
        seekVmX.setOnSeekBarChangeListener(l);
        seekVmY.setOnSeekBarChangeListener(l);
        seekVmZ.setOnSeekBarChangeListener(l);
        overlayView.findViewById(R.id.btnVmOn).setOnClickListener(v -> onVmOn(true));
        // Long press is the safe mode. No new button, because the panel is already full and
        // this is a switch that gets used while something is broken, not every session.
        overlayView.findViewById(R.id.btnVmOn).setOnLongClickListener(v -> {
            onVmOn(false);
            return true;
        });
        overlayView.findViewById(R.id.btnVmOff).setOnClickListener(v -> {
            seekVmX.setProgress(50); seekVmY.setProgress(50); seekVmZ.setProgress(50);
            onVmTune(0);
        });
        renderVmLabels();
    }

    /** Slider 0..80 is FOV 30..110: wider than any sane value, because nobody knows yet
     *  which end of it the weapon camera lives at. */
    private int vmFov() {
        return 30 + seekVmFov.getProgress();
    }

    /** 0 is the auto pick, so the indices start at 1 and the payload sees -1..15. */
    private int vmCam() {
        return seekVmCam.getProgress() - 1;
    }

    private void renderVmLabels() {
        txtVmFov.setText(getString(R.string.vm_fov, vmFov()));
        txtVmX.setText(getString(R.string.vm_x, seekVmX.getProgress() - 50));
        txtVmY.setText(getString(R.string.vm_y, seekVmY.getProgress() - 50));
        txtVmZ.setText(getString(R.string.vm_z, seekVmZ.getProgress() - 50));
        int cam = vmCam();
        txtVmCam.setText(cam < 0 ? getString(R.string.vm_cam_auto) : getString(R.string.vm_cam, cam));
    }

    /** Both the collapsed icon and the header support dragging and tap to toggle. */
    private void wireTitle(View handle, View body) {
        final int slop = (int) (8 * getResources().getDisplayMetrics().density);
        handle.setOnClickListener(v -> {
            boolean hide = body.getVisibility() == View.VISIBLE;
            body.setVisibility(hide ? View.GONE : View.VISIBLE);
            overlayView.findViewById(R.id.panelHeader).setVisibility(hide ? View.GONE : View.VISIBLE);
            overlayView.findViewById(R.id.btnMenuBubble).setVisibility(hide ? View.VISIBLE : View.GONE);
            int padding = hide ? 0 : dp(8);
            overlayView.setPadding(padding, padding, padding, padding);
            overlayView.setBackgroundResource(hide ? 0 : R.drawable.panel_background);
            if (hide) closeSearch();
            fitPanel();
        });
        handle.setOnTouchListener(new View.OnTouchListener() {
            int startX, startY;
            float touchX, touchY;
            boolean moved;

            @Override
            public boolean onTouch(View v, MotionEvent e) {
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        startX = params.x;
                        startY = params.y;
                        touchX = e.getRawX();
                        touchY = e.getRawY();
                        moved = false;
                        return true;
                    case MotionEvent.ACTION_MOVE:
                        int dx = (int) (e.getRawX() - touchX);
                        int dy = (int) (e.getRawY() - touchY);
                        if (Math.abs(dx) > slop || Math.abs(dy) > slop) moved = true;
                        if (!moved) return true;
                        params.x = Math.max(0, Math.min(startX + dx,
                                getResources().getDisplayMetrics().widthPixels - overlayView.getWidth()));
                        params.y = Math.max(0, Math.min(startY + dy,
                                getResources().getDisplayMetrics().heightPixels - overlayView.getHeight()));
                        windowManager.updateViewLayout(overlayView, params);
                        return true;
                    case MotionEvent.ACTION_UP:
                        if (moved) return true;
                        handle.performClick();
                        return true;
                    default:
                        return false;
                }
            }
        });
    }

    private ArrayAdapter<String> adapter(List<String> items) {
        ArrayAdapter<String> a = new ArrayAdapter<>(overlayView.getContext(), R.layout.spinner_item, items);
        a.setDropDownViewResource(R.layout.spinner_item);
        return a;
    }

    /** Only the target list is filtered by the search box; the source list is never long. */
    private void loadSkinsFor(String weapon) {
        List<String> all = ClientSkins.skins(weapon);
        String q = editSearch == null ? "" : editSearch.getText().toString().trim();
        List<String> skins = filter(all, q);
        spinnerSkin.setAdapter(adapter(skins));
        spinnerSkin.setEnabled(!skins.isEmpty());
        if (all.isEmpty()) setStatus("нет id скинов для " + weapon);
        else if (skins.isEmpty()) setStatus("в " + weapon + " ничего не подходит под \"" + q + "\"");
    }

    /**
     * The ЕСТЬ list, narrowed to what the engine has already found in this account's
     * memory when the box is ticked.
     *
     * A hit in the game's memory is the only ownership signal there is - the catalog in
     * the APK holds every skin in the game, so the full list says nothing about what he
     * bought. When the weapon has no proven skin yet the full list stays: an empty
     * spinner looks like a broken app, and the note only builds up as swaps land.
     */
    private void reloadSourceSkins() {
        spinnerFrom.setAdapter(adapter(Collections.singletonList("Default")));
    }

    /** Case-insensitive substring, so "cata" finds Catalyst and Catalyst ST. */
    private static List<String> filter(List<String> names, String query) {
        if (query.isEmpty()) return names;
        String needle = query.toLowerCase(Locale.ROOT);
        List<String> out = new ArrayList<>();
        for (String n : names) {
            if (n.toLowerCase(Locale.ROOT).contains(needle)) out.add(n);
        }
        return out;
    }

    /**
     * A window carrying FLAG_NOT_FOCUSABLE gets no key events at all, so an EditText
     * inside this overlay stays empty however long you type. Focus is taken only
     * while the search box is in use and handed straight back, because a permanently
     * focusable overlay steals the back button and the keyboard from the game.
     */
    private void wireSearch() {
        editSearch.setOnClickListener(v -> {
            focusable(true);
            editSearch.requestFocus();
            InputMethodManager imm = getSystemService(InputMethodManager.class);
            if (imm != null) imm.showSoftInput(editSearch, InputMethodManager.SHOW_IMPLICIT);
        });
        editSearch.setOnEditorActionListener((v, actionId, event) -> {
            if (actionId == EditorInfo.IME_ACTION_SEARCH || actionId == EditorInfo.IME_ACTION_DONE) {
                closeSearch();
                return true;
            }
            return false;
        });
        editSearch.addTextChangedListener(new TextWatcher() {
            @Override
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {
            }

            @Override
            public void onTextChanged(CharSequence s, int start, int before, int count) {
            }

            @Override
            public void afterTextChanged(Editable s) {
                Object weapon = spinnerWeapon.getSelectedItem();
                if (weapon != null) loadSkinsFor((String) weapon);
            }
        });
    }

    private void closeSearch() {
        InputMethodManager imm = getSystemService(InputMethodManager.class);
        if (imm != null) imm.hideSoftInputFromWindow(editSearch.getWindowToken(), 0);
        editSearch.clearFocus();
        focusable(false);
    }

    private void focusable(boolean on) {
        if (on) params.flags &= ~WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE;
        else params.flags |= WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE;
        windowManager.updateViewLayout(overlayView, params);
    }

    private void addEspOverlay() {
        espView = new EspView(new File(getFilesDir(), "anodize_esp.bin"));
        WindowManager.LayoutParams p = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.MATCH_PARENT,
                Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                        ? WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY
                        : WindowManager.LayoutParams.TYPE_PHONE,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE
                        | WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED
                        | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN
                        | WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS
                        | WindowManager.LayoutParams.FLAG_FULLSCREEN,
                PixelFormat.TRANSLUCENT);
        p.gravity = Gravity.TOP | Gravity.START;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
            p.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P)
            p.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        windowManager.addView(espView, p);
    }

    private int espFlags() {
        return (espBoxes.isChecked() ? 1 : 0) | (espSkeleton.isChecked() ? 2 : 0)
                | (espChams.isChecked() ? 4 : 0) | (espTracers.isChecked() ? 8 : 0)
                | (espSteps.isChecked() ? 16 : 0);
    }

    private boolean featuresActive() {
        return espFlags()!=0 || (aimEnabled!=null && aimEnabled.isChecked()) ||
                (sprayEnabled!=null && sprayEnabled.isChecked());
    }

    private boolean saveFeatures() {
        return espEngine.configure(this,espFlags(),aimEnabled!=null && aimEnabled.isChecked(),
                aimRadius==null ? 3 : aimRadius.getProgress()+1,
                aimSmooth==null ? 260 : 100+aimSmooth.getProgress()*10,
                aimBone==null ? 2 : aimBone.getSelectedItemPosition(),
                aimRandom!=null && aimRandom.isChecked(), sprayEnabled!=null && sprayEnabled.isChecked(),
                sprayStrength==null ? 70 : sprayStrength.getProgress());
    }

    private void wireAim() {
        aimEnabled=overlayView.findViewById(R.id.checkAim);
        aimRadius=overlayView.findViewById(R.id.seekAimRadius);
        aimSmooth=overlayView.findViewById(R.id.seekAimSmooth);
        aimBone=overlayView.findViewById(R.id.spinnerAimBone);
        aimRandom=overlayView.findViewById(R.id.checkAimRandom);
        sprayEnabled=overlayView.findViewById(R.id.checkSpray);
        sprayStrength=overlayView.findViewById(R.id.seekSprayStrength);
        aimBone.setAdapter(adapter(java.util.Arrays.asList(getResources().getStringArray(R.array.aim_bones))));
        aimBone.setSelection(2);
        aimBone.setOnItemSelectedListener(new android.widget.AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(android.widget.AdapterView<?> parent, View view, int position, long id) { updateEsp(); }
            @Override public void onNothingSelected(android.widget.AdapterView<?> parent) { }
        });
        aimRandom.setOnCheckedChangeListener((button,on)-> { aimBone.setEnabled(!on); updateEsp(); });
        sprayEnabled.setOnCheckedChangeListener((button,on)-> { renderAimLabels(); updateEsp(); });
        aimEnabled.setOnCheckedChangeListener((button,on)->updateEsp());
        SeekBar.OnSeekBarChangeListener listener=new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar,int progress,boolean fromUser) { renderAimLabels(); }
            @Override public void onStartTrackingTouch(SeekBar bar) { }
            @Override public void onStopTrackingTouch(SeekBar bar) { updateEsp(); }
        };
        aimRadius.setOnSeekBarChangeListener(listener);
        aimSmooth.setOnSeekBarChangeListener(listener);
        sprayStrength.setOnSeekBarChangeListener(listener);
        renderAimLabels();
    }

    private void renderAimLabels() {
        String radius=getString(R.string.aim_radius_value,aimRadius.getProgress()+1);
        String smooth=getString(R.string.aim_smooth_value,100+aimSmooth.getProgress()*10);
        ((TextView)overlayView.findViewById(R.id.txtAimRadius)).setText(radius);
        ((TextView)overlayView.findViewById(R.id.txtAimSmooth)).setText(smooth);
        aimRadius.setContentDescription(radius); aimSmooth.setContentDescription(smooth);
        String spray=getString(R.string.spray_strength_value,sprayStrength.getProgress());
        ((TextView)overlayView.findViewById(R.id.txtSprayStrength)).setText(spray);
        sprayStrength.setContentDescription(spray);
        sprayStrength.setEnabled(sprayEnabled.isChecked());
    }

    private void resetEsp() {
        espResetting = true;
        espBoxes.setChecked(false); espSkeleton.setChecked(false); espChams.setChecked(false);
        espTracers.setChecked(false); espSteps.setChecked(false);
        if (aimEnabled!=null) aimEnabled.setChecked(false);
        if (sprayEnabled!=null) sprayEnabled.setChecked(false);
        ui.removeCallbacks(featureLease);
        espResetting = false;
        espEngine.configure(this, 0);
        espEngine.stop();
        espView.setOptions(0);
    }

    private void updateEsp() {
        if (espView == null || espResetting) return;
        int flags = espFlags();
        if (!saveFeatures()) { setStatus("Не удалось сохранить настройки"); resetEsp(); return; }
        espView.setOptions(flags);
        ui.removeCallbacks(featureLease);
        if (!featuresActive()) {
            espEngine.stop();
            boolean idle = !espEngine.isRunning();
            espBoxes.setEnabled(idle); espSkeleton.setEnabled(idle); espChams.setEnabled(idle);
            espTracers.setEnabled(idle); espSteps.setEnabled(idle);
            aimEnabled.setEnabled(idle);
            sprayEnabled.setEnabled(idle);
            return;
        }
        ui.postDelayed(featureLease,500);
        if (!espEngine.isRunning()) startEspWorker();
    }

    private void startEspWorker() {
        espEngine.start(this, TARGET_PACKAGE, new RootEngine.Listener() {
            @Override public void onLine(String line) {
                ui.post(() -> { if (espView != null && featuresActive()) setStatus(line); });
            }
            @Override public void onExit(int code) {
                ui.post(() -> {
                    if (espView == null) return;
                    boolean unexpected = featuresActive();
                    resetEsp();
                    espBoxes.setEnabled(true); espSkeleton.setEnabled(true); espChams.setEnabled(true);
                    espTracers.setEnabled(true); espSteps.setEnabled(true);
                    aimEnabled.setEnabled(true);
                    sprayEnabled.setEnabled(true);
                    if (unexpected) setStatus("ESP: движок остановлен, код " + code);
                });
            }
        });
    }

    private final class EspView extends View {
        private final File file;
        private final Object frameLock = new Object();
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint hud = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path chamsPath = new Path();
        private EspFrame frame = new EspFrame(), nextFrame = new EspFrame();
        private final ByteBuffer input = ByteBuffer.allocateDirect(EspFrame.MAX_BYTES);
        private final float[] lines = new float[EspFrame.MAX_SEGMENTS * 4];
        private volatile int flags;
        private volatile Handler reader;
        private HandlerThread readThread;
        private FileObserver observer;
        private final Runnable readLatest = this::readLatest;
        private final Runnable expire = () -> {
            synchronized (frameLock) {
                if (SystemClock.elapsedRealtime() - frame.timestamp > 250) frame.count = 0;
            }
            postInvalidateOnAnimation();
        };

        EspView(File file) {
            super(OverlayService.this);
            this.file = file;
            paint.setColor(Color.WHITE);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeJoin(Paint.Join.MITER);
            setBackgroundColor(Color.TRANSPARENT);
        }

        @Override protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            readThread = new HandlerThread("esp-frames");
            readThread.start();
            reader = new Handler(readThread.getLooper());
            // The worker atomically renames each completed frame into this directory.
            // Wake on that event instead of polling the UI thread every 33 ms.
            observer = new FileObserver(file.getParent(), FileObserver.MOVED_TO | FileObserver.DELETE) {
                @Override public void onEvent(int event, String path) {
                    if (file.getName().equals(path)) queueFrame();
                }
            };
            observer.startWatching();
            queueFrame();
        }

        @Override protected void onDetachedFromWindow() {
            observer.stopWatching();
            Handler handler = reader;
            reader = null;
            if (handler != null) handler.removeCallbacksAndMessages(null);
            readThread.quitSafely();
            super.onDetachedFromWindow();
        }

        private synchronized void queueFrame() {
            Handler handler = reader;
            if (handler == null || flags == 0) return;
            handler.removeCallbacks(readLatest);
            handler.post(readLatest);
        }

        void setOptions(int options) {
            flags = options;
            if (options == 0) {
                Handler handler = reader;
                if (handler != null) {
                    handler.removeCallbacks(readLatest);
                    handler.removeCallbacks(expire);
                }
                synchronized (frameLock) { frame.count = 0; }
            } else queueFrame();
            invalidate();
        }

        private void readLatest() {
            if (flags == 0 || reader == null) return;
            EspFrame target = nextFrame;
            target.count = 0;
            try (FileInputStream stream = new FileInputStream(file)) {
                java.nio.channels.FileChannel channel = stream.getChannel();
                long length = channel.size();
                if (length >= EspFrame.HEADER && length <= EspFrame.MAX_BYTES) {
                    input.clear();
                    input.limit((int) length);
                    while (input.hasRemaining() && channel.read(input) > 0) { }
                    if (!input.hasRemaining()) {
                        input.flip();
                        target.decode(input, SystemClock.elapsedRealtime());
                    }
                }
            } catch (IOException ignored) { target.count = 0; }
            Handler handler = reader;
            if (handler == null || flags == 0) return;
            // Only the swap/draw share this lock. File I/O and decoding stay outside it.
            synchronized (frameLock) {
                nextFrame = frame;
                frame = target;
            }
            handler.removeCallbacks(expire);
            if (target.count != 0) handler.postDelayed(expire,
                    Math.max(1, 251 - (SystemClock.elapsedRealtime() - target.timestamp)));
            postInvalidateOnAnimation();
        }

        @Override protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            synchronized (frameLock) {
                if (SystemClock.elapsedRealtime() - frame.timestamp > 250) return;
                float w = getWidth(), h = getHeight();
                float stroke = Math.max(1f, Math.min(2f, getResources().getDisplayMetrics().density * .7f));
                // Round every chams polygon corner: the box-body fallback rig stops
                // reading as a lego man, resolved rigs get a softer silhouette.
                paint.setPathEffect(new CornerPathEffect(stroke * 8f));
                for (int i = 0; (flags & 4) != 0 && i < frame.count; i++) {
                    chamsPath.rewind();
                    // All body polygons share one winding: overlaps fill once.
                    for (int j = 0; j < frame.partCounts[i]; j++) {
                        int part = i * EspFrame.MAX_PARTS + j;
                        int at = part * EspFrame.MAX_POINTS * 2;
                        chamsPath.moveTo(frame.points[at] * w, frame.points[at + 1] * h);
                        for (int k = 1; k < frame.pointCounts[part]; k++)
                            chamsPath.lineTo(frame.points[at + k * 2] * w, frame.points[at + k * 2 + 1] * h);
                        chamsPath.close();
                    }
                    // Lit body + 3-stop bloomed rim: widest-faintest to crisp-core, so the
                    // edge glows with a soft gaussian-ish falloff instead of one hard halo.
                    // Fakes a glow mesh shader on the external (projected-polygon) path.
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(Color.argb(95, 80, 255, 130));
                    canvas.drawPath(chamsPath, paint);
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setStrokeJoin(Paint.Join.ROUND);
                    paint.setColor(Color.argb(30, 150, 255, 190));
                    paint.setStrokeWidth(stroke * 10f);
                    canvas.drawPath(chamsPath, paint);
                    paint.setColor(Color.argb(80, 180, 255, 210));
                    paint.setStrokeWidth(stroke * 5f);
                    canvas.drawPath(chamsPath, paint);
                    paint.setColor(Color.argb(240, 235, 255, 248));
                    paint.setStrokeWidth(stroke);
                    canvas.drawPath(chamsPath, paint);
                    paint.setStrokeJoin(Paint.Join.MITER);
                }
                paint.setPathEffect(null);
                paint.setStyle(Paint.Style.STROKE);
                for (int i = 0; (flags & 1) != 0 && i < frame.count; i++) {
                    int at = i * 4;
                    for (int pass = 0; pass < 2; pass++) {
                        paint.setColor(pass == 0 ? Color.argb(190, 0, 0, 0) : Color.WHITE);
                        paint.setStrokeWidth(pass == 0 ? stroke + 2f : stroke);
                        canvas.drawRect(frame.boxes[at] * w, frame.boxes[at+1] * h,
                                frame.boxes[at+2] * w, frame.boxes[at+3] * h, paint);
                    }
                }
                // HP bar + distance ride with the box toggle (flags&1). HP is 1..100 or
                // -1 (unreadable), distance is metres or -1 (no local feet this frame).
                float density = getResources().getDisplayMetrics().density;
                for (int i = 0; (flags & 1) != 0 && i < frame.count; i++) {
                    int at = i * 4;
                    float left = frame.boxes[at] * w, top = frame.boxes[at+1] * h;
                    float right = frame.boxes[at+2] * w, bottom = frame.boxes[at+3] * h;
                    int hp = frame.health[i];
                    if (hp > 0) {
                        float bw = Math.max(3f, density * 2.5f), bx = left - bw - density * 3f;
                        float fillTop = bottom - (bottom - top) * Math.min(1f, hp / 100f);
                        int g = Math.round(hp * 2.55f);
                        hud.setStyle(Paint.Style.FILL);
                        hud.setColor(Color.argb(160, 0, 0, 0));
                        canvas.drawRect(bx - 1, top - 1, bx + bw + 1, bottom + 1, hud);
                        hud.setColor(Color.rgb(255 - g, g, 60));
                        canvas.drawRect(bx, fillTop, bx + bw, bottom, hud);
                    }
                    if (frame.distance[i] >= 0) {
                        String text = Math.round(frame.distance[i]) + "м";
                        float tx = (left + right) * .5f, ty = bottom + density * 12f;
                        hud.setTextAlign(Paint.Align.CENTER);
                        hud.setTextSize(Math.max(10f, density * 9f));
                        hud.setStyle(Paint.Style.STROKE);
                        hud.setStrokeWidth(Math.max(2f, density * 1.5f));
                        hud.setColor(Color.argb(200, 0, 0, 0));
                        canvas.drawText(text, tx, ty, hud);
                        hud.setStyle(Paint.Style.FILL);
                        hud.setColor(Color.WHITE);
                        canvas.drawText(text, tx, ty, hud);
                    }
                }
                // Step circle (16): a ground ring under a player moving fast enough to make
                // footstep noise. The worker sets info bit0; the ring is a flat ellipse.
                for (int i = 0; (flags & 16) != 0 && i < frame.count; i++) {
                    if ((frame.info[i] & 1) == 0) continue;
                    int at = i * 4;
                    float cx = (frame.boxes[at] + frame.boxes[at+2]) * .5f * w;
                    float cy = frame.boxes[at+3] * h;
                    float rx = (frame.boxes[at+2] - frame.boxes[at]) * w * .55f, ry = rx * .35f;
                    hud.setStyle(Paint.Style.STROKE);
                    hud.setStrokeWidth(Math.max(4f, density * 5f));
                    hud.setColor(Color.argb(60, 255, 210, 70));
                    canvas.drawOval(cx - rx, cy - ry, cx + rx, cy + ry, hud);
                    hud.setStrokeWidth(Math.max(2f, density * 2f));
                    hud.setColor(Color.argb(230, 255, 210, 70));
                    canvas.drawOval(cx - rx, cy - ry, cx + rx, cy + ry, hud);
                }
                // Skeleton (2) lives in the per-player segment channel.
                for (int i = 0; (flags & 2) != 0 && i < frame.count; i++) {
                    int lineCount = frame.segmentCounts[i] * 4;
                    for (int j = 0; j < lineCount; j++)
                        lines[j] = frame.segments[i * EspFrame.MAX_SEGMENTS * 4 + j] * (j % 2 == 0 ? w : h);
                    for (int pass = 0; pass < 2 && lineCount > 0; pass++) {
                        paint.setColor(pass == 0 ? Color.argb(190, 0, 0, 0) : Color.rgb(100, 235, 255));
                        paint.setStrokeWidth(pass == 0 ? stroke + 2f : stroke);
                        canvas.drawLines(lines, 0, lineCount, paint);
                    }
                }
                // Bullet tracer (8): a muzzle→crosshair streak while firing. The worker
                // sets features bit 8 for ~150 ms after each shot, so it flashes on every
                // shot and needs no enemy in view.
                if ((flags & 8) != 0 && (frame.features & 8) != 0) {
                    float cx = w * .5f;
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setStrokeCap(Paint.Cap.ROUND);
                    // Wide faint glow -> mid -> crisp bright core, so the muzzle->crosshair
                    // streak is unmistakable during the ~150 ms flash.
                    paint.setColor(Color.argb(60, 100, 235, 255));
                    paint.setStrokeWidth(stroke * 9f);
                    canvas.drawLine(cx, h, cx, h * .5f, paint);
                    paint.setColor(Color.argb(150, 140, 245, 255));
                    paint.setStrokeWidth(stroke * 4f);
                    canvas.drawLine(cx, h, cx, h * .5f, paint);
                    paint.setColor(Color.argb(255, 220, 255, 255));
                    paint.setStrokeWidth(stroke * 1.6f);
                    canvas.drawLine(cx, h, cx, h * .5f, paint);
                    paint.setStrokeCap(Paint.Cap.BUTT);
                }
            }
        }
    }

    private boolean skinsActive;
    private final Runnable skinLease = new Runnable() {
        @Override public void run() {
            if (!skinsActive || overlayView == null) return;
            try { ClientSkins.renew(OverlayService.this, true); }
            catch (Exception e) { setStatus("Не удалось продлить настройки скинов"); stopSkins(); return; }
            ui.postDelayed(this, 1000);
        }
    };

    private void stopSkins() {
        skinsActive = false;
        ui.removeCallbacks(skinLease);
        try { ClientSkins.renew(this, false); } catch (Exception e) { android.util.Log.w("ANODIZE", "skin stop", e); }
        engine.stop();
        btnApply.setText(R.string.apply);
    }

    private void onApply() {
        if (skinsActive) { stopSkins(); setStatus("Восстанавливаю исходный вид оружия"); return; }
        if (engine.isRunning()) { setStatus("Дождись завершения другой операции"); return; }
        SkinConfig.Pair pair = currentPair();
        if (pair == null) { setStatus("Выбери оружие и нужный скин"); return; }
        runQueue(Collections.singletonList(pair));
    }

    /** The four spinners as one pair, null while any of them is still empty. */
    private SkinConfig.Pair currentPair() {
        Object ownWeapon = spinnerFromWeapon.getSelectedItem();
        Object ownSkin = spinnerFrom.getSelectedItem();
        Object wantWeapon = spinnerWeapon.getSelectedItem();
        Object wantSkin = spinnerSkin.getSelectedItem();
        if (ownWeapon == null || ownSkin == null || wantWeapon == null || wantSkin == null) {
            return null;
        }
        return new SkinConfig.Pair((String) ownWeapon, (String) ownSkin,
                (String) wantWeapon, (String) wantSkin);
    }

    private void refreshCfg(int size) {
        btnCfgRun.setText(getString(R.string.cfg_run) + " " + size);
    }

    private void onCfgAdd() {
        SkinConfig.Pair pair = currentPair();
        if (pair == null) {
            setStatus("выбери оба скина, потом жми + В КФГ");
            return;
        }
        int size = SkinConfig.add(this, pair);
        if (size < 0) {
            setStatus("не могу записать кфг");
            return;
        }
        refreshCfg(size);
        setStatus("в кфг (" + size + "): " + pair);
    }

    private void onCfgDel() {
        int size = SkinConfig.removeLast(this);
        if (size < 0) {
            setStatus("не могу записать кфг");
            return;
        }
        refreshCfg(size);
        setStatus(size == 0 ? "кфг пустой" : "убрал последнюю пару, осталось " + size);
    }

    private void onCfgRun() {
        if (engine.isRunning()) {
            onApply();  // the button that stops one swap stops the chain too
            return;
        }
        List<SkinConfig.Pair> pairs = SkinConfig.load(this);
        if (pairs.isEmpty()) {
            setStatus("кфг пустой — собери пары кнопкой + В КФГ");
            return;
        }
        runQueue(pairs);
    }

    /** All selections run together; switching weapons needs no new memory scan. */
    private void runQueue(List<SkinConfig.Pair> pairs) {
        if (engine.isRunning()) { setStatus("Дождись завершения другой операции"); return; }
        try {
            ClientSkins.Plan plan = ClientSkins.plan(pairs);
            ClientSkins.activate(this, plan);
            skinsActive = true;
            skinLease.run();
            closeSearch();
            hint = "";
            btnApply.setText(R.string.stop);
            setStatus("Загружаю материалы для локального оружия");
            engine.startClientSkins(this, plan, new RootEngine.Listener() {
                @Override public void onLine(String line) { ui.post(() -> { if (overlayView != null) setStatus(line); }); }
                @Override public void onExit(int code) { ui.post(() -> {
                    skinsActive = false;
                    ui.removeCallbacks(skinLease);
                    try { ClientSkins.renew(OverlayService.this, false); } catch (Exception ignored) { }
                    if (overlayView == null) return;
                    btnApply.setText(R.string.apply);
                    if (code == 0) setStatus("Скины отключены");
                    else if (code == 5) setStatus("Старый модуль: полностью перезапусти игру");
                    else if (code == 7) setStatus("Модуль не отвечает. Журнал: anodize_skins_log.txt");
                    else if (code == 9) setStatus("Нет новых кадров Unity. Журнал: anodize_skins_log.txt");
                    else setStatus("Скины: ошибка " + code + ". Журнал: anodize_skins_log.txt");
                }); }
            });
        } catch (Exception e) {
            skinsActive = false;
            ui.removeCallbacks(skinLease);
            btnApply.setText(R.string.apply);
            setStatus(e.getMessage() == null ? "Не удалось подготовить скины" : e.getMessage());
        }
    }

    /**
     * Pulls the map metadata out of the OBB and leaves it in one archive on /sdcard.
     *
     * The strip only shows which slice is running and, at the end, the name of the file
     * to send: the answer is six megabytes of Unity object tables, and no photograph of
     * a 230dp panel could carry it. The reading happens on the PC.
     */
    private void onProbeWorld() {
        if (engine.isRunning()) {
            setStatus("движок ещё работает — подожди");
            return;
        }
        hint = "";
        setStatus("вытаскиваю карты из OBB, это минута");
        engine.probeWorld(this, TARGET_PACKAGE, new RootEngine.Listener() {
            @Override
            public void onLine(String line) {
                ui.post(() -> setStatus(line));
            }

            @Override
            public void onExit(int code) {
                ui.post(() -> {
                    if (code == 3) setStatus("не нашёл OBB игры в /sdcard/Android/obb");
                    else if (code != 0) setStatus("не смог прочитать OBB, код " + code);
                    else setStatus("скинь мне anodize_world.tgz — там сцены и список карт");
                });
            }
        });
    }

    /**
     * Puts the payload inside the game once, then hands it the current slider values.
     *
     * The camera list comes back on the strip because the pick is a heuristic that can
     * miss. "(main!)" next to the target means the game draws everything with one camera,
     * and then FOV is the wrong lever - nothing gets written in that case, on purpose,
     * since raising the world FOV would zoom the whole screen instead of shrinking the gun.
     *
     * hook=false is what a long press asks for: the payload goes in and reports the camera
     * list but never touches the game's LateUpdate. Injecting and hooking are two separate
     * ways to kill the game and from the outside they look the same, so there has to be a
     * press that only does the first one.
     */
    private void onVmOn(boolean hook) {
        if (!engine.isVmInjectionAllowed()) { setStatus("FOV: инъекция отключена"); return; }
        if (engine.isRunning()) {
            setStatus("движок ещё работает — подожди");
            return;
        }
        engine.setVmOffsets((seekVmX.getProgress()-50)/100f,
                (seekVmY.getProgress()-50)/100f, (seekVmZ.getProgress()-50)/100f);
        if (vmInjected) {
            // A normal press after a safe-mode one arms the hook through the cfg: the payload
            // is already inside and still trying to plant it, so nothing has to be injected.
            engine.setVmHook(hook);
            onVmTune(vmFov());
            return;
        }
        hint = getString(R.string.vm_hint);
        setStatus(hook ? "заношу вью модель в игру, секунд пять"
                : "диагностика камер: инъекция без хука");
        engine.startViewModel(this, TARGET_PACKAGE, vmFov(), vmCam(), hook, new RootEngine.Listener() {
            @Override
            public void onLine(String line) {
                ui.post(() -> setStatus(line));
            }

            @Override
            public void onExit(int code) {
                ui.post(() -> {
                    if (code == 3) setStatus("игра не запущена — запусти её и жми снова");
                    else if (code == 4) setStatus("не смог положить libviewmodel.so в /data/local/tmp");
                    else if (code != 0) setStatus("инжект не прошёл, код " + code);
                    else {
                        vmInjected = true;
                        setStatus(!engine.isVmInjectionAllowed() ? "Инъекция завершилась; запрошен сброс FOV."
                                : hook ? "Модуль подключён. Настройки применятся, когда найдена камера рук."
                                : "зашло без хука. игра цела — значит виноват хук, не инжект");
                    }
                });
            }
        });
    }

    /** 0 turns it off and the payload puts the game's own FOV back. */
    private void onVmTune(int fov) {
        if (fov != 0 && !engine.isVmInjectionAllowed()) { setStatus("FOV: инъекция отключена"); return; }
        if (engine.isRunning()) {
            setStatus("движок ещё работает — подожди");
            return;
        }
        engine.setVmOffsets((seekVmX.getProgress()-50)/100f,
                (seekVmY.getProgress()-50)/100f, (seekVmZ.getProgress()-50)/100f);
        if (!vmInjected && fov == 0) {
            setStatus("нечего выключать — вью модель ещё не заходила");
            return;
        }
        setStatus(fov == 0 ? "возвращаю как было" : "ставлю FOV " + fov);
        engine.tuneViewModel(fov, vmCam(), new RootEngine.Listener() {
            @Override
            public void onLine(String line) {
                ui.post(() -> setStatus(line));
            }

            @Override
            public void onExit(int code) {
                if (code != 0) ui.post(() -> setStatus("не смог записать кфг, код " + code));
            }
        });
    }

    private void setStatus(String text) {
        if (status == null) return;
        recent.addLast(text);
        while (recent.size() > STATUS_LINES) recent.removeFirst();
        render();
    }

    /** Repaints without pushing a line, for when only the hint changed. */
    private void render() {
        if (status == null) return;
        StringBuilder sb = new StringBuilder(hint);
        for (String line : recent) {
            if (sb.length() > 0) sb.append('\n');
            sb.append(line);
        }
        status.setText(sb);
        ScrollView scroll = overlayView.findViewById(R.id.statusScroll);
        scroll.post(() -> scroll.fullScroll(View.FOCUS_DOWN));
    }

    private void startForegroundWithNotification() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                    getString(R.string.notif_channel), NotificationManager.IMPORTANCE_LOW);
            getSystemService(NotificationManager.class).createNotificationChannel(channel);
        }
        Notification notification = new NotificationCompat.Builder(this, CHANNEL_ID)
                .setContentTitle(getString(R.string.app_name))
                .setContentText(getString(R.string.notif_text))
                .setSmallIcon(android.R.drawable.ic_menu_edit)
                .setOngoing(true)
                .build();
        startForeground(NOTIF_ID, notification);
    }

    @Override
    public void onDestroy() {
        ui.removeCallbacks(featureLease);
        stopSkins();
        // A one-shot run is usually over before the panel closes, but the scan of a
        // whole address space takes seconds and the flag file is the only way to cut
        // it short: the app cannot signal a root pid.
        engine.stop();
        engine.stopViewModel();
        espEngine.configure(this, 0);
        espEngine.stop();
        if (overlayView != null) {
            windowManager.removeView(overlayView);
            overlayView = null;
        }
        if (espView != null) {
            windowManager.removeView(espView);
            espView = null;
        }
        super.onDestroy();
    }
}
