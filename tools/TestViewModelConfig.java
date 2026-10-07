import com.theone.galdachanger.utils.RootEngine;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

// Run with -ea and android.jar on the classpath. No su process is launched.
public class TestViewModelConfig {
    private static Field field(String name) throws Exception {
        Field f = RootEngine.class.getDeclaredField(name);
        f.setAccessible(true);
        return f;
    }

    public static void main(String[] args) throws Exception {
        RootEngine engine = new RootEngine();
        assert !engine.isVmInjectionAllowed();
        final int[] denied = {0};
        RootEngine.Listener listener = new RootEngine.Listener() {
            public void onLine(String line) { assert line.contains("отключена"); }
            public void onExit(int code) { assert code == 9; denied[0]++; }
        };
        // Null Context would fail if the guard allowed any injection setup to run.
        engine.startViewModel(null,"example.game",90,0,true,listener);
        engine.tuneViewModel(90,0,listener);
        assert denied[0] == 2 && !field("vmUsed").getBoolean(engine);
        engine.setVmInjectionAllowed(true);
        assert engine.isVmInjectionAllowed();
        engine.setVmInjectionAllowed(false);
        engine.stopViewModel(); // Closing an unused service must not ask for root.
        assert !field("vmStopRequested").getBoolean(engine);
        assert engine.getVmFov() == 0;
        engine.setVmOffsets(.1f, -.2f, .3f);
        try { engine.setVmOffsets(Float.NaN, 0, 0); assert false; }
        catch (IllegalArgumentException expected) { }

        // A close during injection must wait for the active cfg writer to finish.
        Process busy = new Process() {
            public OutputStream getOutputStream() { return OutputStream.nullOutputStream(); }
            public InputStream getInputStream() { return InputStream.nullInputStream(); }
            public InputStream getErrorStream() { return InputStream.nullInputStream(); }
            public int waitFor() { return 0; }
            public int exitValue() { return 0; }
            public void destroy() {}
        };
        field("su").set(engine, busy);
        field("vmUsed").setBoolean(engine, true);
        field("vmFov").setInt(engine, 95);
        engine.stopViewModel();
        assert field("vmStopRequested").getBoolean(engine);
        assert field("su").get(engine) == busy;
        engine.setVmInjectionAllowed(true);
        engine.setVmInjectionAllowed(false);
        assert !engine.isVmInjectionAllowed() && field("vmStopRequested").getBoolean(engine);
        engine.tuneViewModel(20, 1, null); // Busy changes must not corrupt the saved request.
        assert engine.getVmFov() == 95;

        engine.setVmHook(false);
        Method write = RootEngine.class.getDeclaredMethod("vmCfgWrite", int.class, int.class);
        write.setAccessible(true);
        String off = (String)write.invoke(engine, 0, -1);
        assert off.startsWith("echo '0 -1 0 0.1 -0.2 0.3' > ");
        assert off.contains("$VM_GAME_DIR/anodize_vm.cfg") && off.contains("chmod 644 ");
        assert off.contains("chown \"$VM_OWNER\"") && off.contains("chcon \"$VM_LABEL\"");
        assert off.contains("mv \"$VM_GAME_DIR/anodize_vm.cfg\".tmp");
        assert off.endsWith(" || exit 6; ");
        assert !engine.getVmHook();
        field("vmNativeDir").set(engine, "/data/app/example/lib/arm64");
        Method directory = RootEngine.class.getDeclaredMethod("vmDirectory", boolean.class);
        directory.setAccessible(true);
        String setup = (String)directory.invoke(engine, true);
        assert setup.contains("libesp.so' --game-dir \"$P\"");
        assert setup.contains("VM_OWNER=") && setup.contains("VM_LABEL=");
        assert setup.contains("exit 3;");
        assert ((String)directory.invoke(engine, false)).contains("exit 0;");
        System.out.println("View model config regression checks passed");
    }
}
