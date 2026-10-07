import com.theone.galdachanger.utils.ClientSkins;
import com.theone.galdachanger.utils.SkinConfig;
import android.content.ContextWrapper;
import android.os.SystemClock;
import org.json.JSONArray;
import org.json.JSONObject;
import java.io.File;
import java.lang.reflect.Field;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Collections;
import java.util.Map;

/** Run with Android app_process; uses the production planner and lease writer. */
public class TestClientSkins {
    private static void check(boolean ok) { if (!ok) throw new AssertionError(); }
    private static Field field(String name) throws Exception {
        Field f=ClientSkins.class.getDeclaredField(name);f.setAccessible(true);return f;
    }
    public static void main(String[] args) throws Exception {
        JSONObject catalog=new JSONObject(new String(Files.readAllBytes(new File(args[0]).toPath()),"UTF-8"));
        @SuppressWarnings("unchecked") Map<String,JSONObject> weapons=(Map<String,JSONObject>)field("weapons").get(null);
        JSONArray list=catalog.getJSONArray("weapons");
        for(int i=0;i<list.length();i++){JSONObject w=list.getJSONObject(i);weapons.put(w.getString("name"),w);}
        field("bundles").set(null,catalog.getJSONObject("bundles"));
        int count=0;
        for(String weapon:ClientSkins.weapons()) for(String skin:ClientSkins.skins(weapon)) {
            ClientSkins.Plan p=ClientSkins.plan(Collections.singletonList(new SkinConfig.Pair(weapon,"Default",weapon,skin)));
            check(!p.files.isEmpty() && p.config.contains("\nR|"));count++;
        }
        SkinConfig.Pair knife=new SkinConfig.Pair("Knife","Default","M9 Bayonet",ClientSkins.skins("M9 Bayonet").get(0));
        ClientSkins.Plan plan=ClientSkins.plan(Collections.singletonList(knife));check(plan.config.contains("R|70|71|"));
        int refused=0;
        try {ClientSkins.plan(Arrays.asList(knife,knife));}catch(IllegalArgumentException expected){refused++;}
        try {ClientSkins.plan(Collections.singletonList(new SkinConfig.Pair("AKR","Default","M9 Bayonet",knife.wantSkin)));}catch(IllegalArgumentException expected){refused++;}
        try {ClientSkins.plan(Collections.singletonList(new SkinConfig.Pair("Knife","Default","Mantis",ClientSkins.skins("Mantis").get(0))));}catch(IllegalArgumentException expected){refused++;}
        try {ClientSkins.plan(Collections.emptyList());}catch(IllegalArgumentException expected){refused++;}
        check(refused==4);
        File directory=new File(args[1]);check(directory.mkdirs() || directory.isDirectory());
        ContextWrapper context=new ContextWrapper(null){@Override public File getFilesDir(){return directory;}};
        ClientSkins.activate(context,plan);
        String first=new String(Files.readAllBytes(new File(directory,ClientSkins.CONFIG).toPath()),"UTF-8");
        String[] header=first.split("\n",2)[0].split(" ");
        check(header[0].equals("SKN1") && Long.parseLong(header[1])>SystemClock.elapsedRealtime());
        check(first.endsWith(plan.config));
        ClientSkins.renew(context,false);
        String stopped=new String(Files.readAllBytes(new File(directory,ClientSkins.CONFIG).toPath()),"UTF-8");
        check(stopped.startsWith("SKN1 0 "+header[2]+"\n"));
        check(new File(directory,ClientSkins.CONFIG).delete());check(directory.delete());
        System.out.println("Client skin planner: "+count+" skins, rigid knife, invalid pairs and atomic lease checks passed");
    }
}
