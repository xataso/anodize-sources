// Standoff2 remaster: player-array prober (authorized, own device, READ-ONLY).
// Synthesis of krm_scan (structural: uniform-klass pointer szarray = a net-object collection)
// + spotdump (motion: players move, geometry doesn't). The recomputed dump offsets don't match
// live bytes, so instead of trusting OwnerId@+0x14 we: find every uniform-klass array, scan each
// ELEMENT object for a groundish world Vec3, then re-read 600ms later. The array whose elements
// (a) number ~playercount and (b) MOVE is the players -> we read their id + nearby bytes live.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ probe.cpp -o probe
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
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
static std::vector<RB> mem;
static bool RN(addr_t a, void* dst, size_t n) {
    int lo=0, hi=(int)mem.size()-1;
    while (lo<=hi){int m=(lo+hi)/2;
        if (a<mem[m].s) hi=m-1; else if (a>=mem[m].e) lo=m+1;
        else { if (a+n>mem[m].e) return false; memcpy(dst, mem[m].b.data()+(a-mem[m].s), n); return true; }}
    return false;
}
static bool R(addr_t a, addr_t& o){ return RN(a,&o,8); }
static bool groundish_at(addr_t a){ float v[3]; return RN(a,v,12) && groundish(v[0],v[1],v[2]); }

static bool load_all(pid_t pid) {                        // (re)snapshot every rw plain-anon heap region
    mem.clear();
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); if (!f) return false;
    char line[768]; addr_t lo=~0ULL, hi=0;
    while (fgets(line, sizeof line, f)) {
        unsigned long s=0,e=0; char perms[8]={};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0]!='r'||perms[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e-s < 0x1000 || e-s > (300ull<<20)) continue;
        RB r; r.s=s; r.e=e; r.b.resize(e-s);
        if (pread(mem_fd, r.b.data(), e-s, (off_t)s) == (ssize_t)(e-s)) { if(s<lo)lo=s; if(e>hi)hi=e; mem.push_back(std::move(r)); }
    }
    fclose(f); if (mem.empty()) return false;
    g_lo=lo; g_hi=hi;
    std::sort(mem.begin(), mem.end(), [](const RB&a, const RB&b){ return a.s<b.s; });
    return true;
}

// A world Vec3 scanned out of an element object: its address + which offset held it + value@A.
struct El { addr_t ea; uint32_t id; int poff; float a[3]; };
struct Arr { addr_t arr; addr_t klass; uint32_t len; std::vector<El> els; };
static const int VOFF[] = {0x14,0x18,0x1c,0x20,0x24,0x28,0x2c,0x30,0x34,0x38,0x3c,0x40,0x44,0x48,0x4c,0x50};

int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char p[64]; snprintf(p, sizeof p, "/proc/%d/mem", pid);
    mem_fd = open(p, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    if (!load_all(pid)) { puts("no heap"); return 4; }
    size_t total=0; for (auto& r:mem) total += r.e-r.s;
    printf("pid=%d heap=%zu regions (%.0f MB)\n", pid, mem.size(), total/1048576.0);

    // Pass A: every uniform-klass pointer szarray; per element, first groundish Vec3 after the id lane.
    std::vector<Arr> cands;
    for (auto& r : mem)
        for (size_t i = 0; i + 0x20 <= r.b.size(); i += 8) {
            addr_t K, bnd, len;
            memcpy(&K, r.b.data()+i, 8);           if (!in_band(K)) continue;
            addr_t kk; if (!R(K,kk) || !in_band(kk)) continue;
            memcpy(&bnd, r.b.data()+i+0x10, 8);     if (bnd != 0) continue;
            memcpy(&len, r.b.data()+i+0x18, 8);     if (len < 2 || len > 256) continue;
            addr_t A = r.s + i, Ke = 0; bool uni = true;
            std::vector<addr_t> ev(len);
            for (uint32_t j = 0; j < len; j++) {
                addr_t e, ek;
                if (!R(A+0x20+8*j, e) || !in_band(e)) { uni=false; break; }
                if (!R(e, ek) || !in_band(ek)) { uni=false; break; }
                if (j==0) Ke=ek; else if (ek!=Ke) { uni=false; break; }
                ev[j]=e;
            }
            if (!uni) continue;
            Arr a{A, Ke, (uint32_t)len, {}};
            for (uint32_t j = 0; j < len; j++) {
                uint32_t id=0; RN(ev[j]+0x10, &id, 4);
                int poff=-1; for (int off : VOFF) if (groundish_at(ev[j]+off)) { poff=off; break; }
                if (poff>=0) { El el{ev[j], id, poff, {}}; RN(ev[j]+poff, el.a, 12); a.els.push_back(el); }
            }
            if (a.els.size() >= 2) cands.push_back(std::move(a));
        }
    printf("=== %zu uniform-klass arrays carrying >=2 groundish Vec3 elements ===\n", cands.size());

    // Pass B: 600ms later, re-read the SAME element addresses -> motion.
    usleep(600000);
    if (!load_all(pid)) { puts("reload failed"); return 5; }
    struct Row { Arr* arr; int movers; };
    std::vector<Row> rows;
    for (auto& a : cands) {
        int mv=0;
        for (auto& el : a.els) {
            float b[3]; if (!RN(el.ea+el.poff, b, 12)) continue;
            float d = sqrtf((b[0]-el.a[0])*(b[0]-el.a[0])+(b[1]-el.a[1])*(b[1]-el.a[1])+(b[2]-el.a[2])*(b[2]-el.a[2]));
            if (d>0.05f && d<15.f) mv++;
        }
        rows.push_back({&a, mv});
    }
    std::sort(rows.begin(), rows.end(), [](const Row&x, const Row&y){ return x.movers>y.movers; });

    for (size_t t=0; t<rows.size() && t<12; t++) {
        Arr& a = *rows[t].arr;
        printf("\narr=0x%llx klass=0x%llx len=%u  spatial=%zu movers=%d\n",
               (ull)a.arr, (ull)a.klass, a.len, a.els.size(), rows[t].movers);
        size_t show = a.els.size()<16 ? a.els.size() : 16;
        for (size_t j=0; j<show; j++) {
            El& el = a.els[j];
            uint8_t b14=0,b15=0; RN(el.ea+0x14,&b14,1); RN(el.ea+0x15,&b15,1);
            float b[3]={0,0,0}; RN(el.ea+el.poff, b, 12);
            float d = sqrtf((b[0]-el.a[0])*(b[0]-el.a[0])+(b[1]-el.a[1])*(b[1]-el.a[1])+(b[2]-el.a[2])*(b[2]-el.a[2]));
            printf("   id=%-5u @0x14=%-3u @0x15=%-3u pos+0x%02x=(%.1f,%.1f,%.1f) mv=%.2fm%s\n",
                   el.id, b14, b15, el.poff, el.a[0],el.a[1],el.a[2], d, (d>0.05f&&d<15.f)?"  MOVED":"");
        }
    }
    printf("\n=== the array with ~playercount movers is the players (id + @0x14/@0x15 = owner/type) ===\n");
    return 0;
}
