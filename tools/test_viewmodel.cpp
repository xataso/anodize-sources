// Run on ARM64 Android. Real camera selection, FOV/XYZ lifecycle and config parser.
#define VM_DIR "/data/local/tmp/anodize-viewmodel-test"
#define main visuals_regression_main
#include "test_visuals.cpp"
#undef main

enum { VM_GO=100, VM_ACTIVE, VM_TRANSFORM, VM_POSITION_SET };
struct TestCamera : Object {
    Bone transform;
    bool active=true, enabled=true;
    float depth=0;
    const char* name="WorldCamera";
};
static TestCamera world, hands, inactive;
static MaterialArray cameras;
static int position_writes, camera_queries;
static Il2CppObject* vm_invoke(visuals::Method m, void* object, void** args, void** error) {
    *error=nullptr;
    switch ((uintptr_t)m) {
        case VM_GO: return (Il2CppObject*)object;
        case VM_ACTIVE: return (Il2CppObject*)&((TestCamera*)object)->active;
        case VM_TRANSFORM: return (Il2CppObject*)&((TestCamera*)object)->transform;
        case VM_POSITION_SET:
            ((Bone*)object)->point=*(Vec3*)args[0]; position_writes++; return nullptr;
        default: return invoke(m,object,args,error);
    }
}
static void write_config(const char* text) {
    FILE* f=fopen(CFG_PATH,"w"); assert(f); fputs(text,f); fclose(f); read_cfg();
}
int main() {
    mkdir(VM_DIR,0700);
    visuals_regression_main();
    il2cpp::runtime_invoke=vm_invoke;
    vm_get_go=(visuals::Method)VM_GO; vm_active=(visuals::Method)VM_ACTIVE;
    vm_get_transform=(visuals::Method)VM_TRANSFORM;
    vm_get_position=fake_method(BONE_POSITION); vm_set_position=(visuals::Method)VM_POSITION_SET;
    vm_camera_type=visuals::retain(&world); vm_find_cameras=nullptr;
    vm_find_icall=[](void* type)->void* { assert(type==&world); camera_queries++; return &cameras; };
    cam_all=find_cameras;
    cam_main=[]()->void* { return &world; };
    cam_geten=[](void* o) { return ((TestCamera*)o)->enabled; };
    cam_getdepth=[](void* o) { return ((TestCamera*)o)->depth; };
    cam_getname=[](void* o)->void* {
        static struct { char head[16]; int length; uint16_t chars[40]; } text{};
        const char* name=((TestCamera*)o)->name; text.length=0;
        while (*name && text.length<40) text.chars[text.length++]=*name++;
        return &text;
    };
    hands.name="FPS Camera"; hands.depth=1; hands.fov=65;
    inactive.name="Weapon Preview"; inactive.depth=10; inactive.active=false;
    cameras.length=3; cameras.items[0]=&world; cameras.items[1]=&inactive; cameras.items[2]=&hands;
    g_want_idx=-1; g_want_hook=1; g_want_fov=95; g_want_offset={.1f,-.2f,.3f};
    vm_tick();
    assert(g_nrows==2 && visuals::target(vm_camera)==&hands);
    assert(hands.fov==95 && world.fov==60 && inactive.fov==60);
    assert(same_position(hands.transform.point,{-.1f,.2f,-.3f}));
    assert(!vm_strcmp(vm_status,"applied"));
    int writes=position_writes, queries=camera_queries;
    for(int i=0;i<100;i++) vm_tick();
    assert(position_writes==writes && camera_queries==queries); // No drift or per-player enumeration.
    hands.transform.point={.2f,.1f,.05f}; // The game's animation changed its baseline.
    vm_tick();
    assert(same_position(hands.transform.point,{.1f,.3f,-.25f}));
    g_want_offset={-.1f,0,0}; vm_tick();
    assert(same_position(hands.transform.point,{.3f,.1f,.05f}));
    g_want_fov=0; vm_tick();
    assert(hands.fov==65 && !vm_camera && !vm_transform);
    assert(same_position(hands.transform.point,{.2f,.1f,.05f}));
    g_want_fov=95; g_want_idx=0; vm_tick(); // Even an explicit world-camera pick must not modify it.
    assert(!vm_camera && world.fov==60 && same_position(world.transform.point,{}));
    hands.enabled=false; g_want_idx=-1; vm_tick();
    assert(!vm_camera);
    queries=camera_queries;
    for(int i=0;i<100;i++) vm_tick();
    assert(camera_queries==queries); // Missing hands camera must not allocate every callback.
    visuals::release(vm_camera_type);
    write_config("100 -1 1 0.12 -0.08 0.2\n");
    assert(g_want_fov==100 && same_position(g_want_offset,{.12f,-.08f,.2f}));
    for(const char* bad:{"90 -1 1 nan 0 0", "90 -1 1 0.5 0", "90 -1 1 2 0 0", "90 -1 1 0 0 0 extra"}) {
        write_config(bad); assert(g_want_fov==100 && same_position(g_want_offset,{.12f,-.08f,.2f}));
    }
    write_config("85 -1 1\n"); assert(g_want_fov==85 && same_position(g_want_offset,{}));
    write_config("0 -1 0 0 0 0\n"); assert(!g_want_hook && !g_want_fov);
    unlink(CFG_PATH); unlink(OUT_PATH); rmdir(VM_DIR);
    puts("Viewmodel: camera fallback, active filtering, world exclusion, FOV/XYZ, animation, reset and config passed");
}
