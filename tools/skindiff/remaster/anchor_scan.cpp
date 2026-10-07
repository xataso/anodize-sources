// Standoff2 remaster: dumpless anchor re-finder (authorized, own device).
// The remaster moved the PLAYER_MANAGER static RVA inside libunity.so. Rather
// than dump the (encrypted) metadata, scan libunity.so's data for a slot whose
// value chains through the cheat's EXISTING offsets to a valid local player /
// held weapon. A hit = the new PLAYER_MANAGER RVA AND proof the chain survived.
// No hit = the struct offsets shifted too (escalate to a real dump).
//
// Build: "$CC" -std=c++17 -O2 -static-libstdc++ anchor_scan.cpp -o anchor_scan
// Run (be IN A MATCH with a gun in hand): anchor_scan
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

using addr_t = uintptr_t;
static int mem_fd = -1;
template <typename T> static bool rd(addr_t at, T& out) {
    return at > 0x10000 && pread(mem_fd, &out, sizeof out, (off_t)at) == (ssize_t)sizeof out;
}
static bool ptr(addr_t p) { return p > 0x10000 && p < 0x0000FFFFFFFFFFFFull; }

static pid_t find_pid(const char* pkg) {
    DIR* proc = opendir("/proc"); if (!proc) return -1; pid_t found = -1;
    while (dirent* e = readdir(proc)) {
        char* end = nullptr; long v = strtol(e->d_name, &end, 10);
        if (end == e->d_name || *end) continue;
        char path[64], name[256] = {};
        snprintf(path, sizeof path, "/proc/%ld/cmdline", v);
        int fd = open(path, O_RDONLY); if (fd < 0) continue;
        ssize_t n = read(fd, name, sizeof name - 1); close(fd);
        if (n > 0 && strcmp(name, pkg) == 0) { found = (pid_t)v; break; }
    }
    closedir(proc); return found;
}

struct Reg { addr_t s, e; };
// libunity.so's readable, non-executable mappings (data/bss/rodata) = anchor lives here
static std::vector<Reg> unity_data(pid_t pid, addr_t& base) {
    std::vector<Reg> v; base = 0; addr_t best = 0; unsigned long bestsz = ~0ul;
    char path[64]; snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r"); if (!f) return v;
    char line[768];
    while (fgets(line, sizeof line, f)) {
        unsigned long s = 0, e = 0, off = 1; char perms[8] = {}, file[512] = {};
        if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %511s", &s, &e, perms, &off, file) < 5) continue;
        if (!strstr(file, "libunity.so")) continue;
        if (perms[0] == 'r' && off == 0 && e - s < bestsz) { best = s; bestsz = e - s; } // load base
        if (perms[0] == 'r' && perms[2] != 'x') v.push_back({(addr_t)s, (addr_t)e});      // data
    }
    fclose(f); base = best; return v;
}

// try the cheat's chain from a candidate root; return depth reached + weapon_id
static int chain(addr_t root, int& wid) {
    addr_t a = 0, pm = 0, local = 0, b = 0, r2 = 0, wpn = 0, props = 0; wid = -1;
    // resolve pm exactly like player_manager()
    bool ok = false;
    if (rd(root + 0x90, a) && ptr(a) && rd(a + 0x10, pm) && ptr(pm) &&
        rd(pm + 0x70, local) && ptr(local)) ok = true;
    if (!ok && rd(root + 0x58, a) && ptr(a) && rd(a + 0xB8, b) && ptr(b) &&
        rd(b, pm) && ptr(pm) && rd(pm + 0x70, local) && ptr(local)) ok = true;
    if (!ok) return 0;                          // reached pm+local (depth 1)
    if (!(rd(local + 0x88, r2) && ptr(r2))) return 1;
    if (!(rd(r2 + 0xA0, wpn) && ptr(wpn))) return 2;
    if (!(rd(wpn + 0xA8, props) && ptr(props))) return 3;
    rd(props + 0x18, wid);
    return 4;                                   // full chain to weapon_id
}

int main(int argc, char** argv) {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    mem_fd = open(path, O_RDONLY);
    if (mem_fd < 0) { puts("cannot open mem (need root)"); return 3; }
    addr_t base = 0; auto regs = unity_data(pid, base);
    if (!base) { puts("libunity.so not mapped"); return 4; }
    printf("pid=%d libunity base=0x%llx  data regions=%zu\n",
           pid, (unsigned long long)base, regs.size());

    auto push_uniq = [](std::vector<addr_t>& v, addr_t x) {
        for (addr_t y : v) if (y == x) return;
        if (v.size() < 32) v.push_back(x);
    };
    std::vector<addr_t> weak;                    // last pass's partial-chain hits
    for (int pass = 0; pass < 40; pass++) {      // ~scan-paced poll for user to be in-match
        std::vector<addr_t> strong; weak.clear();
        std::vector<uint8_t> buf;
        for (auto& r : regs) {
            size_t len = r.e - r.s; buf.resize(len);
            ssize_t got = pread(mem_fd, buf.data(), len, (off_t)r.s);
            if (got <= 0) continue;
            for (ssize_t i = 0; i + 8 <= got; i += 8) {
                addr_t v; memcpy(&v, buf.data() + i, 8);
                if (!ptr(v) || (v >= base && v < base + 0x20000000ull)) continue; // root is heap, not in .so
                int wid = -1; int d = chain(v, wid);
                if (d < 3) continue;             // need at least root->weapon
                addr_t rva = r.s + i - base;
                if (d == 4 && wid >= 0 && wid < 300) push_uniq(strong, rva);
                else push_uniq(weak, rva);
            }
        }
        if (!strong.empty()) {
            printf("STRONG anchor(s) -- full chain to a held weapon (old RVA was 0xAC5E190):\n");
            for (addr_t rva : strong) printf("  PLAYER_MANAGER = 0x%llx\n", (unsigned long long)rva);
            puts("chain SURVIVED the remaster; relocate PLAYER_MANAGER + re-validate the rest.");
            return 0;
        }
        if (pass == 0) puts("no full chain yet; get in a MATCH with a gun in hand (polling)...");
        usleep(200000);
    }
    if (!weak.empty()) {
        printf("WEAK only -- reached local player but not the weapon chain:\n");
        for (addr_t rva : weak) printf("  candidate RVA = 0x%llx\n", (unsigned long long)rva);
        puts("pm->local offsets held; weapon-side offsets (0x88/0xA0/0xA8/0x18) shifted.");
        return 0;
    }
    puts("-- NO anchor: pm/local struct offsets shifted in remaster; need a real dump --");
    return 5;
}
