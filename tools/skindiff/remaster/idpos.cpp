// Standoff2 remaster: identity+position finder (authorized, own device, READ-ONLY).
// STRUCTURAL anchor (the byte-pattern anchor matched ambient heap = noise). The net-object
// position store is a managed Dict<NetObjectId,sgg>: an il2cpp szarray of Entry structs
// {int hash@0; int next@4; NetObjectId key@8 (uint _id@8, byte OwnerId@C, byte TypeId@D);
//  sgg value@0x10 (a world-pos Vec3)}. We scan for the szarray header (klass ptr, null
// bounds@+0x10, len@+0x18), then for each stride require MANY live entries to each carry a
// small distinct id + OwnerId<64 + TypeId 1..64 + a groundish Vec3. That compound shape is
// specific -> every hit is a real net-object with its OwnerId (self vs enemy) and TypeId
// (player vs prop), positioned. Replaces the geometry-catching [quat][pos] signature.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ idpos.cpp -o idpos
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <array>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;
static bool in_band(addr_t v){ return v >= g_lo && v < g_hi; }
static pid_t find_pid(const char* pkg) {
    DIR* d = opendir("/proc"); if (!d) return -1; pid_t f = -1;
    while (dirent* e = readdir(d)) {
        char* z; long v = strtol(e->d_name, &z, 10); if (z == e->d_name || *z) continue;
        char p[64], n[256] = {}; snprintf(p, sizeof p, "/proc/%ld/cmdline", v);
        int fd = open(p, O_RDONLY); if (fd < 0) continue;
        ssize_t k = read(fd, n, sizeof n - 1); close(fd);
        if (k > 0 && !strcmp(n, pkg)) { f = (pid_t)v; break; }
    }
    closedir(d); return f;
}
static bool groundish(float x, float y, float z) {
    if (!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000) return false;
    if (y < -30 || y > 120) return false;
    return sqrtf(x*x + z*z) > 6.0f;
}
struct RB { addr_t s, e; std::vector<uint8_t> b; };
static std::vector<RB> mem;                                  // all rw-anon regions, resident, sorted by s
static bool RN(addr_t a, void* dst, size_t n) {
    int lo = 0, hi = (int)mem.size() - 1;
    while (lo <= hi) { int m = (lo + hi) / 2;
        if (a < mem[m].s) hi = m - 1;
        else if (a >= mem[m].e) lo = m + 1;
        else { if (a + n > mem[m].e) return false; memcpy(dst, mem[m].b.data() + (a - mem[m].s), n); return true; } }
    return false;
}
static bool groundish_at(addr_t a) { float v[3]; return RN(a, v, 12) && groundish(v[0], v[1], v[2]); }
static bool load_regions(pid_t pid) {
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); if (!f) return false;
    char line[768]; addr_t lo = ~0ULL, hi = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long s=0,e=0; char perms[8]={};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0]!='r'||perms[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e-s < 0x1000 || e-s > (300ull<<20)) continue;
        RB r; r.s=s; r.e=e; r.b.resize(e-s);
        if (pread(mem_fd, r.b.data(), e-s, (off_t)s) == (ssize_t)(e-s)) { if (s<lo) lo=s; if (e>hi) hi=e; mem.push_back(std::move(r)); }
    }
    fclose(f); if (mem.empty()) return false;
    g_lo=lo; g_hi=hi;
    std::sort(mem.begin(), mem.end(), [](const RB&a, const RB&b){ return a.s < b.s; });
    return true;
}
// Entry{hash@0,next@4, NetObjectId key@8 (id u32@8,OwnerId@C,TypeId@D), sgg value@0x10}.
// A Dict<NetObjectId,sgg> entries[] at `arr` with capacity `len`: count the LIVE entries that
// carry a small distinct id + OwnerId<64 + TypeId 1..64 + a groundish Vec3 in the value, at a
// fixed stride S. posrel = which value sub-slot holds the world pos (sgg may hold 1..3 Vec3s).
static const int POSREL[] = {0x10, 0x1c, 0x28};
static int validate(addr_t arr, uint32_t len, uint32_t S, int& posrel_out) {
    int posrel = -1;
    for (uint32_t k = 0; k < len && posrel < 0; k++) {        // lock posrel on first clean entry
        addr_t e = arr + 0x20 + (addr_t)k*S; uint32_t id; uint8_t ow, ty;
        if (!RN(e+8,&id,4) || id==0 || id>=0x08000000u) continue;
        if (!RN(e+0xC,&ow,1) || ow>=64 || !RN(e+0xD,&ty,1) || ty<1 || ty>64) continue;
        for (int pr : POSREL) if (groundish_at(e+pr)) { posrel = pr; break; }
    }
    if (posrel < 0) return 0;
    int valid = 0, bad = 0; std::unordered_set<uint32_t> ids;
    for (uint32_t k = 0; k < len; k++) {
        addr_t e = arr + 0x20 + (addr_t)k*S; uint32_t id; uint8_t ow, ty;
        if (!RN(e+8,&id,4)) return 0;
        if (id == 0) continue;                                // empty slot
        bool ok = id<0x08000000u && RN(e+0xC,&ow,1) && ow<64 && RN(e+0xD,&ty,1) && ty>=1 && ty<=64
                  && groundish_at(e+posrel) && ids.insert(id).second;
        if (ok) valid++; else bad++;
    }
    if (valid >= 6 && bad*4 <= valid) { posrel_out = posrel; return valid; }
    return 0;
}
struct Ent { uint8_t owner, type; float x, y, z; };
static void extract(addr_t arr, uint32_t len, uint32_t S, int posrel, std::unordered_map<uint32_t,Ent>& out) {
    out.clear();
    for (uint32_t k = 0; k < len; k++) {
        addr_t e = arr + 0x20 + (addr_t)k*S; uint32_t id; uint8_t ow, ty; float v[3];
        if (!RN(e+8,&id,4) || id==0 || id>=0x08000000u) continue;
        if (!RN(e+0xC,&ow,1) || ow>=64 || !RN(e+0xD,&ty,1) || ty<1 || ty>64) continue;
        if (!RN(e+posrel,v,12) || !groundish(v[0],v[1],v[2])) continue;
        out[id] = {ow, ty, v[0], v[1], v[2]};
    }
}
struct Cand { addr_t arr; uint32_t stride, len; int valid, posrel; };
static const uint32_t STRIDES[] = {0x20,0x28,0x30,0x38,0x40,0x48,0x50,0x58};
int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char p[64]; snprintf(p, sizeof p, "/proc/%d/mem", pid);
    mem_fd = open(p, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    if (!load_regions(pid)) { puts("no heap regions"); return 4; }
    size_t total=0; for (auto& r:mem) total += r.e-r.s;
    printf("pid=%d heap=%zu regions (%.0f MB)\n", pid, mem.size(), total/1048576.0);

    std::vector<Cand> cands;
    for (auto& r : mem) {
        const uint8_t* b = r.b.data(); size_t n = r.b.size();
        for (size_t i = 0; i + 0x20 <= n; i += 8) {
            addr_t K; memcpy(&K, b+i, 8); if (!in_band(K)) continue;
            addr_t kk; if (!RN(K,&kk,8) || !in_band(kk)) continue;         // K is a klass
            addr_t bnd; memcpy(&bnd, b+i+0x10, 8); if (bnd != 0) continue; // szarray null bounds
            addr_t L; memcpy(&L, b+i+0x18, 8); if (L < 8 || L > 256) continue;
            addr_t arr = r.s + i; int bestV=0, bestPR=-1; uint32_t bestS=0;
            for (uint32_t S : STRIDES) { int pr; int v = validate(arr,(uint32_t)L,S,pr); if (v>bestV){bestV=v;bestS=S;bestPR=pr;} }
            if (bestV >= 6) cands.push_back({arr,bestS,(uint32_t)L,bestV,bestPR});
        }
    }
    std::sort(cands.begin(),cands.end(),[](const Cand&a,const Cand&b){return a.valid>b.valid;});
    printf("=== %zu NetObjectId+pos entry-array candidate(s) ===\n", cands.size());
    for (size_t t=0; t<cands.size() && t<8; t++)
        printf("  arr=0x%llx stride=0x%x cap=%u live=%d posrel=0x%x\n",
               (ull)cands[t].arr, cands[t].stride, cands[t].len, cands[t].valid, cands[t].posrel);
    if (cands.empty()) { puts("no store found (in a populated round?)"); return 5; }

    Cand c = cands[0];
    std::unordered_map<uint32_t,Ent> A; extract(c.arr,c.len,c.stride,c.posrel,A);
    usleep(500000);
    std::unordered_map<uint32_t,Ent> B; extract(c.arr,c.len,c.stride,c.posrel,B);  // same array, 500ms later
    int tcnt[256]={0}, ocnt[256]={0};
    struct Row { uint32_t id; Ent e; float mv; };
    std::vector<Row> rows; rows.reserve(A.size());
    for (auto& kv : A) {
        tcnt[kv.second.type]++; ocnt[kv.second.owner]++;
        float mv=-1; auto it=B.find(kv.first);
        if (it!=B.end()){float dx=it->second.x-kv.second.x,dy=it->second.y-kv.second.y,dz=it->second.z-kv.second.z; mv=sqrtf(dx*dx+dy*dy+dz*dz);}
        rows.push_back({kv.first,kv.second,mv});
    }
    std::sort(rows.begin(),rows.end(),[](const Row&a,const Row&b){
        bool am=a.mv>0.15f&&a.mv<12.f, bm=b.mv>0.15f&&b.mv<12.f;
        if (am!=bm) return am; if (a.e.type!=b.e.type) return a.e.type<b.e.type; return a.e.owner<b.e.owner; });
    printf("best arr=0x%llx entries=%zu posrel=0x%x\n", (ull)c.arr, A.size(), c.posrel);
    printf("TypeId hist:");  for (int t=0;t<256;t++) if (tcnt[t]) printf(" T%d=%d", t, tcnt[t]); printf("\n");
    printf("OwnerId hist:"); for (int o=0;o<256;o++) if (ocnt[o]) printf(" O%d=%d", o, ocnt[o]); printf("\n");
    int movers=0;
    printf("=== move | type | owner | world xyz | id ===\n");
    for (auto& r : rows) {
        bool mv = r.mv>0.15f && r.mv<12.f; if (mv) movers++;
        printf("%s T%-2d O%-2d (%.1f,%.1f,%.1f) id=%u mv=%.2fm\n",
               mv?"MOVED":"stat ", r.e.type, r.e.owner, r.e.x,r.e.y,r.e.z, r.id, r.mv<0?0:r.mv);
    }
    printf("=== movers=%d (player TypeId = the type whose entries move; OwnerId = per-player id) ===\n", movers);
    return 0;
}


