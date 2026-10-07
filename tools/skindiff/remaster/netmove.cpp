// Standoff2 remaster: scoped motion-diff on the netcode entity class (authorized, own device, READ-ONLY).
// posdiff(all-memory) surfaced Unity transforms, not the net-objects. So aim HERE: enumerate every live
// instance of the netcode klass (default 0x79f1813610, krm[]), snapshot each object's first 0x140 bytes
// AND one hop through its in-band pointer fields, sleep while players move, re-read, and report which
// 4-byte lanes changed -- shown as BOTH float and int32 so quantized/fixed-point rollback positions can't
// hide. Answers: does position live in the net-object (and at what offset), or in a referenced component.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ netmove.cpp -o netmove
// Run:   netmove [klass_hex=79f1813610] [sleep=8]      (players must MOVE during the window)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t = uintptr_t; using ull = unsigned long long;
static int mem_fd = -1;
static addr_t g_lo = 0x7000000000ULL, g_hi = 0x8000000000ULL;
static bool in_band(addr_t v){ return v>=g_lo && v<g_hi; }
static bool LR(addr_t a, void* d, size_t n){ return pread(mem_fd,d,n,(off_t)a)==(ssize_t)n; }  // live read
static pid_t find_pid(const char* pkg){
    DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char p[64],n[256]={}; snprintf(p,sizeof p,"/proc/%ld/cmdline",v);
        int fd=open(p,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0 && !strcmp(n,pkg)){ f=(pid_t)v; break; } }
    closedir(d); return f;
}
struct Blk { char tag[48]; addr_t base; uint8_t a[0x140]; uint8_t b[0x140]; size_t n; };
static const int SPAN_OBJ=0x140, SPAN_PTR=0x100;

int main(int argc, char** argv){
    addr_t KLASS = argc>1 ? (addr_t)strtoull(argv[1],0,16) : 0x79f1813610ULL;
    int slp = argc>2 ? atoi(argv[2]) : 8;
    pid_t pid=find_pid("com.axlebolt.standoff2"); if(pid<=0){ puts("game not running"); return 2; }
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid); mem_fd=open(p,O_RDONLY); if(mem_fd<0){ puts("need root"); return 3; }
    // readable-writable heap band -> set g_lo/g_hi + collect rw regions to scan for instances
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",pid); FILE* f=fopen(mp,"r"); char line[768];
    std::vector<std::pair<addr_t,addr_t>> rw; addr_t lo=~0ULL,hi=0;
    while(f && fgets(line,sizeof line,f)){ unsigned long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%lx-%lx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if(s<0x7000000000ULL||s>=0x8000000000ULL) continue; if(e-s<0x1000||e-s>(300ull<<20)) continue;
        rw.push_back({(addr_t)s,(addr_t)e}); if(s<lo)lo=s; if(e>hi)hi=e; }
    if(f) fclose(f); if(hi){ g_lo=lo; g_hi=hi; }

    // find instances: object whose +0x0 == KLASS
    std::vector<addr_t> inst; std::vector<uint8_t> buf;
    for(auto& r:rw){ size_t len=r.second-r.first; buf.resize(len);
        if(pread(mem_fd,buf.data(),len,(off_t)r.first)!=(ssize_t)len) continue;
        for(size_t i=0;i+8<=len;i+=8){ addr_t v; memcpy(&v,buf.data()+i,8);
            if(v==KLASS){ inst.push_back(r.first+i); if(inst.size()>=96) break; } }
        if(inst.size()>=96) break; }
    printf("pid=%d klass=0x%llx  live instances=%zu\n", pid,(ull)KLASS, inst.size());
    if(inst.empty()){ puts("no instances -> klass stale (relaunch/ASLR); re-run krm_scan to re-fingerprint"); return 4; }

    // build snapshot blocks: each object + up to 2 pointer-hop targets
    std::vector<Blk> blk;
    for(size_t k=0;k<inst.size() && blk.size()<160;k++){
        Blk o{}; snprintf(o.tag,sizeof o.tag,"inst[%zu]@0x%llx",k,(ull)inst[k]); o.base=inst[k]; o.n=SPAN_OBJ; blk.push_back(o);
        for(int off : {0x28,0x50}){ addr_t ptr=0; if(LR(inst[k]+off,&ptr,8) && in_band(ptr)){
            Blk t{}; snprintf(t.tag,sizeof t.tag,"inst[%zu]+0x%x->0x%llx",k,off,(ull)ptr); t.base=ptr; t.n=SPAN_PTR;
            if(blk.size()<160) blk.push_back(t); } }
    }
    for(auto& x:blk) LR(x.base,x.a,x.n);                 // snapshot A
    printf("snapshotted %zu blocks; MOVE for %ds...\n", blk.size(), slp); fflush(stdout);
    sleep(slp);
    for(auto& x:blk) LR(x.base,x.b,x.n);                 // snapshot B

    // report changed 4-byte lanes (float OR int32), id/owner header for correlation
    int lines=0;
    for(auto& x:blk){
        bool hdr=false;
        for(size_t o=0;o+4<=x.n;o+=4){
            float fa,fb; int32_t ia,ib; memcpy(&fa,x.a+o,4); memcpy(&fb,x.b+o,4); memcpy(&ia,x.a+o,4); memcpy(&ib,x.b+o,4);
            bool fmove = std::isfinite(fa)&&std::isfinite(fb)&&fabsf(fa)<5000&&fabsf(fb)<5000&&fabsf(fa-fb)>0.03f;
            long di = (long)ib-(long)ia; bool imove = di && labs(di)>=16 && labs(di)<2000000 && !fmove;  // quantized pos lane
            if(!fmove && !imove) continue;
            if(!hdr){ uint32_t id=0; uint8_t ow=0; LR(x.base+0x10,&id,4); LR(x.base+0x30,&ow,1);
                      printf("\n%s  id=%u owner=%u\n", x.tag, id, ow); hdr=true; }
            printf("   +0x%03zx  f %9.3f -> %9.3f   i %11d -> %11d\n", o, fa, fb, ia, ib);
            if(++lines>400){ puts("...(cap)"); return 0; }
        }
    }
    if(!lines) puts("\nNO lane moved in any net-object or its +0x28/+0x50 target -> position reached via a different pointer/offset");
    return 0;
}
