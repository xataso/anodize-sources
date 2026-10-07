package com.theone.galdachanger;

import android.Manifest;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.util.Log;
import android.widget.Button;
import android.widget.Toast;
import android.widget.TextView;

import androidx.appcompat.app.AppCompatActivity;

import com.theone.galdachanger.services.OverlayService;

import java.io.BufferedReader;
import java.io.DataOutputStream;
import java.io.InputStreamReader;

public class MainActivity extends AppCompatActivity {
    private static final String TAG = "THEONE";
    private static final int OVERLAY_PERMISSION_REQ_CODE = 1234;
    private static final int NOTIFICATION_REQ_CODE = 1235;

    private Button btnStart;
    private TextView launchStatus;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        // Without this the foreground service runs but its notification never
        // shows, so there is no visible sign the engine is alive.
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS},
                    NOTIFICATION_REQ_CODE);
        }

        btnStart = findViewById(R.id.btnStart);
        launchStatus = findViewById(R.id.txtLaunchStatus);
        btnStart.setOnClickListener(v -> checkRoot());
    }

    /**
     * su can sit on its confirmation dialog for as long as the user takes to tap
     * it. Waiting for that on the main thread is a guaranteed ANR, which is
     * where the old inline requestRoot() call was heading.
     */
    private void checkRoot() {
        btnStart.setEnabled(false);
        btnStart.setText(R.string.root_check);
        launchStatus.setText(R.string.root_check);
        new Thread(() -> {
            boolean granted = hasRoot();
            runOnUiThread(() -> {
                btnStart.setEnabled(true);
                btnStart.setText(R.string.open_menu);
                if (granted) {
                    checkOverlayPermission();
                } else {
                    launchStatus.setText(R.string.root_denied);
                }
            });
        }, "root-check").start();
    }

    /** Reads the uid back instead of trusting the exit code - su stubs exit 0. */
    private static boolean hasRoot() {
        Process p = null;
        try {
            p = Runtime.getRuntime().exec("su");
            DataOutputStream stdin = new DataOutputStream(p.getOutputStream());
            stdin.writeBytes("id -u\n");
            stdin.writeBytes("exit\n");
            stdin.flush();
            BufferedReader stdout = new BufferedReader(new InputStreamReader(p.getInputStream()));
            String uid = stdout.readLine();
            return p.waitFor() == 0 && uid != null && "0".equals(uid.trim());
        } catch (Exception e) {
            Log.e(TAG, "root check failed", e);
            return false;
        } finally {
            if (p != null) p.destroy();
        }
    }

    private void checkOverlayPermission() {
        if (Settings.canDrawOverlays(this)) {
            startFloatingMenu();
            return;
        }
        launchStatus.setText(R.string.overlay_needed);
        startActivityForResult(new Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                Uri.parse("package:" + getPackageName())), OVERLAY_PERMISSION_REQ_CODE);
    }

    private void startFloatingMenu() {
        Intent intent = new Intent(this, OverlayService.class);
        // finish() lands right after this, so a plain startService would be
        // killed on O+ before the service reaches startForeground.
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(intent);
        } else {
            startService(intent);
        }
        Toast.makeText(this, R.string.menu_started, Toast.LENGTH_SHORT).show();
        finish();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == OVERLAY_PERMISSION_REQ_CODE && Settings.canDrawOverlays(this)) {
            startFloatingMenu();
        }
    }
}
