#pragma once
// Runs only inside viewmodel.cpp's Unity-thread hook. No inventory or RPC writes.
#include "client_skin_meshes.hpp"

namespace clientskins {
using visuals::Method;
using visuals::call;
using visuals::value;
using visuals::retain;
using visuals::target;
using visuals::release;
using visuals::living;
using visuals::method;

struct Rule {
    int source, wanted;
    char bundle[128], prefab[160], materials[4][320];
};
struct Config {
    unsigned long long expires, revision;
    int count, bundles;
    char names[96][128];
    Rule rules[16];
};
static Config config;
static unsigned long long applied_revision;
static const char* status = "off";
static int applied_count;
static int renderer_count, fps_count, matched_count;
static unsigned long long local_ticks;

static bool requested() { return config.count && vis_now() < config.expires; }
static void read_config() {
    FILE* f = fopen(VM_DIR "/anodize_skins.cfg", "r");
    if (!f) { config.expires = 0; status = "configuration unreadable"; return; }
    char line[1800]; unsigned long long expires = 0, revision = 0;
    int consumed = 0;
    bool ok = fgets(line, sizeof line, f) &&
        sscanf(line, "SKN1 %llu %llu %n", &expires, &revision, &consumed) == 2 && !line[consumed];
    if (!ok || !expires || expires <= vis_now() || expires > vis_now()+15000) {
        config.expires = 0; status = "configuration expired or invalid"; fclose(f); return;
    }
    if (revision == config.revision) { config.expires = expires; fclose(f); return; }
    static Config next;
    vm_zero(&next, sizeof next); next.expires = expires; next.revision = revision;
    while (ok && fgets(line, sizeof line, f)) {
        consumed = 0;
        if (line[0] == 'B' && next.bundles < 96) {
            ok = sscanf(line, "B|%127[^\r\n] %n", next.names[next.bundles], &consumed) == 1 && !line[consumed];
            if (ok) {
                for (const char* p = next.names[next.bundles]; *p; p++)
                    if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) ok = false;
                next.bundles++;
            }
        } else if (line[0] == 'R' && next.count < 16) {
            Rule& r = next.rules[next.count];
            ok = sscanf(line, "R|%d|%d|%127[^|]|%159[^|]|%319[^|]|%319[^|]|%319[^|]|%319[^\r\n] %n",
                        &r.source, &r.wanted, r.bundle, r.prefab, r.materials[0], r.materials[1],
                        r.materials[2], r.materials[3], &consumed) == 8 && !line[consumed];
            bool have_bundle = false;
            for (int i = 0; i < next.bundles; i++) if (!vm_strcmp(r.bundle, next.names[i])) have_bundle = true;
            ok = ok && have_bundle && r.source > 0 && r.source < 200 && r.wanted > 0 && r.wanted < 200;
            for (int i = 0; i < next.count; i++) if (next.rules[i].source == r.source) ok = false;
            next.count++;
        } else ok = false;
    }
    ok = ok && !ferror(f) && feof(f) && next.count > 0;
    fclose(f);
    if (ok) { vm_memcpy(&config, &next, sizeof config); status = "waiting for local player"; }
    else { config.expires = 0; status = "invalid configuration"; }
}

static Method find_all, object_name, get_go, get_layer, active, component, go_component;
static Method go_components_internal;
static void* (*go_components_injected)(void*, void*, bool, bool, bool, bool, void*);
static void* (*find_all_icall)(void*);
static void* (*resources_load_icall)(void*, void*);
static Method mesh_get, mesh_set, materials_get, materials_set, material_set, shader_get, supported;
static Method transform_get, rotation_get, rotation_set, resources_load, load_bundle, load_asset, unload_bundle;
static Method transform_parent;
static Method child_component;
static Method position_get, position_set, scale_get, scale_set;
static uintptr_t renderer_type, filter_type, go_type, material_type, bundle_type;
static bool ready;
static uint64_t api_retry;
static char api_error[160] = "not resolved";

static Il2CppClass* cls(const char* module, const char* name) {
    auto a = il2cpp::domain_assembly_open(il2cpp::domain_get(), module);
    return a ? il2cpp::class_from_name(il2cpp::assembly_get_image(a), "UnityEngine", name) : nullptr;
}
static uintptr_t type(Il2CppClass* c) {
    return c ? retain(il2cpp::type_get_object(il2cpp::class_get_type(c))) : 0;
}
static void bind_find_all(Il2CppClass* resources, Il2CppClass* internal) {
    find_all = method(resources, "FindObjectsOfTypeAll", 1, "System.Type");
    if (!find_all) find_all = method(internal, "FindObjectsOfTypeAll", 1, "System.Type");
    if (!find_all) find_all_icall = (decltype(find_all_icall))visuals::icall(
        "UnityEngine.ResourcesAPIInternal::FindObjectsOfTypeAll(System.Type)");
}
static void* find_objects(void* type_object) {
    if (!type_object) return nullptr;
    void* args[] = {type_object};
    return find_all ? call(find_all, nullptr, args) : find_all_icall ? find_all_icall(type_object) : nullptr;
}
// Unity strips the public Resources.Load wrapper on this build; fall back to
// the engine icall. Only mesh/weapon-swap rules need it (material-only skins
// never call this), so a null result degrades to "target mesh unavailable"
// rather than blocking init.
static void* load_resource(void* path, void* type_object) {
    if (!path || !type_object) return nullptr;
    void* args[] = {path, type_object};
    return resources_load ? call(resources_load, nullptr, args)
         : resources_load_icall ? resources_load_icall(path, type_object) : nullptr;
}
static void bind_components(Il2CppClass* co, Il2CppClass* go) {
    component = method(co, "GetComponent", 1, "System.Type");
    go_component = method(go, "GetComponent", 1, "System.Type");
    go_components_internal = nullptr; go_components_injected = nullptr;
    if (go_component && child_component) return;
    go_components_internal = method(go, "GetComponentsInternal", 6, "System.Type", "System.Boolean");
    if (!go_components_internal) go_components_injected = (decltype(go_components_injected))visuals::icall(
        "UnityEngine.GameObject::GetComponentsInternal_Injected(System.IntPtr,System.Type,System.Boolean,System.Boolean,System.Boolean,System.Boolean,System.Object)");
}
static bool have_components() {
    return component || (get_go && (go_component || go_components_internal || go_components_injected));
}
static void* internal_component(void* go, void* type_object, bool recursive) {
    if (!go || !type_object) return nullptr;
    bool no = false, yes = true;
    void* internal_args[] = {type_object, &no, &recursive, &yes, &no, nullptr};
    void* array = nullptr;
    if (go_components_internal) array = call(go_components_internal, go, internal_args);
    else if (go_components_injected) {
        void* native = (void*)rd64((uintptr_t)go + 0x10);
        if (native) array = go_components_injected(native, type_object, false, recursive, true, false, nullptr);
    }
    return array && visuals::length(array, 32) > 0 ? visuals::item(array, 0) : nullptr;
}
static void* game_component(void* go, void* type_object) {
    if (!go || !type_object) return nullptr;
    void* args[] = {type_object};
    // Same GameObject only: a recursive search can select another weapon/LOD.
    return go_component ? call(go_component, go, args) : internal_component(go, type_object, false);
}
// Prefabs can have their MeshFilter on an inactive LOD child. Only prefab
// extraction searches recursively, including when public wrappers are stripped.
static void* prefab_component(void* go, void* type_object) {
    if (!go || !type_object) return nullptr;
    if (child_component) {
        bool include_inactive = true;
        void* args[] = {type_object, &include_inactive};
        void* found = call(child_component, go, args);
        if (found) return found;
    }
    void* found = internal_component(go, type_object, true);
    return found ? found : game_component(go, type_object);
}
static void* get_component(void* object, void* type_object) {
    if (!object || !type_object) return nullptr;
    void* args[] = {type_object};
    return component ? call(component, object, args) : game_component(call(get_go, object), type_object);
}
static bool init() {
    if (ready) return true;
    uint64_t now = vis_now();
    if (now < api_retry) return false;
    api_retry = now + 2000;
    report_stage("skin Unity API lookup");
    if (!visuals::init_lifetime()) {
        snprintf(api_error, sizeof api_error, "%s", visuals::lifetime_error);
        return false;
    }
    // ponytail: trace. If the report freezes here, init_lifetime returned fine and the
    // wedge is in the class/method scan below (not the GCHandle bootstrap).
    report_stage("skin resolving core classes");
    auto ob = cls("UnityEngine.CoreModule", "Object");
    auto re = cls("UnityEngine.CoreModule", "Renderer");
    auto mr = cls("UnityEngine.CoreModule", "MeshRenderer");
    auto mf = cls("UnityEngine.CoreModule", "MeshFilter");
    auto go = cls("UnityEngine.CoreModule", "GameObject");
    auto co = cls("UnityEngine.CoreModule", "Component");
    auto tr = cls("UnityEngine.CoreModule", "Transform");
    auto ma = cls("UnityEngine.CoreModule", "Material");
    auto sh = cls("UnityEngine.CoreModule", "Shader");
    auto rs = cls("UnityEngine.CoreModule", "Resources");
    auto ri = cls("UnityEngine.CoreModule", "ResourcesAPIInternal");
    auto ab = cls("UnityEngine.AssetBundleModule", "AssetBundle");
    if (!ob || !re || !mr || !mf || !go || !co || !tr || !ma || !sh || !rs || !ab) {
        snprintf(api_error, sizeof api_error, "missing class: %s", !ob ? "Object" :
            !re ? "Renderer" : !mr ? "MeshRenderer" : !mf ? "MeshFilter" : !go ? "GameObject" :
            !co ? "Component" : !tr ? "Transform" : !ma ? "Material" : !sh ? "Shader" :
            !rs ? "Resources" : "AssetBundle");
        return false;
    }
    bind_find_all(rs, ri);
    if (!find_all && !find_all_icall) {
        snprintf(api_error, sizeof api_error, "unresolved objects: Resources/ResourcesAPIInternal/icall");
        return false;
    }
    object_name = method(ob, "get_name", 0);
    get_go = method(co, "get_gameObject", 0);
    get_layer = method(go, "get_layer", 0);
    active = method(go, "get_activeInHierarchy", 0);
    child_component = method(go, "GetComponentInChildren", 2, "System.Type", "System.Boolean");
    bind_components(co, go);
    if (!have_components()) {
        snprintf(api_error, sizeof api_error, "unresolved components: Component/GameObject/internal binding");
        return false;
    }
    mesh_get = method(mf, "get_sharedMesh", 0);
    mesh_set = method(mf, "set_sharedMesh", 1);
    materials_get = method(re, "get_sharedMaterials", 0);
    materials_set = method(re, "set_sharedMaterials", 1);
    material_set = method(re, "set_sharedMaterial", 1);
    shader_get = method(ma, "get_shader", 0);
    supported = method(sh, "get_isSupported", 0);
    transform_get = method(co, "get_transform", 0);
    transform_parent = method(tr, "get_parent", 0);
    position_get = method(tr, "get_localPosition", 0);
    position_set = method(tr, "set_localPosition", 1);
    scale_get = method(tr, "get_localScale", 0);
    scale_set = method(tr, "set_localScale", 1);
    rotation_get = method(tr, "get_localRotation", 0);
    rotation_set = method(tr, "set_localRotation", 1);
    resources_load = method(rs, "Load", 2, "System.String", "System.Type");
    if (!resources_load) resources_load = method(ri, "Load", 2, "System.String", "System.Type");
    if (!resources_load) resources_load_icall = (decltype(resources_load_icall))visuals::icall(
        "UnityEngine.ResourcesAPIInternal::Load(System.String,System.Type)");
    load_bundle = method(ab, "LoadFromFile", 1, "System.String");
    if (!load_bundle) load_bundle = method(ab, "LoadFromFile", 3, "System.String", "System.UInt32");
    if (!load_bundle) load_bundle = method(ab, "LoadFromFile_Internal", 3, "System.String", "System.UInt32");
    load_asset = method(ab, "LoadAsset", 2, "System.String", "System.Type");
    if (!load_asset) load_asset = method(ab, "LoadAsset_Internal", 2, "System.String", "System.Type");
    unload_bundle = method(ab, "Unload", 1);
    const struct { Method method; const char* name; } required[] = {
        {object_name, "Object.get_name"},
        {get_go, "Component.get_gameObject"}, {get_layer, "GameObject.get_layer"},
        {active, "GameObject.get_activeInHierarchy"},
        {mesh_get, "MeshFilter.get_sharedMesh"},
        {mesh_set, "MeshFilter.set_sharedMesh"}, {materials_get, "Renderer.get_sharedMaterials"},
        {materials_set, "Renderer.set_sharedMaterials"}, {material_set, "Renderer.set_sharedMaterial"},
        {shader_get, "Material.get_shader"}, {supported, "Shader.get_isSupported"},
        {transform_get, "Component.get_transform"}, {transform_parent, "Transform.get_parent"},
        {position_get, "Transform.get_localPosition"}, {position_set, "Transform.set_localPosition"},
        {scale_get, "Transform.get_localScale"}, {scale_set, "Transform.set_localScale"},
        {rotation_get, "Transform.get_localRotation"}, {rotation_set, "Transform.set_localRotation"},
        {load_bundle, "AssetBundle.LoadFromFile(String)"},
        {load_asset, "AssetBundle.LoadAsset(String,Type)"}, {unload_bundle, "AssetBundle.Unload"}
    };
    for (const auto& r : required) if (!visuals::require_method(r.method, api_error, r.name)) return false;
    // ponytail: breadcrumb. class_get_type/type_get_object RVAs are first exercised here;
    // if the report freezes on this stage the fault is the type-object retain, not the API scan.
    report_stage("skin retaining Unity types");
    if (!renderer_type) renderer_type = type(mr);
    if (!filter_type) filter_type = type(mf);
    if (!go_type) go_type = type(go);
    if (!material_type) material_type = type(ma);
    if (!bundle_type) bundle_type = type(ab);
    ready = renderer_type && filter_type && go_type && material_type && bundle_type;
    snprintf(api_error, sizeof api_error, "%s", ready ? "ready" : "cannot retain Unity type objects");
    return ready;
}
static void name(void* o, char* out, int cap) {
    out[0] = 0;
    uint64_t s = (uint64_t)call(object_name, o);
    int n = s ? rd32(s+STR_LEN) : 0;
    if (n < 1 || n >= cap) return;
    for (int i = 0; i < n; i++) {
        uint16_t ch = rd16(s+STR_CHARS+2*i);
        if (ch < 32 || ch > 126) { out[0] = 0; return; }
        out[i] = (char)ch;
    }
    out[n] = 0;
}
static int weapon(void* mesh) {
    char text[128]; name(mesh, text, sizeof text);
    for (const auto& row : client_skin_meshes) if (!vm_strcmp(text, row.name)) return row.weapon;
    return 0;
}
static int render_weapon(void* filter) {
    int id = weapon(call(mesh_get, filter));
    // Magazines and bolts have shared names across guns. Identify them through
    // their actual parent's main mesh, never by an ambiguous part name.
    void* parent = call(transform_get, filter);
    for (int depth = 0; !id && parent && depth < 8; depth++) {
        parent = call(transform_parent, parent);
        if (!parent) break;
        void* f = get_component(parent, target(filter_type));
        if (f) id = weapon(call(mesh_get, f));
    }
    return id;
}
struct Quaternion { float x, y, z, w; };
struct Loaded { uintptr_t bundle; bool own; };
struct Assets { uintptr_t material[4], mesh; Quaternion rotation; Vec3 position, scale; bool tried; };
static Loaded loaded[96];
static Assets assets[16];
static bool bundles_ready;

static bool prepare() {
    if (bundles_ready) return true;
    uintptr_t all = retain(find_objects(target(bundle_type)));
    if (!all) return false;
    for (int i = 0; i < config.bundles; i++) {
        if (loaded[i].bundle) continue;
        void* list = target(all);
        for (int j = 0; j < visuals::length(list, 4096); j++) {
            void* b = visuals::item(list, j); char nm[128]; name(b, nm, sizeof nm);
            if (!vm_strcmp(nm, config.names[i])) { loaded[i].bundle = retain(b); break; }
        }
        if (!loaded[i].bundle) {
            char path[256]; snprintf(path, sizeof path, VM_DIR "/anodize_skins/%s.bundle", config.names[i]);
            uint32_t crc = 0; uint64_t offset = 0;
            void* load_args[] = {il2cpp::string_new(path), &crc, &offset};
            loaded[i].bundle = retain(call(load_bundle, nullptr, load_args));
            loaded[i].own = loaded[i].bundle != 0;
        }
        if (!loaded[i].bundle) {
            LG("skins: bundle load failed: %s", config.names[i]);
            release(all); status = "bundle load failed"; return false;
        }
    }
    release(all); bundles_ready = true; return true;
}
static void* material(int at, int quality) {
    Assets& a = assets[at]; const Rule& r = config.rules[at];
    if (!a.tried) {
        void* bundle = nullptr;
        for (int i = 0; i < config.bundles; i++) if (!vm_strcmp(config.names[i], r.bundle)) bundle = target(loaded[i].bundle);
        for (int q = 0; q < 4; q++) {
            if (!vm_strcmp(r.materials[q], "-")) continue;
            void* args[] = {il2cpp::string_new(r.materials[q]), target(material_type)};
            void* m = call(load_asset, bundle, args);
            bool usable = false;
            if (living(m) && value(supported, call(shader_get, m), usable) && usable) a.material[q] = retain(m);
        }
        if (r.source != r.wanted) {
            uintptr_t prefab = retain(load_resource(il2cpp::string_new(r.prefab), target(go_type)));
            void* filter = prefab_component(target(prefab), target(filter_type));
            void* mesh = filter ? call(mesh_get, filter) : nullptr;
            void* transform = filter ? call(transform_get, filter) : nullptr;
            if (living(mesh) && weapon(mesh) == r.wanted &&
                value(rotation_get, transform, a.rotation) && value(position_get, transform, a.position) &&
                value(scale_get, transform, a.scale)) a.mesh = retain(mesh);
            release(prefab);
        }
        a.tried = true;
    }
    if (r.source != r.wanted && !a.mesh) { status = "target mesh unavailable"; return nullptr; }
    if (a.material[quality]) return target(a.material[quality]);
    for (int q = 0; q < 4; q++) if (a.material[q]) return target(a.material[q]);
    status = "material or shader unavailable"; return nullptr;
}
struct State {
    uintptr_t renderer, filter, originals, mesh, applied_material, applied_mesh;
    Quaternion rotation;
    Vec3 position, scale;
    uint64_t seen;
    bool mesh_changed;
};
static State states[64];
static bool pending_restore() {
    for (const auto& s : states) if (s.renderer) return true;
    return false;
}
static bool restore(State& s) {
    if (!s.renderer) {
        release(s.filter); release(s.originals); release(s.mesh);
        release(s.applied_material); release(s.applied_mesh); vm_zero(&s, sizeof s);
        return true;
    }
    bool ok = false;
    void* renderer = target(s.renderer, &ok);
    if (!ok) return false;
    bool live = living(renderer, &ok);
    if (!ok) return false;
    if (live) {
        void* current = call(materials_get, renderer, nullptr, &ok);
        if (!ok) return false;
        if (visuals::length(current, 32) == 1 && visuals::item(current, 0) == target(s.applied_material)) {
            void* args[] = {target(s.originals)};
            if (!args[0]) return false;
            call(materials_set, renderer, args, &ok);
            if (!ok) return false;
        }
        if (s.mesh_changed) {
            void* filter = target(s.filter);
            void* current_mesh = call(mesh_get, filter, nullptr, &ok);
            if (!ok) return false;
            // A new weapon may reuse this renderer. Restore only values still ours.
            if (current_mesh == target(s.applied_mesh)) {
                void* args[] = {target(s.mesh)};
                if (!args[0]) return false;
                void* transform = call(transform_get, filter);
                void* rot[] = {&s.rotation};
                call(rotation_set, transform, rot, &ok); if (!ok) return false;
                void* pos[] = {&s.position}; call(position_set, transform, pos, &ok); if (!ok) return false;
                void* scale[] = {&s.scale}; call(scale_set, transform, scale, &ok); if (!ok) return false;
                call(mesh_set, filter, args, &ok); if (!ok) return false;
            }
        }
    }
    release(s.renderer); release(s.filter); release(s.originals); release(s.mesh);
    release(s.applied_material); release(s.applied_mesh); vm_zero(&s, sizeof s);
    return true;
}
static bool clear() {
    bool ok = true;
    for (auto& s : states) if (!restore(s)) ok = false;
    if (!ok) { status = "restore pending"; return false; }
    for (auto& a : assets) { for (auto& m : a.material) release(m); release(a.mesh); vm_zero(&a, sizeof a); }
    for (auto& b : loaded) {
        if (b.bundle && b.own) { bool destroy_assets = false; void* args[] = {&destroy_assets}; call(unload_bundle, target(b.bundle), args); }
        release(b.bundle); b.own = false;
    }
    bundles_ready = false; applied_count = 0; return true;
}
static void tick(void* player) {
    if (!requested() || applied_revision != config.revision) {
        if (!clear()) return;
        applied_revision = config.revision;
        if (!requested()) { status = "off"; return; }
    }
    if (!init()) { status = api_error; return; }
    // ponytail: one-shot breadcrumb. If the report reaches this stage, init() returned and the
    // wedge (if any) is downstream in local_player()/the scan; if it never does, it is in init().
    static bool traced_ready; if (!traced_ready) { traced_ready = true; report_stage("skin API ready; finding local player"); }
    // Only the real local player's tick may apply first-person cosmetics.
    uint64_t local = visuals::local_player();
    if (!local) { status = "local player not found"; return; }
    if ((uint64_t)player != local) return;
    local_ticks++;
    static uint64_t next;
    uint64_t now = vis_now(); if (now < next) return; next = now+250;
    if (!bundles_ready) report_stage("skin bundle loading");
    if (!prepare()) return;
    uintptr_t renderers = retain(find_objects(target(renderer_type)));
    if (!renderers) { status = "renderer lookup failed"; return; }
    status = "waiting for FPS weapon"; applied_count = 0;
    void* all = target(renderers);
    renderer_count = visuals::length(all, 16384); fps_count = matched_count = 0;
    for (int i = 0; i < renderer_count; i++) {
        void* renderer = visuals::item(all, i), *go = call(get_go, renderer);
        int layer = -1; bool enabled = false;
        if (!value(get_layer, go, layer) || layer != 8 || !value(active, go, enabled) || !enabled) continue;
        fps_count++;
        void* filter = get_component(renderer, target(filter_type));
        void* mesh = filter ? call(mesh_get, filter) : nullptr;
        if (!living(mesh)) continue;
        State* state = nullptr;
        for (auto& s : states) if (s.renderer && target(s.renderer) == renderer) { state = &s; break; }
        void* original_array = call(materials_get, renderer);
        if (visuals::length(original_array, 32) != 1) continue;
        void* current_material = visuals::item(original_array, 0);
        if (state) {
            if (current_material == target(state->applied_material) &&
                mesh == target(state->mesh_changed ? state->applied_mesh : state->mesh)) {
                state->seen = now; applied_count++; matched_count++; continue;
            }
            if (!restore(*state)) continue;
            original_array = call(materials_get, renderer); mesh = call(mesh_get, filter);
            current_material = visuals::item(original_array, 0);
        }
        int id = render_weapon(filter), at = -1;
        for (int r = 0; r < config.count; r++) if (config.rules[r].source == id) { at = r; break; }
        if (at < 0) continue;
        matched_count++;
        char matname[160]; name(current_material, matname, sizeof matname);
        int quality = vm_strstr(matname, "BumpedSpecular") ? 1 : vm_strstr(matname, "BumpedDiffuse") ? 2 : vm_strstr(matname, "Diffuse") ? 3 : 0;
        void* wanted = material(at, quality); if (!wanted) continue;
        if (!state) for (auto& s : states) if (!s.renderer) { state = &s; break; }
        if (!state) { status = "renderer limit reached"; continue; }
        state->renderer = retain(renderer); state->filter = retain(filter);
        state->originals = retain(original_array); state->mesh = retain(mesh);
        state->applied_material = retain(wanted);
        if (!state->renderer || !state->filter || !state->originals || !state->mesh || !state->applied_material) { restore(*state); continue; }
        bool ok = true;
        if (config.rules[at].source != config.rules[at].wanted) {
            state->applied_mesh = retain(target(assets[at].mesh));
            void* transform = call(transform_get, filter);
            ok = state->applied_mesh && value(rotation_get, transform, state->rotation) &&
                value(position_get, transform, state->position) && value(scale_get, transform, state->scale);
            if (ok) {
                void* mesh_args[] = {target(state->applied_mesh)};
                call(mesh_set, filter, mesh_args, &ok);
                state->mesh_changed = ok;
            }
            if (ok) { void* rot[] = {&assets[at].rotation}; call(rotation_set, transform, rot, &ok); }
            if (ok) { void* pos[] = {&assets[at].position}; call(position_set, transform, pos, &ok); }
            if (ok) { void* scale[] = {&assets[at].scale}; call(scale_set, transform, scale, &ok); }
        }
        if (ok) { void* mat_args[] = {wanted}; call(material_set, renderer, mat_args, &ok); }
        if (!ok) { restore(*state); status = "renderer update failed"; continue; }
        state->seen = now; applied_count++;
    }
    release(renderers);
    for (auto& s : states) if (s.renderer && s.seen != now) restore(s);
    if (applied_count) status = "applied to FPS renderers";
}
} // namespace clientskins
