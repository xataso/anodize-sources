package com.theone.galdachanger.utils;

import android.content.Context;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * The saved list of swaps - a cfg, in the sense the rest of the scene means it.
 *
 * Every write dies with the game process, so tomorrow the same four spinners get
 * thumbed through again: 58 weapons, two thousand skins, once per swap. A cfg makes
 * that one tap. It is plain text on the shared volume for the second half of the
 * reason - LO builds the list on his own phone and hands the file to the tester
 * instead of talking him through the panel over voice.
 *
 * One swap per line, the owned side first, fields split on a pipe:
 *
 *     FAMAS|Battle Steel|Butterfly|Cold Flame
 *
 * Names rather than ids, because ids move with every game update while the generated
 * skins.json follows them - a cfg written in March still means the same two skins in
 * August. A name the current table has dropped is caught when the line runs, which is
 * the only place the panel can say which line was bad.
 */
public final class SkinConfig {
    private static final String TAG = "THEONE";
    private static final String FILE = "anodize_cfg.txt";
    private static final String OWN = "anodize_own.txt";
    private static final String SEP = "|";
    private static final String HEADER =
            "# Anodize: <есть оружие>|<есть скин>|<хочу оружие>|<хочу скин>";

    /** One line of the cfg: a skin the account has, and the skin it should render as. */
    public static final class Pair {
        public final String ownWeapon;
        public final String ownSkin;
        public final String wantWeapon;
        public final String wantSkin;

        public Pair(String ownWeapon, String ownSkin, String wantWeapon, String wantSkin) {
            this.ownWeapon = ownWeapon;
            this.ownSkin = ownSkin;
            this.wantWeapon = wantWeapon;
            this.wantSkin = wantSkin;
        }

        /** The panel reads the arrow, not the field names. */
        @Override
        public String toString() {
            return ownWeapon + " " + ownSkin + " → " + wantWeapon + " " + wantSkin;
        }

        String line() {
            return ownWeapon + SEP + ownSkin + SEP + wantWeapon + SEP + wantSkin;
        }
    }

    private SkinConfig() {
    }

    /**
     * getExternalFilesDir: needs no storage permission, survives an upgrade, and can be
     * reached from a second phone with a file manager - which takes root since Android
     * 11, and root is already the price of running this app at all.
     */
    public static File file(Context ctx) {
        File dir = ctx.getExternalFilesDir(null);
        if (dir == null) dir = ctx.getFilesDir();  // no shared volume mounted
        return new File(dir, FILE);
    }

    /**
     * Marks a source skin as one this account really has.
     *
     * The engine finding the id in the game's own memory is the only proof of ownership
     * that exists here: the catalog shipped in the APK lists every skin in the game and
     * says nothing about what was bought. A run that exited clean is therefore worth
     * writing down - two thousand names sit in the ЕСТЬ spinner and the man scrolling it
     * is hunting for the twenty he owns.
     */
    public static void rememberOwned(Context ctx, String weapon, String skin) {
        String line = weapon + SEP + skin;
        List<String> lines = ownedLines(ctx);
        if (lines.contains(line)) return;
        lines.add(line);
        File f = new File(file(ctx).getParentFile(), OWN);
        try (FileWriter out = new FileWriter(f)) {
            for (String have : lines) out.write(have + "\n");
        } catch (IOException e) {
            // Losing the note costs one more scroll tomorrow, which is not worth
            // interrupting a swap that has already landed.
            Log.w(TAG, "cannot write " + f, e);
        }
    }

    /** The remembered skins of one weapon, in the order the engine proved them. */
    public static List<String> ownedSkins(Context ctx, String weapon) {
        List<String> out = new ArrayList<>();
        String prefix = weapon + SEP;
        for (String line : ownedLines(ctx)) {
            if (line.startsWith(prefix)) out.add(line.substring(prefix.length()).trim());
        }
        return out;
    }

    private static List<String> ownedLines(Context ctx) {
        List<String> out = new ArrayList<>();
        File f = new File(file(ctx).getParentFile(), OWN);
        if (!f.isFile()) return out;
        try (BufferedReader in = new BufferedReader(new FileReader(f))) {
            String line;
            while ((line = in.readLine()) != null) {
                String s = line.trim();
                if (!s.isEmpty() && s.contains(SEP)) out.add(s);
            }
        } catch (IOException e) {
            Log.e(TAG, "cannot read " + f, e);
        }
        return out;
    }

    public static int count(Context ctx) {
        return load(ctx).size();
    }

    /** Whatever the file holds, minus blanks, comments and lines that are not four fields. */
    public static List<Pair> load(Context ctx) {
        List<Pair> out = new ArrayList<>();
        File f = file(ctx);
        if (!f.isFile()) return out;
        try (BufferedReader in = new BufferedReader(new FileReader(f))) {
            String line;
            while ((line = in.readLine()) != null) {
                Pair p = parse(line);
                if (p != null) out.add(p);
                else if (!line.trim().isEmpty() && !line.trim().startsWith("#")) {
                    Log.w(TAG, "cfg line ignored: " + line);
                }
            }
        } catch (IOException e) {
            Log.e(TAG, "cannot read " + f, e);
        }
        return out;
    }

    /** Appends unless the exact pair is already there; new size, or -1 if nothing was written. */
    public static int add(Context ctx, Pair p) {
        List<Pair> pairs = load(ctx);
        for (Pair have : pairs) {
            if (have.line().equals(p.line())) return pairs.size();
        }
        pairs.add(p);
        return save(ctx, pairs) ? pairs.size() : -1;
    }

    /**
     * Drops the last line. There is no clear-all button: the panel is 230dp wide, one
     * mis-tap there would cost the whole list, and tapping this three times costs
     * nothing.
     */
    public static int removeLast(Context ctx) {
        List<Pair> pairs = load(ctx);
        if (pairs.isEmpty()) return 0;
        pairs.remove(pairs.size() - 1);
        return save(ctx, pairs) ? pairs.size() : -1;
    }

    /** null for a blank, a comment, or anything that is not four filled fields. */
    private static Pair parse(String line) {
        String s = line.trim();
        if (s.isEmpty() || s.startsWith("#")) return null;
        // -1 keeps a trailing empty field, so "AKR|Gold|Karambit|" is refused here
        // instead of becoming a run with no target.
        String[] f = s.split("\\|", -1);
        if (f.length != 4) return null;
        for (String part : f) {
            if (part.trim().isEmpty()) return null;
        }
        return new Pair(f[0].trim(), f[1].trim(), f[2].trim(), f[3].trim());
    }

    private static boolean save(Context ctx, List<Pair> pairs) {
        File f = file(ctx);
        try (FileWriter out = new FileWriter(f)) {
            out.write(HEADER + "\n");
            for (Pair p : pairs) out.write(p.line() + "\n");
            Log.i(TAG, "cfg: " + pairs.size() + " pair(s) in " + f);
            return true;
        } catch (IOException e) {
            // The caller puts this on the panel. A "saved" line over a file that was
            // never written is the one failure here that gets found out tomorrow.
            Log.e(TAG, "cannot write " + f, e);
            return false;
        }
    }
}
