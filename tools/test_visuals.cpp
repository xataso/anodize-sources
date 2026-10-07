// Build with NDK aarch64-linux-android24-clang++ -std=c++17 tools/test_visuals.cpp
//   -llog -ldl -o build/test_visuals, then run on an arm64 Android device.
// Includes production code; mocks only the Unity API. No game or injection required.
#define VIEWMODEL_SELF_TEST
#include "../app/src/main/cpp/viewmodel.cpp"
#include <cassert>
#include <map>
#include <deque>
#include <string>

enum MethodId { ALIVE=1, ALLOC, TARGET, FREE, MATERIALS, OCCLUSION, OFFSCREEN,
                DESTROY, FOV_GET, FOV_SET, BONE_POSITION, BONE_PARENT, PROJECT,
                SHADER_FIND, SHADER_SUPPORTED, MATERIAL_CTOR, HAS_PROPERTY,
                SET_INT, SET_COLOR, QUEUE, GET_MATERIALS, CLONE_ARRAY, SET_ARRAY,
                GET_OCCLUSION, GET_OFFSCREEN, SET_FLOAT, BUNDLE_LOAD, BUNDLE_ASSET, CHILDREN };
static visuals::Method fake_method(MethodId id) { return (visuals::Method)(uintptr_t)id; }
struct Object {
    void* klass = nullptr;
    bool live = true;
    void* materials = nullptr;
    bool occlusion = false, offscreen = true;
    float fov = 60.f;
};
struct Bone : Object { Vec3 point; Bone* parent = nullptr; };
static std::map<uintptr_t, void*> handles;
static uintptr_t next_handle;
static int fail_method, material_writes, fov_writes, original_calls;
struct MaterialArray { char header[24]{}; uint64_t length = 2; void* items[4]{}; };
static std::deque<MaterialArray> arrays;
static Object shaders[1], new_material;
static int available_shader = -1, constructed_shader = -1;
static bool supports_shader = true, has_color = true;
static std::map<std::string, int> shader_ints;
static std::map<std::string, float> shader_floats;
static Object bundle_object;
static bool bundle_available;
static void* child_array;

static Il2CppObject* invoke(visuals::Method method, void* object, void** args, void** exception) {
    static uintptr_t boxed_handle;
    static bool boxed_bool;
    static float boxed_float;
    static Vec3 boxed_point;
    int id = (int)(uintptr_t)method;
    *exception = nullptr;
    if (id == fail_method) { *exception = &boxed_handle; return nullptr; }
    auto* o = (Object*)object;
    switch (id) {
        case CHILDREN: return (Il2CppObject*)child_array;
        case ALLOC:
            boxed_handle = ++next_handle;
            handles[boxed_handle] = args[0];
            return (Il2CppObject*)&boxed_handle;
        case TARGET: return (Il2CppObject*)handles.at(*(uintptr_t*)object);
        case FREE: handles.erase(*(uintptr_t*)object); break;
        case SHADER_FIND:
            for (int i = 0; i < 1; i++)
                if (vm_strcmp((char*)args[0], visuals::shader_names[i]) == 0)
                    return available_shader == i ? (Il2CppObject*)&shaders[i] : nullptr;
            return nullptr;
        case SHADER_SUPPORTED: boxed_bool = supports_shader; return (Il2CppObject*)&boxed_bool;
        case BUNDLE_LOAD: return bundle_available ? (Il2CppObject*)&bundle_object : nullptr;
        case BUNDLE_ASSET:
            assert(vm_strcmp((char*)args[0],"assets/anodize/glow.shader")==0);
            return (Il2CppObject*)&shaders[0];
        case MATERIAL_CTOR:
            for (int i = 0; i < 1; i++) if (args[0] == &shaders[i]) constructed_shader = i;
            break;
        case HAS_PROPERTY: boxed_bool = has_color; return (Il2CppObject*)&boxed_bool;
        case SET_INT: shader_ints[(char*)args[0]] = *(int*)args[1]; break;
        case SET_COLOR: assert(((float*)args[1])[3] > 0); break;
        case SET_FLOAT: shader_floats[(char*)args[0]]=*(float*)args[1]; break;
        case QUEUE: assert(*(int*)args[0] == 4000); break;
        case GET_MATERIALS: // Unity returns a new array, not the renderer's storage.
            arrays.push_back(*(MaterialArray*)o->materials);
            return (Il2CppObject*)&arrays.back();
        case CLONE_ARRAY:
            arrays.push_back(*(MaterialArray*)object);
            return (Il2CppObject*)&arrays.back();
        case SET_ARRAY: ((MaterialArray*)object)->items[*(int*)args[1]] = args[0]; break;
        case GET_OCCLUSION: boxed_bool = o->occlusion; return (Il2CppObject*)&boxed_bool;
        case GET_OFFSCREEN: boxed_bool = o->offscreen; return (Il2CppObject*)&boxed_bool;
        case ALIVE:
            boxed_bool = ((Object*)args[0])->live;
            return (Il2CppObject*)&boxed_bool;
        case MATERIALS: o->materials = args[0]; material_writes++; break;
        case OCCLUSION: o->occlusion = *(bool*)args[0]; break;
        case OFFSCREEN: o->offscreen = *(bool*)args[0]; break;
        case DESTROY: ((Object*)args[0])->live = false; break;
        case FOV_GET: boxed_float = o->fov; return (Il2CppObject*)&boxed_float;
        case FOV_SET: o->fov = *(float*)args[0]; fov_writes++; break;
        case BONE_POSITION: boxed_point = ((Bone*)object)->point; return (Il2CppObject*)&boxed_point;
        case BONE_PARENT: return (Il2CppObject*)((Bone*)object)->parent;
        case PROJECT: {
            auto p = *(Vec3*)args[0];
            boxed_point = {.5f + p.x / 10.f, .5f + p.y / 10.f, p.z};
            return (Il2CppObject*)&boxed_point;
        }
        default: assert(false);
    }
    return nullptr;
}

static void check_chams_fallback_and_refresh() {
    il2cpp::string_new = [](const char* s) { return (Il2CppString*)s; };
    il2cpp::object_new = [](const Il2CppClass*) {
        new_material = Object{};
        return (Il2CppObject*)&new_material;
    };
    visuals::shader_find = fake_method(SHADER_FIND);
    visuals::shader_supported = fake_method(SHADER_SUPPORTED);
    visuals::material_ctor = fake_method(MATERIAL_CTOR);
    visuals::has_property = fake_method(HAS_PROPERTY);
    visuals::set_float = fake_method(SET_FLOAT);
    visuals::set_color = fake_method(SET_COLOR);
    visuals::queue = fake_method(QUEUE); visuals::get_materials = fake_method(GET_MATERIALS);
    visuals::clone_array = fake_method(CLONE_ARRAY); visuals::set_array = fake_method(SET_ARRAY);
    visuals::get_occlusion = fake_method(GET_OCCLUSION);
    visuals::get_offscreen = fake_method(GET_OFFSCREEN);
    for (int candidate = 0; candidate < 1; candidate++) {
        available_shader = candidate;
        visuals::chams_retry = 0;
        assert(visuals::make_chams() == &new_material);
        assert(constructed_shader == candidate && visuals::shader_status == candidate + 1);
        assert(shader_floats["_FresnelFilling"] == 1.f && shader_floats["_OriginalOverlay"] == 0.f);
        assert(shader_floats["_BehindWalls"] == 1.f && shader_floats["_Exponent"] > 0.f);
        Object original_a, original_b, changed;
        MaterialArray initial; initial.items[0] = &original_a; initial.items[1] = &original_b;
        Object renderer; renderer.materials = &initial;
        renderer.occlusion = true; renderer.offscreen = false;
        visuals::PlayerState tracked{};
        tracked.count=1;
        auto& state=tracked.renderers[0]; state.renderer = visuals::retain(&renderer);
        visuals::apply_chams(state, &renderer, true);
        auto applied = (MaterialArray*)renderer.materials;
        assert(applied->items[0] == &new_material && applied->items[1] == &new_material);
        assert(!renderer.occlusion && renderer.offscreen);
        int writes = material_writes;
        visuals::apply_chams(state, &renderer, true);
        assert(material_writes == writes); // No redundant assignment when still applied.
        MaterialArray children; children.length=1; children.items[0]=&renderer;
        child_array=&children;
        visuals::children=fake_method(CHILDREN);
        visuals::renderer_type=visuals::retain(&renderer);
        size_t array_count=arrays.size(), handle_count=handles.size();
        for (int i=0;i<100;i++) {
            visuals::scan(tracked,nullptr,1000+i*1000,false);
            assert(state.originals && state.renderer && tracked.count==1);
        }
        assert(material_writes==writes && arrays.size()==array_count && handles.size()==handle_count);
        puts("100 unchanged model rescans: 0 material writes, 0 material array allocations");
        fail_method=CHILDREN;
        visuals::scan(tracked,nullptr,102000,false);
        assert(state.originals && state.renderer && tracked.count==1);
        fail_method=0;
        visuals::release(visuals::renderer_type); child_array=nullptr;
        MaterialArray replaced = *applied; replaced.items[1] = &changed;
        renderer.materials = &replaced;
        visuals::apply_chams(state, &renderer, true);
        assert(material_writes == writes + 1);
        assert(((MaterialArray*)renderer.materials)->items[1] == &new_material);
        visuals::apply_chams(state, &renderer, false);
        auto restored = (MaterialArray*)renderer.materials;
        assert(restored->items[0] == &original_a && restored->items[1] == &changed);
        assert(renderer.occlusion && !renderer.offscreen);
        visuals::release(state.renderer);
        assert(visuals::destroy_chams() && handles.empty());
    }
    for (int scenario = 0; scenario < 4; scenario++) {
        available_shader = scenario == 0 ? -1 : 0;
        supports_shader = scenario != 1;
        has_color = scenario != 2;
        fail_method = scenario == 3 ? SET_COLOR : 0;
        visuals::chams_retry = 0;
        assert(!visuals::make_chams() && !visuals::chams_ready);
        assert(handles.empty() && visuals::shader_status == -1);
    }
    fail_method = 0; supports_shader = has_color = true;
    available_shader = -1;
    visuals::bundle_load=fake_method(BUNDLE_LOAD);
    visuals::bundle_asset=fake_method(BUNDLE_ASSET);
    visuals::shader_type=visuals::retain(&shaders[0]);
    bundle_available=false; visuals::chams_retry=0;
    assert(!visuals::make_chams() && !visuals::glow_bundle);
    bundle_available=true; visuals::chams_retry=0;
    assert(visuals::make_chams()==&new_material && visuals::glow_bundle);
    assert(visuals::destroy_chams());
    // Shader.Find may be stripped; the bundled shader must still load.
    visuals::shader_find=nullptr; visuals::chams_retry=0;
    assert(visuals::make_chams()==&new_material);
    assert(visuals::destroy_chams());
    // The preset bundle keeps the finish when the player strips setters.
    visuals::Method* optional[] = {&visuals::set_color, &visuals::set_float,
        &visuals::queue, &visuals::has_property, &visuals::shader_supported};
    visuals::Method saved[5];
    for (int i=0; i<5; ++i) { saved[i]=*optional[i]; *optional[i]=nullptr; }
    for (int repeat=0; repeat<3; ++repeat) {
        visuals::chams_retry=0;
        assert(visuals::make_chams()==&new_material);
        assert(visuals::chams_ready && visuals::shader_status==1);
        assert(visuals::destroy_chams());
    }
    fail_method=MATERIAL_CTOR; visuals::chams_retry=0;
    assert(!visuals::make_chams() && !visuals::chams_ready);
    fail_method=0;
    visuals::material_ctor=nullptr; visuals::chams_retry=0;
    assert(!visuals::make_chams() && visuals::shader_status==-2);
    assert(vm_strstr(visuals::chams_error,"Material..ctor"));
    visuals::material_ctor=fake_method(MATERIAL_CTOR);
    // Never use an unrelated shader's defaults when the bundle is missing.
    visuals::release(visuals::glow_bundle); bundle_available=false;
    available_shader=0; visuals::shader_find=fake_method(SHADER_FIND);
    visuals::chams_retry=0;
    assert(!visuals::make_chams() && !visuals::chams_ready);
    for (int i=0; i<5; ++i) *optional[i]=saved[i];
    visuals::shader_find=fake_method(SHADER_FIND);
    visuals::release(visuals::glow_bundle); visuals::release(visuals::shader_type);
    visuals::bundle_load=visuals::bundle_asset=nullptr;
    assert(handles.empty());
}

static void check_skeleton_without_chams_shader() {
    Bone rig[4];
    rig[0].point = {0, 0, 10};
    rig[1].point = {0, .5f, 10}; rig[1].parent = &rig[0];
    rig[2].point = {0, 1, 10}; rig[2].parent = &rig[1];
    rig[3].point = {0, 1.01f, 10}; rig[3].parent = &rig[2];
    struct { char header[24]; uint64_t length; void* items[4]; } array{};
    array.length = 4;
    for (int i = 0; i < 4; i++) array.items[i] = &rig[i];
    visuals::RenderState r{};
    r.bones = visuals::retain(&array);
    visuals::position = fake_method(BONE_POSITION);
    visuals::parent = fake_method(BONE_PARENT);
    visuals::viewport = fake_method(PROJECT);
    Object renderer, camera;
    int writes = material_writes;
    for (bool chams : {false, true, false}) {
        visuals::apply_chams(r, &renderer, chams); // No shader exists in this fixture.
        EspPlayer result{};
        visuals::skeleton(r, &camera, result);
        assert(result.segment_count == 2); // Finger helper is excluded, both body bones remain.
        assert(result.segments[0].x1 == .5f && result.segments[0].y2 == .5f);
        assert(material_writes == writes && !r.originals);
    }
    rig[1].live = false;
    EspPlayer result{};
    visuals::skeleton(r, &camera, result);
    assert(result.segment_count == 0); // No segment may use a destroyed parent.
    visuals::release(r.bones);
    assert(handles.empty());
}

static visuals::RenderState saved_renderer(Object& renderer, Object& original) {
    visuals::RenderState r{};
    r.renderer = visuals::retain(&renderer);
    r.originals = visuals::retain(&original);
    r.occlusion = true;
    r.offscreen = false;
    r.changed_occlusion = r.changed_offscreen = true;
    return r;
}

static void check_render_restore() {
    Object renderer, original, replacement;
    renderer.materials = &replacement;
    auto r = saved_renderer(renderer, original);
    for (int failure : {TARGET, ALIVE, MATERIALS}) {
        fail_method = failure;
        assert(!visuals::restore(r));
        assert(r.originals && r.changed_occlusion && r.changed_offscreen);
        assert(renderer.materials == &replacement);
    }
    fail_method = OCCLUSION;
    assert(!visuals::restore(r));
    assert(!r.originals && renderer.materials == &original);
    int writes = material_writes;
    fail_method = OFFSCREEN;
    assert(!visuals::restore(r));
    assert(!r.changed_occlusion && r.changed_offscreen && renderer.occlusion);
    fail_method = 0;
    assert(visuals::restore(r));
    assert(!r.changed_offscreen && !renderer.offscreen && material_writes == writes);
    assert(visuals::restore(r)); // Idempotent; no repeated material assignment.
    visuals::release(r.renderer);

    r = saved_renderer(renderer, original);
    renderer.live = false;
    fail_method = MATERIALS;
    assert(visuals::restore(r)); // A confirmed destroyed renderer needs no setter.
    assert(!r.originals && !r.changed_occlusion && !r.changed_offscreen);
    visuals::release(r.renderer);
    fail_method = 0;

    renderer.live = true;
    auto& player = visuals::players[0];
    player.id = 1;
    player.renderers[0] = saved_renderer(renderer, original);
    visuals::chams_material = visuals::retain(&replacement);
    visuals::chams_ready = true;
    assert(!visuals::destroy_chams()); // Still referenced by a renderer.
    fail_method = MATERIALS;
    assert(!visuals::clear(player) && player.id && player.renderers[0].originals);
    fail_method = 0;
    assert(visuals::clear(player) && !player.id);
    fail_method = DESTROY;
    assert(!visuals::destroy_chams() && visuals::chams_material);
    fail_method = 0;
    assert(visuals::destroy_chams() && !visuals::chams_material && !replacement.live);
    assert(!visuals::pending_restore() && handles.empty());

    replacement.live = true;
    renderer.materials = &replacement;
    renderer.occlusion = false; renderer.offscreen = true;
    player.id = 1;
    player.renderers[0] = saved_renderer(renderer, original);
    visuals::chams_material = visuals::retain(&replacement);
    visuals::chams_ready = visuals::ready = true;
    vis_flags = ESP_CHAMS; vis_expires = vis_now() - 1;
    fail_method = ALIVE;
    visuals::tick(nullptr);
    assert(visuals::pending_restore() && replacement.live);
    fail_method = 0;
    visuals::tick(nullptr); // Expired worker lease cleans up on the next Unity tick.
    assert(!visuals::pending_restore() && handles.empty() && !replacement.live);
    assert(renderer.materials == &original && renderer.occlusion && !renderer.offscreen);
    visuals::ready = false;
    vis_flags = 0;
}

static Object camera_a, camera_b;
static struct { char header[24]; uint64_t length; void* items[2]; } camera_array;
static void* all_cameras() { return &camera_array; }
static float get_fov(void* camera) { return ((Object*)camera)->fov; }
static void set_fov(void* camera, float fov) { ((Object*)camera)->fov = fov; }

static void check_camera_restore() {
    camera_b.fov = 70.f;
    camera_array.length = 2;
    camera_array.items[0] = &camera_a;
    camera_array.items[1] = &camera_b;
    cam_all = all_cameras; cam_getfov = get_fov; cam_setfov = set_fov;
    g_api_ok = 1; g_want_hook = 1; g_want_fov = 100.f; g_want_idx = 0;
    vm_tick();
    assert(camera_a.fov == 100.f && vm_original_fov == 60.f);
    g_want_idx = 1;
    fail_method = FOV_SET;
    vm_tick();
    assert(camera_a.fov == 100.f && camera_b.fov == 70.f && vm_camera);
    fail_method = 0;
    vm_tick();
    assert(camera_a.fov == 60.f && camera_b.fov == 100.f && vm_original_fov == 70.f);
    g_want_hook = 0; // Safe mode must restore even while visuals need the callback.
    vis_flags = ESP_CHAMS; vis_expires = vis_now() + 10000;
    fail_method = ALIVE;
    vm_tick();
    assert(vm_camera && camera_b.fov == 100.f);
    fail_method = 0;
    vm_tick();
    assert(!vm_camera && camera_b.fov == 70.f && handles.empty());
    int writes = fov_writes;
    vm_tick();
    assert(fov_writes == writes);
    vis_flags = 0;
    g_want_hook = 1; g_want_idx = 0;
    vm_tick();
    assert(vm_camera);
    camera_a.live = false;
    g_want_fov = 0;
    writes = fov_writes;
    vm_tick();
    assert(!vm_camera && handles.empty() && fov_writes == writes);
    camera_a.live = true;
}

static void original_late_update(void* object, void* method) {
    assert(object == &camera_a && method == &camera_b);
    original_calls++;
}
static void other_late_update(void*, void*) {}

static void check_chams_without_rig() {
    Object renderer, type;
    MaterialArray list;
    list.length = 1; list.items[0] = &renderer;
    child_array = &list;
    visuals::children = fake_method(CHILDREN);
    visuals::renderer_type = visuals::retain(&type);
    visuals::bones = nullptr;
    visuals::PlayerState state{};
    visuals::scan(state, nullptr, vis_now(), false);
    assert(state.count == 1 && state.renderers[0].renderer && !state.renderers[0].bones);
    Object replacement;
    uintptr_t old_handle=state.renderers[0].renderer;
    list.items[0]=&replacement;
    visuals::scan(state,nullptr,vis_now(),false);
    assert(state.count==1 && visuals::target(state.renderers[0].renderer)==&replacement);
    assert(!handles.count(old_handle));
    list.length=0;
    visuals::scan(state,nullptr,vis_now(),false);
    assert(state.count==0);
    assert(visuals::clear(state));
    list.length=1;
    visuals::scan(state, nullptr, vis_now(), true);
    assert(state.count == 0); // A skeleton still requires a usable rig.
    visuals::release(visuals::renderer_type);
    child_array = nullptr;
    assert(handles.empty());
}

static void check_detached_body_renderer() {
    unsigned char player[0x50]{}, view[0x48]{}, lod[0x38]{};
    auto link = [](void* at, void* value) { memcpy(at, &value, sizeof value); };
    link(player+0x48, view); link(view+0x40, lod);
    Object renderer, replacement, original, type;
    visuals::mesh_class = (Il2CppClass*)&type;
    renderer.klass = replacement.klass = &type;
    MaterialArray materials; materials.length=1; materials.items[0]=&original;
    renderer.materials = replacement.materials = &materials;
    link(lod+0x30, &renderer);
    MaterialArray empty; empty.length=0;
    child_array=&empty; // No renderers under the controller, as on the phone.
    visuals::children=fake_method(CHILDREN);
    visuals::PlayerState state{};
    visuals::scan(state, player, vis_now(), false);
    assert(state.count==1 && visuals::target(state.renderers[0].renderer)==&renderer);
    available_shader=0; visuals::chams_retry=0;
    visuals::apply_chams(state.renderers[0], &renderer, true);
    assert(state.renderers[0].originals);
    link(lod+0x30, &replacement); // LOD/skin replacement restores the old mesh first.
    visuals::scan(state, player, vis_now(), false);
    assert(state.count==1 && visuals::target(state.renderers[0].renderer)==&replacement);
    assert(((MaterialArray*)renderer.materials)->items[0]==&original);
    replacement.klass=nullptr;
    visuals::scan(state, player, vis_now(), false);
    assert(state.count==0); // Never call Unity on an unverified object type.
    assert(visuals::clear(state) && visuals::destroy_chams() && handles.empty());
    visuals::mesh_class=nullptr; child_array=nullptr;
    puts("Detached body renderer: discovery, LOD replacement and type validation passed");
}

static void check_hook_restore() {
    size_t size = (size_t)sysconf(_SC_PAGESIZE);
    void* page = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED);
    lu_mi = (Il2CppMethod*)page;
    auto slot = (void**)((char*)page + il2cpp::offset::il2cpp_method_pointer);
    *slot = (void*)original_late_update;
    assert(mprotect(page, size, PROT_READ) == 0);
    g_want_hook = 1; g_want_fov = 0;
    hook_lu();
    assert(!g_hooked); // ESP having injected the library does not enable FOV.
    g_want_fov = 100;
    hook_lu();
    assert(g_hooked && *slot == (void*)hk_lu && page_prot((uintptr_t)slot) == PROT_READ);
    g_want_fov = 0;
    hk_lu(&camera_a, &camera_b);
    assert(!g_hooked && *slot == (void*)original_late_update && original_calls == 1);
    hk_lu(&camera_a, &camera_b); // A callback dispatched before removal remains safe.
    assert(original_calls == 2);
    vis_flags = ESP_CHAMS; vis_expires = vis_now() + 10000;
    hook_lu();
    assert(g_hooked);
    vis_expires = vis_now() - 1;
    assert(!hook_requested());
    assert(mprotect(page, size, PROT_READ | PROT_WRITE) == 0);
    *slot = (void*)other_late_update;
    assert(mprotect(page, size, PROT_READ) == 0);
    unhook_lu();
    assert(*slot == (void*)other_late_update); // Never overwrite another owner.
    assert(mprotect(page, size, PROT_READ | PROT_WRITE) == 0);
    *slot = (void*)hk_lu;
    assert(mprotect(page, size, PROT_READ) == 0);
    hk_lu(&camera_a, &camera_b);
    assert(!g_hooked && *slot == (void*)original_late_update);
    assert(!lu_page_open && page_prot((uintptr_t)slot) == PROT_READ);
    munmap(page, size);
}

int main() {
    il2cpp::runtime_invoke = invoke;
    il2cpp::object_unbox = [](const Il2CppObject* o) { return (void*)o; };
    il2cpp::method_get_name = [](const Il2CppMethod*) { return "test"; };
    visuals::alive = fake_method(ALIVE); visuals::gc_alloc = fake_method(ALLOC);
    visuals::gc_target = fake_method(TARGET); visuals::gc_free = fake_method(FREE);
    visuals::set_materials = fake_method(MATERIALS);
    visuals::set_occlusion = fake_method(OCCLUSION);
    visuals::set_offscreen = fake_method(OFFSCREEN);
    visuals::destroy = fake_method(DESTROY);
    cam_fov_get = fake_method(FOV_GET); cam_fov_set = fake_method(FOV_SET);
    check_render_restore();
    check_skeleton_without_chams_shader();
    check_chams_fallback_and_refresh();
    check_camera_restore();
    check_hook_restore();
    check_chams_without_rig();
    check_detached_body_renderer();
    puts("Visual lifecycle regression checks passed");
    return 0;
}
