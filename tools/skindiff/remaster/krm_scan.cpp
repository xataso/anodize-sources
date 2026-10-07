// Standoff2 remaster: locate the netcode krm[] entity array externally (authorized,
// own device). No name/export/static anchor -- pure structural fingerprint. All
// net-objects are ONE klass krm (TDI 15022), held in a managed szarray; each element
// carries a NetObjectId at +0x10 (OwnerId byte @+0x14, TypeId byte @+0x15) and an
// rct component-container ptr @+0x28. That combo (uniform-klass small array, every
// element has owner<64 and an in-band rct ptr) is highly specific. From a hit we walk
// krm -> rct -> eur[] to resolve the sgg/qjf holder offset live. Only exists in a match.
// arm64 layout per dump-analysis 2026-09-29.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ krm_scan.cpp -o krm_scan
// Run:   krm_scan            (stand in a match)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

using addr_t = uintptr_t;
using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;   // dynamic; ASLR relocates the managed heap each launch
static bool in_band(addr_t v) { return v >= g_lo && v < g_hi; }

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

struct RB { addr_t s, e; std::vector<uint8_t> b; };
static std::vector<RB> mem;                                   // sorted by s, heap preloaded
static bool RN(addr_t a, void* dst, size_t n) {
    int lo = 0, hi = (int)mem.size() - 1;
    while (lo <= hi) { int m = (lo + hi) / 2;
        if (a < mem[m].s) hi = m - 1;
        else if (a >= mem[m].e) lo = m + 1;
        else { if (a + n > mem[m].e) return false; memcpy(dst, mem[m].b.data() + (a - mem[m].s), n); return true; } }
    return false;
}
static bool R(addr_t a, addr_t& o) { return RN(a, &o, 8); }

static void dump_elem(addr_t e) {                            // raw first 0x80 bytes of an element, to read layout by eye
    for (int off = 0; off < 0x80; off += 8) {
        addr_t v = 0; if (!R(e + off, v)) break;
        addr_t vk;
        if (in_band(v) && R(v, vk) && in_band(vk)) { printf("     +0x%02x 0x%llx -> klass\n", off, (ull)v); continue; }
        uint8_t b[8]; memcpy(b, &v, 8);
        float f0, f1; memcpy(&f0, b, 4); memcpy(&f1, b + 4, 4);
        uint32_t lo = (uint32_t)v, hi = (uint32_t)(v >> 32);
        printf("     +0x%02x 0x%016llx  u32=%u,%u  f=%.3f,%.3f  b=%u,%u,%u,%u,%u,%u,%u,%u\n",
               off, (ull)v, lo, hi, f0, f1, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
    }
}

struct Cand { addr_t arr, ke; uint32_t len; int idoff, owoff, didc, downers; };
int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY); if (mem_fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); char line[768]; addr_t lo = ~0ULL, hi = 0;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0; char perms[8] = {};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w' || strchr(line, '/') || strchr(line, '[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e - s < 0x1000 || e - s > (300ull << 20)) continue;
        RB r; r.s = s; r.e = e; r.b.resize(e - s);
        if (pread(mem_fd, r.b.data(), e - s, (off_t)s) == (ssize_t)(e - s)) { if (s < lo) lo = s; if (e > hi) hi = e; mem.push_back(std::move(r)); }
    }
    if (f) fclose(f);
    if (!mem.empty()) { g_lo = lo; g_hi = hi; }
    std::sort(mem.begin(), mem.end(), [](const RB& a, const RB& b) { return a.s < b.s; });
    size_t total = 0; for (auto& r : mem) total += r.e - r.s;
    printf("pid=%d heap=%zu regions (%.0f MB)\n", pid, mem.size(), total / 1048576.0);

    std::vector<Cand> cands;
    for (auto& r : mem)
        for (size_t i = 0; i + 0x20 <= r.b.size(); i += 8) {
            addr_t K, bnd, len;
            memcpy(&K, r.b.data() + i, 8);          if (!in_band(K)) continue;   // array klass ptr
            addr_t kk; if (!R(K, kk) || !in_band(kk)) continue;                   // ...which itself has a klass
            memcpy(&bnd, r.b.data() + i + 0x10, 8); if (bnd != 0) continue;       // szarray: null bounds
            memcpy(&len, r.b.data() + i + 0x18, 8); if (len < 2 || len > 256) continue;
            addr_t A = r.s + i, Ke = 0, ev[256]; bool uni = true;
            for (uint32_t j = 0; j < len; j++) {                                 // uniform-klass elements (offset-free krm[] signature)
                addr_t e, ek;
                if (!R(A + 0x20 + 8 * j, e) || !in_band(e)) { uni = false; break; }
                if (!R(e, ek) || !in_band(ek)) { uni = false; break; }
                if (j == 0) Ke = ek; else if (ek != Ke) { uni = false; break; }
                ev[j] = e;
            }
            if (!uni) continue;
            int idoff = -1, didc = 0;                                            // NetObjectId.id lane: u32 nonzero + ALL distinct
            for (int off = 0x08; off <= 0x38 && idoff < 0; off += 4) {
                uint32_t v[256]; bool good = true;
                for (uint32_t j = 0; j < len; j++) if (!RN(ev[j] + off, &v[j], 4) || v[j] == 0 || v[j] >= 0x08000000u) { good = false; break; }
                if (!good) continue;
                int d = 0; for (uint32_t a = 0; a < len; a++) { bool dup = false; for (uint32_t b = 0; b < a; b++) if (v[b]==v[a]) { dup = true; break; } if (!dup) d++; }
                if (d == (int)len) { idoff = off; didc = d; }
            }
            int owoff = -1, downers = 0;                                        // OwnerId byte lane: <64 on every elem, >=2 distinct, NOT the id lane
            for (int off = 0x08; off <= 0x3c; off++) {
                if (idoff >= 0 && off >= idoff && off < idoff + 4) continue;     // skip the 4 bytes of the id u32
                uint8_t v[256]; bool good = true;
                for (uint32_t j = 0; j < len; j++) if (!RN(ev[j] + off, &v[j], 1) || v[j] >= 64) { good = false; break; }
                if (!good) continue;
                uint64_t seen = 0; int d = 0; for (uint32_t j = 0; j < len; j++) if (!(seen & (1ull << v[j]))) { seen |= 1ull << v[j]; d++; }
                if (d >= 2 && d > downers) { downers = d; owoff = off; }
            }
            cands.push_back({A, Ke, (uint32_t)len, idoff, owoff, didc, downers});
        }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        if ((a.idoff >= 0) != (b.idoff >= 0)) return a.idoff >= 0;     // all-distinct id lane == strongest krm signal
        if (a.downers != b.downers) return a.downers > b.downers;
        return a.len > b.len; });
    printf("=== %zu uniform-klass szarray(s) len 2..64; idoff-bearing first ===\n", cands.size());
    int shown = 0;
    for (auto& c : cands) {
        printf("\narr=0x%llx elemKlass=0x%llx len=%u  idoff=0x%x(distinct=%d)  ownoff=0x%x(distinct=%d)\n",
               (ull)c.arr, (ull)c.ke, c.len, c.idoff, c.didc, c.owoff, c.downers);
        uint32_t rows = c.len < 12 ? c.len : 12;
        for (uint32_t j = 0; j < rows; j++) {
            addr_t e = 0; R(c.arr + 0x20 + 8 * j, e);
            uint32_t id = 0; uint8_t ow = 0; if (c.idoff >= 0) RN(e + c.idoff, &id, 4); if (c.owoff >= 0) RN(e + c.owoff, &ow, 1);
            printf("   [%u] e=0x%llx id=%u owner=%u\n", j, (ull)e, id, ow);
        }
        if (c.owoff >= 0 && c.downers >= 2 && c.downers <= 12) {                  // low-card byte lane -> histogram: 2 buckets=team, several=type (one bucket ~playercount)
            int cnt[256] = {};
            for (uint32_t j = 0; j < c.len; j++) { addr_t e = 0; R(c.arr + 0x20 + 8 * j, e); uint8_t v = 0; RN(e + c.owoff, &v, 1); cnt[v]++; }
            printf("   hist@0x%x:", c.owoff);
            for (int v = 0; v < 256; v++) if (cnt[v]) printf(" %d=%d", v, cnt[v]);
            printf("\n");
        }
        if (++shown >= 25) break;
    }
    std::vector<addr_t> dumped;                                                 // one raw dump PER distinct elemKlass (not global top 6, which repeat 2-3 klasses)
    for (int t = 0; t < (int)cands.size() && (int)dumped.size() < 12; t++) {     // raw layout of several elements → read NetObjectId/OwnerId/TypeId/positions by eye
        if (std::find(dumped.begin(), dumped.end(), cands[t].ke) != dumped.end()) continue;
        dumped.push_back(cands[t].ke);
        printf("\n== cand%d arr=0x%llx klass=0x%llx len=%u idoff=0x%x ownoff=0x%x ==\n",
               t, (ull)cands[t].arr, (ull)cands[t].ke, cands[t].len, cands[t].idoff, cands[t].owoff);
        for (int j = 0; j < 3 && (uint32_t)j < cands[t].len; j++) {
            addr_t e = 0; R(cands[t].arr + 0x20 + 8 * j, e);
            if (in_band(e)) { printf("  elem[%d]=0x%llx\n", j, (ull)e); dump_elem(e); }
        }
    }
    return 0;
}
