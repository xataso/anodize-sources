#pragma once
#include <sys/wait.h>
#include <sys/xattr.h>
#include <string>
#include "payload_protocol.hpp"
#include "game_directory.hpp"

static std::string model_dir;
static std::string model_path(const char* name) { return model_dir+"/"+name; }
static pid_t model_child=-1, model_attempt_pid=-1;
static uint64_t model_attempt_time;
static bool model_attempted;
static pid_t model_staged_pid=-1;
static uint64_t model_chams_until;

// Root-created files need the game's owner and SELinux category, including
// temporary files left by another launcher. chmod alone does not grant access.
static bool model_file_access(int fd, mode_t mode) {
    struct stat owner{};
    if (stat(model_dir.c_str(),&owner)!=0 || fchown(fd,owner.st_uid,owner.st_gid)!=0 || fchmod(fd,mode)!=0) return false;
    char label[256], current[256];
    ssize_t n=getxattr(model_dir.c_str(),"security.selinux",label,sizeof label);
    if (n<0) return errno==ENODATA || errno==ENOTSUP;
    ssize_t have=fgetxattr(fd,"security.selinux",current,sizeof current);
    return (have==n && memcmp(current,label,n)==0) || fsetxattr(fd,"security.selinux",label,n,0)==0;
}

static bool model_prepare() {
    // Only the chams report/scratch files. anodize_vm.cfg (the FOV config) is
    // owned solely by RootEngine's vmCfgWrite (mode 644 + chcon + atomic mv);
    // staging it here fought that writer and knocked the viewmodel offline.
    const char* files[]={"anodize_vm.txt", "anodize_vm.txt.tmp",
        "anodize_visuals.bin", "anodize_visuals.bin.tmp"};
    for (const char* name:files) {
        int fd=open(model_path(name).c_str(),O_WRONLY|O_CREAT,0660);
        if (fd<0) return false;
        bool ok=model_file_access(fd,0660);
        close(fd);
        if (!ok) return false;
    }
    return true;
}

static bool copy_glow(const char* source) {
    int from=open(source,O_RDONLY);
    if (from<0) return false;
    std::string temp=model_path("anodize_glow.bundle.tmp");
    const char* tmp=temp.c_str();
    int to=open(tmp,O_WRONLY|O_CREAT|O_TRUNC,0666);
    bool ok=to>=0;
    char buffer[8192]; ssize_t n;
    while (ok && (n=read(from,buffer,sizeof buffer))>0) {
        ssize_t at=0;
        while (at<n) { ssize_t written=write(to,buffer+at,n-at); if(written<=0){ok=false;break;} at+=written; }
    }
    if (ok && n<0) ok=false;
    close(from);
    if (to>=0) { if (!model_file_access(to,0644)) ok=false; close(to); }
    if (ok) ok=rename(tmp,model_path("anodize_glow.bundle").c_str())==0;
    if (!ok) unlink(tmp);
    return ok;
}

static bool model_config(uint32_t flags) {
    if (model_dir.empty()) return false;
    VisualConfig cfg{FRAME_MAGIC,flags & ESP_CHAMS,elapsed_ms()+1500};
    std::string output=model_path("anodize_visuals.cfg"), tmp=model_path("anodize_visuals.cfg.tmp");
    const char* path=output.c_str();
    const char* temp=tmp.c_str();
    int fd=open(temp,O_WRONLY|O_CREAT|O_TRUNC,0666);
    if (fd<0) return false;
    bool ok=write(fd,&cfg,sizeof cfg)==sizeof cfg && model_file_access(fd,0644);
    close(fd);
    if (ok && rename(temp,path)==0) return true;
    unlink(temp);
    return false;
}

static bool model_report_current(const char* report,pid_t pid,uint64_t now) {
    char identity[64], version[100];
    snprintf(identity,sizeof identity,"\npid %d\n",pid);
    snprintf(version,sizeof version,"anodize viewmodel visuals9 %s\n",PAYLOAD_SKINS_VERSION);
    const char* heartbeat=strstr(report,"\nbeat ");
    unsigned long long beat=0;
    return strstr(report,version)==report && strstr(report,identity) && heartbeat &&
        sscanf(heartbeat,"\nbeat %llu",&beat)==1 && beat<=now && now-beat<=8000;
}

static uint64_t model_chams_deadline(const char* report,pid_t pid,uint64_t now) {
    if (!model_report_current(report,pid,now)) return 0;
    const char* status=strstr(report,"\nchams: Zenin/Chams/Glow  models ");
    int models=0, applied=0;
    unsigned long long beat=0;
    if (!status || sscanf(status,"\nchams: Zenin/Chams/Glow  models %d  applied %d",&models,&applied)!=2 ||
        models<=0 || applied!=models || !strstr(report,"\napi ok  hook ok  ticks ")) return 0;
    sscanf(strstr(report,"\nbeat "),"\nbeat %llu",&beat);
    return now-beat<=3500 ? beat+3500 : 0;
}

static uint32_t model_overlay_flags(uint32_t flags,pid_t,uint64_t) {
    // Chams render externally: the ESP worker projects the bone-attached body
    // volumes and the overlay fills them as a translucent glow mesh. In-process
    // injection is off (see the model_tick call in esp.cpp), so the shader/stripping
    // dead end is gone — pass every bit straight through to the external frame.
    return flags;
}

static void model_tick(uint32_t flags,pid_t pid,const char* native_dir,const char* bundle) {
    // Injected mesh chams: pass the chams bit through to the module config so
    // visuals::tick resolves the SkinnedMeshRenderer API and applies the Glow
    // material. (The external 2D fallback is stripped in model_overlay_flags.)
    // ponytail: chams+skeleton both on lets the injected module also emit a
    // skeleton frame; the headline chams-only case applies materials and returns.
    if (!(flags & ESP_CHAMS) || pid!=model_attempt_pid || pid<=0) model_chams_until=0;
    if (model_child>0) {
        int status=0;
        pid_t done=waitpid(model_child,&status,WNOHANG);
        if (done==model_child || done<0) {
            if (done==model_child && (!WIFEXITED(status) || WEXITSTATUS(status)!=0))
                puts("Чамсы: модуль не загрузился; перезапусти игру");
            model_child=-1;
        }
    }
    if (pid<=0) return;
    if (model_attempt_pid!=pid) {
        model_dir.clear(); model_attempt_pid=pid; model_attempted=false; model_staged_pid=-1;
    }
    if (model_dir.empty()) {
        if (!(flags & ESP_CHAMS)) return;
        char directory[512];
        if (!game_directory(pid,directory,sizeof directory)) {
            if (elapsed_ms()-model_attempt_time>=2000) {
                model_attempt_time=elapsed_ms();
                puts("Чамсы: каталог игры недоступен даже через /proc/PID/root");
            }
            return;
        }
        model_dir=directory;
        printf("Чамсы: каталог %s\n",directory);
    }
    if (!model_config(flags)) {
        model_chams_until=0;
        if ((flags & ESP_CHAMS) && elapsed_ms()-model_attempt_time>=2000) {
            model_attempt_time=elapsed_ms();
            printf("Чамсы: запись настроек не удалась: %s\n",strerror(errno));
        }
        return;
    }
    if (!(flags & ESP_CHAMS) || !native_dir || !bundle) return;
    if (model_child>0) return;
    uint64_t now=elapsed_ms();
    if (now-model_attempt_time<2000) return;
    model_attempt_time=now;
    if (model_staged_pid!=pid) {
        if (!model_prepare()) { printf("Чамсы: подготовка файлов не удалась: %s\n",strerror(errno)); return; }
        if (!copy_glow(bundle)) { puts("Чамсы: не удалось подготовить Glow shader"); return; }
        model_staged_pid=pid;
    }
    char report[PAYLOAD_REPORT_CAPACITY]{};
    int fd=open(model_path("anodize_vm.txt").c_str(),O_RDONLY);
    if (fd>=0) { read(fd,report,sizeof report-1); close(fd); }
    model_chams_until=model_chams_deadline(report,pid,now);
    if (model_report_current(report,pid,now)) {
        model_attempted=true;
        const char* api=strstr(report,"\napi ");
        if (api) { char line[180]; snprintf(line,sizeof line,"%s",api+1); char* end=strchr(line,'\n'); if(end)*end=0; puts(line); }
        const char* status=strstr(report,"chams:");
        if (status) { char line[180]; snprintf(line,sizeof line,"%s",status); char* end=strchr(line,'\n'); if(end)*end=0; puts(line); }
        const char* detail=strstr(report,"chams detail:");
        if (!detail) detail=strstr(report,"chams api:");
        if (detail) { char line[180]; snprintf(line,sizeof line,"%s",detail); char* end=strchr(line,'\n'); if(end)*end=0; puts(line); }
        return;
    }
    if (model_attempted) {
        puts("Чамсы: нет свежего ответа модуля; полностью перезапусти игру");
        return; // Never inject a second copy into the same process.
    }
    // A previous-generation payload has no PID; check its process mappings too.
    char maps[64]; snprintf(maps,sizeof maps,"/proc/%d/maps",pid);
    FILE* f=fopen(maps,"r"); bool existing=false;
    if (f) { char line[768]; while(fgets(line,sizeof line,f)) if(strstr(line,"libviewmodel.so")) existing=true; fclose(f); }
    struct stat info{};
    bool recent=stat(model_path("anodize_vm.txt").c_str(),&info)==0 &&
        time(nullptr)-info.st_mtime>=0 && time(nullptr)-info.st_mtime<8;
    if (existing || (recent && strstr(report,"anodize viewmodel"))) {
        puts("Чамсы: уже загружен другой модуль — перезапусти игру"); model_attempted=true; return;
    }
    char injector[1024],library[1024],process[32];
    snprintf(injector,sizeof injector,"%s/libinj.so",native_dir);
    snprintf(library,sizeof library,"%s/libviewmodel.so",native_dir);
    snprintf(process,sizeof process,"%d",pid);
    model_child=fork();
    if(model_child==0){execl(injector,injector,process,library,(char*)nullptr);_exit(127);}
    model_attempted=model_child>0;
    if(model_attempted) puts("Чамсы: подключаю Glow к моделям");
}
