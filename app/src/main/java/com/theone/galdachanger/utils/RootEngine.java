package com.theone.galdachanger.utils;

import android.content.Context;
import android.util.Log;

import java.io.BufferedReader;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;

/**
 * Runs the native engine as a separate root process and pipes its log back.
 *
 * The engine cannot live inside this app: process_vm_readv against the game
 * needs uid 0, and `su` only elevates its own child. So we exec the packaged
 * binary through su and talk to it over stdout.
 *
 * Stopping goes through a flag file rather than Process.destroy(), because a
 * SIGKILL from uid 10xxx to a root pid is just EPERM.
 */
public final class RootEngine {
    private static final String TAG = "THEONE";
    private static final String BINARY = "libengine.so";
    private static final String STOP_FLAG = "engine.stop";
    // Shared storage, not the app's own files: the point of the report is that it can be
    // sent out of the phone by a man using a file manager and Telegram.
    private static final String REPORT = "/sdcard/anodize_world.txt";
    // The view model half. The library itself stays in /data/local/tmp - only inj reads
    // it, and inj runs as root. The two data files cannot live there. That directory is
    // shell_data_file and the game runs as untrusted_app, which has no search permission
    // on it, so the payload's open() failed with EACCES on every single press: the report
    // stayed zero bytes and the slider moved nothing. Relabelling the files did not help
    // because the gate is the directory, not the file - and it also locked adb out of its
    // own tmp, which is how it was finally caught.
    //
    // The game can access its own data directory. The skin launcher also prepares
    // report ownership/mode and restores file labels from that directory.
    // Hardcoded rather than derived from the target
    // package because viewmodel.cpp has the same path hardcoded - it also hardcodes the
    // PlayerController class name and an RVA table for one build of one game. The two
    // sides move together or not at all.
    private static final String VM_CFG = "\"$VM_GAME_DIR/anodize_vm.cfg\"";
    private static final String VM_OUT = "\"$VM_GAME_DIR/anodize_vm.txt\"";
    // Shared storage again, for the same reason as REPORT: these are meant to be sent.
    private static final String CRASH = "/sdcard/anodize_crash.txt";
    private static final String CRASH_LOG = "/sdcard/anodize_crash_log.txt";
    private static final String INJ_LOG = "/sdcard/anodize_inj_log.txt";

    public interface Listener {
        void onLine(String line);

        void onExit(int code);
    }

    private Process su;
    private File stopFile;
    // What the last injection asked for, so a slider move does not silently arm the hook.
    private boolean vmHook = true;
    private int vmFov;
    private float vmX, vmY, vmZ;
    private String vmNativeDir;
    private boolean vmUsed, vmStopRequested;

    public synchronized int getVmFov() { return vmFov; }
    public synchronized boolean getVmHook() { return vmHook; }

    public synchronized void setVmOffsets(float x, float y, float z) {
        if (su != null) return;
        if (!Float.isFinite(x) || !Float.isFinite(y) || !Float.isFinite(z)
                || Math.abs(x) > 1 || Math.abs(y) > 1 || Math.abs(z) > 1)
            throw new IllegalArgumentException("Invalid viewmodel offset");
        vmX = x; vmY = y; vmZ = z;
    }

    public synchronized boolean isRunning() {
        return su != null;
    }

    /**
     * One search-and-write pass, then the engine exits by itself.
     *
     * Holding the value down was the old shape and it killed the game on match load:
     * a match reallocates hard, and every write between two re-scans can land in
     * memory the allocator has already given to something else. The changer that
     * works on this game writes once and leaves, so this does too - which also means
     * the skin survives closing the menu, because nothing restores it.
     */
    public synchronized void start(Context ctx, String targetPackage, SkinData.Patch patch,
                                   boolean strict, Listener listener) {
        run(ctx, listener, shellQuote(targetPackage)
                + " " + patch.find + " " + patch.write
                + " " + shellQuote(stopPath(ctx))
                + (strict ? " --follow " + patch.follow : " --loose")
                + " --region " + shellQuote(patch.region)
                + " --type " + shellQuote(patch.type)
                + " --offset " + patch.offset
                + " --once");
    }

    /**
     * Reads every catalog id the engine can find in the game's memory. The overlay
     * no longer calls this: an owned entry and the catalog definition of the same
     * item are the same two dwords, so the sweep kept reporting items the account
     * does not own. Kept because it is the only way to see what ids are actually
     * live in the process, which is what a stubborn "no match" needs.
     */
    public synchronized void startInventory(Context ctx, String targetPackage, String region,
                                            Listener listener) {
        File ids;
        try {
            ids = SkinData.exportIds(ctx);
        } catch (IOException e) {
            Log.e(TAG, "cannot stage the id catalog", e);
            listener.onLine("не могу подготовить каталог id: " + e.getMessage());
            listener.onExit(-1);
            return;
        }
        run(ctx, listener, "--inventory " + shellQuote(targetPackage)
                + " " + shellQuote(ids.getAbsolutePath())
                + " " + shellQuote(stopPath(ctx))
                + " --region " + shellQuote(region));
    }

    private String stopPath(Context ctx) {
        return new File(ctx.getFilesDir(), STOP_FLAG).getAbsolutePath();
    }

    /** Stage immutable assets and relay a leased renderer config to the Unity payload. */
    public synchronized void startClientSkins(Context ctx, ClientSkins.Plan plan, Listener listener) {
        if (su != null) { listener.onExit(8); return; }
        stopFile = new File(stopPath(ctx));
        if (stopFile.exists() && !stopFile.delete()) { listener.onExit(6); return; }
        String nativeDir = ctx.getApplicationInfo().nativeLibraryDir;
        String cfg = shellQuote(new File(ctx.getFilesDir(), ClientSkins.CONFIG).getAbsolutePath());
        StringBuilder command = new StringBuilder()
                .append("INJECTOR=").append(shellQuote(nativeDir + "/libinj.so")).append('\n')
                .append("PAYLOAD=").append(shellQuote(nativeDir + "/libviewmodel.so")).append('\n')
                .append("RESOLVER=").append(shellQuote(nativeDir + "/libesp.so")).append('\n')
                .append("SOURCE_CFG=").append(cfg).append('\n')
                .append("STOP=").append(shellQuote(stopPath(ctx))).append('\n')
                .append("stage_bundles() {\n");
        for (java.util.Map.Entry<String, String> f : plan.files.entrySet()) {
            String dest = "\"$ASSETS\"/" + shellQuote(f.getKey() + ".bundle");
            command.append("[ ! -f \"$STOP\" ] || return 0\n")
                    .append("unzip -p \"$O\" ").append(shellQuote(f.getValue())).append(" > ").append(dest).append(".tmp")
                    .append(" && test -s ").append(dest).append(".tmp && chmod 644 ").append(dest).append(".tmp")
                    .append(" && mv ").append(dest).append(".tmp ").append(dest)
                    .append(" || { echo 'skins: cannot extract bundle'; return 6; }\n");
        }
        command.append("}\n");
        try (BufferedReader script = new BufferedReader(new InputStreamReader(
                ctx.getAssets().open("client_skins.sh"), java.nio.charset.StandardCharsets.UTF_8))) {
            String line;
            while ((line = script.readLine()) != null) command.append(line).append('\n');
        } catch (IOException e) {
            listener.onLine("Не удалось прочитать сценарий запуска скинов");
            listener.onExit(6);
            return;
        }
        spawn(command.toString(), listener);
    }

    /**
     * Pulls out of the OBB the few megabytes that say which scene is which map.
     *
     * The graphics API stopped mattering. Repainting the world means editing texture
     * bytes inside data.unity3d, which no driver ever sees, so the old grep over
     * /proc/pid/maps and the logcat line are gone with it.
     *
     * The first run of this probe answered less than it asked. Both globalgamemanagers
     * pulls came back empty because neither archive has that file under assets/bin/Data:
     * the APK carries its own small data.unity3d (1.7 MB) and the scene list is in there,
     * so this pass takes that bundle whole instead. Free space and the bin/Data listings
     * are gone from the report - 79.9 GB and the file names are known now, and the second
     * `pm path` only ever printed a failed binder transaction.
     *
     * What travels now, ~10 MB of an 809 MB bundle:
     *   - the last 256 KB of the OBB, which is the zip central directory. It holds the
     *     absolute offset where the bundle's stored bytes begin, and a patch that writes
     *     at a fixed offset is worthless without that number measured rather than assumed.
     *   - the APK's boot bundle, for the scene names.
     *   - the object tables of scenes 11 and 12. Not arbitrary: those two are the scenes
     *     whose texture blobs contain blocks the bundle stored uncompressed, so a first
     *     patch there needs no LZ4 encoder and no size arithmetic at all.
     *
     * The byte ranges are not guesses; tools/peek_unityfs.py --slice printed them from the
     * block table in the 512 KB already on this PC. The game does not need to be running.
     *
     * The script stays pure ASCII on purpose. DataOutputStream.writeBytes() truncates
     * every char to one byte, so a Cyrillic word in the command reaches the shell as
     * mojibake; the Russian half of this lives in the panel instead.
     */
    public synchronized void probeWorld(Context ctx, String targetPackage, Listener listener) {
        if (su != null) return;
        String obbDir = "/sdcard/Android/obb/" + targetPackage;
        spawn("{ O=$(ls -d " + shellQuote(obbDir) + "/*.obb 2>&1 | head -1); "
                + "[ -f \"$O\" ] || exit 3; "
                + "R=" + shellQuote(REPORT) + "; E=assets/bin/Data/data.unity3d; "
                + "A=$(pm path " + shellQuote(targetPackage) + " 2>&1 | cut -d: -f2 | head -1); "
                + "rm -f /sdcard/anodize_ggm_obb.bin /sdcard/anodize_ggm_apk.bin "
                + "/sdcard/anodize_s13.bin /sdcard/anodize_s28.bin; "
                + "{ echo \"obb $O\"; echo \"apk $A\"; ls -l \"$O\"; } > \"$R\" 2>&1; "
                // The zip central directory: 46 bytes plus a name per entry, so ~130 KB for
                // this OBB. It is the only place that says at which absolute byte the bundle's
                // stored data begins - which is the one number a byte-exact patch cannot guess.
                + "echo 'zip dir'; tail -c 262144 \"$O\" > /sdcard/anodize_obb_dir.bin; "
                + "echo 'boot bundle'; unzip -p \"$A\" \"$E\" > /sdcard/anodize_boot.bin 2>>\"$R\"; "
                + "echo 'slice 11'; "
                + "unzip -p \"$O\" \"$E\" 2>>\"$R\" | head -c 109830278 | tail -c 4500763 "
                + "> /sdcard/anodize_s11.bin; "
                + "echo 'slice 12'; "
                + "unzip -p \"$O\" \"$E\" 2>>\"$R\" | head -c 146339065 | tail -c 3751618 "
                + "> /sdcard/anodize_s12.bin; "
                + "ls -l /sdcard/anodize_obb_dir.bin /sdcard/anodize_boot.bin "
                + "/sdcard/anodize_s11.bin /sdcard/anodize_s12.bin >> \"$R\" 2>&1; "
                + "T=/sdcard/anodize_world.tgz; "
                + "tar -czf \"$T\" -C /sdcard anodize_world.txt anodize_obb_dir.bin "
                + "anodize_boot.bin anodize_s11.bin anodize_s12.bin 2>&1; "
                + "echo \"send: $T\"; } 2>&1\nexit\n", listener);
    }


    /**
     * Injects the view model payload into the running game.
     *
     * The engine writes dwords from outside, which cannot shrink the gun: the weapon is
     * drawn by its own Camera and making it smaller means *calling* set_fieldOfView on a
     * managed object. So this half is a real library that gets loaded into the game and
     * speaks il2cpp from inside.
     *
     * One injection is enough for the whole session - the payload rereads the cfg every
     * two seconds, so the slider afterwards goes through tuneViewModel. Injecting twice is
     * not free either: inj maps the library by hand rather than calling dlopen, so a second
     * run would put a second copy inside with its own hook chained onto the first. Hence
     * the age check - the payload rewrites its report every two seconds, so a report
     * younger than eight is proof that a copy is already in there and still alive. A stale
     * one means the game has restarted since, and then injecting again is the right move.
     *
     * Pure ASCII, like every command here: DataOutputStream.writeBytes() truncates each
     * char to one byte, so a Cyrillic word would reach the shell as mojibake.
     *
     * hook=false is the safe mode a long press asks for: the payload goes in, resolves the
     * il2cpp API and reports the camera list, but never touches LateUpdate. Injecting and
     * hooking are two different ways to kill the game and they look identical from the
     * outside, so there has to be a way to run only the first one.
     */
    public synchronized void startViewModel(Context ctx, String targetPackage, int fov, int camIdx,
                                            boolean hook, Listener listener) {
        if (su != null) return;
        if (!vmInjectionAllowed) { injectionDisabled(listener); return; }
        vmHook = hook;
        vmFov = fov;
        vmUsed = true;
        String dir = ctx.getApplicationInfo().nativeLibraryDir;
        vmNativeDir = dir;
        spawn("set -o pipefail\n{ "
                // First thing, before the pid check can bail: whatever the last native crash
                // on this phone was, put it where a file manager can reach it. It has to run
                // even with the game closed, because the press right after a crash is the one
                // where the game is not running.
                + grabCrash(targetPackage)
                + vmDirectory(true)
                + "echo \"pid $P\"; "
                + "if grep -q \"^pid $P$\" " + VM_OUT + " 2>/dev/null; then "
                + "grep -q '^build chams-mesh-v15$' " + VM_OUT
                + " || { echo 'old payload: restart game'; exit 5; }; fi; "
                + vmCfgWrite(fov, camIdx)
                + "if grep -q \"^pid $P$\" " + VM_OUT + " 2>/dev/null; then echo 'already inside'; else "
                // Mode 666 is all these need now that they sit in the game's own directory:
                // a file made there carries that directory's label whoever created it.
                + "touch " + VM_OUT + " " + VM_OUT + ".tmp && chown \"$VM_OWNER\" " + VM_OUT + " " + VM_OUT + ".tmp"
                + " && chmod 660 " + VM_OUT + " " + VM_OUT + ".tmp || exit 6; "
                + "case \"$VM_LABEL\" in u:object_r:*) chcon \"$VM_LABEL\" " + VM_OUT + " " + VM_OUT + ".tmp || exit 6;; esac; "
                + shellQuote(dir + "/libinj.so") + " $P " + shellQuote(dir + "/libviewmodel.so") + " 2>&1 || exit 4; fi; "
                // Long enough for the payload's first poll to land, so the camera list that
                // comes back is the real one rather than an empty file.
                + "sleep 4; "
                // Whatever the last native crash on this phone was, put it somewhere a file
                // manager can reach. Runs after the sleep so a crash caused by this very
                // injection is already on disk, and before the report so the camera list
                // stays the last thing on a four-line status strip.
                + grabCrash(targetPackage)
                // The status strip shows four lines and inj alone prints a dozen, so the ones
                // that matter had all scrolled away before anyone could read them. Same text,
                // kept on disk.
                + "cat " + VM_OUT + " 2>&1; "
                + "[ -s " + VM_OUT + " ] || exit 7; "
                + "grep -q '^anodize viewmodel visuals9 clientskins3$' " + VM_OUT + " || exit 5; "
                + "grep -q '^build chams-mesh-v15$' " + VM_OUT + " || exit 5; } 2>&1 | tee " + INJ_LOG
                + "\nRC=$?\n[ \"$RC\" -eq 0 ] || exit \"$RC\"\n"
                + "exit\n", listener);
    }

    /**
     * Collects everything the phone knows about the game's last death into one file.
     *
     * The first version of this took `ls -t /data/tombstones/* | head -1` with no filter
     * at all, so what actually reached the tester was a six-day-old tombstone from a
     * Dolby vendor HAL. Worse, it hid the real finding: this game leaves no tombstone.
     * It is a protected process, debuggerd never writes one, and `logcat -b crash` comes
     * back empty for the same reason - that buffer only carries what debuggerd and the
     * Java crash handler put there.
     *
     * So the order below is by how likely each channel is to say anything:
     *   exit-info  - the one that always works. `reason=2 (SIGNALED) status=11` with a
     *                timestamp and the rss at death, no root and no dump needed.
     *   ANODIZE    - the payload's own breadcrumbs, straight out of the game process.
     *                A line missing from this list is what names the step that killed it.
     *   tombstone  - only if one actually mentions this package. Says so when none does,
     *                instead of shipping somebody else's crash.
     */
    private static String grabCrash(String pkg) {
        String p = shellQuote(pkg);
        return "{ echo '=== exit-info'; dumpsys activity exit-info " + p + " 2>&1 | tail -40; "
                + "echo '=== anodize'; "
                + "logcat -d -t 4000 ANODIZE:V DEBUG:V libc:V Unity:V AndroidRuntime:E '*:S' 2>&1; "
                + "echo '=== tombstone'; "
                + "T=$(ls -t /data/tombstones/* 2>/dev/null | grep -v '[.]pb$' | while read f; "
                + "do grep -q " + p + " \"$f\" 2>/dev/null && echo \"$f\" && break; done); "
                + "if [ -n \"$T\" ]; then echo \"file $T\"; cp \"$T\" " + CRASH + " 2>/dev/null; "
                + "chmod 666 " + CRASH + " 2>/dev/null; cat \"$T\"; "
                + "else echo 'none for this package - protected process, debuggerd wrote nothing'; fi; "
                + "} > " + CRASH_LOG + " 2>&1; chmod 666 " + CRASH_LOG + " 2>/dev/null; "
                + "echo 'crash log " + CRASH_LOG + "'; ";
    }

    /**
     * Moves the FOV without injecting anything: the payload is already inside and polling.
     * A fov of 0 is off - the payload puts back the value the game had, so a wrong camera
     * pick costs a slider move instead of a restart.
     *
     * No report is read back here. The feedback for a slider is the gun changing size on
     * screen, and waiting out the payload's poll would lock the panel for three seconds
     * every time the finger lifts.
     *
     * The hook digit is carried over from whatever the last injection asked for. The cfg is
     * rewritten whole every time, so leaving it out would silently arm a hook the user
     * deliberately asked to stay out of the way.
     */
    public synchronized void tuneViewModel(int fov, int camIdx, Listener listener) {
        if (su != null) return;
        if (fov != 0 && !vmInjectionAllowed) { injectionDisabled(listener); return; }
        vmFov = fov;
        if (vmNativeDir == null) { if (listener != null) listener.onExit(3); return; }
        spawn("{ " + vmDirectory(fov != 0) + vmCfgWrite(fov, camIdx) + "echo 'cfg " + fov + " " + camIdx + "'; } 2>&1\nexit\n",
                listener);
    }

    /** Closing the service must also restore FOV, including during an injection. */
    public synchronized void stopViewModel() {
        if (!vmUsed) return;
        vmStopRequested = true;
        if (su != null) return; // pump runs this after the current cfg writer exits.
        vmStopRequested = false;
        vmHook = false;
        tuneViewModel(0, -1, new Listener() {
            @Override public void onLine(String line) { Log.i(TAG, line); }
            @Override public void onExit(int code) {
                if (code != 0) Log.e(TAG, "cannot disable view model, code " + code);
            }
        });
    }

    /**
     * Arms or disarms the hook for a payload that is already inside.
     *
     * The payload rereads the cfg every couple of seconds and keeps trying to plant the
     * hook until it succeeds, so flipping this digit is enough - a normal press after a
     * safe-mode injection arms the hook without a second injection or a game restart.
     */
    public synchronized void setVmHook(boolean hook) {
        vmHook = hook;
    }

    // Off on every app/service launch. This prevents accidental injection;
    // it is not an anti-cheat bypass or a claim of account safety.
    private boolean vmInjectionAllowed;

    public synchronized boolean isVmInjectionAllowed() { return vmInjectionAllowed; }

    public synchronized void setVmInjectionAllowed(boolean allowed) {
        vmInjectionAllowed = allowed;
        if (!allowed) stopViewModel();
    }

    private static void injectionDisabled(Listener listener) {
        listener.onLine("FOV: инъекция отключена в настройках камеры");
        listener.onExit(9);
    }

    /** Resolve the current game's data namespace for both startup and slider updates. */
    private String vmDirectory(boolean required) {
        return "P=$(pidof com.axlebolt.standoff2 2>/dev/null | cut -d' ' -f1); "
                + "[ -n \"$P\" ] || exit " + (required ? 3 : 0) + "; "
                + "VM_GAME_DIR=$(" + shellQuote(vmNativeDir + "/libesp.so") + " --game-dir \"$P\"); "
                + "[ -n \"$VM_GAME_DIR\" ] || exit 6; "
                + "VM_OWNER=$(stat -c '%u:%g' \"$VM_GAME_DIR\") || exit 6; "
                + "VM_LABEL=$(ls -Zd \"$VM_GAME_DIR\" | awk '{print $1}'); ";
    }

    /** "<fov> <camIndex> <hook> <x> <y> <z>"; Java float text is locale independent. */
    private String vmCfgWrite(int fov, int camIdx) {
        return "echo '" + fov + " " + camIdx + " " + (vmHook ? 1 : 0)
                + " " + vmX + " " + vmY + " " + vmZ + "' > " + VM_CFG + ".tmp"
                + " && chown \"$VM_OWNER\" " + VM_CFG + ".tmp && chmod 644 " + VM_CFG + ".tmp || exit 6; "
                + "case \"$VM_LABEL\" in u:object_r:*) chcon \"$VM_LABEL\" " + VM_CFG + ".tmp || exit 6;; esac; "
                + "mv " + VM_CFG + ".tmp " + VM_CFG
                + " || exit 6; ";
    }

    private void run(Context ctx, Listener listener, String args) {
        if (su != null) return;

        File binary = new File(ctx.getApplicationInfo().nativeLibraryDir, BINARY);
        stopFile = new File(ctx.getFilesDir(), STOP_FLAG);
        if (stopFile.exists() && !stopFile.delete()) {
            listener.onLine("не могу убрать старый стоп-флаг — движок выйдет сразу же");
            listener.onExit(-1);
            return;
        }
        reapStrays();

        // exec replaces the su shell with the engine, so the pipe closes exactly
        // when the engine exits and waitFor() gives us its real exit code.
        spawn("exec " + shellQuote(binary.getAbsolutePath()) + " " + args + " 2>&1\n", listener);
    }

    private void spawn(String cmd, Listener listener) {
        try {
            Process p = Runtime.getRuntime().exec("su");
            DataOutputStream stdin = new DataOutputStream(p.getOutputStream());
            stdin.writeBytes(cmd);
            stdin.flush();
            su = p;
            Thread pump = new Thread(() -> pump(p, listener), "engine-io");
            pump.setDaemon(true);
            pump.start();
        } catch (IOException e) {
            Log.e(TAG, "su failed", e);
            listener.onLine("не могу запустить su — нужен рут: " + e.getMessage());
            listener.onExit(-1);
        }
    }

    public synchronized void stop() {
        if (stopFile == null) return;
        try {
            new FileOutputStream(stopFile).close();
        } catch (IOException e) {
            Log.e(TAG, "cannot raise the stop flag", e);
        }
    }

    /**
     * Kills engines left over from an earlier app session.
     *
     * The engine is a root orphan: `exec` replaced the su child, so nothing in the app's
     * process tree owns it, and killing or reinstalling the app does not touch it. One
     * left running from a build that held its value kept rewriting the game's memory
     * while a map loaded, which looks exactly like a game that hangs on Loading and
     * cannot be fixed from inside the app that no longer knows about it.
     *
     * The bracket in the pattern is what keeps pkill from matching the shell that runs
     * it: the regex needs a literal dot there, and the command line has a bracket.
     */
    private void reapStrays() {
        try {
            Process p = Runtime.getRuntime().exec(new String[]{
                    "su", "-c", "pkill -f 'libengine[.]so'"});
            p.waitFor();
        } catch (IOException | InterruptedException e) {
            // No pkill on the device, or su said no. A stray is the unusual case and
            // this is a courtesy, so the run it precedes must still go ahead.
            Log.w(TAG, "cannot reap old engines", e);
            if (e instanceof InterruptedException) Thread.currentThread().interrupt();
        }
    }

    private void pump(Process p, Listener listener) {
        try (BufferedReader out = new BufferedReader(new InputStreamReader(p.getInputStream()))) {
            String line;
            while ((line = out.readLine()) != null) {
                Log.i(TAG, line);
                listener.onLine(line);
            }
        } catch (IOException e) {
            Log.e(TAG, "engine pipe broke", e);
        }

        int code = -1;
        try {
            code = p.waitFor();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        synchronized (this) {
            su = null;
            if (vmStopRequested) stopViewModel();
        }
        listener.onExit(code);
    }

    /** The package name reaches a shell, so quote it instead of trusting it. */
    private static String shellQuote(String s) {
        return "'" + s.replace("'", "'\\''") + "'";
    }
}
