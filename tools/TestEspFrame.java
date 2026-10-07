import com.theone.galdachanger.utils.EspFrame;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.nio.file.Files;
import java.nio.file.Paths;

// javac -d build/esp-tests app/src/main/java/com/theone/galdachanger/utils/EspFrame.java tools/TestEspFrame.java
// java -ea -cp build/esp-tests TestEspFrame
public class TestEspFrame {
    public static void main(String[] args) throws Exception {
        EspFrame frame = new EspFrame();
        ByteBuffer b = ByteBuffer.allocate(EspFrame.HEADER + EspFrame.PLAYER_BYTES).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(0x33505345).putInt(1).putLong(1000).putInt(42).putInt(7);
        b.putFloat(.3f).putFloat(.2f).putFloat(.6f).putFloat(.8f).putInt(1);
        b.putFloat(.4f).putFloat(.3f).putFloat(.5f).putFloat(.7f);
        int partsOffset = EspFrame.HEADER + 20 + EspFrame.MAX_SEGMENTS * 16;
        b.position(partsOffset);
        b.putInt(1).putInt(4);
        b.putFloat(.3f).putFloat(.2f).putFloat(.6f).putFloat(.2f);
        b.putFloat(.6f).putFloat(.8f).putFloat(.3f).putFloat(.8f);
        byte[] valid = b.array();
        assert frame.decode(valid, 1000) && frame.count == 1 && frame.segmentCounts[0] == 1;
        assert frame.segments[2] == .5f;
        assert frame.partCounts[0] == 1 && frame.pointCounts[0] == 4 && frame.points[5] == .8f;
        b.putInt(0,0x32505345);
        assert !frame.decode(valid,1000) : "Reject old ESP2 protocol";
        b.putInt(0,0x33505345);
        assert !frame.decode(valid, 1251) && frame.count == 0 : "Stale overlay must disappear";
        assert !frame.decode(valid, 999) : "Reject future timestamps";
        assert !frame.decode(Arrays.copyOf(valid, valid.length-1), 1000) : "Reject truncation";
        b.putInt(4,97);
        assert !frame.decode(valid,1000) : "Bound player count";
        b.putInt(4,1).putInt(40,65);
        assert !frame.decode(valid,1000) : "Bound segment count";
        b.putInt(40,1).putFloat(44,Float.NaN);
        assert !frame.decode(valid,1000) : "Reject invalid bone coordinates";
        b.putFloat(44,.4f).putFloat(24,.7f);
        assert !frame.decode(valid,1000) : "Reject inverted boxes";
        b.putFloat(24,.3f);
        assert frame.decode(valid,1000) : "Recover after malformed frames";
        for (int count : new int[]{-1,21}) {
            b.putInt(partsOffset,count);
            assert !frame.decode(valid,1000) && frame.count == 0 : "Bound body-part count";
        }
        b.putInt(partsOffset,1);
        for (int count : new int[]{-1,0,2,13,Integer.MAX_VALUE}) {
            b.putInt(partsOffset+4,count);
            assert !frame.decode(valid,1000) : "Bound polygon vertex count";
        }
        b.putInt(partsOffset+4,4);
        for (float coordinate : new float[]{Float.NaN,Float.POSITIVE_INFINITY,Float.NEGATIVE_INFINITY,4.01f,-4.01f}) {
            b.putFloat(partsOffset+8,coordinate);
            assert !frame.decode(valid,1000) : "Reject invalid polygon coordinates";
        }
        b.putFloat(partsOffset+8,.3f);
        assert frame.decode(valid,1000) && frame.partCounts[0] == 1;
        b.putInt(partsOffset,0);
        assert frame.decode(valid,1000) && frame.partCounts[0] == 0 : "Disabling chams clears old parts";
        ByteBuffer empty = ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN);
        empty.putInt(0x33505345).putInt(0).putLong(1100).putInt(42).putInt(1);
        assert frame.decode(empty.array(),1100) && frame.count == 0;
        // The Android reader reuses one direct buffer for frames of different sizes.
        ByteBuffer reusable = ByteBuffer.allocateDirect(EspFrame.MAX_BYTES);
        reusable.put(valid).flip();
        assert frame.decode(reusable,1000) && frame.count == 1 && frame.timestamp == 1000;
        reusable.clear(); reusable.put(empty.array()).flip();
        assert frame.decode(reusable,1100) && frame.count == 0 && frame.timestamp == 1100;
        reusable.clear(); reusable.put(valid).flip(); reusable.limit(valid.length-1);
        assert !frame.decode(reusable,1000) && frame.count == 0;
        reusable.clear(); reusable.put(valid).flip();
        assert frame.decode(reusable,1000) && frame.count == 1;
        if (args.length == 1) {
            byte[] nativeFrame = Files.readAllBytes(Paths.get(args[0]));
            assert frame.decode(nativeFrame,1000) && frame.count == 2 : "Read actual C++ packet";
            for (int i=0; i<2; i++) {
                assert frame.partCounts[i] == 19 && frame.segmentCounts[i] == 18;
                assert frame.pointCounts[i * EspFrame.MAX_PARTS] >= 3;
            }
            assert frame.points[EspFrame.MAX_PARTS * EspFrame.MAX_POINTS * 2] > frame.points[0];
            assert !frame.decode(nativeFrame,1251) && frame.count == 0;
        }
        System.out.println("ESP3 regression checks passed: boxes, skeletons, polygons, native packet, malformed/stale frames");
    }
}
