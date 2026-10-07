// peek.cpp — watch 16 floats (a 4x4) at a live address update frame-to-frame. READ-ONLY.
// Confirms a camera view-projection: a real VP is rewritten every frame (CHANGED as the view moves)
// and its w-row (perspective-divide) is the camera-forward UNIT vector (wmag~1). Static block = not it.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ peek.cpp -o peek
// Run:   peek <addr_hex> [count=6] [sleep_ms=200]   (finds the game pid itself)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using ull=unsigned long long;
static pid_t find_pid(const char* pkg){
    DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char q[64],n[256]={}; snprintf(q,sizeof q,"/proc/%ld/cmdline",v);
        int fd=open(q,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f;
}
static float l3(float a,float b,float c){ return sqrtf(a*a+b*b+c*c); }
int main(int argc,char** argv){
    if(argc<2){ puts("usage: peek <addr_hex> [count] [sleep_ms]"); return 1; }
    ull addr=strtoull(argv[1],0,16); int cnt=argc>2?atoi(argv[2]):6, ms=argc>3?atoi(argv[3]):200;
    pid_t pid=find_pid("com.axlebolt.standoff2"); if(pid<=0){ puts("game not running"); return 2; }
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid); int fd=open(p,O_RDONLY); if(fd<0){ puts("need root"); return 3; }
    printf("pid=%d addr=0x%llx\n",pid,addr);
    float prev[16]={0}; int changes=0;
    for(int i=0;i<cnt;i++){ float m[16];
        if(pread(fd,m,64,(off_t)addr)!=64){ printf("[%d] read fail\n",i); usleep(ms*1000); continue; }
        bool ch = i>0 && memcmp(prev,m,64)!=0; if(ch) changes++;
        printf("[%d] wmag_row=%.3f wmag_col=%.3f %s\n", i, l3(m[12],m[13],m[14]), l3(m[3],m[7],m[11]), ch?"CHANGED":"same");
        for(int r=0;r<4;r++) printf("   % 9.3f % 9.3f % 9.3f % 9.3f\n",m[r*4],m[r*4+1],m[r*4+2],m[r*4+3]);
        memcpy(prev,m,64); usleep(ms*1000); }
    printf("=> %s over %d reads\n", changes>0?"LIVE (updates every frame = camera)":"STATIC (not the camera)", cnt);
    return 0;
}
