// NDK x86_64/ARM64: compile and run on Android. Uses the production file bridge.
#define main esp_worker_main
#include "../app/src/main/cpp/esp.cpp"
#undef main
#include <cassert>

int main() {
    char directory[512]; int probes=0;
    assert(game_directory_for(17517,10234,directory,sizeof directory,[&](const char* path,unsigned uid) {
        probes++; assert(uid==10234);
        return strcmp(path,"/proc/17517/root/data/user/0/com.axlebolt.standoff2")==0;
    }));
    assert(probes==1); // The namespace-isolated case from the user's log.
    assert(game_directory_for(88,1010234,directory,sizeof directory,[](const char* path,unsigned uid) {
        return uid==1010234 && strcmp(path,"/data/user/10/com.axlebolt.standoff2")==0;
    }));
    assert(!game_directory_for(88,10234,directory,sizeof directory,[](const char*,unsigned) { return false; }));
    assert(!directory[0]);
    const char* ready="anodize viewmodel visuals9 clientskins3\npid 123\nbeat 10000\n";
    assert(model_report_current(ready,123,10001));
    assert(!model_report_current(ready,12,10001));
    assert(!model_report_current(ready,123,18001));
    assert(!model_report_current(ready,123,9999));
    assert(!model_report_current("anodize viewmodel visuals9 clientskins1\npid 123\nbeat 10000\n",123,10001));
    assert(!model_report_current("anodize viewmodel visuals9 clientskins3\npid 123\n",123,10001));
    const char* glow="anodize viewmodel visuals9 clientskins3\napi ok  hook ok  ticks 42\n"
        "pid 123\nchams: Zenin/Chams/Glow  models 2  applied 2\nbeat 10000\n";
    assert(model_chams_deadline(glow,123,10001)==13500);
    assert(!model_chams_deadline(glow,124,10001));
    assert(!model_chams_deadline(glow,123,14000));
    assert(!model_chams_deadline(glow,123,9999));
    assert(!model_chams_deadline(ready,123,10001));
    std::string partial=glow;
    partial.replace(partial.find("applied 2"),9,"applied 1");
    assert(!model_chams_deadline(partial.c_str(),123,10001));
    std::string unhooked=glow;
    unhooked.replace(unhooked.find("hook ok"),7,"hook no");
    assert(!model_chams_deadline(unhooked.c_str(),123,10001));
    model_attempt_pid=123;
    model_chams_until=model_chams_deadline(glow,123,10001);
    assert(model_overlay_flags(7,123,10001)==(ESP_BOXES|ESP_SKELETON));
    assert(model_overlay_flags(ESP_CHAMS,123,10001)==0);
    assert(model_overlay_flags(ESP_CHAMS,123,13500)==0);
    assert(model_overlay_flags(ESP_CHAMS,124,10001)==0);
    assert(model_overlay_flags(7,124,18001)==(ESP_BOXES|ESP_SKELETON));
    model_tick(0,0,nullptr,nullptr);
    assert(!model_chams_until);

    char temp[]="/data/local/tmp/anodize-model-check-XXXXXX";
    assert(mkdtemp(temp)); model_dir=temp;
    // A stale root-created report temp file cannot remain read-only.
    int fd=open(model_path("anodize_vm.txt.tmp").c_str(),O_CREAT|O_WRONLY,0400);
    assert(fd>=0); close(fd);
    // The emulator shell owns this fixture: permit its open, then check final mode.
    assert(chmod(model_path("anodize_vm.txt.tmp").c_str(),0600)==0);
    assert(model_prepare());
    struct stat info{};
    assert(stat(model_path("anodize_vm.txt.tmp").c_str(),&info)==0);
    assert((info.st_mode&0777)==0660 && info.st_uid==getuid());
    fd=open(model_path("anodize_vm.cfg").c_str(),O_WRONLY|O_TRUNC);
    assert(fd>=0 && write(fd,"95 2 1\n",7)==7); close(fd);
    assert(model_prepare());
    char data[32]{}; fd=open(model_path("anodize_vm.cfg").c_str(),O_RDONLY);
    assert(fd>=0 && read(fd,data,sizeof data)==7 && strcmp(data,"95 2 1\n")==0); close(fd);
    assert(copy_glow(model_path("anodize_vm.cfg").c_str()));
    assert(stat(model_path("anodize_glow.bundle").c_str(),&info)==0 && info.st_size==7 && (info.st_mode&0777)==0644);
    assert(model_config(ESP_CHAMS));
    VisualConfig cfg{}; fd=open(model_path("anodize_visuals.cfg").c_str(),O_RDONLY);
    assert(fd>=0 && read(fd,&cfg,sizeof cfg)==sizeof cfg); close(fd);
    assert(cfg.magic==FRAME_MAGIC && cfg.flags==ESP_CHAMS && cfg.expires>elapsed_ms());
    assert(model_config(0));
    fd=open(model_path("anodize_visuals.cfg").c_str(),O_RDONLY);
    assert(fd>=0 && read(fd,&cfg,sizeof cfg)==sizeof cfg && cfg.flags==0); close(fd);
    for (const char* name:{"anodize_vm.txt","anodize_vm.txt.tmp","anodize_vm.cfg",
            "anodize_visuals.bin","anodize_visuals.bin.tmp","anodize_visuals.cfg","anodize_glow.bundle"})
        assert(unlink(model_path(name).c_str())==0);
    assert(rmdir(temp)==0);
    puts("Model bridge: isolated namespace, UID, report freshness, file access, config and Glow passed");
}
