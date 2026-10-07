// Real skin initialization and component lookup with stripped Unity wrappers.
#define main startup_regression_main
#include "test_unity_startup.cpp"
#undef main

static TestMethod co_methods[] = {
    {nullptr, (void*)unused_entry, "get_gameObject", 0},
    {nullptr, (void*)unused_entry, "GetComponent", 1, {"System.Type"}},
};
static TestMethod go_methods[] = {
    {nullptr, (void*)unused_entry, "GetComponent", 1, {"System.Type"}},
    {nullptr, (void*)unused_entry, "GetComponentsInternal", 6, {"System.Type", "System.Boolean"}},
    {nullptr, (void*)unused_entry, "stripped", 2, {"System.Type", "System.Boolean"}},
};
static TestMethod common_methods[] = {
    {nullptr,(void*)unused_entry,"FindObjectsOfTypeAll",1,{"System.Type"}},
    {nullptr,(void*)unused_entry,"get_name",0},
    {nullptr,(void*)unused_entry,"get_layer",0},
    {nullptr,(void*)unused_entry,"get_activeInHierarchy",0},
    {nullptr,(void*)unused_entry,"get_sharedMesh",0},
    {nullptr,(void*)unused_entry,"set_sharedMesh",1},
    {nullptr,(void*)unused_entry,"get_sharedMaterials",0},
    {nullptr,(void*)unused_entry,"set_sharedMaterials",1},
    {nullptr,(void*)unused_entry,"set_sharedMaterial",1},
    {nullptr,(void*)unused_entry,"get_shader",0},
    {nullptr,(void*)unused_entry,"get_isSupported",0},
    {nullptr,(void*)unused_entry,"get_transform",0},
    {nullptr,(void*)unused_entry,"get_parent",0},
    {nullptr,(void*)unused_entry,"get_localPosition",0},
    {nullptr,(void*)unused_entry,"set_localPosition",1},
    {nullptr,(void*)unused_entry,"get_localScale",0},
    {nullptr,(void*)unused_entry,"set_localScale",1},
    {nullptr,(void*)unused_entry,"get_localRotation",0},
    {nullptr,(void*)unused_entry,"set_localRotation",1},
    {nullptr,(void*)unused_entry,"Load",2,{"System.String","System.Type"}},
    {nullptr,(void*)unused_entry,"LoadFromFile",1,{"System.String"}},
    {nullptr,(void*)unused_entry,"LoadAsset",2,{"System.String","System.Type"}},
    {nullptr,(void*)unused_entry,"Unload",1},
};
static TestClass common_class{common_methods,sizeof common_methods/sizeof *common_methods,nullptr};
static TestClass co_class{co_methods,2,&common_class}, go_class{go_methods,3,&common_class};
static uintptr_t go_object[3]{}, component_object, type_object, result_object, native_object, child_object;
static struct { uintptr_t header[3]; uint64_t count; void* items[1]; } results{{},1,{&result_object}};
static decltype(results) child_results{{},1,{&child_object}};
static bool valid_icall=true, fail_call=false;
static void check_prefab_lookup() {
    results.count=0; // Empty prefab root; MeshFilter exists only on its child.
    assert(!clientskins::game_component(go_object,&type_object));
    assert(clientskins::prefab_component(go_object,&type_object)==&child_object);
    child_results.count=0;
    assert(!clientskins::prefab_component(go_object,&type_object));
    child_results.count=33;
    assert(!clientskins::prefab_component(go_object,&type_object));
    child_results.count=1;
    assert(!clientskins::prefab_component(nullptr,&type_object));
    assert(!clientskins::prefab_component(go_object,nullptr));
    results.count=1;
}
static void* injected_components(void* native, void* type, bool typed, bool recursive,
                                 bool inactive, bool reverse, void* list) {
    assert(native==&native_object && type==&type_object);
    assert(!typed && inactive && !reverse && !list);
    return recursive ? &child_results : &results;
}
int main() {
    startup_regression_main();
    il2cpp::class_from_name=[](const Il2CppImage*,const char*,const char* name) {
        return (Il2CppClass*)(!strcmp(name,"Component") ? &co_class :
            !strcmp(name,"GameObject") ? &go_class : &common_class);
    };
    il2cpp::class_get_method_from_name=lookup;
    il2cpp::method_is_generic=[](const Il2CppMethod* m){return ((TestMethod*)m)->generic;};
    il2cpp::method_get_param=[](const Il2CppMethod* m,uint32_t i){return (const Il2CppType*)((TestMethod*)m)->params[i];};
    il2cpp::type_get_name=[](const Il2CppType* t)->const char*{return strdup((const char*)t);};
    il2cpp::free=[](void* p){free(p);};
    il2cpp::class_get_type=[](const Il2CppClass*){return (Il2CppType*)&type_object;};
    il2cpp::type_get_object=[](const Il2CppType*){return (Il2CppObject*)&type_object;};
    il2cpp::object_unbox=[](const Il2CppObject* o){return (void*)o;};
    visuals::alive=visuals::gc_alloc=visuals::gc_target=visuals::gc_free=(visuals::Method)1;
    il2cpp::runtime_invoke=[](const Il2CppMethod* m,void* object,void** args,void** error)->Il2CppObject* {
        *error=nullptr;
        if(m==(visuals::Method)1) {static uintptr_t handle=1;return (Il2CppObject*)&handle;}
        if(fail_call){*error=(void*)1;return nullptr;}
        if(m==(visuals::Method)&co_methods[0]){
            assert(object==&component_object);return (Il2CppObject*)go_object;
        }
        assert(args[0]==&type_object);
        if(m==(visuals::Method)&co_methods[1]) assert(object==&component_object);
        else if(m==(visuals::Method)&go_methods[0]) {
            assert(object==go_object);
            return results.count ? (Il2CppObject*)&result_object : nullptr;
        } else if(m==(visuals::Method)&go_methods[2]) {
            assert(object==go_object && *(bool*)args[1]); // Include inactive LODs.
            return child_results.count ? (Il2CppObject*)&child_object : nullptr;
        } else {
            assert(m==(visuals::Method)&go_methods[1] && object==go_object);
            assert(!*(bool*)args[1] && *(bool*)args[3] && !*(bool*)args[4] && !args[5]);
            return (Il2CppObject*)(*(bool*)args[2] ? &child_results : &results);
        }
        return (Il2CppObject*)&result_object;
    };
    il2cpp::resolve_icall=[](const char* name)->void* {
        assert(!strcmp(name,"UnityEngine.GameObject::GetComponentsInternal_Injected(System.IntPtr,System.Type,System.Boolean,System.Boolean,System.Boolean,System.Boolean,System.Object)"));
        return valid_icall ? (void*)injected_components : (void*)&native_object;
    };
    go_object[2]=(uintptr_t)&native_object;
    auto initialize=[] {
        clientskins::ready=false;clientskins::api_retry=0;
        return clientskins::init();
    };
    // The phone's missing GameObject wrapper must not veto Component support.
    go_methods[0].name="stripped";
    assert(initialize());
    assert(clientskins::get_component(&component_object,&type_object)==&result_object);
    assert(clientskins::game_component(go_object,&type_object)==&result_object);
    check_prefab_lookup(); // Recursive managed internal path.
    fail_call=true;assert(!clientskins::prefab_component(go_object,&type_object));fail_call=false;
    co_methods[1].name="stripped";
    assert(initialize());
    assert(clientskins::get_component(&component_object,&type_object)==&result_object);
    results.count=0;assert(!clientskins::game_component(go_object,&type_object));results.count=1;
    fail_call=true;assert(!clientskins::get_component(&component_object,&type_object));fail_call=false;
    go_methods[1].name="stripped";
    assert(initialize());
    assert(clientskins::get_component(&component_object,&type_object)==&result_object);
    assert(clientskins::game_component(go_object,&type_object)==&result_object);
    check_prefab_lookup(); // Recursive native path.
    go_object[2]=0;
    assert(!clientskins::game_component(go_object,&type_object));
    assert(!clientskins::prefab_component(go_object,&type_object));
    go_object[2]=(uintptr_t)&native_object;
    go_methods[0].name="GetComponent";
    assert(initialize() && clientskins::go_components_injected);
    check_prefab_lookup(); // Public root lookup must not disable recursive fallback.
    go_methods[0].name="stripped";
    results.count=33;assert(!clientskins::game_component(go_object,&type_object));results.count=1;
    assert(!clientskins::game_component(nullptr,&type_object));
    assert(!clientskins::get_component(&component_object,nullptr));
    valid_icall=false;assert(!initialize());
    assert(strstr(clientskins::api_error,"unresolved components"));
    // Rebinding must discard an obsolete native entry; restored public API wins.
    go_methods[0].name="GetComponent";
    assert(initialize() && !clientskins::go_components_injected);
    assert(clientskins::get_component(&component_object,&type_object)==&result_object);
    go_methods[2].name="GetComponentInChildren";
    assert(initialize() && clientskins::child_component);
    results.count=0;
    assert(!clientskins::game_component(go_object,&type_object));
    assert(clientskins::prefab_component(go_object,&type_object)==&child_object);
    child_results.count=0;assert(!clientskins::prefab_component(go_object,&type_object));
    child_results.count=1;
    fail_call=true;assert(!clientskins::prefab_component(go_object,&type_object));fail_call=false;
    results.count=1;
    puts("Skin component checks passed: init, nonrecursive live lookup, inactive prefab child via public/internal/native APIs, missing/invalid binding");
}
