package com.theone.galdachanger.utils;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** ESP3 wire format, shared with esp_geometry.hpp. No Android dependency. */
public final class EspFrame {
    public static final int MAX_PLAYERS = 96, MAX_SEGMENTS = 64;
    public static final int MAX_PARTS = 20, MAX_POINTS = 12;
    // Trailing 12 bytes per player: health (int), distance (float), info (int).
    public static final int HEADER = 24, PLAYER_BYTES = 24 + MAX_SEGMENTS * 16 + MAX_PARTS * (4 + MAX_POINTS * 8) + 12;
    public static final int MAX_BYTES = HEADER + MAX_PLAYERS * PLAYER_BYTES;
    public final float[] boxes = new float[MAX_PLAYERS * 4];
    public final int[] segmentCounts = new int[MAX_PLAYERS];
    public final float[] segments = new float[MAX_PLAYERS * MAX_SEGMENTS * 4];
    public final int[] partCounts = new int[MAX_PLAYERS];
    public final int[] pointCounts = new int[MAX_PLAYERS * MAX_PARTS];
    public final float[] points = new float[MAX_PLAYERS * MAX_PARTS * MAX_POINTS * 2];
    public final int[] health = new int[MAX_PLAYERS];
    public final float[] distance = new float[MAX_PLAYERS];
    public final int[] info = new int[MAX_PLAYERS];
    public int count;
    public int features;
    public long timestamp;

    public boolean decode(byte[] bytes, long now) {
        return decode(ByteBuffer.wrap(bytes), now);
    }

    /** Decode the reusable input buffer without allocating a wrapper per frame. */
    public boolean decode(ByteBuffer b, long now) {
        count = 0;
        features = 0;
        int length = b.limit();
        if (b.position() != 0 || length < HEADER || length > MAX_BYTES) return false;
        b.order(ByteOrder.LITTLE_ENDIAN);
        if (b.getInt() != 0x33505345) return false;
        int n = b.getInt();
        long stamp = b.getLong();
        b.getInt(); // Producer PID (the file belongs to this app's worker).
        features = b.getInt(); // Active feature bits; bit 8 is the tracer fire flag.
        if (n < 0 || n > MAX_PLAYERS || length != HEADER + n * PLAYER_BYTES ||
                stamp < 0 || stamp > now || now - stamp > 250) return false;
        for (int i = 0; i < n; i++) {
            int at = i * 4;
            for (int j = 0; j < 4; j++) {
                float v = b.getFloat();
                if (!finite(v) || Math.abs(v) > 4) return false;
                boxes[at + j] = v;
            }
            if (boxes[at] >= boxes[at+2] || boxes[at+1] >= boxes[at+3]) return false;
            int lines = b.getInt();
            if (lines < 0 || lines > MAX_SEGMENTS) return false;
            segmentCounts[i] = lines;
            int segmentEnd = b.position() + MAX_SEGMENTS * 16;
            for (int j = 0; j < lines * 4; j++) {
                float v = b.getFloat();
                if (!finite(v) || Math.abs(v) > 4) return false;
                segments[i * MAX_SEGMENTS * 4 + j] = v;
            }
            b.position(segmentEnd);
            int parts = b.getInt();
            if (parts < 0 || parts > MAX_PARTS) return false;
            partCounts[i] = parts;
            for (int j = 0; j < parts; j++) {
                int partEnd = b.position() + 4 + MAX_POINTS * 8;
                int vertices = b.getInt();
                if (vertices < 3 || vertices > MAX_POINTS) return false;
                int part = i * MAX_PARTS + j;
                pointCounts[part] = vertices;
                for (int k = 0; k < vertices * 2; k++) {
                    float v = b.getFloat();
                    if (!finite(v) || Math.abs(v) > 4) return false;
                    points[part * MAX_POINTS * 2 + k] = v;
                }
                b.position(partEnd);
            }
            b.position(HEADER + i * PLAYER_BYTES + PLAYER_BYTES - 12);
            health[i] = b.getInt();
            distance[i] = b.getFloat();
            info[i] = b.getInt();
        }
        timestamp = stamp;
        count = n;
        return true;
    }

    private static boolean finite(float v) { return !Float.isNaN(v) && !Float.isInfinite(v); }
}
