package com.theone.galdachanger.utils;

import android.content.Context;
import android.util.Log;
import android.os.SystemClock;

import java.io.BufferedReader;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.InputStream;

public final class EspEngine {
    private Process process;
    private File stop;

    public synchronized boolean isRunning() { return process != null; }

    public boolean configure(Context context, int flags) {
        return configure(context,flags,false,3,260);
    }

    public boolean configure(Context context, int flags, boolean aim, int radius, int smooth) {
        return configure(context,flags,aim,radius,smooth,2,false,false,70);
    }

    public boolean configure(Context context, int flags, boolean aim, int radius, int smooth,
                             int bone, boolean random, boolean spray, int strength) {
        File output = new File(context.getFilesDir(), "anodize_esp.bin.cfg");
        File temp = new File(output.getPath() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(temp)) {
            String config=(flags & 31)+" "+(aim ? 1 : 0)+" "+Math.max(1,Math.min(8,radius))
                    +" "+Math.max(100,Math.min(600,smooth))+" "+(SystemClock.elapsedRealtime()+2000)
                    +" "+Math.max(0,Math.min(3,bone))+" "+(random ? 1 : 0)+" "+(spray ? 1 : 0)
                    +" "+Math.max(0,Math.min(100,strength));
            out.write(config.getBytes(java.nio.charset.StandardCharsets.US_ASCII));
        } catch (IOException e) { return false; }
        return temp.renameTo(output);
    }

    public synchronized void start(Context context, String packageName, RootEngine.Listener listener) {
        if (process != null) return;
        File dir = context.getFilesDir();
        File output = new File(dir, "anodize_esp.bin");
        stop = new File(dir, "anodize_esp.stop");
        if (stop.exists() && !stop.delete()) {
            listener.onLine("ESP: cannot remove old stop flag");
            listener.onExit(-1);
            return;
        }
        output.delete();
        new File(output.getPath() + ".models").delete();
        File binary = new File(context.getApplicationInfo().nativeLibraryDir, "libesp.so");
        try {
            File bundle = new File(dir,"anodize_glow.bundle");
            try (InputStream in = context.getAssets().open("anodize_glow.bundle");
                 FileOutputStream out = new FileOutputStream(bundle)) {
                byte[] buffer = new byte[8192];
                int n;
                while ((n=in.read(buffer))!=-1) out.write(buffer,0,n);
            }
            process = new ProcessBuilder("su").redirectErrorStream(true).start();
            try (DataOutputStream in = new DataOutputStream(process.getOutputStream())) {
                in.writeBytes("set -o pipefail\n" + quote(binary.getAbsolutePath()) + " " + quote(packageName)
                        + " " + quote(output.getAbsolutePath()) + " " + quote(stop.getAbsolutePath())
                        + " " + quote(context.getApplicationInfo().nativeLibraryDir)
                        + " " + quote(bundle.getAbsolutePath())
                        + " 2>&1 | tee /sdcard/anodize_visuals_log.txt\nexit $?\n");
                in.flush();
            }
            Process running = process;
            Thread waiter = new Thread(() -> {
                try (BufferedReader out = new BufferedReader(new InputStreamReader(running.getInputStream()))) {
                    String line;
                    while ((line = out.readLine()) != null) {
                        Log.i("ANODIZE-ESP", line);
                        listener.onLine(line);
                    }
                } catch (IOException e) {
                    listener.onLine("ESP: " + e.getMessage());
                }
                int code = -1;
                try { code = running.waitFor(); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
                synchronized (EspEngine.this) { if (process == running) process = null; }
                listener.onExit(code);
            }, "esp-wait");
            waiter.setDaemon(true);
            waiter.start();
        } catch (IOException e) {
            stop();
            if (process != null) process.destroy();
            process = null;
            listener.onLine("ESP: cannot start worker: " + e.getMessage());
            listener.onExit(-1);
        }
    }

    public synchronized void stop() {
        if (stop == null) return;
        try { new FileOutputStream(stop).close(); } catch (IOException ignored) {}
    }

    private static String quote(String value) {
        return "'" + value.replace("'", "'\\''") + "'";
    }
}
