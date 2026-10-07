#pragma once
// Included by viewmodel.cpp: reuse its IL2CPP resolution and Unity-thread hook.
#include "esp_geometry.hpp"
#include <sys/stat.h>

#define VIS_CFG VM_DIR "/anodize_visuals.cfg"
#define VIS_FRAME VM_DIR "/anodize_visuals.bin"

// One-shot logcat breadcrumb (tag ANODIZE), prints once ever. The chams path
// runs on the Unity render thread under state_mutex; if it hangs, the report
// file is frozen behind that lock and cannot show where. logcat survives, so
// the last "vis: X" printed names the step that hung.
#define VIS_ONCE(msg) do { static bool seen__ = false; if (!seen__) { seen__ = true; LG("vis: " msg); report_stage("vis: " msg); } } while (0)

static uint64_t vis_now() {
    timespec t{};
    clock_gettime(CLOCK_BOOTTIME, &t);
    return uint64_t(t.tv_sec)*1000 + t.tv_nsec/1000000;
}
static uint32_t vis_flags;
static uint64_t vis_expires;

static void vis_read_cfg() {
    VisualConfig c{};
    int fd = open(VIS_CFG, O_RDONLY);
    bool ok = fd >= 0 && read(fd, &c, sizeof c) == sizeof c && c.magic == FRAME_MAGIC;
    if (fd >= 0) close(fd);
    __atomic_store_n(&vis_expires, ok ? c.expires : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&vis_flags, ok ? c.flags & 7 : 0, __ATOMIC_RELEASE);
}

namespace visuals {
using Method = const Il2CppMethod*;
static Method children, enabled, bounds, bones, parent, position, viewport, alive;
static Method children_go, components_internal, component_go;
static void* (*components_injected)(void*, void*, bool, bool, bool, bool, void*);
static Method get_materials, set_materials, clone_array, destroy;
static Method get_occlusion, set_occlusion, get_offscreen, set_offscreen, shader_supported;
static Method gc_alloc, gc_target, gc_free, shader_find, material_ctor, set_color, queue;
static Method has_property;
static Method set_float, bundle_load, bundle_asset;
static Method create_with_shader; // engine binding, invoked via runtime_invoke when Material(Shader) ctor is stripped
static uintptr_t glow_bundle, shader_type;
static const char* const shader_names[] = {"Zenin/Chams/Glow"};
// Published by the Unity thread, read by the report worker.
static int shader_status, model_count, applied_count;
static unsigned long long enemy_ticks, scan_calls;
static uint64_t last_local, last_player;
static int last_local_team, last_team, scan_size;
static Il2CppClass* material_class;
static Il2CppClass* mesh_class;
static uintptr_t renderer_type, chams_material;
static bool ready, chams_ready;
static uint64_t chams_retry, api_retry, lifetime_retry;
static bool gc_alloc_typed;
static char lifetime_error[160] = "not resolved", api_error[160] = "not resolved";
static char chams_error[160] = "not attempted";
static char chams_diag[160] = "no attempt"; // bundle/shader sub-step outcome, survives chams_error overwrite
static char bundle_methods[256] = ""; // AssetBundle Load* landscape: name/argc/mp
static bool destroy_chams();

static bool signature(Method m, int argc, const char* first, const char* second) {
    if (!m || !il2cpp::method_get_param_count || !il2cpp::method_is_generic ||
        (int)il2cpp::method_get_param_count(m) != argc || il2cpp::method_is_generic(m)) return false;
    const char* expected[] = {first, second};
    for (unsigned i = 0; i < 2; i++) if (expected[i]) {
        if (!il2cpp::method_get_param || !il2cpp::type_get_name || !il2cpp::free) return false;
        char* type = (char*)il2cpp::type_get_name(il2cpp::method_get_param(m, i));
        bool match = type && vm_strcmp(type, expected[i]) == 0;
        if (type) il2cpp::free(type);
        if (!match) return false;
    }
    return mp(m) != nullptr;
}

static Method method(Il2CppClass* c, const char* name, int argc, const char* first = nullptr,
                     const char* second = nullptr) {
    for (; c; c = il2cpp::class_get_parent ? il2cpp::class_get_parent(c) : nullptr) {
        if (il2cpp::class_get_method_from_name) {
            Method m = il2cpp::class_get_method_from_name(c, name, argc);
            if (signature(m, argc, first, second)) return m;
        }
        if (!il2cpp::class_get_methods || !il2cpp::method_get_name) continue;
        void* it = nullptr;
        while (Method m = il2cpp::class_get_methods(c, &it)) {
            const char* nm = il2cpp::method_get_name(m);
            if (nm && !vm_strcmp(nm, name) && signature(m, argc, first, second)) return m;
        }
    }
    return nullptr;
}

// Unity 6 strips the public LoadFromFile/LoadAsset overloads the game never
// calls and keeps only the engine-bound internals, whose param types differ
// from the managed wrappers. Resolve by name across arities, requiring only a
// live method pointer (a callable body) and argc<=max (il2cpp reads only the
// declared count, so passing extra args is harmless). Prefer the highest such
// arity — the 3-arg LoadFromFile_Internal(string,uint,ulong) the game uses.
static Method method_live(Il2CppClass* c, const char* name, int max_argc) {
    Method best = nullptr; int best_argc = -1;
    if (!il2cpp::class_get_methods || !il2cpp::method_get_name ||
        !il2cpp::method_get_param_count || !il2cpp::method_is_generic) return nullptr;
    for (; c; c = il2cpp::class_get_parent ? il2cpp::class_get_parent(c) : nullptr) {
        void* it = nullptr;
        while (Method m = il2cpp::class_get_methods(c, &it)) {
            const char* nm = il2cpp::method_get_name(m);
            if (!nm || vm_strcmp(nm, name) || il2cpp::method_is_generic(m) || !mp(m)) continue;
            int argc = (int)il2cpp::method_get_param_count(m);
            if (argc <= max_argc && argc > best_argc) { best = m; best_argc = argc; }
        }
    }
    return best;
}

static bool require_method(Method m, char (&error)[160], const char* name) {
    if (m) return true;
    snprintf(error, sizeof error, "unresolved method: %s", name);
    return false;
}

// Unity 6 can strip public convenience wrappers while retaining engine bindings.
// Resolve only the exact ABI present in the game's native registration table.
static void* icall(const char* name) {
    if (!callable((void*)il2cpp::resolve_icall)) return nullptr;
    void* entry = il2cpp::resolve_icall(name);
    return callable(entry) ? entry : nullptr;
}

static void* call(Method m, void* object = nullptr, void** args = nullptr, bool* success = nullptr) {
    void* exception = nullptr;
    void* result = m ? il2cpp::runtime_invoke(m, object, args, &exception) : nullptr;
    if (success) *success = m && !exception;
    if (exception) {
        static uint64_t last;
        if (vis_now()-last > 2000) { last = vis_now(); LG("visuals: managed call failed: %s", il2cpp::method_get_name(m)); }
        return nullptr;
    }
    return result;
}
template<class T> static bool value(Method m, void* object, T& out, void** args = nullptr) {
    void* boxed = call(m, object, args);
    return boxed && safe_read((uint64_t)il2cpp::object_unbox((Il2CppObject*)boxed), &out, sizeof out);
}
static uintptr_t retain(void* object) {
    uintptr_t handle = 0;
    int normal_handle = 2; // System.Runtime.InteropServices.GCHandleType.Normal.
    void* args[] = {object, &normal_handle};
    if (object) value(gc_alloc, nullptr, handle, args);
    return handle;
}
static void* target(uintptr_t handle, bool* success = nullptr) {
    if (success) *success = true;
    return handle ? call(gc_target, &handle, nullptr, success) : nullptr;
}
static void release(uintptr_t& handle) { if (handle) call(gc_free, &handle); handle = 0; }
static bool living(void* object, bool* success = nullptr) {
    bool result = false;
    void* args[] = {object};
    bool ok = !object || value(alive, nullptr, result, args);
    if (success) *success = ok;
    return ok && result;
}
static int length(void* array, int cap) {
    if (!array || cap <= 0) return 0;
    uint64_t n = rd64((uint64_t)array + ARR_LEN);
    return n <= (uint64_t)cap ? (int)n : 0;
}
static void* item(void* array, int i) { return (void*)rd64((uint64_t)array + ARR_DATA + 8*i); }
static void set_item(void* array, int i, void* v) { wr64((uint64_t)array + ARR_DATA + 8*i, (uint64_t)v); }

static bool init_lifetime() {
    if (alive && gc_alloc && gc_target && gc_free) return true;
    uint64_t now = vis_now();
    if (now < lifetime_retry) return false;
    lifetime_retry = now + 2000;
    // ponytail: trace. report_stage flushes the report before each step, so a hang
    // OR crash freezes the file on the last step reached. Splits init_lifetime into
    // named regions so the next report names the exact primitive that wedges.
    report_stage("lifetime: probe il2cpp exports");
    const struct { const char* name; const void* entry; } exports[] = {
        {"runtime_invoke", (void*)il2cpp::runtime_invoke}, {"object_unbox", (void*)il2cpp::object_unbox},
        {"type_get_name", (void*)il2cpp::type_get_name}, {"free", (void*)il2cpp::free},
        {"method_get_param_count", (void*)il2cpp::method_get_param_count},
        {"method_is_generic", (void*)il2cpp::method_is_generic}
    };
    for (const auto& e : exports) if (!callable(e.entry)) {
        snprintf(lifetime_error, sizeof lifetime_error, "IL2CPP export unavailable: %s", e.name);
        return false;
    }
    report_stage("lifetime: open mscorlib+CoreModule");
    auto d = il2cpp::domain_get();
    auto core_asm = il2cpp::domain_assembly_open(d, "UnityEngine.CoreModule");
    auto sys_asm = il2cpp::domain_assembly_open(d, "mscorlib");
    if (!core_asm || !sys_asm) {
        snprintf(lifetime_error, sizeof lifetime_error, "missing assembly: %s", core_asm ? "mscorlib" : "CoreModule");
        return false;
    }
    report_stage("lifetime: get images");
    auto core = il2cpp::assembly_get_image(core_asm);
    auto sys = il2cpp::assembly_get_image(sys_asm);
    report_stage("lifetime: find UnityEngine.Object");
    auto object = il2cpp::class_from_name(core, "UnityEngine", "Object");
    report_stage("lifetime: find System GCHandle");
    auto gc = il2cpp::class_from_name(sys, "System.Runtime.InteropServices", "GCHandle");
    if (!object || !gc) {
        snprintf(lifetime_error, sizeof lifetime_error, "missing class: %s", object ? "GCHandle" : "Object");
        return false;
    }
    report_stage("lifetime: resolve Object.op_Implicit");
    alive = method(object, "op_Implicit", 1);
    report_stage("lifetime: resolve GCHandle.Alloc");
    gc_alloc = method(gc, "Alloc", 1);
    gc_alloc_typed = !gc_alloc;
    if (!gc_alloc) gc_alloc = method(gc, "Alloc", 2, "System.Object", "System.Runtime.InteropServices.GCHandleType");
    report_stage("lifetime: resolve GCHandle.get_Target/Free");
    gc_target = method(gc, "get_Target", 0);
    gc_free = method(gc, "Free", 0);
    if (!require_method(alive, lifetime_error, "Object.op_Implicit/1") ||
        !require_method(gc_alloc, lifetime_error, "GCHandle.Alloc/1 or /2") ||
        !require_method(gc_target, lifetime_error, "GCHandle.get_Target/0") ||
        !require_method(gc_free, lifetime_error, "GCHandle.Free/0")) return false;
    snprintf(lifetime_error, sizeof lifetime_error, "ready (GCHandle.Alloc/%d)", gc_alloc_typed ? 2 : 1);
    return true;
}
static void bind_children(Il2CppClass* component, Il2CppClass* game_object) {
    children = method(component, "GetComponentsInChildren", 2, "System.Type", "System.Boolean");
    if (!children) children = method(component, "GetComponentsInChildren", 1, "System.Type");
    if (children) return;
    component_go = method(component, "get_gameObject", 0);
    children_go = method(game_object, "GetComponentsInChildren", 2, "System.Type", "System.Boolean");
    if (!children_go) children_go = method(game_object, "GetComponentsInChildren", 1, "System.Type");
    if (children_go) return;
    components_internal = method(game_object, "GetComponentsInternal", 6, "System.Type", "System.Boolean");
    if (!components_internal) components_injected = (decltype(components_injected))icall(
        "UnityEngine.GameObject::GetComponentsInternal_Injected(System.IntPtr,System.Type,System.Boolean,System.Boolean,System.Boolean,System.Boolean,System.Object)");
}
static bool have_children() {
    return children || (component_go && (children_go || components_internal || components_injected));
}
static void* child_renderers(void* player, void* type) {
    bool yes = true, no = false;
    void* args[] = {type, &yes};
    if (children) return call(children, player, args);
    void* go = call(component_go, player);
    if (!go || !type) return nullptr;
    if (children_go) return call(children_go, go, args);
    // useSearchTypeAsArrayReturnType=false, recursive=true, includeInactive=true,
    // reverse=false, resultList=null: the same arguments as the public wrapper.
    void* internal_args[] = {type, &no, &yes, &yes, &no, nullptr};
    if (components_internal) return call(components_internal, go, internal_args);
    void* native = (void*)rd64((uintptr_t)go + 0x10);
    return native && components_injected ? components_injected(native, type, false, true, true, false, nullptr) : nullptr;
}

static bool init() {
    if (ready) return true;
    uint64_t now = vis_now();
    if (now < api_retry) return false;
    api_retry = now + 2000;
    if (!init_lifetime()) {
        snprintf(api_error, sizeof api_error, "%s", lifetime_error);
        __atomic_store_n(&shader_status, -2, __ATOMIC_RELEASE);
        return false;
    }
    report_stage("init: resolve classes+methods"); // lifetime ok; below is metadata only
    auto d = il2cpp::domain_get();
    auto core = il2cpp::assembly_get_image(il2cpp::domain_assembly_open(d, "UnityEngine.CoreModule"));
    auto sys = il2cpp::assembly_get_image(il2cpp::domain_assembly_open(d, "mscorlib"));
    auto component = il2cpp::class_from_name(core, "UnityEngine", "Component");
    auto game_object = il2cpp::class_from_name(core, "UnityEngine", "GameObject");
    auto renderer = il2cpp::class_from_name(core, "UnityEngine", "SkinnedMeshRenderer");
    mesh_class = renderer;
    auto transform = il2cpp::class_from_name(core, "UnityEngine", "Transform");
    auto camera = il2cpp::class_from_name(core, "UnityEngine", "Camera");
    auto object = il2cpp::class_from_name(core, "UnityEngine", "Object");
    auto array = il2cpp::class_from_name(sys, "System", "Array");
    material_class = il2cpp::class_from_name(core, "UnityEngine", "Material");
    auto shader = il2cpp::class_from_name(core, "UnityEngine", "Shader");
    if (!component || !renderer || !object || !array || !material_class || !shader) {
        snprintf(api_error, sizeof api_error, "missing class: %s", !component ? "Component" :
            !renderer ? "SkinnedMeshRenderer" : !object ? "Object" : !array ? "Array" :
            !material_class ? "Material" : "Shader");
        __atomic_store_n(&shader_status, -2, __ATOMIC_RELEASE);
        return false;
    }
    report_stage("init: core classes ok"); // class_from_name block survived
    bind_children(component, game_object);
    report_stage("init: bind_children ok"); // generic method + icall resolution survived
    enabled = method(renderer, "get_enabled", 0);
    bounds = method(renderer, "get_bounds", 0);
    bones = method(renderer, "get_bones", 0);
    parent = method(transform, "get_parent", 0);
    position = method(transform, "get_position", 0);
    viewport = method(camera, "WorldToViewportPoint", 1);
    destroy = method(object, "Destroy", 1);
    get_materials = method(renderer, "get_sharedMaterials", 0);
    set_materials = method(renderer, "set_sharedMaterials", 1);
    get_occlusion = method(renderer, "get_allowOcclusionWhenDynamic", 0);
    set_occlusion = method(renderer, "set_allowOcclusionWhenDynamic", 1);
    get_offscreen = method(renderer, "get_updateWhenOffscreen", 0);
    set_offscreen = method(renderer, "set_updateWhenOffscreen", 1);
    clone_array = method(array, "Clone", 0);
    report_stage("init: element methods ok"); // renderer/transform/camera/array methods survived
    shader_find = method(shader, "Find", 1);
    report_stage("init: Shader.Find ok");
    shader_supported = method(shader, "get_isSupported", 0);
    report_stage("init: Shader.isSupported ok");
    material_ctor = method(material_class, ".ctor", 1, "UnityEngine.Shader");
    report_stage("init: Material.ctor ok");
    // Unity 6000.3 strips the managed Material(Shader) ctor AND raises from
    // resolve_icall("UnityEngine.Material::CreateWithShader"); the module is
    // manually mapped (invisible to the C++ unwinder) so that throw can't be
    // caught and terminates the game. Resolve the engine binding as a MethodInfo
    // instead — its icall is bound in metadata, and runtime_invoke traps any
    // raise into an out-param rather than propagating it.
    if (!material_ctor) create_with_shader = method(material_class, "CreateWithShader", 2);
    report_stage("init: shader+material ctor ok"); // Shader.Find/isSupported + Material .ctor resolution survived
    set_color = method(material_class, "SetColor", 2, "System.String");
    set_float = method(material_class, "SetFloat", 2, "System.String");
    queue = method(material_class, "set_renderQueue", 1);
    has_property = method(material_class, "HasProperty", 1, "System.String");
    report_stage("init: bundle + first managed invoke (GCHandle.Alloc)"); // retain() below runtime_invokes on the render thread
    auto bundle_asm = il2cpp::domain_assembly_open(d, "UnityEngine.AssetBundleModule");
    if (bundle_asm) {
        auto bundle_class = il2cpp::class_from_name(il2cpp::assembly_get_image(bundle_asm), "UnityEngine", "AssetBundle");
        if (bundle_class) {
            bundle_load = method_live(bundle_class, "LoadFromFile", 3);
            if (!bundle_load) bundle_load = method_live(bundle_class, "LoadFromFile_Internal", 3);
            bundle_asset = method_live(bundle_class, "LoadAsset", 2);
            if (!bundle_asset) bundle_asset = method_live(bundle_class, "LoadAsset_Internal", 2);
            if (!shader_type) shader_type = retain(il2cpp::type_get_object(il2cpp::class_get_type(shader)));
            // Diagnostic: real names of every AssetBundle Load* method with argc
            // and whether it has a callable pointer (mp). Distinguishes "wrong
            // name" from "icall with null methodPointer" without invoking anything.
            if (il2cpp::class_get_methods && il2cpp::method_get_name && il2cpp::method_get_param_count) {
                void* it = nullptr; int shown = 0;
                while (Method m = il2cpp::class_get_methods(bundle_class, &it)) {
                    const char* nm = il2cpp::method_get_name(m);
                    if (!nm || !strstr(nm, "Load")) continue;
                    int len = (int)strlen(bundle_methods);
                    if (len > (int)sizeof bundle_methods - 40) break;
                    snprintf(bundle_methods + len, sizeof bundle_methods - len, "%s/%d/%d ",
                        nm, (int)il2cpp::method_get_param_count(m), mp(m) ? 1 : 0);
                    if (++shown >= 14) break;
                }
            }
        }
    }
    if (!have_children() ||
        !require_method(enabled, api_error, "Renderer.get_enabled/0")) {
        if (!have_children()) snprintf(api_error, sizeof api_error, "unresolved children: Component/GameObject/internal binding");
        __atomic_store_n(&shader_status, -2, __ATOMIC_RELEASE);
        return false;
    }
    renderer_type = retain(il2cpp::type_get_object(il2cpp::class_get_type(renderer)));
    ready = renderer_type != 0;
    snprintf(api_error, sizeof api_error, "%s", ready ? "ready" : "cannot retain SkinnedMeshRenderer type");
    return ready;
}

static void* make_chams() {
    if (chams_material) {
        bool ok = false;
        void* material = target(chams_material, &ok);
        if (!ok) return nullptr;
        bool live = living(material, &ok);
        if (!ok) return nullptr;
        if (chams_ready && live) return material;
        if (!destroy_chams()) return nullptr;
    }
    uint64_t now = vis_now();
    if (now < chams_retry) return nullptr;
    chams_retry = now + 2000; // Shader loading can finish after ESP is enabled.
    VIS_ONCE("make_chams enter");
    // The render path only needs a shader, a material constructor and the
    // renderer array operations. Unity strips the convenience property APIs
    // independently on some builds; those setters are presentation knobs, not
    // reasons to disable the real animated mesh.
    if ((!material_ctor && !create_with_shader) || !get_materials || !set_materials || !clone_array || !destroy) {
        const char* missing = (!material_ctor && !create_with_shader) ? "Material..ctor/CreateWithShader" :
            !get_materials ? "Renderer.get_sharedMaterials" :
            !set_materials ? "Renderer.set_sharedMaterials" :
            !clone_array ? "Array.Clone" : "Object.Destroy";
        snprintf(chams_error, sizeof chams_error, "missing required API: %s", missing);
        __atomic_store_n(&shader_status, -2, __ATOMIC_RELEASE);
        return nullptr;
    }
    if (!shader_find && !(bundle_load && bundle_asset && shader_type)) {
        snprintf(chams_error, sizeof chams_error, "no shader lookup or bundle loader");
        __atomic_store_n(&shader_status, -2, __ATOMIC_RELEASE);
        return nullptr;
    }
    snprintf(chams_error, sizeof chams_error, "shader unavailable or unsupported");
    __atomic_store_n(&shader_status, -1, __ATOMIC_RELEASE);
    for (int candidate = 0; candidate < 1; candidate++) {
        void* args[] = {il2cpp::string_new(shader_names[candidate])};
        // Load the standalone shader first so the material always has the
        // transparent Glow passes and property defaults we control. Shader.Find
        // is only the fallback for players that reject AssetBundle calls.
        void* shader = nullptr;
        bool preset = false;
        if (bundle_load && bundle_asset && shader_type) {
            if (!glow_bundle) {
                uint32_t crc = 0; uint64_t offset = 0;
                VIS_ONCE("pre-bundle-load"); // synchronous AssetBundle load on the render thread
                void* path[] = {il2cpp::string_new(VM_DIR "/anodize_glow.bundle"), &crc, &offset};
                glow_bundle = retain(call(bundle_load, nullptr, path));
            }
            if (glow_bundle) {
                void* asset[] = {il2cpp::string_new("assets/anodize/glow.shader"), target(shader_type)};
                shader = call(bundle_asset, target(glow_bundle), asset);
                preset = living(shader);
            }
        }
        if (!preset) {
            // A same-named shader already in the game need not have our defaults.
            if (!set_color || !set_float || !queue) {
                snprintf(chams_error, sizeof chams_error, "preset bundle unavailable; material setters missing");
                if (!shader_find) continue;
            }
            if (!living(shader)) shader = shader_find ? call(shader_find, nullptr, args) : nullptr;
        }
        snprintf(chams_diag, sizeof chams_diag,
            "ld=%d/%d as=%d/%d ty=%d bundle=%d preset=%d find=%d shader=%d sc=%d sf=%d q=%d",
            !!bundle_load, bundle_load ? (int)il2cpp::method_get_param_count(bundle_load) : -1,
            !!bundle_asset, bundle_asset ? (int)il2cpp::method_get_param_count(bundle_asset) : -1,
            !!shader_type, !!glow_bundle, preset,
            !!shader_find, living(shader), !!set_color, !!set_float, !!queue);
        bool supported = true;
        if (!living(shader)) continue;
        // `Shader.get_isSupported` is stripped by some Unity player builds.
        // A shader returned by Shader.Find/AssetBundle.LoadAsset is still a
        // valid source; only reject it when the check exists and says no.
        if (shader_supported && (!value(shader_supported, shader, supported) || !supported)) continue;
        void* material = il2cpp::object_new(material_class);
        if (!material) return nullptr;
        chams_material = retain(material);
        if (!chams_material) return nullptr;
        bool ok = false;
        args[0] = shader;
        VIS_ONCE("pre-material-ctor");
        if (material_ctor) call(material_ctor, material, args, &ok);
        else { void* cw[] = {material, shader}; call(create_with_shader, nullptr, cw, &ok); } // static (Material,Shader); ok from runtime_invoke, validated below by HasProperty("_Color")
        bool colored = true;
        void* property_args[] = {il2cpp::string_new("_Color")};
        if (!ok || (has_property && (!value(has_property, material, colored, property_args) || !colored))) {
            snprintf(chams_error, sizeof chams_error, "material construction or _Color validation failed");
            if (!destroy_chams()) return nullptr;
            continue;
        }
        // Glow contains the required depth/blend passes in the compiled bundle.
        struct Color { float r,g,b,a; } color{.42f, 1.f, .55f, .9f};
        void* color_args[] = {il2cpp::string_new("_Color"), &color};
        if (ok && set_color) call(set_color, material, color_args, &ok);
        Color hidden{.24f,.8f,.36f,.55f}, fill{.035f,.15f,.065f,.3f};
        void* hidden_args[] = {il2cpp::string_new("_HiddenColor"), &hidden};
        void* fill_args[] = {il2cpp::string_new("_FillColor"), &fill};
        if (ok && set_color) call(set_color, material, hidden_args, &ok);
        if (ok && set_color) call(set_color, material, fill_args, &ok);
        const char* options[] = {"_BehindWalls", "_Exponent", "_FresnelFilling", "_OriginalOverlay"};
        float settings[] = {1.f, 1.2f, 1.f, 0.f};
        for (int i = 0; set_float && i < 4 && ok; i++) {
            void* a[] = {il2cpp::string_new(options[i]), &settings[i]};
            call(set_float, material, a, &ok);
        }
        int order = 4000;
        void* order_args[] = {&order};
        if (ok && queue) call(queue, material, order_args, &ok);
        if (!ok) {
            snprintf(chams_error, sizeof chams_error, "material configuration failed");
            if (!destroy_chams()) return nullptr;
            continue;
        }
        chams_ready = true;
        VIS_ONCE("material ready");
        snprintf(chams_error, sizeof chams_error, "ready (%s color=%s float=%s queue=%s)",
            material_ctor ? "ctor" : "CreateWithShader", set_color ? "yes" : "no", set_float ? "yes" : "no", queue ? "yes" : "no");
        __atomic_store_n(&shader_status, candidate + 1, __ATOMIC_RELEASE);
        LG("visuals: chams shader %s", shader_names[candidate]);
        return material;
    }
    __atomic_store_n(&shader_status, -1, __ATOMIC_RELEASE);
    LG("visuals: Glow shader unavailable (bundle or GPU support)");
    return nullptr;
}

struct RenderState {
    uintptr_t renderer, bones, originals;
    bool occlusion, offscreen, changed_occlusion, changed_offscreen;
};
struct PlayerState {
    uint64_t id, seen, scanned, sampled;
    uintptr_t owner;
    int count;
    RenderState renderers[8];
    EspPlayer output;
    bool visible;
};
static PlayerState players[MAX_BOXES];

static bool restore(RenderState& r) {
    if (!r.originals && !r.changed_occlusion && !r.changed_offscreen) return true;
    bool ok = false;
    void* renderer = target(r.renderer, &ok);
    if (!ok) return false;
    bool live = living(renderer, &ok);
    if (!ok) return false; // An invocation failure does not prove the renderer died.
    if (live) {
        if (r.originals) {
            void* originals = target(r.originals, &ok);
            if (!ok || !originals) return false;
            void* args[] = {originals};
            call(set_materials, renderer, args, &ok);
            if (!ok) return false; // Keep originals alive for the next Unity tick.
            release(r.originals);
        }
        if (r.changed_occlusion) {
            void* args[] = {&r.occlusion};
            call(set_occlusion, renderer, args, &ok);
            if (!ok) return false;
            r.changed_occlusion = false;
        }
        if (r.changed_offscreen) {
            void* args[] = {&r.offscreen};
            call(set_offscreen, renderer, args, &ok);
            if (!ok) return false;
            r.changed_offscreen = false;
        }
    }
    release(r.originals);
    r.changed_occlusion = r.changed_offscreen = false;
    return true;
}
static bool destroy_chams() {
    if (!chams_material) return true;
    // Destroy only after every renderer has let go of this material.
    for (const auto& s : players) for (const auto& r : s.renderers)
        if (r.originals) return false;
    bool ok = false;
    void* material = target(chams_material, &ok);
    if (!ok) return false;
    bool live = living(material, &ok);
    if (!ok) return false;
    if (live) {
        void* args[] = {material};
        call(destroy, nullptr, args, &ok);
        if (!ok) return false;
    }
    release(chams_material);
    chams_ready = false;
    __atomic_store_n(&shader_status, 0, __ATOMIC_RELEASE);
    return true;
}
static bool clear(PlayerState& s) {
    bool ok = true;
    for (auto& r : s.renderers) if (!restore(r)) ok = false;
    if (!ok) return false;
    for (auto& r : s.renderers) { release(r.bones); release(r.renderer); }
    release(s.owner);
    vm_zero(&s, sizeof s);
    return true;
}
static void apply_chams(RenderState& r, void* renderer, bool on) {
    if (!on) { restore(r); return; }
    if (!r.originals && (r.changed_occlusion || r.changed_offscreen) && !restore(r)) return;
    void* material = make_chams();
    if (!material) return;
    void* originals = call(get_materials, renderer);
    int n = length(originals, 16);
    if (!n) return;
    if (r.originals) {
        bool unchanged = true;
        for (int i = 0; i < n; i++) if (item(originals, i) != material) unchanged = false;
        if (unchanged) return;
        // The game can reassign a skin/LOD material after our first application.
        // Merge only changed slots into the restore snapshot, never save our tint.
        void* previous = target(r.originals);
        int old_n = length(previous, 16);
        uintptr_t hold = retain(originals);
        if (!hold || !old_n) { release(hold); return; }
        bool ok = true;
        for (int i = 0; i < n && ok; i++) if (item(originals, i) == material) {
            if (i >= old_n) { ok = false; break; }
            set_item(originals, i, item(previous, i));
        }
        if (!ok) { release(hold); return; }
        release(r.originals);
        r.originals = hold;
    } else r.originals = retain(originals);
    if (!r.originals) return;
    void* replacement = call(clone_array, originals);
    uintptr_t hold = retain(replacement);
    bool ok = hold != 0;
    // Raw element store: Array.SetValue(Object,Int32) is stripped on this build.
    // chams_material is GCHandle-retained, so no managed write barrier is needed.
    for (int i = 0; i < n && ok; i++) set_item(replacement, i, material);
    if (ok) { void* a[] = {replacement}; call(set_materials, renderer, a, &ok); }
    release(hold);
    if (!ok) { restore(r); return; }
    // ZTest cannot draw a mesh Unity has culled. Save and restore both settings.
    if (!r.changed_occlusion && set_occlusion && value(get_occlusion, renderer, r.occlusion) && r.occlusion) {
        bool off = false;
        void* a[] = {&off};
        r.changed_occlusion = true;
        call(set_occlusion, renderer, a);
    }
    if (!r.changed_offscreen && set_offscreen && value(get_offscreen, renderer, r.offscreen) && !r.offscreen) {
        bool on = true;
        void* a[] = {&on};
        r.changed_offscreen = true;
        call(set_offscreen, renderer, a);
    }
}

static bool screen(void* camera, const Vec3& world, float& x, float& y) {
    Vec3 projected;
    void* args[] = {const_cast<Vec3*>(&world)};
    if (!finite_vec(world) || !value(viewport, camera, projected, args) ||
        !finite_vec(projected) || projected.z <= .01f) return false;
    x = projected.x; y = 1.f-projected.y;
    return true;
}

static bool renderer_box(void* renderer, void* camera, Box& out) {
    struct { Vec3 center, extents; } b;
    if (!value(bounds, renderer, b) || !finite_vec(b.center) || !finite_vec(b.extents) ||
        b.extents.x <= 0 || b.extents.y <= 0 || b.extents.z <= 0 ||
        b.extents.x > 3 || b.extents.y > 3 || b.extents.z > 3) return false;
    out = {1e9f,1e9f,-1e9f,-1e9f};
    for (int i = 0; i < 8; i++) {
        Vec3 p{b.center.x + ((i&1) ? b.extents.x : -b.extents.x),
               b.center.y + ((i&2) ? b.extents.y : -b.extents.y),
               b.center.z + ((i&4) ? b.extents.z : -b.extents.z)};
        float x,y;
        if (!screen(camera,p,x,y)) return false;
        out.left = std::fmin(out.left,x); out.right = std::fmax(out.right,x);
        out.top = std::fmin(out.top,y); out.bottom = std::fmax(out.bottom,y);
    }
    return visible_box(out);
}

static void skeleton(RenderState& r, void* camera, EspPlayer& out) {
    void* array = target(r.bones);
    int n = length(array, 256);
    void* transforms[256];
    Vec3 points[256];
    bool valid[256];
    for (int i = 0; i < n; i++) {
        transforms[i] = item(array,i);
        valid[i] = living(transforms[i]) && value(position, transforms[i], points[i]) && finite_vec(points[i]);
    }
    for (int i = 0; i < n && out.segment_count < MAX_SEGMENTS; i++) {
        if (!valid[i]) continue;
        void* p = call(parent, transforms[i]);
        for (int j = 0; j < n; j++) {
            if (p != transforms[j] || !valid[j]) continue;
            float dx=points[i].x-points[j].x, dy=points[i].y-points[j].y, dz=points[i].z-points[j].z;
            float distance=dx*dx+dy*dy+dz*dz;
            // Suppress fingers, twist helpers and accessory chains; use actual rig parents.
            if (distance < .0036f || distance > 1.f) break;
            Segment line;
            if (screen(camera,points[i],line.x1,line.y1) && screen(camera,points[j],line.x2,line.y2) &&
                std::fabs(line.x1) <= 4 && std::fabs(line.y1) <= 4 &&
                std::fabs(line.x2) <= 4 && std::fabs(line.y2) <= 4)
                out.segments[out.segment_count++] = line;
            break;
        }
    }
}

static void scan(PlayerState& s, void* player, uint64_t now, bool need_rig) {
    s.scanned = now;
    // 0.39.2 keeps the active body renderer in PlayerCharacterView.CharacterLodGroup.
    // It is not necessarily a child of PlayerController (confirmed on device).
    // Check the exact managed type before passing a version-specific pointer to Unity.
    uint64_t view = player ? rd64((uint64_t)player + 0x48) : 0;
    uint64_t lod = view ? rd64(view + 0x40) : 0;
    void* body = lod ? (void*)rd64(lod + 0x30) : nullptr;
    if (!mesh_class || rd64((uint64_t)body) != (uint64_t)mesh_class) body = nullptr;
    void* array = body ? nullptr : child_renderers(player, target(renderer_type));
    void* found[32]{};
    int n = body ? 1 : length(array, 32);
    for (int i = 0; i < n; i++) found[i] = body ? body : item(array, i);
    scan_calls++;
    scan_size = body || array ? n : -1;
    uintptr_t hold = retain(body ? body : array);
    if (!hold) return;
    bool unchanged = !need_rig && n == s.count;
    for (int i = 0; i < s.count && unchanged; i++) {
        void* renderer = found[i];
        unchanged = renderer == target(s.renderers[i].renderer) && living(renderer) &&
                    (s.renderers[i].bones != 0) == need_rig;
    }
    // A stable model needs no material restoration, cloning, or new GC handles.
    if (unchanged) { release(hold); return; }
    for (auto& r : s.renderers) if (!restore(r)) { release(hold); return; }
    for (auto& r : s.renderers) { release(r.bones); release(r.renderer); }
    s.count = 0;
    for (int i = 0; i < n && s.count < 8; i++) {
        void* renderer = found[i];
        if (!living(renderer)) continue;
        void* rig = need_rig ? call(bones,renderer) : nullptr;
        if (need_rig && length(rig,256) < 8) continue;
        auto& r = s.renderers[s.count];
        r.renderer = retain(renderer); r.bones = retain(rig);
        if (r.renderer && (!need_rig || r.bones)) s.count++;
        else { release(r.renderer); release(r.bones); }
    }
    release(hold);
}

static uint64_t local_player() {
    uint64_t base = 0, size = UINT64_MAX;
    for (int i = 0; i < g_nsegs; i++)
        if (!g_segs[i].forge && g_segs[i].foff == 0 && g_segs[i].size < size) {
            base = g_segs[i].va; size = g_segs[i].size;
        }
    uint64_t root = rd64(base + 0xAC5E190);
    uint64_t pm = rd64(rd64(root+0x90)+0x10);
    uint64_t local = rd64(pm+0x70);
    if (!local) local = rd64(rd64(rd64(rd64(root+0x58)+0xB8))+0x70);
    return local;
}

static void tick(void* player) {
    uint64_t now = vis_now();
    uint32_t flags = __atomic_load_n(&vis_flags, __ATOMIC_ACQUIRE);
    if (now > __atomic_load_n(&vis_expires, __ATOMIC_ACQUIRE)) flags = 0;
    bool active = flags & (ESP_SKELETON | ESP_CHAMS);
    if (!active) {
        __atomic_store_n(&model_count, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&applied_count, 0, __ATOMIC_RELEASE);
        if (ready) {
            bool restored = true;
            for (auto& s : players) if (s.id && !clear(s)) restored = false;
            if (!restored) return;
            if (destroy_chams()) chams_retry = 0;
        }
        return;
    }
    if (!init()) return;
    if (!(flags & ESP_CHAMS)) {
        // Restore all tracked players immediately, even if their LateUpdate stops.
        for (auto& s : players) for (auto& r : s.renderers) restore(r);
        destroy_chams();
    }
    uint64_t local = local_player();
    uint8_t local_team = 0, team = 0;
    safe_read(local+0x79, &local_team, 1);
    safe_read((uint64_t)player+0x79, &team, 1);
    last_local = local; last_player = (uint64_t)player;
    last_local_team = local_team; last_team = team;
    bool enemy = local && player != (void*)local && local_team >= 1 && local_team <= 2 &&
                 team >= 1 && team <= 2 && team != local_team && living(player);
    PlayerState* state = nullptr;
    for (auto& s : players) {
        if (s.id && (now-s.seen > 250 || (s.id == (uint64_t)player && !enemy))) clear(s);
        if (s.id == (uint64_t)player) state = &s;
    }
    if (enemy) {
        enemy_ticks++;
        if (!state) for (auto& s : players) if (!s.id) {
            s.id = (uint64_t)player; s.owner = retain(player); state = &s; break;
        }
        if (state) {
            auto& s = *state;
            s.seen = now;
            uint64_t sample_period = (flags & ESP_SKELETON) ? 30u :
                ((flags & ESP_CHAMS) ? 250u : 100u);
            if (now-s.sampled >= sample_period) {
                s.sampled = now; s.visible = false;
                bool need_projection = (flags & ESP_SKELETON) && bones && parent && position && viewport && bounds;
                if (need_projection) vm_zero(&s.output,sizeof s.output);
                VIS_ONCE("pre-scan");
                if (!s.scanned || now-s.scanned > 1000) scan(s,player,now,need_projection);
                void* camera = nullptr;
                if (need_projection) {
                    camera = (void*)rd64(rd64(local+0xE8)+0x20);
                    if (!living(camera)) camera = cam_main ? cam_main() : nullptr;
                }
                for (int i = 0; i < s.count; i++) {
                    auto& r = s.renderers[i];
                    void* renderer = target(r.renderer);
                    bool on = false;
                    if (!living(renderer) || !value(enabled,renderer,on) || !on) { restore(r); continue; }
                    VIS_ONCE("pre-apply_chams");
                    apply_chams(r,renderer,(flags & ESP_CHAMS) != 0);
                    if (!living(camera)) continue;
                    Box box;
                    if (renderer_box(renderer,camera,box)) {
                        if (!s.visible) vm_memcpy(&s.output.box,&box,sizeof box);
                        else {
                            auto& b = s.output.box;
                            b.left=std::fmin(b.left,box.left); b.top=std::fmin(b.top,box.top);
                            b.right=std::fmax(b.right,box.right); b.bottom=std::fmax(b.bottom,box.bottom);
                        }
                        s.visible = true;
                    }
                    if ((flags & ESP_SKELETON) && s.output.segment_count == 0) skeleton(r,camera,s.output);
                }
            }
        }
    }
    static uint64_t last_publish;
    if (now-last_publish < 30) return;
    last_publish = now;
    int models = 0, applied = 0;
    for (const auto& s : players) for (const auto& r : s.renderers) {
        if (r.renderer) models++;
        if (r.originals) applied++;
    }
    __atomic_store_n(&model_count, models, __ATOMIC_RELEASE);
    __atomic_store_n(&applied_count, applied, __ATOMIC_RELEASE);
    // Boxes/skeletons are produced by the external worker. Material-only chams
    // do not need camera projection, bone arrays or a second frame file.
    if (!(flags & ESP_SKELETON)) return;
    Frame frame;
    vm_zero(&frame,sizeof frame);
    frame.magic = FRAME_MAGIC; frame.timestamp = now; frame.pid = getpid();
    frame.features = ESP_BOXES;
    if ((flags & ESP_CHAMS) && applied) frame.features |= ESP_CHAMS;
    for (auto& s : players)
        if (s.id && s.visible && now-s.sampled <= 100 && visible_box(s.output.box)) {
            vm_memcpy(&frame.players[frame.count++],&s.output,sizeof s.output);
            if (s.output.segment_count) frame.features |= ESP_SKELETON;
        }
    int fd = open(VIS_FRAME ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        size_t size = FRAME_HEADER + frame.count*sizeof(EspPlayer);
        bool ok = write(fd,&frame,size) == (ssize_t)size;
        close(fd);
        if (ok) rename(VIS_FRAME ".tmp",VIS_FRAME);
    }
}
static bool pending_restore() {
    for (const auto& s : players) if (s.id) return true;
    return chams_material != 0;
}
} // namespace visuals
