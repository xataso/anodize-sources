package com.theone.galdachanger.utils;

import android.content.Context;
import android.os.SystemClock;
import android.util.AtomicFile;
import org.json.JSONArray;
import org.json.JSONObject;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** Local renderer selections. Inventory IDs are never sent to the memory engine. */
public final class ClientSkins {
    private static final Map<String, JSONObject> weapons = new LinkedHashMap<>();
    private static JSONObject bundles;
    private static String body = "";
    private static long revision;
    public static final String CONFIG = "client_skins.cfg";

    public static void load(Context ctx) throws Exception {
        if (bundles != null) return;
        try (InputStream in = ctx.getAssets().open("client_skins.json")) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192]; int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            JSONObject root = new JSONObject(out.toString("UTF-8"));
            JSONArray list = root.getJSONArray("weapons");
            for (int i = 0; i < list.length(); i++) {
                JSONObject w = list.getJSONObject(i);
                weapons.put(w.getString("name"), w);
            }
            bundles = root.getJSONObject("bundles");
        }
    }

    public static List<String> weapons() { return new ArrayList<>(weapons.keySet()); }
    public static List<String> skins(String weapon) {
        List<String> out = new ArrayList<>();
        JSONObject w = weapons.get(weapon);
        if (w == null) return out;
        JSONObject skins = w.optJSONObject("skins");
        if (skins != null) skins.keys().forEachRemaining(out::add);
        java.util.Collections.sort(out);
        return out;
    }
    private static String field(String s) {
        if (s.isEmpty() || s.indexOf('|') >= 0 || s.indexOf('\n') >= 0 || s.indexOf('\r') >= 0)
            throw new IllegalArgumentException("Некорректная строка ресурсов");
        return s;
    }
    public static final class Plan {
        public final Map<String, String> files = new LinkedHashMap<>();
        public String config;
    }
    public static Plan plan(List<SkinConfig.Pair> pairs) throws Exception {
        if (pairs.isEmpty() || pairs.size() > 16) throw new IllegalArgumentException("В наборе должно быть от 1 до 16 замен");
        Plan p = new Plan(); StringBuilder rules = new StringBuilder();
        java.util.HashSet<Integer> sources = new java.util.HashSet<>();
        for (SkinConfig.Pair pair : pairs) {
            JSONObject from = weapons.get(pair.ownWeapon), to = weapons.get(pair.wantWeapon);
            if (from == null || to == null) throw new IllegalArgumentException("Оружия нет в локальных ресурсах: " + pair);
            int source = from.getInt("id"), target = to.getInt("id");
            if (!sources.add(source)) throw new IllegalArgumentException("Две замены одного оружия: " + pair.ownWeapon);
            if (source != target && !(source >= 70 && source < 90 && target >= 70 && target < 90 && to.getBoolean("rigid") && from.getBoolean("rigid")))
                throw new IllegalArgumentException("Для этой пары нужна другая анимация. Выбери тот же тип оружия или односоставной нож.");
            JSONObject skin = to.getJSONObject("skins").optJSONObject(pair.wantSkin);
            if (skin == null) throw new IllegalArgumentException("Материалы скина отсутствуют в каталоге: " + pair.wantSkin);
            JSONArray deps = skin.getJSONArray("dependencies");
            for (int i = 0; i < deps.length(); i++) {
                String entry = deps.getString(i);
                String name = bundles.getJSONObject(entry).getString("name");
                p.files.put(field(name), field(entry));
            }
            String name = bundles.getJSONObject(skin.getString("bundle")).getString("name");
            JSONObject mat = skin.getJSONObject("materials");
            rules.append("R|").append(source).append('|').append(target).append('|').append(field(name)).append('|')
                    .append(field(to.getString("model")));
            for (String quality : new String[]{"PBR", "BumpedSpecular", "BumpedDiffuse", "Diffuse"})
                rules.append('|').append(field(mat.optString(quality, "-")));
            rules.append('\n');
        }
        if (p.files.size() > 96) throw new IllegalArgumentException("Слишком много ресурсов в наборе");
        StringBuilder text = new StringBuilder();
        for (String name : p.files.keySet()) text.append("B|").append(name).append('\n');
        p.config = text.append(rules).toString();
        if (p.config.getBytes(StandardCharsets.UTF_8).length > 60000) throw new IllegalArgumentException("Набор слишком большой");
        return p;
    }
    public static void activate(Context ctx, Plan plan) throws Exception {
        body = plan.config;
        revision = Math.max(revision + 1, SystemClock.elapsedRealtime());
        renew(ctx, true);
    }
    public static void renew(Context ctx, boolean enabled) throws Exception {
        long expires = enabled ? SystemClock.elapsedRealtime() + 10000 : 0;
        byte[] bytes = ("SKN1 " + expires + " " + revision + "\n" + body).getBytes(StandardCharsets.UTF_8);
        AtomicFile file = new AtomicFile(new File(ctx.getFilesDir(), CONFIG));
        FileOutputStream out = file.startWrite();
        try { out.write(bytes); file.finishWrite(out); }
        catch (Exception e) { file.failWrite(out); throw e; }
    }
    private ClientSkins() { }
}
