// Standoff2 remaster: spot classifier (authorized, own device, READ-ONLY).
// Reuses espwrite's acquire (pos ring + VP), then scans the ring TWICE 500ms apart
// and tags each spot STATIC vs MOVED, with its on-screen projection. Players move;
// map geometry/props don't -> this shows whether real players are in the spot set
// and separable from the static clutter that MIN_HITS currently selects.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ -I<app/src/main/cpp> spotdump.cpp -o spotdump
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include "esp_geometry.hpp"
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;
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
static bool groundish(float x, float y, float z) {
    if (!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(z)) return false;
    if (fabsf(x) > 4000 || fabsf(z) > 4000) return false;
    if (y < -30 || y > 120) return false;
    return sqrtf(x*x + z*z) > 6.0f;
}
static bool unit_quat(const float* q) {
    for (int k=0;k<4;k++) if (!std::isfinite(q[k])||fabsf(q[k])>1.05f) return false;
    float s=q[0]*q[0]+q[1]*q[1]+q[2]*q[2]+q[3]*q[3];
    if (s<0.9f||s>1.1f) return false;
    int nz=0; for (int k=0;k<4;k++) if (fabsf(q[k])>0.05f) nz++;
    return nz>=2;
}
struct Region { addr_t s, e; };
struct Spot { float x, y, z; int hits; };
static std::vector<Region> g_regions; static std::vector<uint8_t> g_buf;
static bool read_regions(pid_t pid) {
    g_regions.clear();
    char mp[64]; snprintf(mp, sizeof mp, "/proc/%d/maps", pid);
    FILE* f = fopen(mp, "r"); if (!f) return false;
    char line[768]; addr_t lo = ~0ULL, hi = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long s=0,e=0; char perms[8]={};
        if (sscanf(line, "%lx-%lx %7s", &s, &e, perms) != 3) continue;
        if (perms[0]!='r'||perms[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if (s < 0x7000000000ULL || s >= 0x8000000000ULL) continue;
        if (e-s < 0x1000 || e-s > (300ull<<20)) continue;
        g_regions.push_back({(addr_t)s,(addr_t)e}); if (s<lo) lo=s; if (e>hi) hi=e;
    }
    fclose(f); if (g_regions.empty()) return false; g_lo=lo; g_hi=hi; return true;
}
static void scan_positions(const uint8_t* b, size_t len, std::vector<Spot>& spots) {
    for (size_t i=0;i+28<=len;i+=4) {
        float q[4]; memcpy(q,b+i,16); if (!unit_quat(q)) continue;
        float x,y,z; memcpy(&x,b+i+16,4); memcpy(&y,b+i+20,4); memcpy(&z,b+i+24,4);
        if (!groundish(x,y,z)) continue;
        bool dup=false;
        for (auto& s:spots){float dx=s.x-x,dz=s.z-z; if(dx*dx+dz*dz<4.0f){s.hits++;dup=true;break;}}
        if (!dup && spots.size()<256) spots.push_back({x,y,z,1});
    }
}
static void merge_spot(std::vector<Spot>& into, const Spot& s) {
    for (auto& t:into){float dx=t.x-s.x,dz=t.z-s.z; if(dx*dx+dz*dz<4.0f){t.hits+=s.hits;return;}}
    if (into.size()<256) into.push_back(s);
}
static bool vp_sane(const float* m) {
    for (int k=0;k<16;k++) if (!std::isfinite(m[k])||fabsf(m[k])>1e4f) return false;
    float ax=m[0],ay=m[4],az=m[8],bx=m[1],by=m[5],bz=m[9],cx=m[3],cy=m[7],cz=m[11];
    float nX=ax*ax+bx*bx+cx*cx,nY=ay*ay+by*by+cy*cy,nZ=az*az+bz*bz+cz*cz;
    if (nX<0.01f||nY<0.01f||nZ<0.01f) return false;
    float det=ax*(by*cz-bz*cy)-ay*(bx*cz-bz*cx)+az*(bx*cy-by*cx);
    return fabsf(det)>=1e-3f;
}
static int vp_score(const float* m, const std::vector<Spot>& gt, float& spread) {
    int score=0; float minx=2,maxx=-2,miny=2,maxy=-2;
    for (auto& s:gt){ClipPoint c=clip_point({s.x,s.y,s.z},m);
        if (!finite_clip(c)||c.w<0.05f) continue;
        float nx=c.x/c.w,ny=c.y/c.w; if (fabsf(nx)>1.15f||fabsf(ny)>1.15f) continue;
        score++; minx=std::min(minx,nx);maxx=std::max(maxx,nx);miny=std::min(miny,ny);maxy=std::max(maxy,ny);}
    spread = score ? std::min(maxx-minx,maxy-miny) : 0.f; return score;
}
static Region g_pos{0,0}; static float g_vp[16];
static constexpr int MIN_HITS = 20;
static bool acquire(pid_t pid) {
    if (!read_regions(pid)) return false;
    std::vector<Spot> spots; addr_t best=0; int bestH=-1;
    for (auto& r:g_regions){size_t len=r.e-r.s; g_buf.resize(len);
        if (pread(mem_fd,g_buf.data(),len,(off_t)r.s)!=(ssize_t)len) continue;
        std::vector<Spot> tmp; scan_positions(g_buf.data(),len,tmp);
        int rh=0; for (auto& s:tmp) rh+=s.hits;
        if (rh>bestH){bestH=rh;best=r.s;} for (auto& s:tmp) merge_spot(spots,s);}
    for (auto& r:g_regions) if (r.s==best){g_pos=r;break;}
    std::sort(spots.begin(),spots.end(),[](const Spot&a,const Spot&b){return a.hits>b.hits;});
    std::vector<Spot> gt; for (auto& s:spots){if(s.hits<MIN_HITS)break; gt.push_back(s); if(gt.size()>=16)break;}
    printf("acquire: posRegion=0x%llx gt=%zu\n",(ull)g_pos.s,gt.size());
    if (gt.size()<2) return false;
    int bestScore=0; float bestSpread=0; addr_t bestAddr=0; float bestM[16];
    for (auto& r:g_regions){size_t len=r.e-r.s; g_buf.resize(len);
        if (pread(mem_fd,g_buf.data(),len,(off_t)r.s)!=(ssize_t)len) continue;
        const uint8_t* base=g_buf.data();
        for (size_t i=0;i+64<=len;i+=8){float m0,m5; memcpy(&m0,base+i,4);memcpy(&m5,base+i+20,4);
            if (m0==0.0f&&m5==0.0f) continue; float m[16]; memcpy(m,base+i,64);
            if (!vp_sane(m)) continue; float sp; int sc=vp_score(m,gt,sp);
            if (sc<2||sp<0.12f) continue;
            if (sc>bestScore||(sc==bestScore&&sp>bestSpread)){bestScore=sc;bestSpread=sp;bestAddr=r.s+i;memcpy(bestM,m,64);}}}
    if (!bestAddr) return false; memcpy(g_vp,bestM,64);
    printf("VP score=%d spread=%.2f\n",bestScore,bestSpread); return true;
}
static void scan_ring(std::vector<Spot>& out) {
    out.clear(); size_t len=g_pos.e-g_pos.s; g_buf.resize(len);
    if (pread(mem_fd,g_buf.data(),len,(off_t)g_pos.s)==(ssize_t)len) scan_positions(g_buf.data(),len,out);
    std::sort(out.begin(),out.end(),[](const Spot&a,const Spot&b){return a.hits>b.hits;});
}
static void scan_all(std::vector<Spot>& out) {   // whole heap, merged within 2m
    out.clear();
    for (auto& r:g_regions){size_t len=r.e-r.s; g_buf.resize(len);
        if (pread(mem_fd,g_buf.data(),len,(off_t)r.s)!=(ssize_t)len) continue;
        std::vector<Spot> tmp; scan_positions(g_buf.data(),len,tmp);
        for (auto& s:tmp) merge_spot(out,s);}
    std::sort(out.begin(),out.end(),[](const Spot&a,const Spot&b){return a.hits>b.hits;});
}
int main() {
    pid_t pid = find_pid("com.axlebolt.standoff2");
    if (pid<=0){puts("game not running");return 2;}
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid);
    mem_fd=open(p,O_RDONLY); if (mem_fd<0){puts("need root");return 3;}
    if (!acquire(pid)){puts("acquire failed");return 4;}
    std::vector<Spot> A,B; scan_all(A); usleep(500000); scan_all(B);
    int moved=0, stat=0, onscreen_moved=0;
    // movers first so players (if any) are visible above static clutter
    std::vector<std::pair<float,Spot>> rows;
    for (auto& s:A){
        if (s.hits<4) continue;
        float best=1e9f; for (auto& t:B){float dx=t.x-s.x,dy=t.y-s.y,dz=t.z-s.z; float d=sqrtf(dx*dx+dy*dy+dz*dz); if (d<best) best=d;}
        rows.push_back({best,s});
    }
    std::sort(rows.begin(),rows.end(),[](auto&a,auto&b){return a.first>b.first;});
    printf("=== whole-heap, movers first | tag | world xyz | hits | screen nx,ny w | move ===\n");
    for (auto& pr:rows){
        float best=pr.first; const Spot& s=pr.second;
        bool mv = best>0.15f && best<12.0f;
        if (mv) moved++; else stat++;
        ClipPoint c=clip_point({s.x,s.y,s.z},g_vp);
        float nx=c.w>0.01f?c.x/c.w:9, ny=c.w>0.01f?c.y/c.w:9;
        bool onscr = c.w>0.05f && fabsf(nx)<1.0f && fabsf(ny)<1.0f;
        if (mv&&onscr) onscreen_moved++;
        if (mv || s.hits>=20)   // show every mover + the static spots the ESP currently boxes
            printf("%s%s (%.1f,%.1f,%.1f) h=%d  scr=%.2f,%.2f w=%.1f  mv=%.2fm\n",
                   mv?"MOVED":"stat ", onscr?"*":" ", s.x,s.y,s.z, s.hits, nx,ny,c.w, best);
    }
    printf("=== moved=%d static=%d  moved&onscreen=%d (players should be ~enemy count) ===\n", moved, stat, onscreen_moved);
    return 0;
}
