// camscan.cpp — find the camera view-projection (VP) matrix by VALIDATING against known live player
// world positions (from the confirmed pos@0x64 store). READ-ONLY. The real VP is the 16-float block
// that projects the on-screen players into valid NDC (|x|,|y|<=1, w>0) with real spread. Scan rw mem,
// score every candidate both row- and column-major, print the best + where they put each player.
// Build: "$CXX" -std=c++17 -O2 -static-libstdc++ camscan.cpp -o camscan
// Run:   camscan [klass_hex=auto] [posoff_hex=64]
// Self-check (host): c++ -DSELFTEST -std=c++17 camscan.cpp -o t && ./t
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <array>
#include <map>
#include <unordered_map>
#include <vector>

// ---- pure projection core (tested under SELFTEST) ----
static bool finite_f(float f){ return f==f && f<3.0e38f && f>-3.0e38f; }
static void mul_row(const float*m,const float*p,float*o){ for(int r=0;r<4;r++) o[r]=m[4*r]*p[0]+m[4*r+1]*p[1]+m[4*r+2]*p[2]+m[4*r+3]; }
static void mul_col(const float*m,const float*p,float*o){ for(int r=0;r<4;r++) o[r]=m[r]*p[0]+m[r+4]*p[1]+m[r+8]*p[2]+m[r+12]; }
// project world p with matrix m (col-major if colmaj) -> ndc; returns false if behind camera (w<=0).
// wout (optional) gets clip w = metric depth in front of camera (sanity-gated by caller).
static bool project(const float*m,const float*p,bool colmaj,float ndc[3],float* wout=nullptr){
    float o[4]; if(colmaj) mul_col(m,p,o); else mul_row(m,p,o);
    if(wout)*wout=o[3];
    if(o[3]<=1e-3f) return false; float iw=1.f/o[3];
    ndc[0]=o[0]*iw; ndc[1]=o[1]*iw; ndc[2]=o[2]*iw; return true;
}
static bool onscreen(const float n[3]){ return fabsf(n[0])<=1.f && fabsf(n[1])<=1.f && n[2]>=-1.1f && n[2]<=1.1f; }
// functional for output component r: coeffs (a,b,c,d) s.t. clip[r]=a*x+b*y+c*z+d. Hides row/col-major.
static void coeffs(const float*m,bool colmaj,int r,float c[4]){
    if(colmaj){ c[0]=m[r];c[1]=m[r+4];c[2]=m[r+8];c[3]=m[r+12]; }
    else      { c[0]=m[4*r];c[1]=m[4*r+1];c[2]=m[4*r+2];c[3]=m[4*r+3]; } }
static float vlen3(const float*c){ return sqrtf(c[0]*c[0]+c[1]*c[1]+c[2]*c[2]); }
// two clip-row functionals near-identical (xyz) => rank-deficient fake (maps every pt to x==y etc.)
static bool rowdup(const float*a,const float*b){
    float la=vlen3(a),lb=vlen3(b); if(la<1e-6f||lb<1e-6f) return false;
    float d=a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; return d/(la*lb)>0.999f && fabsf(la-lb)/std::max(la,lb)<0.02f; }
// a real VP: w-row (perspective divide) is the camera-forward UNIT vector; the 3 clip rows are distinct.
static bool vp_shaped(const float*m,bool colmaj){
    float r0[4],r1[4],r2[4],w[4]; coeffs(m,colmaj,0,r0);coeffs(m,colmaj,1,r1);coeffs(m,colmaj,2,r2);coeffs(m,colmaj,3,w);
    float wm=vlen3(w); if(wm<0.8f||wm>1.25f) return false;              // forward axis is unit length
    if(rowdup(r0,r1)||rowdup(r1,r2)||rowdup(r0,r2)) return false;       // not degenerate
    return true; }

#ifndef SELFTEST
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
using addr_t=uintptr_t; using ull=unsigned long long;
static int mem_fd=-1; static addr_t g_lo=0x7000000000ULL,g_hi=0x8000000000ULL;
static bool in_band(addr_t v){ return v>=g_lo&&v<g_hi; }
static bool LR(addr_t a,void* d,size_t n){ return pread(mem_fd,d,n,(off_t)a)==(ssize_t)n; }
static pid_t find_pid(const char* pkg){
    DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char q[64],n[256]={}; snprintf(q,sizeof q,"/proc/%ld/cmdline",v);
        int fd=open(q,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f;
}
struct RB{ addr_t s,e; std::vector<uint8_t> b; };
static std::vector<RB> mem;
static const uint8_t* pat(addr_t a,size_t n){ int lo=0,hi=(int)mem.size()-1;
    while(lo<=hi){ int m=(lo+hi)/2; if(a<mem[m].s) hi=m-1; else if(a>=mem[m].e) lo=m+1;
        else { if(a+n>mem[m].e) return nullptr; return mem[m].b.data()+(a-mem[m].s); } } return nullptr; }
static bool groundish(const float* v){
    if(!finite_f(v[0])||!finite_f(v[1])||!finite_f(v[2])) return false;
    if(fabsf(v[0])>2000||fabsf(v[2])>2000) return false; if(v[1]<-30||v[1]>120) return false;
    return fabsf(v[0])+fabsf(v[2])>0.5f;
}
static int rk(float f){ return (int)lroundf(f*2); }
static const int RINGMIN=20, RINGLIVE=4;   // RINGLIVE low: catch alive-but-shallow-ring frames for the cam scan

int main(int argc,char** argv){
    addr_t PIN=(argc>1&&strcmp(argv[1],"auto"))?(addr_t)strtoull(argv[1],0,16):0;
    int POFF=argc>2?(int)strtol(argv[2],0,16):0x64;
    pid_t pid=find_pid("com.axlebolt.standoff2"); if(pid<=0){ puts("game not running"); return 2; }
    char p[64]; snprintf(p,sizeof p,"/proc/%d/mem",pid); mem_fd=open(p,O_RDONLY); if(mem_fd<0){ puts("need root"); return 3; }
    char mp[64]; snprintf(mp,sizeof mp,"/proc/%d/maps",pid); FILE* f=fopen(mp,"r"); char line[768]; addr_t lo=~0ULL,hi=0;
    while(f&&fgets(line,sizeof line,f)){ unsigned long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%lx-%lx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'/')||strchr(line,'[')) continue;
        if(s<0x7000000000ULL||s>=0x8000000000ULL) continue; if(e-s<0x1000||e-s>(300ull<<20)) continue;
        RB r; r.s=s; r.e=e; r.b.resize(e-s);
        if(pread(mem_fd,r.b.data(),e-s,(off_t)s)==(ssize_t)(e-s)){ if(s<lo)lo=s; if(e>hi)hi=e; mem.push_back(std::move(r)); } }
    if(f) fclose(f); if(hi){ g_lo=lo; g_hi=hi; }
    std::sort(mem.begin(),mem.end(),[](const RB&a,const RB&b){ return a.s<b.s; });
    printf("pid=%d regions=%zu band=0x%llx-0x%llx posoff=0x%x\n",pid,mem.size(),(ull)g_lo,(ull)g_hi,POFF);

    // --- re-find pos klass by ring signature (same as finish.cpp) ---
    addr_t K=PIN;
    if(!K){ struct Cell{ int cnt=0; float ysum=0; }; struct KG{ std::map<std::pair<int,int>,Cell> cells; };
        std::unordered_map<addr_t,KG> grp;
        for(auto& r:mem) for(size_t i=0;i+0x10<=r.b.size();i+=8){ addr_t W; memcpy(&W,r.b.data()+i,8);
            if(!in_band(W)) continue; auto pk=pat(W,8); if(!pk) continue; addr_t kk; memcpy(&kk,pk,8); if(!in_band(kk)) continue;
            auto pv=pat(r.s+i+POFF,12); if(!pv) continue; float v[3]; memcpy(v,pv,12); if(!groundish(v)) continue;
            auto& g=grp[W]; auto key=std::make_pair(rk(v[0]),rk(v[2]));
            if(g.cells.size()<512||g.cells.count(key)){ auto& c=g.cells[key]; c.cnt++; c.ysum+=v[1]; } }
        struct Cand{ addr_t k; float sp; }; std::vector<Cand> q;
        for(auto& kv:grp){ float xmn=1e9,xmx=-1e9,zmn=1e9,zmx=-1e9,ylo=1e9,yhi=-1e9; int fat=0;
            for(auto& ce:kv.second.cells){ if(ce.second.cnt<RINGMIN) continue; fat++;
                float cx=ce.first.first*0.5f,cz=ce.first.second*0.5f,cy=ce.second.ysum/ce.second.cnt;
                xmn=std::min(xmn,cx);xmx=std::max(xmx,cx);zmn=std::min(zmn,cz);zmx=std::max(zmx,cz);
                ylo=std::min(ylo,cy);yhi=std::max(yhi,cy); }
            if(fat<2||fat>16) continue; float xs=xmx-xmn,zs=zmx-zmn;
            if(xs<6||zs<6||ylo<-10||yhi>20) continue; q.push_back({kv.first,xs+zs}); }
        std::sort(q.begin(),q.end(),[](auto&a,auto&b){ return a.sp>b.sp; });
        if(q.empty()){ puts("no player-store klass -> get in a round"); return 5; } K=q[0].k; }
    printf("using klass=0x%llx\n",(ull)K);

    // --- gather live player world centroids (fat groups) ---
    std::vector<addr_t> inst;
    for(auto& r:mem) for(size_t i=0;i+8<=r.b.size();i+=8){ addr_t W; memcpy(&W,r.b.data()+i,8); if(W==K) inst.push_back(r.s+i); }
    std::vector<float> px,py,pz;
    { std::map<std::pair<int,int>,std::vector<std::array<float,3>>> g;
      for(auto a:inst){ float v[3]; if(!LR(a+POFF,v,12)) continue; if(!groundish(v)) continue;
          g[{rk(v[0]),rk(v[2])}].push_back({v[0],v[1],v[2]}); }
      for(auto& kv:g){ if((int)kv.second.size()<RINGLIVE) continue;
          px.push_back(kv.second[0][0]); py.push_back(kv.second[0][1]); pz.push_back(kv.second[0][2]); } }
    int NP=(int)px.size();
    printf("players=%d:",NP); for(int i=0;i<NP;i++) printf(" (%.1f,%.1f,%.1f)",px[i],py[i],pz[i]); puts("");
    if(NP<2){ puts("need >=2 players on map to validate a matrix"); return 6; }

    // --- scan rw mem for VP matrices. A REAL VP never sends a live player to an absurd place:
    // each player must land on-screen, just off the edge, or BEHIND the camera (w<=0) at a sane
    // metric depth. One "wild" player (crazy ndc / impossible depth) disqualifies the matrix. ---
    const float WLO=0.3f,WHI=400.f;                 // clip w = metres in front of camera
    struct Hit{ addr_t a; bool col; int on; float spread; };
    std::vector<Hit> hits;
    for(auto& r:mem){ const uint8_t* B=r.b.data(); size_t n=r.b.size();
        for(size_t o=0;o+64<=n;o+=4){ const float* m=(const float*)(B+o);
            bool okf=true; int nz=0; float mx=0; for(int i=0;i<16;i++){ float a=fabsf(m[i]);
                if(!finite_f(m[i])||a>1e4f){ okf=false; break; } if(m[i]!=0.f) nz++; mx=std::max(mx,a); }
            if(!okf||nz<8||mx<0.5f) continue;        // finite, bounded, not sparse, not all-tiny(degenerate)
            if(!vp_shaped(m,false)&&!vp_shaped(m,true)) continue;   // must look like a VP in some order
            for(int cm=0;cm<2;cm++){ if(!vp_shaped(m,cm==1)) continue;
                int on=0,wild=0; float xmn=9,xmx=-9,ymn=9,ymx=-9;
                for(int i=0;i<NP;i++){ float wp[3]={px[i],py[i]+1.0f,pz[i]},nd[3],w;   // +1m ~ chest
                    if(!project(m,wp,cm==1,nd,&w)) continue;                 // behind camera: fine
                    if(w<WLO||w>WHI||fabsf(nd[0])>3||fabsf(nd[1])>3){ wild++; break; } // impossible -> kill
                    if(onscreen(nd)){ on++; xmn=std::min(xmn,nd[0]);xmx=std::max(xmx,nd[0]);
                                             ymn=std::min(ymn,nd[1]);ymx=std::max(ymx,nd[1]); } }
                if(wild||on<2) continue; float sp=(xmx-xmn)+(ymx-ymn);
                if(sp>0.4f) hits.push_back({r.s+o,cm==1,on,sp}); } } }
    std::sort(hits.begin(),hits.end(),[](const Hit&a,const Hit&b){ return a.on!=b.on?a.on>b.on:a.spread>b.spread; });
    printf("=== %zu VP candidates (VP-shaped, no wild players, >=2 on-screen) ===\n",hits.size());
    // keep unique matrices (same slot re-found), then LIVENESS: a real camera VP is rewritten every
    // frame -> re-read 150ms later; the true matrix CHANGES, coincidental fits in static data don't.
    std::vector<std::array<int,8>> seen; std::vector<Hit> show;
    for(size_t j=0;j<hits.size()&&show.size()<12;j++){ Hit&h=hits[j]; float m[16]; if(!LR(h.a,m,64)) continue;
        std::array<int,8> sig; for(int i=0;i<8;i++) sig[i]=(int)lroundf(m[i]*32);
        bool dup=false; for(auto& s:seen) if(s==sig){ dup=true; break; } if(dup) continue; seen.push_back(sig); show.push_back(h); }
    std::vector<std::array<float,16>> a0(show.size()),a1(show.size());
    for(size_t j=0;j<show.size();j++) LR(show[j].a,a0[j].data(),64);
    usleep(150000);
    for(size_t j=0;j<show.size();j++) LR(show[j].a,a1[j].data(),64);
    for(size_t j=0;j<show.size();j++){ Hit&h=show[j]; float* m=a1[j].data();
        bool live=memcmp(a0[j].data(),a1[j].data(),64)!=0;
        float w[4]; coeffs(m,h.col,3,w);
        printf("[%zu] @0x%llx %s on=%d spread=%.2f wmag=%.2f %s\n",
               j,(ull)h.a,h.col?"col":"row",h.on,h.spread,vlen3(w),live?"LIVE(changed)":"static");
        for(int i=0;i<NP;i++){ float wp[3]={px[i],py[i]+1.0f,pz[i]},nd[3],wv;
            bool ok=project(m,wp,h.col,nd,&wv);
            printf("    p%d (%.1f,%.1f,%.1f) ->",i,px[i],py[i],pz[i]);
            if(!ok) printf(" BEHIND(w=%.1f)\n",wv);
            else printf(" ndc(%.2f,%.2f,%.2f) w=%.1f%s\n",nd[0],nd[1],nd[2],wv,onscreen(nd)?" ON":""); }
        for(int r=0;r<4;r++) printf("      % 9.3f % 9.3f % 9.3f % 9.3f\n",m[r*4],m[r*4+1],m[r*4+2],m[r*4+3]); }
    return 0;
}
#else
#include <cassert>
int main(){ // host self-check: col-major GL perspective, V=identity (cam at origin looking -z)
    float n=0.1f,fr=100.f,fov=1.047f,asp=1.777f,ff=1.f/tanf(fov/2);
    float m[16]={0}; m[0]=ff/asp; m[5]=ff; m[10]=(fr+n)/(n-fr); m[11]=-1.f; m[14]=2*fr*n/(n-fr); // col-major cols
    float nd[3];
    float front[3]={0,0,-5}; assert(project(m,front,true,nd) && onscreen(nd) && fabsf(nd[0])<0.01f && fabsf(nd[1])<0.01f);
    float behind[3]={0,0,5}; assert(!project(m,behind,true,nd));                 // w<=0 -> rejected
    float side[3]={100,0,-5}; assert(!project(m,side,true,nd) || !onscreen(nd)); // far to the side -> off-screen
    puts("ok"); return 0;
}
#endif
