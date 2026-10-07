// Standoff2 remaster: plaintext il2cpp metadata-string harvester (authorized, own device, READ-ONLY).
// klassdump proved type-name strings are PLAINTEXT in RAM (header magic stripped != strings encrypted).
// So recover the real type vocabulary live: scan readable RAM for C#-identifier runs, print the ones
// matching gameplay/netcode/player keywords. Replaces the guessed krm/mfc names with the real catalog
// to anchor the player/net-object class. Works at the menu (metadata loads at il2cpp init).
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ strfind.cpp -o strfind
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using ull = unsigned long long;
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
static bool idstart(unsigned char c){ return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_'; }
static bool idchar(unsigned char c){ return idstart(c)||(c>='0'&&c<='9')||c=='.'||c=='<'||c=='>'||c=='`'||c=='+'||c=='/'||c=='['||c==']'; }
static bool icontains(const std::string& h, const char* n){
    std::string a=h,b=n; for(char&c:a)c=tolower(c); for(char&c:b)c=tolower(c);
    return a.find(b)!=std::string::npos;
}
int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid <= 0) { puts("game not running"); return 2; }
    char p[64]; snprintf(p, sizeof p, "/proc/%d/mem", pid);
    int fd = open(p, O_RDONLY); if (fd < 0) { puts("need root"); return 3; }
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); char line[1024];
    const char* kw[] = {"NetCode","Snapshot","Replica","Player","Pawn","Entity","Character",
                        "Health","Damage","Weapon","Position","Velocity","Transform","Team",
                        "Owner","Enemy","Hitbox","Bone","Spawn","Rollback","Tick","Component"};
    int nkw = sizeof(kw)/sizeof(kw[0]);
    std::set<std::string> hits;                       // dedup matches
    std::vector<uint8_t> buf;
    size_t bestStrings=0; unsigned long bestS=0,bestE=0;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long s=0,e=0; char perms[8]={}, rest[900]={};
        if (sscanf(line,"%lx-%lx %7s %*s %*s %*s %899[^\n]",&s,&e,perms,rest)<3) continue;
        if (perms[0]!='r') continue;
        if (strstr(rest,"/dev/")||strstr(rest,"[vdso")||strstr(rest,"[vvar")||strstr(rest,"[vsyscall")) continue;
        size_t len=e-s; if (len<0x1000||len>(512ull<<20)) continue;
        buf.resize(len);
        if (pread(fd,buf.data(),len,(off_t)s)!=(ssize_t)len) continue;
        size_t nstr=0;
        for (size_t i=0;i<len;) {
            if (!idstart(buf[i])) { i++; continue; }
            size_t j=i; while (j<len && idchar(buf[j]) && j-i<128) j++;
            if (j<len && buf[j]==0 && j-i>=4) {        // null-terminated identifier
                nstr++;
                std::string sv((char*)buf.data()+i, j-i);
                for (int k=0;k<nkw;k++) if (icontains(sv,kw[k])) { hits.insert(sv); break; }
            }
            i=j+1;
        }
        if (nstr>bestStrings){ bestStrings=nstr; bestS=s; bestE=e; }
    }
    if (f) fclose(f); close(fd);
    printf("pid=%d  densest string region=0x%lx-0x%lx (%zu identifiers) <- metadata string table\n",
           pid, bestS, bestE, bestStrings);
    printf("=== %zu distinct gameplay/netcode identifiers ===\n", hits.size());
    for (auto& h : hits) printf("%s\n", h.c_str());
    return 0;
}
