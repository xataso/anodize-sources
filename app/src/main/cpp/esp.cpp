#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "esp_geometry.hpp"
#include "chams_geometry.hpp"

using addr_t = uintptr_t;

static constexpr addr_t PLAYER_MANAGER = 0xAC5E190;
static constexpr addr_t PM_LOCAL = 0x70;
static constexpr addr_t PM_LIST = 0x28;
static constexpr addr_t PLAYER_TEAM = 0x79;
static constexpr addr_t PLAYER_MOVEMENT = 0x98;
static constexpr addr_t PLAYER_CAMERA = 0xE8;
static constexpr addr_t MOVEMENT_TRANSFORM = 0xB0;
static constexpr addr_t TRANSFORM_POSITION = 0x44;
static constexpr addr_t CAMERA_MATRIX = 0xF0;
static constexpr const char* VISUAL_FRAME = "/data/data/com.axlebolt.standoff2/anodize_visuals.bin";

static int mem_fd = -1;

template <typename T>
static bool read_mem(addr_t at, T& out) {
    return at > 0x10000 && pread(mem_fd, &out, sizeof out, (off_t)at) == (ssize_t)sizeof out;
}

static bool pointer(addr_t p) {
    return p > 0x10000 && p < 0x0000FFFFFFFFFFFFull;
}

static uint64_t elapsed_ms() {
    timespec t{};
    clock_gettime(CLOCK_BOOTTIME, &t);
    return uint64_t(t.tv_sec)*1000 + t.tv_nsec/1000000;
}

static pid_t find_pid(const char* package_name) {
    DIR* proc = opendir("/proc");
    if (!proc) return -1;
    pid_t found = -1;
    while (dirent* e = readdir(proc)) {
        char* end = nullptr;
        long value = strtol(e->d_name, &end, 10);
        if (end == e->d_name || *end) continue;
        char path[64], name[256] = {};
        snprintf(path, sizeof path, "/proc/%ld/cmdline", value);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, name, sizeof name - 1);
        close(fd);
        if (n > 0 && strcmp(name, package_name) == 0) { found = (pid_t)value; break; }
    }
    closedir(proc);
    return found;
}

static addr_t unity_base(FILE* f) {
    char line[768];
    addr_t best = 0;
    unsigned long best_size = ~0ul;
    while (fgets(line, sizeof line, f)) {
        unsigned long start = 0, end = 0, offset = 1;
        char perms[8] = {}, file[512] = {};
        int fields = sscanf(line, "%lx-%lx %7s %lx %*s %*s %511s",
                            &start, &end, perms, &offset, file);
        // The packer also maps the whole file at offset zero. Its address is
        // not the load base; prefer the smaller ELF header mapping, as in viewmodel.
        if (fields == 5 && offset == 0 && end > start && perms[0] == 'r' &&
            strstr(file, "libunity.so") && end - start < best_size) {
            best = (addr_t)start;
            best_size = end - start;
        }
    }
    return best;
}

static addr_t unity_base(pid_t pid) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    addr_t best = unity_base(f);
    fclose(f);
    return best;
}

static addr_t player_manager(addr_t base) {
    addr_t root = 0, a = 0, b = 0, pm = 0, local = 0;
    if (!read_mem(base + PLAYER_MANAGER, root) || !pointer(root)) return 0;
    if (read_mem(root + 0x90, a) && pointer(a) && read_mem(a + 0x10, pm) &&
        pointer(pm) && read_mem(pm + PM_LOCAL, local) && pointer(local)) return pm;
    if (!read_mem(root + 0x58, a) || !pointer(a) || !read_mem(a + 0xB8, b) || !pointer(b) ||
        !read_mem(b, pm) || !pointer(pm) || !read_mem(pm + PM_LOCAL, local) || !pointer(local))
        return 0;
    return pm;
}

static bool player_pos(addr_t player, Vec3& out) {
    addr_t movement = 0, transform = 0;
    return read_mem(player + PLAYER_MOVEMENT, movement) && pointer(movement) &&
           read_mem(movement + MOVEMENT_TRANSFORM, transform) && pointer(transform) &&
           read_mem(transform + TRANSFORM_POSITION, out) &&
           std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z) &&
           fabsf(out.x) < 20000.f && fabsf(out.y) < 20000.f && fabsf(out.z) < 20000.f &&
           (out.x != 0.f || out.y != 0.f || out.z != 0.f);
}

static bool view_matrix(addr_t pm, float out[16]) {
    addr_t local = 0, camera = 0, component = 0, transform = 0;
    if (!read_mem(pm + PM_LOCAL, local) || !pointer(local) ||
        !read_mem(local + PLAYER_CAMERA, camera) || !pointer(camera) ||
        !read_mem(camera + 0x20, component) || !pointer(component) ||
        !read_mem(component + 0x10, transform) || !pointer(transform)) return false;
    if (pread(mem_fd, out, 64, (off_t)(transform + CAMERA_MATRIX)) != 64) return false;
    bool nonzero = false;
    for (int i = 0; i < 16; i++) {
        if (!std::isfinite(out[i])) return false;
        nonzero |= out[i] != 0.f;
    }
    return nonzero;
}

static int read_list(addr_t list, int layout, addr_t local, addr_t out[MAX_BOXES]) {
    int count = 0;
    addr_t buffer = 0;
    addr_t count_off = layout ? 0x18 : 0x20;
    addr_t buffer_off = layout ? 0x10 : 0x18;
    if (!read_mem(list + count_off, count) || count < 0 || count > MAX_BOXES ||
        !read_mem(list + buffer_off, buffer) || !pointer(buffer)) return -1;
    uint64_t capacity = 0;
    if (!read_mem(buffer + 0x18, capacity) || capacity < (uint64_t)count) return -1;
    int used = 0;
    for (int i = 0; i < count; i++) {
        addr_t entry = 0;
        // List<T>._items is a managed array: elements start after its 0x20-byte header.
        addr_t off = layout ? 0x20 + (addr_t)i * 8 : 0x30 + (addr_t)i * 0x18;
        if (read_mem(buffer + off, entry) && pointer(entry) && entry != local) out[used++] = entry;
    }
    return used;
}

static int players(addr_t pm, addr_t local, addr_t out[MAX_BOXES]) {
    addr_t list = 0;
    if (!read_mem(pm + PM_LIST, list) || !pointer(list)) return -1;
    int n = read_list(list, 0, local, out);
    if (n < 0) n = read_list(list, 1, local, out);
    return n;
}

#include "aim_worker.hpp"
#include "spray_worker.hpp"
#include "model_bridge.hpp"

// ---------------------------------------------------------------------------
// Remaster (1.0.0) data path. The il2cpp PlayerManager chain below is dead:
// every offset + the static RVA moved and the dump is blocked. Positions come
// from the launch-stable TRANSFORM-SNAPSHOT signature - a unit quaternion
// immediately followed by a groundish Vec3 - and the world->clip VP is the
// 16-float window that projects those live positions onto the screen under
// esp_geometry's convention. No per-launch klass, offset, or name; survives
// ASLR. READ-ONLY (pread). Boxes only: skeleton/chams/steps/health/team need a
// per-entity object anchor the netcode ECS no longer exposes (still open).
static pid_t g_pid = -1;
struct Region { addr_t s, e; };
struct Spot { float x, y, z; int hits; };
static Region g_pos_region{0, 0};        // heap region that holds the position ring
static float  g_vp[16];                  // last good view-projection
static addr_t g_vp_addr = 0;             // its live address (re-read every frame)
static uint64_t g_acq_next = 0;          // throttle: don't re-sweep the heap faster than this
static uint64_t g_vp_lost_since = 0;     // grace: tolerate torn/!sane camera reads for ~1s before reacquiring
static uint64_t g_last_spots = 0;        // grace: tolerate a momentarily empty ring for ~1.5s before reacquiring
static std::vector<Region> g_regions;
static std::vector<uint8_t> g_buf;       // reused per-region read buffer
static constexpr int MIN_HITS = 20;      // a spot seen in >=20 ring copies = a real tracked entity

static bool groundish(float x, float y, float z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000) return false;
    if (y < -30 || y > 120) return false;
    return sqrtf(x*x + z*z) > 6.0f;      // a real map coord, not a unit direction / next quaternion lane
}
static bool unit_quat(const float* q) {
    for (int k = 0; k < 4; k++) if (!std::isfinite(q[k]) || fabsf(q[k]) > 1.05f) return false;
    float s = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
    if (s < 0.9f || s > 1.1f) return false;
    int nz = 0; for (int k = 0; k < 4; k++) if (fabsf(q[k]) > 0.05f) nz++;
    return nz >= 2;
}
// Objects are >=8-aligned (klass ptr @+0 -> quat @+0x10 is 8-aligned), so step 8
// catches every real quaternion at half the work of step 4.
static void scan_positions(const uint8_t* b, size_t len, std::vector<Spot>& spots) {
    for (size_t i = 0; i + 28 <= len; i += 8) {
        float q[4]; memcpy(q, b + i, 16);
        if (!unit_quat(q)) continue;
        float x, y, z; memcpy(&x, b + i + 16, 4); memcpy(&y, b + i + 20, 4); memcpy(&z, b + i + 24, 4);
        if (!groundish(x, y, z)) continue;
        bool dup = false;
        for (auto& s : spots) { float dx=s.x-x, dz=s.z-z; if (dx*dx+dz*dz < 4.0f) { s.hits++; dup=true; break; } }
        if (!dup && spots.size() < 256) spots.push_back({x, y, z, 1});
    }
}
static void merge_spot(std::vector<Spot>& into, const Spot& s) {
    for (auto& t : into) { float dx=t.x-s.x, dz=t.z-s.z; if (dx*dx+dz*dz < 4.0f) { t.hits += s.hits; return; } }
    if (into.size() < 256) into.push_back(s);
}
// world->clip 3x3 must be full-rank (every world axis contributes): the gate that
// rejects near-zero / rank-deficient false positives during the self-find.
static bool vp_sane(const float* m) {
    for (int k = 0; k < 16; k++) if (!std::isfinite(m[k]) || fabsf(m[k]) > 1e4f) return false;
    float ax=m[0],ay=m[4],az=m[8], bx=m[1],by=m[5],bz=m[9], cx=m[3],cy=m[7],cz=m[11];
    float nX=ax*ax+bx*bx+cx*cx, nY=ay*ay+by*by+cy*cy, nZ=az*az+bz*bz+cz*cz;
    if (nX<0.01f || nY<0.01f || nZ<0.01f) return false;
    float det = ax*(by*cz-bz*cy) - ay*(bx*cz-bz*cx) + az*(bx*cy-by*cx);
    return fabsf(det) >= 1e-3f;
}
// Recover the camera world position from the view-projection: the eye is the one world
// point projecting to clip (0,0,*,0) -> Cx=Cy=Cw=0. Uses the same 3x3 vp_sane proved
// non-singular, so Cramer's rule is safe. Gives self-exclusion + per-box distance.
static bool camera_eye(const float* m, Vec3& eye) {
    float a[3][3] = {{m[0],m[4],m[8]},{m[1],m[5],m[9]},{m[3],m[7],m[11]}};
    float b[3] = {-m[12], -m[13], -m[15]};
    float det = a[0][0]*(a[1][1]*a[2][2]-a[1][2]*a[2][1])
              - a[0][1]*(a[1][0]*a[2][2]-a[1][2]*a[2][0])
              + a[0][2]*(a[1][0]*a[2][1]-a[1][1]*a[2][0]);
    if (fabsf(det) < 1e-6f) return false;
    float inv = 1.0f/det, e[3];
    for (int k = 0; k < 3; k++) {           // Cramer: swap column k for b
        float c[3][3]; memcpy(c, a, sizeof c);
        for (int r = 0; r < 3; r++) c[r][k] = b[r];
        e[k] = inv * (c[0][0]*(c[1][1]*c[2][2]-c[1][2]*c[2][1])
                    - c[0][1]*(c[1][0]*c[2][2]-c[1][2]*c[2][0])
                    + c[0][2]*(c[1][0]*c[2][1]-c[1][1]*c[2][0]));
    }
    eye = {e[0], e[1], e[2]};
    return true;
}
// Score a candidate against ground-truth spots: on-screen count + NDC spread
// (distinct players must land on distinct pixels).
static int vp_score(const float* m, const std::vector<Spot>& gt, float& spread) {
    int score = 0; float minx=2,maxx=-2,miny=2,maxy=-2;
    for (auto& s : gt) {
        ClipPoint c = clip_point({s.x,s.y,s.z}, m);
        if (!finite_clip(c) || c.w < 0.05f) continue;
        float nx = c.x/c.w, ny = c.y/c.w;
        if (fabsf(nx) > 1.15f || fabsf(ny) > 1.15f) continue;
        score++; minx=std::min(minx,nx); maxx=std::max(maxx,nx); miny=std::min(miny,ny); maxy=std::max(maxy,ny);
    }
    spread = score ? std::min(maxx-minx, maxy-miny) : 0.f;
    return score;
}
// rw plain-anon only, dynamic band (the ASLR fix: the heap moves every launch).
static bool read_regions(pid_t pid) {
    g_regions.clear();
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); if (!f) return false;
    char line[768];
    while (fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        g_regions.push_back({(addr_t)s, (addr_t)e});
    }
    fclose(f);
    return !g_regions.empty();
}
// One-time per match / pid / loss: find the ring region (most signature hits) and
// lock the VP address. Costs one ~1GB sweep (a few seconds); the per-frame track
// path never does this. Blocks the shared loop while running, so make_frame
// throttles retries on failure (menu / empty round) via g_acq_next.
static bool acquire(pid_t pid) {
    if (pid <= 0 || mem_fd < 0 || !read_regions(pid)) return false;
    std::vector<Spot> spots; addr_t bestRegion = 0; int bestRegionHits = -1;
    for (auto& r : g_regions) {
        size_t len = r.e - r.s; g_buf.resize(len);
        if (pread(mem_fd, g_buf.data(), len, (off_t)r.s) != (ssize_t)len) continue;
        std::vector<Spot> tmp; scan_positions(g_buf.data(), len, tmp);
        int rh = 0; for (auto& s : tmp) rh += s.hits;
        if (rh > bestRegionHits) { bestRegionHits = rh; bestRegion = r.s; }
        for (auto& s : tmp) merge_spot(spots, s);
    }
    g_pos_region = {0, 0};
    for (auto& r : g_regions) if (r.s == bestRegion) { g_pos_region = r; break; }
    if (!g_pos_region.e) return false;
    std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b){ return a.hits > b.hits; });
    std::vector<Spot> gt;
    for (auto& s : spots) { if (s.hits < MIN_HITS) break; gt.push_back(s); if (gt.size() >= 16) break; }
    if (gt.size() < 2) return false;
    const int gtN = (int)gt.size();
    const int earlyScore = std::max(6, (gtN * 3) / 5);
    int bestScore = 0; float bestSpread = 0; addr_t bestAddr = 0; float bestM[16]; bool done = false;
    for (auto& r : g_regions) {
        if (done) break;
        size_t len = r.e - r.s; g_buf.resize(len);
        if (pread(mem_fd, g_buf.data(), len, (off_t)r.s) != (ssize_t)len) continue;
        const uint8_t* base = g_buf.data();
        for (size_t i = 0; i + 64 <= len; i += 8) {
            float m0, m5; memcpy(&m0, base + i, 4); memcpy(&m5, base + i + 20, 4);
            if (m0 == 0.0f && m5 == 0.0f) continue;      // zero/sparse window - cheap bail
            float m[16]; memcpy(m, base + i, 64);
            if (!vp_sane(m)) continue;
            float spread; int score = vp_score(m, gt, spread);
            if (score < 2 || spread < 0.12f) continue;
            if (score > bestScore || (score == bestScore && spread > bestSpread)) {
                bestScore = score; bestSpread = spread; bestAddr = r.s + i; memcpy(bestM, m, 64);
                if (bestScore >= earlyScore && bestSpread >= 0.30f) { done = true; break; }
            }
        }
    }
    if (!bestAddr) return false;
    g_vp_addr = bestAddr; memcpy(g_vp, bestM, 64);
    return true;
}

struct VisualRig {
    addr_t player=0;
    uint64_t sampled=0;   // last frame this slot was touched (LRU eviction)
    uint64_t bone_at=0;   // last bone-read refresh (32 ms throttle)
    uint64_t good=0;      // last successful bone read (250 ms hold window)
    Vec3 feet{};          // root at the last good bone sample (hold delta base)
    chams::Pose pose[chams::BONE_COUNT]{};
    bool valid=false;
    Vec3 step_pos{};      // root at the last step-speed sample
    uint64_t step_at=0;   // time of that sample
    uint64_t step_until=0;// "moving" bit lingers until this deadline
};
struct VisualRigCache { VisualRig rigs[MAX_BOXES]; };

// Footstep proxy: no reliable stance/sound offset is known, so "making steps/
// sounds" = horizontal speed over a walk threshold, sampled on a window and held
// briefly so the ground ring pulses per step.
// ponytail: tuned constants; adjust STEP_SPEED if walk/run reads wrong on device.
static constexpr uint64_t STEP_SAMPLE_MS=120, STEP_LINGER_MS=350;
static constexpr float STEP_SPEED=1.3f; // m/s; below this a player is silent (idle/crouch-creep)

static Frame make_frame(addr_t base, const char*& status, uint32_t flags = ESP_BOXES,
                        VisualRigCache* cache = nullptr) {
    (void)base; (void)cache;             // remaster path is anchored by the signature scan, not il2cpp
    Frame frame{};
    frame.magic = FRAME_MAGIC;
    frame.timestamp = elapsed_ms();
    frame.features = ESP_BOXES;
    const uint64_t now = frame.timestamp;
    // Only boxes survive on remaster. If the user turned boxes off there is
    // nothing this path can draw (skeleton/chams/steps need an object anchor).
    if (!(flags & ESP_BOXES)) { status = "ESP: only box ESP works on remaster (enable Boxes)"; return frame; }
    if (!g_vp_addr || !g_pos_region.e) {   // full acquire (start / pid change / loss), throttled
        status = "ESP: scanning for players + camera (be alive in a populated round)";
        if (now < g_acq_next) return frame;
        if (!acquire(g_pid)) { g_acq_next = now + 1000; return frame; }
        g_vp_lost_since = 0; g_last_spots = now;   // fresh lock
    }
    // Track: re-scan only the position ring + re-read the cached camera (both cheap).
    std::vector<Spot> spots;
    size_t len = g_pos_region.e - g_pos_region.s; g_buf.resize(len);
    if (pread(mem_fd, g_buf.data(), len, (off_t)g_pos_region.s) == (ssize_t)len)
        scan_positions(g_buf.data(), len, spots);
    std::sort(spots.begin(), spots.end(), [](const Spot& a, const Spot& b){ return a.hits > b.hits; });
    // The ring stores many copies per entity, but a torn read / brief GC can empty it
    // for a frame. Only a sustained (>1.5s) empty ring means the round ended / it moved.
    if (!spots.empty() && spots.front().hits >= MIN_HITS) g_last_spots = now;
    else if (g_last_spots && now - g_last_spots > 1500) {
        g_vp_addr = 0; g_pos_region = {0, 0};
        status = "ESP: no tracked players (reacquiring)";
        return frame;
    }
    // Re-read the cached camera. A single bad/!sane read (camera mid-update, torn 64B)
    // is transient: keep using the last good VP for up to 1s before forcing a reacquire.
    float matrix[16];
    if (pread(mem_fd, matrix, 64, (off_t)g_vp_addr) == 64 && vp_sane(matrix)) {
        memcpy(g_vp, matrix, 64); g_vp_lost_since = 0;
    } else {
        if (!g_vp_lost_since) g_vp_lost_since = now;
        if (now - g_vp_lost_since > 1000) {
            g_vp_addr = 0; status = "ESP: camera matrix lost (reacquiring)";
            return frame;
        }
    }
    Vec3 eye; bool have_eye = camera_eye(g_vp, eye);
    // Self = the ring entity standing directly under the camera (horizontal < 1m). Only this
    // tight gate is safe: no enemy stands inside you, so it can never hide a kill.
    int self_idx = -1; float self_h2 = 1.0f;
    if (have_eye) for (size_t i = 0; i < spots.size(); i++) {
        if (spots[i].hits < MIN_HITS) break;
        float dx = spots[i].x-eye.x, dz = spots[i].z-eye.z, h2 = dx*dx+dz*dz;
        if (h2 < self_h2) { self_h2 = h2; self_idx = (int)i; }
    }
    for (size_t i = 0; i < spots.size(); i++) {   // project with the last good camera, so one bad read never drops the frame
        const Spot& s = spots[i];
        if (s.hits < MIN_HITS || frame.count >= (uint32_t)MAX_BOXES) break;
        if ((int)i == self_idx) continue;         // don't box yourself
        Box box;
        if (!standing_box({s.x, s.y, s.z}, g_vp, box)) continue;
        EspPlayer& p = frame.players[frame.count++];
        p.box = box; p.segment_count = 0; p.part_count = 0;
        p.health = -1; p.info = 0;                 // team-blind: no per-entity anchor yet
        if (have_eye) { float dx=s.x-eye.x, dy=s.y-eye.y, dz=s.z-eye.z; p.distance = sqrtf(dx*dx+dy*dy+dz*dz); }
        else p.distance = -1;
    }
    status = frame.count ? "ESP: boxes active (remaster signature, team-blind)"
                         : "ESP: tracked players outside view";
    if ((flags & ESP_TRACERS) && elapsed_ms() < g_shot_flash_until) frame.features |= ESP_TRACERS;
    return frame;
}

static bool publish(const char* path, const Frame& frame) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    size_t size = FRAME_HEADER + (size_t)frame.count * sizeof(EspPlayer);
    if (write(fd, &frame, size) == (ssize_t)size) {
        bool readable = fchmod(fd, 0666) == 0;
        close(fd);
        if (readable && rename(tmp, path) == 0) return true;
        unlink(tmp);
    } else {
        close(fd);
        unlink(tmp);
    }
    return false;
}

static void visual_options(const char* options, uint32_t& flags) {
    FILE* f = fopen(options, "r");
    unsigned value = 0, enabled = 0;
    float radius=3, smooth=260;
    unsigned long long expires=0;
    int bone=aim::Body, random=0, spray=0;
    float strength=70;
    aim::Config next;
    flags=0;
    if (f) {
        char extra;
        int count=fscanf(f,"%u %u %f %f %llu %d %d %d %f %c",&value,&enabled,&radius,&smooth,&expires,
                         &bone,&random,&spray,&strength,&extra);
        // A failed conversion can leave trailing text after a legacy prefix.
        if ((count==1 || count==5) && fscanf(f," %c",&extra)==1) count=0;
        fclose(f);
        if (count==1) flags=value & 3; // Legacy external boxes/skeletons only.
        uint64_t now=elapsed_ms();
        if ((count==5 || count==9) && expires>=now && expires-now<=3000 &&
            bone>=aim::Head && bone<=aim::Leg && random>=0 && random<=1 && spray>=0 && spray<=1 &&
            std::isfinite(strength) && strength>=0 && strength<=100) {
            flags=value & 31;
            next.enabled=enabled==1 && std::isfinite(radius) && radius>=1 && radius<=8 &&
                std::isfinite(smooth) && smooth>=100 && smooth<=600;
            next.radius=radius; next.smooth_ms=smooth; next.bone=bone; next.random=random==1;
            next.spray=spray==1; next.spray_percent=strength;
        }
    }
    if (next.bone!=aim_config.bone || next.random!=aim_config.random || next.enabled!=aim_config.enabled) aim_reset();
    aim_config=next;
}

[[maybe_unused]] static bool visual_frame(pid_t pid, Frame& frame, const char* path = VISUAL_FRAME) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    Frame next{};
    ssize_t n = read(fd, &next, sizeof next);
    close(fd);
    uint64_t now = elapsed_ms();
    if (n < (ssize_t)FRAME_HEADER || next.magic != FRAME_MAGIC || next.pid != (uint32_t)pid ||
        next.count > MAX_BOXES || n != (ssize_t)(FRAME_HEADER + next.count*sizeof(EspPlayer)) ||
        next.timestamp > now || now - next.timestamp > 250) return false;
    for (uint32_t i = 0; i < next.count; i++) {
        if (!visible_box(next.players[i].box) || next.players[i].segment_count > MAX_SEGMENTS ||
            next.players[i].part_count > MAX_CHAMS_PARTS) return false;
        for (uint32_t j = 0; j < next.players[i].segment_count; j++) {
            const auto& s = next.players[i].segments[j];
            if (!std::isfinite(s.x1) || !std::isfinite(s.y1) ||
                !std::isfinite(s.x2) || !std::isfinite(s.y2) ||
                fabsf(s.x1) > 4 || fabsf(s.y1) > 4 || fabsf(s.x2) > 4 || fabsf(s.y2) > 4) return false;
        }
        for (uint32_t j=0;j<next.players[i].part_count;j++) {
            const auto& part=next.players[i].parts[j];
            if (part.count<3 || part.count>MAX_CHAMS_POINTS) return false;
            for (uint32_t k=0;k<part.count;k++)
                if (!std::isfinite(part.points[k].x) || !std::isfinite(part.points[k].y) ||
                    fabsf(part.points[k].x)>4 || fabsf(part.points[k].y)>4) return false;
        }
    }
    frame = next;
    return true;
}

int main(int argc, char** argv) {
    if (argc==3 && strcmp(argv[1],"--game-dir")==0) {
        char* end=nullptr;
        long pid=strtol(argv[2],&end,10);
        char directory[512];
        if (pid<=0 || pid>INT32_MAX || *end || !game_directory((pid_t)pid,directory,sizeof directory)) return 6;
        puts(directory);
        return 0;
    }
    if (argc != 4 && argc != 6) return 2;
    const char* package_name = argv[1];
    const char* output = argv[2];
    const char* stop = argv[3];
    char options[512], models_output[512];
    snprintf(options, sizeof options, "%s.cfg", output);
    snprintf(models_output, sizeof models_output, "%s.models", output);
    uint32_t flags = ESP_BOXES;
    uint64_t last_config = 0;
    // Java clears the old flag before launching. Clearing it here loses a stop
    // requested while su is still starting.
    setvbuf(stdout, nullptr, _IOLBF, 0);
    puts("ESP: stream visuals9");
    pid_t pid = -1;
    addr_t base = 0;
    uint64_t last_base = 0;
    char previous_status[160] = {};
    uint64_t last_status=0;
    uint64_t next_visual=0;
    uint32_t previous_overlay_flags=0;
    bool empty_published=false;
    VisualRigCache rig_cache;
    while (access(stop, F_OK) != 0) {
        uint64_t tick_started=elapsed_ms();
        if (pid <= 0 || kill(pid, 0) != 0) {
            aim_reset();
            spray_restore();
            // The old process is gone: do not carry pending writes to another PID.
            spray_state={};
            if (spray_fd>=0) close(spray_fd);
            spray_fd=-1;
            if (mem_fd >= 0) close(mem_fd);
            mem_fd = -1;
            pid = find_pid(package_name);
            base = 0;
            rig_cache={};
            g_pid = pid; g_vp_addr = 0; g_pos_region = {0, 0}; g_acq_next = 0;  // new process -> re-acquire signature + VP
            g_vp_lost_since = 0; g_last_spots = 0;
        }
        if (pid > 0 && mem_fd < 0) {
            char path[64];
            snprintf(path, sizeof path, "/proc/%d/mem", pid);
            mem_fd = open(path, O_RDONLY);
        }
        // Loading Unity and granting root can both finish after the first poll.
        // Refresh the base too: unpacking can replace a temporary whole-file map.
        if (mem_fd >= 0 && (!base || elapsed_ms()-last_base>=1000)) {
            addr_t next_base=unity_base(pid);
            if (base!=next_base) rig_cache={};
            base=next_base; last_base=elapsed_ms();
        }
        const char* status = pid <= 0 ? "ESP: waiting for game" :
                mem_fd < 0 ? "ESP: cannot read game memory (check root access)" :
                "ESP: waiting for libunity.so";
        if (elapsed_ms() - last_config >= 200) {
            visual_options(options, flags);
            // Chams render externally (projected glow mesh in the overlay); never
            // inject the in-process module for them. Viewmodel FOV and client skins
            // inject libviewmodel.so on their own from RootEngine, not through here.
            model_tick(flags & ~ESP_CHAMS,pid,argc==6 ? argv[4] : nullptr,argc==6 ? argv[5] : nullptr);
            last_config = elapsed_ms();
        }
        uint32_t overlay_flags=model_overlay_flags(flags,pid,elapsed_ms());
        // Publish empty chams frames too, clearing the overlay after Glow starts.
        bool overlay=(flags & (ESP_BOXES | ESP_SKELETON | ESP_CHAMS | ESP_TRACERS | ESP_STEPS)) != 0;
        uint64_t now=elapsed_ms();
        bool visual_updated=false;
        if (overlay && (now>=next_visual || overlay_flags!=previous_overlay_flags)) {
            visual_updated=true;
            next_visual=now+16;
            previous_overlay_flags=overlay_flags;
            Frame frame{};
            frame.magic = FRAME_MAGIC;
            frame.timestamp = elapsed_ms();
            if (mem_fd >= 0 && base && overlay_flags) frame = make_frame(base, status, overlay_flags, &rig_cache);
            frame.pid = pid > 0 ? (uint32_t)pid : 0;
            // An already empty overlay needs no file write or UI wakeup.
            // Keep republishing while the tracer bit is live so the muzzle streak
            // shows and clears even when no enemy is in the frame.
            bool firing=(frame.features & ESP_TRACERS)!=0;
            if (frame.count || firing || !empty_published) {
                bool published=publish(output,frame);
                empty_published=published && frame.count==0 && !firing;
                if (!published) status = "ESP: cannot publish overlay frame";
                // Oracle: proves the tracer bit reached a published frame (flag on +
                // flash live + write ok). Silence here while "выстрел" logs => flag off.
                static uint64_t tracer_log=0;
                if (firing && published && elapsed_ms()-tracer_log>700) {
                    tracer_log=elapsed_ms();
                    printf("Трейсер: кадр отправлен с битом (flags=%u count=%d)\n",overlay_flags,frame.count);
                }
            }
        }
        spray_tick(base,pid);
        shot_tick(base);
        aim_tick(base,pid,elapsed_ms());
        if (visual_updated && overlay_flags && strcmp(status, previous_status) != 0 && elapsed_ms()-last_status>=1000) {
            puts(status);
            snprintf(previous_status,sizeof previous_status,"%s",status);
            last_status=elapsed_ms();
        }
        // Include work time in the frame period; never add another full frame
        // of delay after collecting and publishing it.
        int period=mem_fd>=0 && base ? (aim_config.enabled || aim_config.spray || overlay_flags ? 16 : 100) : 250;
        int spent=(int)(elapsed_ms()-tick_started);
        usleep((unsigned)std::max(2,period-spent)*1000);
    }
    if (!spray_restore()) puts("Спрей: не удалось восстановить множители при остановке");
    if (mem_fd >= 0) close(mem_fd);
    aim_reset();
    if (argc==6) model_config(0);
    flags = 0;
    visual_options("", flags);
    unlink(output);
    unlink(models_output);
    unlink(stop);
    return 0;
}
