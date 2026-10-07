#pragma once
#include <cstdio>
#include <sys/stat.h>

// Android isolates app data mounts. A root shell can see a different /data/data
// from the game; /proc/PID/root resolves paths in the game's mount namespace.
template<class Probe>
static bool game_directory_for(pid_t pid, unsigned uid, char* out, size_t size, const Probe& probe) {
    const char* formats[]={"/proc/%d/root/data/user/%u/com.axlebolt.standoff2",
        "/proc/%d/root/data/data/com.axlebolt.standoff2",
        "/data/user/%u/com.axlebolt.standoff2", "/data/data/com.axlebolt.standoff2"};
    for (int i=0;i<4;i++) {
        int n=i==0 ? snprintf(out,size,formats[i],pid,uid/100000) :
            i==1 ? snprintf(out,size,formats[i],pid) : snprintf(out,size,formats[i],uid/100000);
        if (n>0 && (size_t)n<size && probe(out,uid)) return true;
    }
    if (size) out[0]=0;
    return false;
}

static bool game_directory(pid_t pid,char* out,size_t size) {
    char path[64],line[256];
    snprintf(path,sizeof path,"/proc/%d/status",pid);
    FILE* f=fopen(path,"r");
    if (!f) return false;
    unsigned uid=0; bool found=false;
    while (fgets(line,sizeof line,f)) if (sscanf(line,"Uid: %u",&uid)==1) { found=true; break; }
    fclose(f);
    return found && game_directory_for(pid,uid,out,size,[](const char* candidate,unsigned owner) {
        struct stat info{};
        return stat(candidate,&info)==0 && S_ISDIR(info.st_mode) && info.st_uid==owner;
    });
}
