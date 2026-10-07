// skinwrite.cpp — external READ+WRITE skin probe for Standoff2 1.0.0 arm64 (own phone, root, READ-ONLY reader
// extended with a WRITE primitive for the client-side skinchanger). Reaches the LOCAL player's equipped weapon
// via the same proven chain the ESP uses, dumps the weapon (qjf) + its metadata so we can spot the skin id,
// and optionally writes a value to a field so we can confirm — live — which offset is the visible skin.
//
//   chain: localAke +0x28 partsContainer +0x10 List{+0x18 count, +0x10 items[+0x20 data]} -> nrk -> +0x78 qjf
//   qjf:   weaponId@0x10(u8), metaData*@0x18, metaId@0x50(u16), mag@0x52, reserve@0x54, float@0x58, def@0x60
//
// Build:  "$CXX" --target=aarch64-linux-android29 -std=c++17 -O2 -static-libstdc++ skinwrite.cpp -o skinwrite
// Usage:  skinwrite                      # locate local weapon, dump qjf + metadata fields
//         skinwrite qjf  <offHex> <val> [width]   # write val (default width 2) at qjf+off, re-dump
//         skinwrite meta <offHex> <val> [width]   # write at metadata(qjf+0x18)+off, re-dump
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/uio.h>
#include <sys/syscall.h>
using addr_t = uint64_t;

static int g_pid=-1; static addr_t g_base=0, g_lo=0x7000000000ULL, g_hi=0x8000000000ULL;
static bool rd(addr_t a,void* d,size_t n){ iovec l{d,n},r{(void*)a,n};
    return (size_t)syscall(SYS_process_vm_readv,g_pid,&l,1,&r,1,0)==n; }
static bool wr(addr_t a,const void* d,size_t n){ iovec l{(void*)d,n},r{(void*)a,n};
    return (size_t)syscall(SYS_process_vm_writev,g_pid,&l,1,&r,1,0)==n; }
template<class T> static T R(addr_t a){ T v{}; rd(a,&v,sizeof v); return v; }
static bool band(addr_t v){ return v>=g_lo&&v<g_hi; }

namespace rva { enum : addr_t { ake=0xC202058, gat=0xC203D50, nrk=0xC2064A8, qjf=0xC207240 }; }  // TypeInfo slots
namespace fo  { enum : addr_t {                                                                  // field offsets
    gat_store=0x30, gzx_objects=0x18, yjk_items=0x10, yjk_count=0x18, arr_data=0x20,
    ake_local=0x44, ake_parts=0x28, part_list=0x10, list_items=0x10, list_count=0x18,
    nrk_active=0x78, qjf_weaponId=0x10, qjf_metaData=0x18, qjf_metaId=0x50 }; }

static pid_t find_pid(const char* pkg){ DIR* d=opendir("/proc"); if(!d) return -1; pid_t f=-1;
    while(dirent* e=readdir(d)){ char* z; long v=strtol(e->d_name,&z,10); if(z==e->d_name||*z) continue;
        char q[64],n[256]={}; snprintf(q,sizeof q,"/proc/%ld/cmdline",v);
        int fd=open(q,O_RDONLY); if(fd<0) continue; ssize_t k=read(fd,n,sizeof n-1); close(fd);
        if(k>0&&!strcmp(n,pkg)){ f=(pid_t)v; break; } } closedir(d); return f; }

static std::vector<addr_t> module_bases(int pid,const char* so){ char p[64]; snprintf(p,sizeof p,"/proc/%d/maps",pid);
    FILE* f=fopen(p,"r"); std::vector<addr_t> out; if(!f) return out; char line[1024];
    while(fgets(line,sizeof line,f)){ if(!strstr(line,so)) continue;
        unsigned long long s=0,e=0,off=1; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s %llx",&s,&e,pm,&off)==4 && off==0) out.push_back((addr_t)s); }
    fclose(f); return out; }

struct RB{ addr_t s; std::vector<uint8_t> b; };
static std::vector<RB> g_mem;
static void load_regions(){ char p[64]; snprintf(p,sizeof p,"/proc/%d/maps",g_pid); FILE* f=fopen(p,"r");
    char line[1024]; addr_t lo=~0ULL,hi=0;
    while(f&&fgets(line,sizeof line,f)){ unsigned long long s=0,e=0; char pm[8]={};
        if(sscanf(line,"%llx-%llx %7s",&s,&e,pm)!=3) continue;
        if(pm[0]!='r'||pm[1]!='w'||strchr(line,'[')) continue;
        if(strchr(line,'/')&&!strstr(line,"libunity.so")) continue;
        if(s<g_lo||s>=g_hi||e-s<0x1000||e-s>(300ull<<20)) continue;
        RB rb; rb.s=s; rb.b.resize(e-s); size_t got=0;
        for(addr_t a=s; a<e; a+=0x100000){ size_t c=std::min<addr_t>(0x100000,e-a);
            if(!rd(a,rb.b.data()+got,c)) break; got+=c; }
        if(got<0x40) continue; rb.b.resize(got); if(s<lo)lo=s; if(s+got>hi)hi=s+got; g_mem.push_back(std::move(rb)); }
    if(f) fclose(f); if(hi){ g_lo=lo; g_hi=hi; }
    std::sort(g_mem.begin(),g_mem.end(),[](const RB&a,const RB&b){ return a.s<b.s; }); }

static std::vector<addr_t> walk_registry(addr_t reg,addr_t akeClass){ std::vector<addr_t> out;
    addr_t store=R<addr_t>(reg+fo::gat_store);  if(!band(store)) return out;
    addr_t yjk=R<addr_t>(store+fo::gzx_objects); if(!band(yjk))  return out;
    int32_t count=R<int32_t>(yjk+fo::yjk_count); if(count<1||count>4096) return out;
    addr_t arr=R<addr_t>(yjk+fo::yjk_items);     if(!band(arr))  return out;
    for(int k=0;k<count&&k<512;k++){ addr_t it=R<addr_t>(arr+fo::arr_data+(addr_t)k*8);
        if(!band(it)||R<addr_t>(it)!=akeClass) continue;
        if(std::find(out.begin(),out.end(),it)==out.end()) out.push_back(it); } return out; }

// localAke -> weapon part (nrk) -> active weapon (qjf)
static addr_t weapon_qjf(addr_t ake,addr_t nrkC){
    addr_t cont=R<addr_t>(ake+fo::ake_parts); if(!band(cont)) return 0;
    addr_t list=R<addr_t>(cont+fo::part_list); if(!band(list)) return 0;
    int32_t cnt=R<int32_t>(list+fo::list_count); if(cnt<=0||cnt>64) return 0;
    addr_t arr=R<addr_t>(list+fo::list_items); if(!band(arr)) return 0;
    for(int i=0;i<cnt;i++){ addr_t part=R<addr_t>(arr+fo::arr_data+(addr_t)i*8);
        if(band(part)&&R<addr_t>(part)==nrkC) return R<addr_t>(part+fo::nrk_active); }
    return 0; }

static void dump(const char* tag,addr_t obj){ if(!band(obj)){ printf("%s: <null 0x%llx>\n",tag,(unsigned long long)obj); return; }
    uint8_t b[0x90]={}; rd(obj,b,sizeof b);
    printf("%s @0x%llx  (off: u32hex / int / u16 / float)\n",tag,(unsigned long long)obj);
    for(int o=0x08;o<0x80;o+=4){ uint32_t u; float f; uint16_t h; memcpy(&u,b+o,4); memcpy(&f,b+o,4); memcpy(&h,b+o,2);
        printf("  +0x%02x  %08x  %11d  %5u  %g\n",o,u,(int)u,h,(double)f); } }

int main(int argc,char** argv){
    g_pid=find_pid("com.axlebolt.standoff2"); if(g_pid<=0){ puts("game not running"); return 2; }
    addr_t akeC=0,gatC=0,nrkC=0,qjfC=0;
    for(addr_t b:module_bases(g_pid,"libunity.so")){ addr_t a=R<addr_t>(b+rva::ake),g=R<addr_t>(b+rva::gat);
        if(band(a)&&band(g)){ g_base=b; akeC=a; gatC=g; nrkC=R<addr_t>(b+rva::nrk); qjfC=R<addr_t>(b+rva::qjf); break; } }
    if(!g_base){ puts("no valid libunity.so base (root?)"); return 3; }
    printf("pid=%d base=0x%llx ake=0x%llx gat=0x%llx nrk=0x%llx qjf=0x%llx\n",g_pid,(unsigned long long)g_base,
           (unsigned long long)akeC,(unsigned long long)gatC,(unsigned long long)nrkC,(unsigned long long)qjfC);
    load_regions();

    std::vector<addr_t> players; addr_t bestReg=0;
    for(auto& rb:g_mem) for(size_t i=0;i+8<=rb.b.size();i+=8){ addr_t w; memcpy(&w,rb.b.data()+i,8);
        if(w!=gatC) continue; auto p=walk_registry(rb.s+i,akeC);
        if(p.size()>players.size()){ players=std::move(p); bestReg=rb.s+i; } }
    (void)bestReg;
    addr_t L=0; for(addr_t a:players) if(R<uint8_t>(a+fo::ake_local)){ L=a; break; }
    printf("players=%zu  local=0x%llx\n",players.size(),(unsigned long long)L);
    if(!L){ puts("no local player -> spawn into a round, re-run"); return 5; }

    addr_t qjf=weapon_qjf(L,nrkC);
    if(!band(qjf)){ printf("no active weapon qjf (0x%llx) -> hold a gun, re-run\n",(unsigned long long)qjf); return 6; }
    addr_t meta=R<addr_t>(qjf+fo::qjf_metaData);
    printf("weapon qjf=0x%llx  weaponId=%u  metaId=%u  metaData=0x%llx\n",(unsigned long long)qjf,
           R<uint8_t>(qjf+fo::qjf_weaponId),R<uint16_t>(qjf+fo::qjf_metaId),(unsigned long long)meta);

    if(argc>=4){ addr_t target = !strcmp(argv[1],"meta")?meta:qjf;
        if(!band(target)){ puts("write target null"); return 7; }
        addr_t off=strtoull(argv[2],0,16); uint64_t val=strtoull(argv[3],0,0);
        int width=argc>=5?atoi(argv[4]):2; int hold=argc>=6?atoi(argv[5]):0;
        bool ok=wr(target+off,&val,width);
        printf("WRITE %s+0x%llx = %llu (w=%d) -> %s\n",argv[1],(unsigned long long)off,
               (unsigned long long)val,width,ok?"ok":"FAILED");
        if(hold>0){ printf("HOLDING write for %dms (watch your hands)...\n",hold);
            for(int t=0;t<hold;t+=10){ wr(target+off,&val,width); usleep(10000); } puts("hold done"); } }

    dump("qjf",qjf);
    if(band(meta)) dump("meta@0x18",meta);
    // follow every in-band pointer inside qjf one level deep — the skin id lives in the definition object.
    for(addr_t o=0x08;o<0x80;o+=8){ addr_t p=R<addr_t>(qjf+o);
        if(band(p)){ char tag[32]; snprintf(tag,sizeof tag,"*(qjf+0x%llx)",(unsigned long long)o); dump(tag,p); } }
    return 0;
}
