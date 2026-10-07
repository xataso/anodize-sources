// Standoff2 remaster: dump the decrypted global-metadata.dat from the live
// process memory (authorized, own rooted device). The remaster apk ships no
// plaintext global-metadata.dat (anti-dump) but il2cpp still decrypts it into
// RAM at load, magic 0xFAB11BAF intact. We scan readable regions for the magic,
// size the blob from its header, and write it out for Il2CppDumper.
//
// Build (NDK clang++ arm64, API 24+):
//   "$CC" -std=c++17 -O2 -static-libstdc++ meta_dump.cpp -o meta_dump
// Run (auto-find pid, game must be RUNNING):
//   meta_dump                       -> /data/local/tmp/global-metadata.dat
//   meta_dump <pid> <out>           -> explicit
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
#include <string>

static const uint8_t MAGIC[4] = {0xAF, 0x1B, 0xB1, 0xFA}; // 0xFAB11BAF LE
static const char* PKG = "com.axlebolt.standoff2";

static int find_pid() {
    DIR* d = opendir("/proc");
    if (!d) return -1;
    dirent* e;
    char path[256], buf[512];
    while ((e = readdir(d))) {
        int pid = atoi(e->d_name);
        if (pid <= 0) continue;
        snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof buf - 1);
        close(fd);
        if (n <= 0) continue;
        buf[n] = 0;                     // cmdline is NUL-separated; first token = pkg
        if (strcmp(buf, PKG) == 0) { closedir(d); return pid; }
    }
    closedir(d);
    return -1;
}

struct Region { uint64_t start, end; };

static std::vector<Region> read_maps(int pid) {
    std::vector<Region> regs;
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE* f = fopen(path, "r");
    if (!f) return regs;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        uint64_t s, e;
        char perms[8];
        if (sscanf(line, "%llx-%llx %7s", (unsigned long long*)&s,
                   (unsigned long long*)&e, perms) != 3) continue;
        if (perms[0] != 'r') continue;                 // must be readable
        // only skip clearly-unmappable device/system font backing; keep .so
        // segments (SO2 may decrypt metadata inside libunity.so's own rw data)
        char* path_field = strchr(line, '/');
        if (path_field) {
            if (strstr(path_field, "/system/fonts") || strstr(path_field, "/dev/") ||
                strstr(path_field, "/apex/")) continue;
        }
        regs.push_back({s, e});
    }
    fclose(f);
    return regs;
}

// metadata total size = max(offset+size) over the header's (offset,size) int pairs
static uint64_t metadata_size(const uint8_t* hdr, size_t hdrlen) {
    uint64_t maxend = 0;
    // ints[0]=sanity, ints[1]=version, then pairs. cap at 40 pairs (~header max).
    size_t nints = hdrlen / 4;
    if (nints > 82) nints = 82;
    const uint32_t* p = (const uint32_t*)hdr;
    for (size_t i = 2; i + 1 < nints; i += 2) {
        uint64_t off = p[i], sz = p[i + 1];
        if (off < 0x40 || off > 0x8000000ULL || sz > 0x8000000ULL) continue;
        uint64_t end = off + sz;
        if (end > 0x8000000ULL) continue;              // >128MB pair = garbage
        if (end > maxend) maxend = end;
    }
    return maxend;
}

int main(int argc, char** argv) {
    int pid = (argc > 1) ? atoi(argv[1]) : find_pid();
    const char* out = (argc > 2) ? argv[2] : "/data/local/tmp/global-metadata.dat";
    if (pid <= 0) { fprintf(stderr, "game not running (pid not found)\n"); return 1; }
    fprintf(stderr, "pid=%d\n", pid);

    char mp[64];
    snprintf(mp, sizeof mp, "/proc/%d/mem", pid);
    int mem = open(mp, O_RDONLY);
    if (mem < 0) { perror("open mem"); return 1; }

    auto regs = read_maps(pid);
    fprintf(stderr, "scanning %zu readable regions...\n", regs.size());

    std::vector<uint8_t> chunk;
    const size_t CHUNK = 8 * 1024 * 1024;
    chunk.resize(CHUNK + 4);

    for (auto& r : regs) {
        for (uint64_t base = r.start; base < r.end; base += CHUNK) {
            size_t want = (size_t)((r.end - base < CHUNK) ? r.end - base : CHUNK);
            // +3 overlap so a magic straddling a chunk boundary is still found
            size_t rd = want + ((base + want < r.end) ? 3 : 0);
            ssize_t got = pread(mem, chunk.data(), rd, (off_t)base);
            if (got < 4) continue;
            for (ssize_t i = 0; i + 4 <= got; i++) {
                if (memcmp(chunk.data() + i, MAGIC, 4) != 0) continue;
                uint64_t addr = base + i;
                uint8_t hdr[512];
                if (pread(mem, hdr, sizeof hdr, (off_t)addr) != (ssize_t)sizeof hdr) continue;
                uint32_t ver = *(uint32_t*)(hdr + 4);
                if (ver < 24 || ver > 35) continue;    // sanity: plausible metadata version
                uint64_t size = metadata_size(hdr, sizeof hdr);
                if (size < 0x10000) continue;          // too small to be real metadata
                fprintf(stderr, "FOUND magic @ 0x%llx  version=%u  size=%llu (%.1f MB)\n",
                        (unsigned long long)addr, ver,
                        (unsigned long long)size, size / 1048576.0);
                // dump [addr, addr+size)
                FILE* of = fopen(out, "wb");
                if (!of) { perror("open out"); close(mem); return 1; }
                std::vector<uint8_t> buf(CHUNK);
                uint64_t left = size, at = addr, written = 0;
                while (left > 0) {
                    size_t n = (size_t)(left < CHUNK ? left : CHUNK);
                    ssize_t g = pread(mem, buf.data(), n, (off_t)at);
                    if (g <= 0) break;
                    fwrite(buf.data(), 1, (size_t)g, of);
                    written += g; at += g; left -= g;
                    if ((size_t)g < n) break;
                }
                fclose(of);
                close(mem);
                fprintf(stderr, "wrote %llu bytes to %s\n",
                        (unsigned long long)written, out);
                return (written == size) ? 0 : 2;
            }
        }
    }
    fprintf(stderr, "metadata magic not found (is the game past the loading screen?)\n");
    close(mem);
    return 3;
}
