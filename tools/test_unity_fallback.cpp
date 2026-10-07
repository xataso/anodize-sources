// Reproduce v5's missing public methods using the production resolver/call paths.
#define main startup_regression_main
#include "test_unity_startup.cpp"
#undef main

static TestMethod component_methods[] = {
    {nullptr, (void*)unused_entry, "get_gameObject", 0},
    {nullptr, (void*)unused_entry, "GetComponentsInChildren", 2, {"System.Type", "System.Boolean"}},
};
static TestMethod go_methods[] = {
    {nullptr, (void*)unused_entry, "GetComponentsInChildren", 2, {"System.Type", "System.Boolean"}},
    {nullptr, (void*)unused_entry, "GetComponentsInternal", 6, {"System.Type", "System.Boolean"}},
    {nullptr, (void*)unused_entry, "get_activeInHierarchy", 0},
};
static TestMethod find_method_info{nullptr, (void*)unused_entry, "FindObjectsOfTypeAll", 1, {"System.Type"}};
static TestClass component_class{component_methods, 2, nullptr}, go_class{go_methods, 3, nullptr};
static TestClass resources_class{nullptr, 0, nullptr}, internal_class{&find_method_info, 1, nullptr};
static uintptr_t go_object[3]{}, player_object, type_object, array_object, native_object;
static bool icalls_valid = true;
static void* injected_children(void* native, void* type, bool typed, bool recursive,
                                bool inactive, bool reverse, void* list) {
    assert(native == &native_object && type == &type_object);
    assert(!typed && recursive && inactive && !reverse && !list);
    return &array_object;
}
static void* injected_find(void* type) { assert(type == &type_object); return &array_object; }
static uintptr_t path_object;
static void* injected_load(void* path, void* type) {
    assert(path == &path_object && type == &type_object); return &array_object;
}
int main() {
    startup_regression_main();
    il2cpp::method_is_generic = [](const Il2CppMethod* m) { return ((TestMethod*)m)->generic; };
    il2cpp::method_get_param = [](const Il2CppMethod* m, uint32_t i) { return (const Il2CppType*)((TestMethod*)m)->params[i]; };
    il2cpp::type_get_name = [](const Il2CppType* t) -> const char* { return strdup((const char*)t); };
    il2cpp::free = [](void* p) { free(p); };
    il2cpp::class_get_method_from_name = lookup;
    il2cpp::runtime_invoke = [](const Il2CppMethod* m, void* object, void** args, void** error) -> Il2CppObject* {
        *error = nullptr;
        if (m == (Il2CppMethod*)&component_methods[0]) {
            assert(object == &player_object); return (Il2CppObject*)go_object;
        }
        assert(args[0] == &type_object);
        if (m == (Il2CppMethod*)&component_methods[1]) assert(object == &player_object && *(bool*)args[1]);
        else if (m == (Il2CppMethod*)&go_methods[0]) assert(object == go_object && *(bool*)args[1]);
        else if (m == (Il2CppMethod*)&go_methods[1]) {
            assert(object == go_object && !*(bool*)args[1] && *(bool*)args[2] &&
                *(bool*)args[3] && !*(bool*)args[4] && !args[5]);
        } else assert(m == (Il2CppMethod*)&find_method_info && !object);
        return (Il2CppObject*)&array_object;
    };
    il2cpp::resolve_icall = [](const char* name) -> void* {
        if (!icalls_valid) return &native_object; // Must reject data as an entry point.
        if (!vm_strcmp(name, "UnityEngine.ResourcesAPIInternal::FindObjectsOfTypeAll(System.Type)")) return (void*)injected_find;
        if (!vm_strcmp(name, "UnityEngine.ResourcesAPIInternal::Load(System.String,System.Type)")) return (void*)injected_load;
        assert(!vm_strcmp(name, "UnityEngine.GameObject::GetComponentsInternal_Injected(System.IntPtr,System.Type,System.Boolean,System.Boolean,System.Boolean,System.Boolean,System.Object)"));
        return (void*)injected_children;
    };
    go_object[2] = (uintptr_t)&native_object;
    auto bind = [] {
        visuals::children = visuals::children_go = visuals::components_internal = nullptr;
        visuals::components_injected = nullptr;
        visuals::bind_children((Il2CppClass*)&component_class, (Il2CppClass*)&go_class);
    };
    bind(); assert(visuals::children);
    assert(visuals::child_renderers(&player_object, &type_object) == &array_object);
    component_methods[1].name = "stripped";
    bind(); assert(visuals::children_go);
    assert(visuals::child_renderers(&player_object, &type_object) == &array_object);
    go_methods[0].name = "stripped";
    bind(); assert(visuals::components_internal);
    assert(visuals::child_renderers(&player_object, &type_object) == &array_object);
    go_methods[1].name = "stripped";
    bind(); assert(visuals::components_injected && visuals::have_children());
    assert(visuals::child_renderers(&player_object, &type_object) == &array_object);
    go_object[2] = 0;
    assert(!visuals::child_renderers(&player_object, &type_object));
    clientskins::bind_find_all((Il2CppClass*)&resources_class, (Il2CppClass*)&internal_class);
    assert(clientskins::find_all && clientskins::find_objects(&type_object) == &array_object);
    find_method_info.name = "stripped";
    clientskins::bind_find_all((Il2CppClass*)&resources_class, (Il2CppClass*)&internal_class);
    assert(!clientskins::find_all && clientskins::find_objects(&type_object) == &array_object);
    assert(!clientskins::find_objects(nullptr));
    // Resources.Load wrapper is stripped on this build; mesh/weapon swaps ride the icall.
    clientskins::resources_load = nullptr;
    clientskins::resources_load_icall = (decltype(clientskins::resources_load_icall))visuals::icall(
        "UnityEngine.ResourcesAPIInternal::Load(System.String,System.Type)");
    assert(clientskins::resources_load_icall);
    assert(clientskins::load_resource(&path_object, &type_object) == &array_object);
    assert(!clientskins::load_resource(nullptr, &type_object) && !clientskins::load_resource(&path_object, nullptr));
    clientskins::resources_load_icall = nullptr; // no wrapper, no icall -> unavailable, never a crash
    assert(!clientskins::load_resource(&path_object, &type_object));
    icalls_valid = false; bind();
    assert(!visuals::have_children());
    clientskins::bind_find_all((Il2CppClass*)&resources_class, (Il2CppClass*)&internal_class);
    assert(!clientskins::find_objects(&type_object));
    // The phone strips Camera.allCameras. Resolve active cameras through Resources.
    icalls_valid=true;
    camera_methods[0].name="stripped";
    il2cpp::class_from_name=[](const Il2CppImage*,const char*,const char* name)->Il2CppClass* {
        if(!vm_strcmp(name,"Camera")) return (Il2CppClass*)&camera_class;
        if(!vm_strcmp(name,"Resources")) return (Il2CppClass*)&resources_class;
        if(!vm_strcmp(name,"ResourcesAPIInternal")) return (Il2CppClass*)&internal_class;
        if(!vm_strcmp(name,"Component")) return (Il2CppClass*)&component_class;
        if(!vm_strcmp(name,"GameObject")) return (Il2CppClass*)&go_class;
        return nullptr;
    };
    find_method_info.name="FindObjectsOfTypeAll";
    assert(bind_unity_methods(nullptr) && g_camera_ok && cam_all==find_cameras && vm_find_cameras);
    find_method_info.name="stripped";
    assert(bind_unity_methods(nullptr) && g_camera_ok && cam_all==find_cameras && vm_find_icall);
    go_methods[2].name="stripped";
    assert(bind_unity_methods(nullptr) && !g_camera_ok); // Cannot select inactive prefab cameras.
    puts("Camera fallback binding: Resources wrapper, exact icall, active filter required");
    puts("Unity fallback checks passed: public, GameObject, internal, exact injected ABI, missing/invalid binding");
}
