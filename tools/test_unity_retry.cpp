// Uses the real Unity callback to reproduce a shared API failure under load.
#define main startup_regression_main
#include "test_unity_startup.cpp"
#undef main

static TestMethod gc_methods[] = {
    {nullptr, (void*)unused_entry, "Alloc", 1},
    {nullptr, (void*)unused_entry, "Alloc", 2,
        {"System.Object", "System.Runtime.InteropServices.GCHandleType"}},
    {nullptr, (void*)unused_entry, "get_Target", 0},
    {nullptr, (void*)unused_entry, "Free", 0},
};
static TestMethod alive_method{nullptr, (void*)unused_entry, "op_Implicit", 1};
static TestClass gc_class{gc_methods, 4, nullptr}, alive_class{&alive_method, 1, nullptr};
static unsigned domain_calls, enumeration_calls;
static bool have_object;

int main() {
    startup_regression_main();
    mkdir(VM_DIR, 0700);
    il2cpp::method_is_generic = [](const Il2CppMethod* m) { return ((TestMethod*)m)->generic; };
    il2cpp::method_get_param = [](const Il2CppMethod* m, uint32_t i) {
        return (const Il2CppType*)((TestMethod*)m)->params[i];
    };
    il2cpp::type_get_name = [](const Il2CppType* t) -> const char* { return strdup((const char*)t); };
    il2cpp::free = [](void* p) { free(p); };
    il2cpp::class_get_method_from_name = lookup;
    auto enumerate = il2cpp::class_get_methods;
    il2cpp::class_get_methods = [](const Il2CppClass*, void**) -> const Il2CppMethod* {
        enumeration_calls++; return nullptr;
    };
    assert(visuals::method((Il2CppClass*)&gc_class, "Alloc", 2, "System.Object",
        "System.Runtime.InteropServices.GCHandleType") == (Il2CppMethod*)&gc_methods[1]);
    assert(!enumeration_calls); // Typed lookup now uses the same direct API as LateUpdate.
    assert(!visuals::method((Il2CppClass*)&gc_class, "Alloc", 2, "System.String"));
    gc_methods[1].generic = true;
    assert(!visuals::method((Il2CppClass*)&gc_class, "Alloc", 2));
    gc_methods[1].generic = false;
    il2cpp::class_get_method_from_name = nullptr;
    il2cpp::class_get_methods = enumerate;
    assert(visuals::method((Il2CppClass*)&gc_class, "Alloc", 2, "System.Object") ==
        (Il2CppMethod*)&gc_methods[1]);
    il2cpp::class_get_method_from_name = lookup;
    il2cpp::domain_get = [] { domain_calls++; return (Il2CppDomain*)1; };
    il2cpp::class_from_name = [](const Il2CppImage*, const char*, const char* name) {
        return (Il2CppClass*)(!vm_strcmp(name, "Object") ? (have_object ? &alive_class : nullptr) :
            !vm_strcmp(name, "GCHandle") ? &gc_class : nullptr);
    };
    il2cpp::object_unbox = [](const Il2CppObject* o) { return (void*)o; };
    il2cpp::runtime_invoke = [](const Il2CppMethod* m, void*, void** args, void** error) {
        *error = nullptr;
        static uintptr_t handle = 17;
        assert(m == (Il2CppMethod*)&gc_methods[1]);
        assert(args[0] && *(int*)args[1] == 2); // Normal, not weak or pinned.
        return (Il2CppObject*)&handle;
    };
    visuals::alive = visuals::gc_alloc = visuals::gc_target = visuals::gc_free = nullptr;
    visuals::lifetime_retry = visuals::api_retry = clientskins::api_retry = 0;
    visuals::ready = clientskins::ready = false;
    clientskins::config.count = 1;
    clientskins::config.revision = 9;
    clientskins::config.expires = vis_now() + 15000;
    vis_flags = ESP_CHAMS; vis_expires = vis_now() + 15000;
    g_hooked = 1;
    hk_lu(nullptr, nullptr);
    assert(domain_calls == 1 && vm_strstr(clientskins::status, "missing class: Object"));
    assert(visuals::api_retry > vis_now() && clientskins::api_retry > vis_now());
    assert(visuals::shader_status == -2);
    struct stat before{}, after{};
    assert(stat(OUT_PATH, &before) == 0);
    for (int i = 0; i < 500; i++) hk_lu(nullptr, nullptr);
    assert(stat(OUT_PATH, &after) == 0);
    assert(domain_calls == 1); // Not 1002 full searches for skins + chams.
    assert(before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec);
    g_hooked = 0; clientskins::config.expires = 0; vis_flags = 0;

    // Retry after the deadline can recover; support stripped Alloc(Object).
    have_object = true;
    gc_methods[0].name = "stripped";
    visuals::lifetime_retry = 0;
    assert(visuals::init_lifetime() && visuals::gc_alloc_typed);
    assert(visuals::retain(&have_object) == 17);
    assert(vm_strstr(visuals::lifetime_error, "Alloc/2"));
    unlink(OUT_PATH); unlink(OUT_PATH ".tmp"); rmdir(VM_DIR);
    puts("Unity retry checks passed: 501 callbacks, one failed lookup, no repeated report writes, typed Alloc recovery");
}
