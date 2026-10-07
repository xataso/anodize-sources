// Android regression check for optional Camera bindings and real hook startup.
#define VIEWMODEL_SELF_TEST
#define VM_DIR "/data/local/tmp/anodize-startup-test"
#include "../app/src/main/cpp/viewmodel.cpp"
#include <cassert>

struct TestMethod {
    void* unused;
    void* entry;
    const char* name;
    uint32_t argc;
    const char* params[2]{};
    bool generic = false;
};
static_assert(offsetof(TestMethod, entry) == il2cpp::offset::il2cpp_method_pointer);
struct TestClass { TestMethod* methods; size_t count; TestClass* parent; };
static int original_calls;
static void original_update(void*, void*) { original_calls++; }
static void unused_entry() { assert(false); }
static TestMethod camera_methods[] = {
    {nullptr, (void*)unused_entry, "get_allCameras", 0},
    {nullptr, (void*)unused_entry, "get_fieldOfView", 0},
    {nullptr, (void*)unused_entry, "set_fieldOfView", 0}, // Wrong overload first.
    {nullptr, (void*)unused_entry, "set_fieldOfView", 1},
};
static TestMethod object_methods[] = {{nullptr, (void*)unused_entry, "get_name", 0}};
static TestMethod player_methods[] = {{nullptr, (void*)original_update, "LateUpdate", 0}};
static TestClass object_class{object_methods, 1, nullptr};
static TestClass camera_class{camera_methods, 4, &object_class};
static TestClass player_class{player_methods, 1, nullptr};
static bool have_camera = true;

static const Il2CppMethod* lookup(const Il2CppClass* klass, const char* name, int argc) {
    auto* c = (const TestClass*)klass;
    for (size_t i = 0; i < c->count; i++) {
        auto* m = &c->methods[i];
        if (!vm_strcmp(m->name, name) && (int)m->argc == argc) return (Il2CppMethod*)m;
    }
    return nullptr;
}

int main() {
    mkdir(VM_DIR, 0700);
    il2cpp::class_from_name = [](const Il2CppImage*, const char*, const char* name) {
        return (Il2CppClass*)(!vm_strcmp(name, "Camera") ?
            (have_camera ? &camera_class : nullptr) : &player_class);
    };
    il2cpp::class_get_parent = [](const Il2CppClass* c) {
        return (Il2CppClass*)((const TestClass*)c)->parent;
    };
    il2cpp::class_get_method_from_name = lookup;
    // Direct lookup must work even without enumeration, including setters.
    assert(find_method((Il2CppClass*)&camera_class, "set_fieldOfView", 1) ==
           (Il2CppMethod*)&camera_methods[3]);
    assert(find_method((Il2CppClass*)&camera_class, "get_name", 0) ==
           (Il2CppMethod*)&object_methods[0]);
    il2cpp::class_get_method_from_name = nullptr;
    il2cpp::class_get_methods = [](const Il2CppClass* klass, void** iterator) -> const Il2CppMethod* {
        auto* c = (const TestClass*)klass;
        size_t i = (uintptr_t)*iterator;
        if (i >= c->count) return nullptr;
        *iterator = (void*)(i + 1);
        return (Il2CppMethod*)&c->methods[i];
    };
    il2cpp::method_get_name = [](const Il2CppMethod* m) { return ((TestMethod*)m)->name; };
    il2cpp::method_get_param_count = [](const Il2CppMethod* m) { return ((TestMethod*)m)->argc; };
    assert(find_method((Il2CppClass*)&camera_class, "set_fieldOfView", 1) ==
           (Il2CppMethod*)&camera_methods[3]);
    assert(find_method((Il2CppClass*)&camera_class, "get_name", 0) ==
           (Il2CppMethod*)&object_methods[0]);
    assert(!find_method((Il2CppClass*)&camera_class, "set_fieldOfView", 2));

    // Stripped allCameras and an uncallable getter must not block the shared API.
    camera_methods[0].name = "stripped";
    camera_methods[1].entry = &camera_class; // Readable data, not executable code.
    assert(bind_unity_methods(nullptr) && g_api_ok && !g_camera_ok);
    assert(vm_strstr(g_camera_reason, "get_allCameras=missing"));
    assert(vm_strstr(g_camera_reason, "get_fieldOfView=entry not executable"));
    g_want_hook = 1; g_want_fov = 100;
    vm_tick(); // No Camera or lifetime calls when required bindings are absent.
    assert(!vm_camera);
    have_camera = false;
    g_api_ok = 0;
    assert(bind_unity_methods(nullptr) && g_api_ok && !g_camera_ok);
    assert(vm_strstr(g_camera_reason, "class=missing"));

    il2cpp::domain_get = [] { return (Il2CppDomain*)1; };
    il2cpp::domain_assembly_open = [](Il2CppDomain*, const char*) { return (Il2CppAssembly*)1; };
    il2cpp::assembly_get_image = [](const Il2CppAssembly*) { return (Il2CppImage*)1; };
    g_want_hook = 0; g_want_fov = 0;
    clientskins::config.count = 1;
    clientskins::config.expires = vis_now() + 10000;
    assert(hook_requested());
    if (g_api_ok && !g_hooked && hook_requested()) { resolve_lu(); hook_lu(); }
    assert(g_hooked && player_methods[0].entry == (void*)hk_lu);
    clientskins::config.expires = 0;
    hk_lu(nullptr, nullptr);
    assert(g_ticks == 1 && original_calls == 1 && !g_hooked);
    assert(player_methods[0].entry == (void*)original_update);
    vis_flags = ESP_CHAMS; vis_expires = vis_now() + 10000;
    hook_lu();
    assert(g_hooked); // Material chams also do not require Camera/FOV bindings.
    vis_flags = 0;
    hk_lu(nullptr, nullptr);
    assert(g_ticks == 2 && original_calls == 2 && !g_hooked);

    // A later retry can enable Camera without reinitializing the shared hook.
    have_camera = true;
    camera_methods[0].name = "get_allCameras";
    camera_methods[1].entry = (void*)unused_entry;
    assert(bind_unity_methods(nullptr) && g_api_ok && g_camera_ok);
    assert(cam_fov_set == (Il2CppMethod*)&camera_methods[3]);
    g_nrows = 16;
    for (auto& row : g_rows) {
        snprintf(row.name, sizeof row.name, "%039d", 1);
        row.fov = 179; row.depth = 100; row.en = 0; row.ismain = 1;
    }
    write_report();
    FILE* report = fopen(OUT_PATH, "r");
    assert(report);
    char text[PAYLOAD_REPORT_CAPACITY]{};
    fread(text, 1, sizeof(text)-1, report); fclose(report);
    assert(vm_strstr(text, "\nbuild ") && vm_strstr(text, "\ncamera api ok:"));
    assert(vm_strstr(text, "[15] ") && vm_strstr(text, "\nbeat "));
    unlink(OUT_PATH); unlink(OUT_PATH ".tmp"); rmdir(VM_DIR);
    puts("Unity startup checks passed: arity, missing Camera, skins/chams hook, recovery");
    return 0;
}
