// Production code with mocked Unity calls; runs on the Android test emulator.
#define VM_DIR "/data/local/tmp/anodize-client-skin-test"
#define main visual_regression_main
#include "test_visuals.cpp"
#undef main
#include <sys/wait.h>

static void check_worker_report() {
    mkdir(VM_DIR,0700);
    unlink(OUT_PATH);
    pid_t child=fork(); assert(child>=0);
    if (!child) {
        // No Unity library/API in this process. A live worker must still report.
        assert(vm_start("test"));
        assert(vm_start("second entry"));
        usleep(300000);
        FILE* report=fopen(OUT_PATH,"r"); assert(report);
        char text[2000]{}; assert(fread(text,1,sizeof text-1,report)>0); fclose(report);
        assert(strstr(text,"visuals9 clientskins3\n"));
        assert(strstr(text,"api=no hook=no ticks=0 applied=0"));
        assert(strstr(text,"beat "));
        char pid[40];snprintf(pid,sizeof pid,"pid %d\n",getpid());assert(strstr(text,pid));
        _exit(0);
    }
    int result; assert(waitpid(child,&result,0)==child);
    assert(WIFEXITED(result) && WEXITSTATUS(result)==0);
    unlink(OUT_PATH); unlink(OUT_PATH ".tmp");
}

enum { SKIN_MESH_GET=100, SKIN_MESH_SET, SKIN_TRANSFORM, SKIN_ROT_GET, SKIN_ROT_SET,
       SKIN_POS_GET, SKIN_POS_SET, SKIN_SCALE_GET, SKIN_SCALE_SET,
       SKIN_FIND, SKIN_GO, SKIN_LAYER, SKIN_ACTIVE, SKIN_COMPONENT, SKIN_NAME, SKIN_MATERIAL,
       SKIN_PREFAB, SKIN_PREFAB_ROOT, SKIN_PREFAB_CHILD, SKIN_LOAD_MATERIAL, SKIN_SHADER };
struct Filter : Object { void* mesh=nullptr; clientskins::Quaternion rotation{}; Vec3 position{},scale{1,1,1}; };
static int fail_skin;
static MaterialArray skin_renderers, skin_materials;
static Filter* skin_filter;
static Object* skin_renderer;
static void* named_mesh;
static const char* source_mesh_name=client_skin_meshes[0].name;
static Object *prefab_root, *prefab_mesh, *prefab_material;
static Filter* prefab_filter;
static const char* prefab_mesh_name="M9_Bayonet";
static int skin_layer=8, mesh_writes;
static bool skin_active=true;
static Il2CppObject* skin_invoke(visuals::Method m, void* o, void** args, void** error) {
    int id=(int)(uintptr_t)m; *error=nullptr;
    if (id==fail_skin) { *error=(void*)1; return nullptr; }
    auto* f=(Filter*)o;
    switch(id) {
        case SKIN_FIND: return (Il2CppObject*)&skin_renderers;
        case SKIN_GO: return (Il2CppObject*)o;
        case SKIN_LAYER: return (Il2CppObject*)&skin_layer;
        case SKIN_ACTIVE: return (Il2CppObject*)&skin_active;
        case SKIN_COMPONENT: assert(o==skin_renderer); return (Il2CppObject*)skin_filter;
        case SKIN_PREFAB:
            assert(!strcmp((char*)args[0],"weapons/knifebayonet/knifebayonet_model/l0_lod0"));
            return (Il2CppObject*)prefab_root;
        case SKIN_PREFAB_ROOT: assert(o==prefab_root); return nullptr;
        case SKIN_PREFAB_CHILD:
            assert(o==prefab_root && *(bool*)args[1]);
            return (Il2CppObject*)prefab_filter;
        case SKIN_LOAD_MATERIAL: return (Il2CppObject*)prefab_material;
        case SKIN_SHADER: return (Il2CppObject*)&shaders[0];
        case SKIN_NAME: {
            static struct { char header[16]; int length; uint16_t chars[160]; } text{};
            const char* name = o == named_mesh ? source_mesh_name : o == prefab_mesh ? prefab_mesh_name : "PBR";
            text.length = (int)strlen(name); assert(text.length < 160);
            for (int i=0; i<text.length; i++) text.chars[i]=(unsigned char)name[i];
            return (Il2CppObject*)&text;
        }
        case SKIN_MATERIAL:
            skin_materials.length=1; skin_materials.items[0]=args[0];
            skin_renderer->materials=&skin_materials; return nullptr;
        case SKIN_MESH_GET: return (Il2CppObject*)f->mesh;
        case SKIN_MESH_SET: f->mesh=args[0]; mesh_writes++; return nullptr;
        case SKIN_TRANSFORM: return (Il2CppObject*)o;
        case SKIN_ROT_GET: return (Il2CppObject*)&f->rotation;
        case SKIN_ROT_SET: f->rotation=*(clientskins::Quaternion*)args[0]; return nullptr;
        case SKIN_POS_GET: return (Il2CppObject*)&f->position;
        case SKIN_POS_SET: f->position=*(Vec3*)args[0]; return nullptr;
        case SKIN_SCALE_GET: return (Il2CppObject*)&f->scale;
        case SKIN_SCALE_SET: f->scale=*(Vec3*)args[0]; return nullptr;
        default:return invoke(m,o,args,error);
    }
}
static clientskins::State changed(Object& r, Filter& f, MaterialArray& original, Object& oldmesh, Object& newmat, Object& newmesh) {
    clientskins::State s{};
    s.renderer=visuals::retain(&r);s.filter=visuals::retain(&f);
    s.originals=visuals::retain(&original);s.mesh=visuals::retain(&oldmesh);
    s.applied_material=visuals::retain(&newmat);s.applied_mesh=visuals::retain(&newmesh);
    s.mesh_changed=true;s.rotation={0,0,0,1};s.position={0,0,0};s.scale={1,1,1};return s;
}
static void write_cfg(const char* text) {
    mkdir(VM_DIR,0700);
    FILE* f=fopen(VM_DIR "/anodize_skins.cfg","w");assert(f);
    assert(fputs(text,f)>=0);fclose(f);clientskins::read_config();
}

static void check_skin_application(int scenario) {
    // 0: material only; 1: M9; 2: missing child; 3: wrong mesh;
    // 4: failed pose setter; 5: non-FPS layer; 6: inactive renderer.
    bool swap=scenario!=0;
    uint8_t klass[0xA0]{}, holder[0x20]{}, manager[0x90]{};
    Object local, other, renderer, oldmesh, original, wanted, type, prefab, m9mesh;
    uintptr_t root=(uintptr_t)klass, h=(uintptr_t)holder, pm=(uintptr_t)manager, lp=(uintptr_t)&local;
    memcpy(klass+0x90,&h,8); memcpy(holder+0x10,&pm,8); memcpy(manager+0x70,&lp,8);
    g_nsegs=1; g_segs[0]={(uintptr_t)&root-0xAC5E190,0,4096,0,false,false};
    MaterialArray materials; materials.length=1; materials.items[0]=&original;
    renderer.materials=&materials;
    Filter filter; filter.mesh=&oldmesh; filter.rotation={0,0,0,1};
    skin_filter=&filter; skin_renderer=&renderer; named_mesh=&oldmesh;
    Filter child; child.mesh=&m9mesh;
    child.rotation={0,0,.6f,.8f}; child.position={1,2,3}; child.scale={2,3,4};
    prefab_root=&prefab; prefab_filter=scenario==2 ? nullptr : &child;
    prefab_mesh=&m9mesh; prefab_material=&wanted;
    source_mesh_name=swap ? "ka_bar_LOD0" : client_skin_meshes[0].name;
    prefab_mesh_name=scenario==3 ? "ka_bar_LOD0" : "M9_Bayonet";
    skin_layer=scenario==5 ? 0 : 8; skin_active=scenario!=6;
    fail_skin=scenario==4 ? SKIN_POS_SET : 0;
    skin_renderers.length=1; skin_renderers.items[0]=&renderer;
    clientskins::find_all=(visuals::Method)SKIN_FIND;
    clientskins::get_go=(visuals::Method)SKIN_GO;
    clientskins::get_layer=(visuals::Method)SKIN_LAYER;
    clientskins::active=(visuals::Method)SKIN_ACTIVE;
    clientskins::component=(visuals::Method)SKIN_COMPONENT;
    clientskins::object_name=(visuals::Method)SKIN_NAME;
    clientskins::material_set=(visuals::Method)SKIN_MATERIAL;
    clientskins::renderer_type=visuals::retain(&type);
    clientskins::filter_type=visuals::retain(&type);
    clientskins::ready=clientskins::bundles_ready=true;
    clientskins::config.count=1;
    clientskins::config.revision=clientskins::applied_revision=10;
    clientskins::config.expires=vis_now()+10000;
    auto& rule=clientskins::config.rules[0];
    rule.source=swap ? 70 : client_skin_meshes[0].weapon;
    rule.wanted=swap ? 71 : rule.source;
    if (swap) {
        strcpy(rule.prefab,"weapons/knifebayonet/knifebayonet_model/l0_lod0");
        for (auto& path : rule.materials) strcpy(path,"pbr");
        clientskins::go_type=visuals::retain(&type);
        clientskins::material_type=visuals::retain(&type);
        clientskins::resources_load=(visuals::Method)SKIN_PREFAB;
        clientskins::go_component=(visuals::Method)SKIN_PREFAB_ROOT;
        clientskins::child_component=(visuals::Method)SKIN_PREFAB_CHILD;
        clientskins::load_asset=(visuals::Method)SKIN_LOAD_MATERIAL;
        clientskins::shader_get=(visuals::Method)SKIN_SHADER;
        clientskins::supported=fake_method(SHADER_SUPPORTED);
    } else {
        clientskins::assets[0].tried=true;
        clientskins::assets[0].material[0]=visuals::retain(&wanted);
    }
    usleep(260000); // Respect the real 250 ms scan throttle across scenarios.
    clientskins::tick(&other);
    assert(renderer.materials==&materials && filter.mesh==&oldmesh && !clientskins::applied_count);
    clientskins::tick(&local);
    if (scenario<=1) {
        assert(clientskins::applied_count==1 && clientskins::fps_count==1 && clientskins::matched_count==1);
        assert(((MaterialArray*)renderer.materials)->items[0]==&wanted);
        assert(!strcmp(clientskins::status,"applied to FPS renderers"));
        assert(filter.mesh==(swap ? &m9mesh : &oldmesh));
        if (swap) {
            assert(!memcmp(&filter.rotation,&child.rotation,sizeof child.rotation));
            assert(!memcmp(&filter.position,&child.position,sizeof child.position));
            assert(!memcmp(&filter.scale,&child.scale,sizeof child.scale));
            int writes=mesh_writes;
            usleep(260000);clientskins::tick(&local);
            assert(clientskins::applied_count==1 && mesh_writes==writes && filter.mesh==&m9mesh);
        }
    } else {
        assert(!clientskins::applied_count);
        assert(((MaterialArray*)renderer.materials)->items[0]==&original);
        if (scenario==2 || scenario==3) {
            assert(!strcmp(clientskins::status,"target mesh unavailable"));
            assert(filter.mesh==&oldmesh && !clientskins::pending_restore());
        }
        if (scenario==4) assert(!strcmp(clientskins::status,"renderer update failed"));
        if (scenario>=5) assert(!clientskins::fps_count && filter.mesh==&oldmesh);
    }
    fail_skin=0;
    clientskins::config.expires=0;
    clientskins::tick(&local);
    assert(((MaterialArray*)renderer.materials)->items[0]==&original);
    assert(filter.mesh==&oldmesh && filter.rotation.x==0 && filter.rotation.y==0 && filter.rotation.z==0 && filter.rotation.w==1);
    assert(filter.position.x==0 && filter.position.y==0 && filter.position.z==0);
    assert(filter.scale.x==1 && filter.scale.y==1 && filter.scale.z==1);
    assert(!clientskins::pending_restore());
    visuals::release(clientskins::renderer_type); visuals::release(clientskins::filter_type);
    visuals::release(clientskins::go_type); visuals::release(clientskins::material_type);
    assert(handles.empty());
    clientskins::ready=false; g_nsegs=0;
}
int main() {
    check_worker_report();
    visual_regression_main();
    il2cpp::runtime_invoke=skin_invoke;
    clientskins::materials_get=fake_method(GET_MATERIALS);
    clientskins::materials_set=fake_method(MATERIALS);
    clientskins::mesh_get=(visuals::Method)SKIN_MESH_GET;
    clientskins::mesh_set=(visuals::Method)SKIN_MESH_SET;
    clientskins::transform_get=(visuals::Method)SKIN_TRANSFORM;
    clientskins::rotation_get=(visuals::Method)SKIN_ROT_GET;
    clientskins::rotation_set=(visuals::Method)SKIN_ROT_SET;
    clientskins::position_get=(visuals::Method)SKIN_POS_GET;
    clientskins::position_set=(visuals::Method)SKIN_POS_SET;
    clientskins::scale_get=(visuals::Method)SKIN_SCALE_GET;
    clientskins::scale_set=(visuals::Method)SKIN_SCALE_SET;
    for (int scenario=0;scenario<5;scenario++) {
        Object renderer, original_mat, original_mesh, desired_mat, desired_mesh, game_mat, game_mesh;
        MaterialArray original;original.length=1;original.items[0]=&original_mat;
        MaterialArray current=original;current.items[0]=&desired_mat;renderer.materials=&current;
        Filter filter;filter.mesh=&desired_mesh;filter.rotation={0,0,0.7f,0.7f};
        auto s=changed(renderer,filter,original,original_mesh,desired_mat,desired_mesh);
        if(scenario==1)fail_skin=SKIN_ROT_SET;
        if(scenario==2)fail_method=MATERIALS;
        if(scenario==3){current.items[0]=&game_mat;filter.mesh=&game_mesh;}
        if(scenario==4)renderer.live=false;
        bool ok=clientskins::restore(s);
        if(scenario==1||scenario==2){
            assert(!ok && s.renderer && filter.mesh==&desired_mesh);
            fail_skin=fail_method=0;assert(clientskins::restore(s));
        }else assert(ok);
        if(scenario<3){assert(((MaterialArray*)renderer.materials)->items[0]==&original_mat);assert(filter.mesh==&original_mesh);assert(filter.rotation.w==1);}
        if(scenario==3){assert(current.items[0]==&game_mat && filter.mesh==&game_mesh);}
        assert(!s.renderer && handles.empty());
    }
    for (int scenario=0;scenario<7;scenario++) check_skin_application(scenario);
    puts("Knife -> M9: child prefab loading, local/FPS filtering, mesh/pose application, repeat tick, failure and restore checks passed");
    char config[2048];
    snprintf(config,sizeof config,"SKN1 %llu 1\nB|test_bundle\nR|70|71|test_bundle|weapons/knifebayonet/knifebayonet_model/l0_lod0|pbr|spec|bump|diffuse\n",(unsigned long long)vis_now()+10000);
    write_cfg(config);assert(clientskins::requested() && clientskins::config.count==1);
    write_cfg("SKN1 0 0\n");assert(!clientskins::requested());
    snprintf(config,sizeof config,"SKN1 %llu 2\nB|../invalid\n",(unsigned long long)vis_now()+10000);
    write_cfg(config);assert(!clientskins::requested());
    snprintf(config,sizeof config,"SKN1 %llu 3\nB|test_bundle\nR|70|71|test_bundle|prefab|pbr\n",(unsigned long long)vis_now()+10000);
    write_cfg(config);assert(!clientskins::requested());
    snprintf(config,sizeof config,"SKN1 %llu 4\nB|test_bundle\nR|70|71|test_bundle|prefab|pbr|spec|bump|diffuse\nR|70|71|test_bundle|prefab|pbr|spec|bump|diffuse\n",(unsigned long long)vis_now()+10000);
    write_cfg(config);assert(!clientskins::requested());
    unlink(VM_DIR "/anodize_skins.cfg");unlink(OUT_PATH);unlink(OUT_PATH ".tmp");rmdir(VM_DIR);
    puts("Client skins: early worker report, material/mesh restore, retry, renderer reuse, destruction and configuration checks passed");
}
