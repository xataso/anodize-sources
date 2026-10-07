// Standoff2 remaster: il2cpp global-metadata recovery (authorized, own device, READ-ONLY).
// 1.0.0 ships NO global-metadata.dat on disk (not in apk, no splits) and NO libil2cpp.so
// (il2cpp code is inside a 205MB libunity.so). The metadata only exists decrypted in RAM
// after il2cpp init. Scan every readable region for the il2cpp sanity magic 0xFAB11BAF,
// validate the header (version + offset/size pairs), compute file size = max(offset+size),
// and dump it to /data/local/tmp/global-metadata.dat for Il2CppDumper.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ mdscan.cpp -o mdscan
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static const uint32_t MAGIC = 0xFAB11BAFu;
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
// metadata size = max(offset+size) over the header's (offset,size) u32 pairs after magic+version
static size_t md_size(const uint8_t* h, size_t avail) {
    size_t n = avail/4; if (n > 72) n = 72; const uint32_t* u = (const uint32_t*)h;
    size_t mx = 0;
    for (size_t i = 2; i + 1 < n; i += 2) {
        uint32_t off = u[i], sz = u[i+1];
        if (off && sz && off < (200u<<20) && sz < (200u<<20) && (size_t)off+sz < (250u<<20))
            if ((size_t)off+sz > mx) mx = (size_t)off+sz;
    }
    return mx;
}
int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char p[64]; snprintf(p, sizeof p, "/proc/%d/mem", pid);
    int fd = open(p, O_RDONLY); if (fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); if (!f) { puts("no maps"); return 4; }
    char line[1024];
    addr_t bestAddr = 0; uint32_t bestVer = 0; size_t bestSize = 0;
    std::vector<uint8_t> buf;
    while (fgets(line, sizeof line, f)) {
        unsigned long s=0,e=0; char perms[8]={}; char rest[900]={};
        if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %899[^\n]", &s, &e, perms, rest) < 3) continue;
        if (perms[0] != 'r') continue;                                   // readable only
        if (strstr(rest,"/dev/") || strstr(rest,"[vdso")||strstr(rest,"[vvar")||strstr(rest,"[vsyscall")) continue;
        size_t len = e - s; if (len < 0x1000 || len > (512ull<<20)) continue;
        buf.resize(len);
        if (pread(fd, buf.data(), len, (off_t)s) != (ssize_t)len) continue; // skip unreadable
        for (size_t i = 0; i + 8 <= len; ) {
            void* hit = memmem(buf.data()+i, len-i, &MAGIC, 4);
            if (!hit) break;
            size_t o = (uint8_t*)hit - buf.data();
            uint32_t ver; memcpy(&ver, buf.data()+o+4, 4);
            if (ver >= 19 && ver <= 35) {
                size_t sz = md_size(buf.data()+o, len-o);
                printf("magic @0x%llx ver=%u size=%zu (%.1fMB) region=0x%lx-0x%lx %s\n",
                       (ull)(s+o), ver, sz, sz/1048576.0, s, e, rest);
                if (sz > bestSize && sz >= (1u<<20)) { bestSize=sz; bestAddr=s+o; bestVer=ver; }
            }
            i = o + 4;
        }
    }
    fclose(f);
    if (!bestAddr) { puts("no metadata magic found (obfuscated header?)"); close(fd); return 5; }
    printf("=== best: @0x%llx ver=%u size=%zu -> dumping ===\n", (ull)bestAddr, bestVer, bestSize);
    int out = open("/data/local/tmp/global-metadata.dat", O_WRONLY|O_CREAT|O_TRUNC, 0644);
    if (out < 0) { puts("cannot open output"); close(fd); return 6; }
    std::vector<uint8_t> ch(1u<<20); size_t done = 0;
    while (done < bestSize) {
        size_t want = bestSize-done < ch.size() ? bestSize-done : ch.size();
        if (pread(fd, ch.data(), want, (off_t)(bestAddr+done)) != (ssize_t)want) { printf("read fail @+%zu\n", done); break; }
        if (write(out, ch.data(), want) != (ssize_t)want) { puts("write fail"); break; }
        done += want;
    }
    close(out); close(fd);
    printf("wrote %zu bytes to /data/local/tmp/global-metadata.dat\n", done);
    return 0;
}
