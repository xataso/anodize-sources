#pragma once
#include "aim.hpp"

static aim::Config aim_config;
static aim::Lock aim_lock;
static int aim_fd=-1;
static addr_t aim_local;
static uint64_t aim_last;
static uint32_t aim_cycle = 1;
static void aim_report(const char* message) {
    static const char* previous=nullptr;
    static uint64_t last=0;
    uint64_t now=elapsed_ms();
    if (previous!=message && now-last>=1000) { puts(message); previous=message; last=now; }
}

static void aim_reset() {
    if (aim_lock.target) ++aim_cycle;
    aim_lock={}; aim_local=0; aim_last=0;
    if (aim_fd>=0) close(aim_fd);
    aim_fd=-1;
}

// 0.39.2 Photon custom-properties layout, bounded and exact-key matched.
// Returns HP 1..100, or -1 when the property cannot be read.
static int player_health(addr_t player) {
    addr_t photon=0, dictionary=0, entries=0;
    int count=0;
    if (!read_mem(player+0x160,photon) || !pointer(photon) ||
        !read_mem(photon+0x38,dictionary) || !pointer(dictionary) ||
        !read_mem(dictionary+0x20,count) || count<1 || count>128 ||
        !read_mem(dictionary+0x18,entries) || !pointer(entries)) return -1;
    // Cache only the entry index, never health or a value pointer. Revalidate
    // the live key on every hit so rehashing/reused objects cannot return stale HP.
    struct Slot { addr_t entries=0; int index=-1; };
    static Slot slots[128];
    Slot& slot=slots[(entries>>4)&127];
    auto health_entry=[&](int i,addr_t& value) {
        addr_t entry[2]{}; int length=0;
        uint16_t name[6]{};
        if (!read_mem(entries+0x28+0x18*i,entry) || !pointer(entry[0]) ||
            !read_mem(entry[0]+0x10,length) || length!=6 ||
            pread(mem_fd,name,sizeof name,entry[0]+0x14)!=sizeof name) return false;
        if (name[0]!='h' || name[1]!='e' || name[2]!='a' || name[3]!='l' || name[4]!='t' || name[5]!='h') return false;
        value=entry[1]; return true;
    };
    addr_t value=0; int health=0;
    if (slot.entries!=entries || slot.index<0 || slot.index>=count || !health_entry(slot.index,value)) {
        slot={entries,-1};
        for (int i=0;i<count;i++) if (health_entry(i,value)) { slot.index=i; break; }
        if (slot.index<0) return -1;
    }
    return (pointer(value) && read_mem(value+0x10,health) && health>0 && health<=100) ? health : -1;
}

static bool healthy(addr_t player) { return player_health(player)>0; }

static bool aim_visible(addr_t player) {
    addr_t occlusion=0; int state=0,hidden=1;
    return read_mem(player+0xB8,occlusion) && pointer(occlusion) &&
           read_mem(occlusion+0x34,state) && read_mem(occlusion+0x38,hidden) && state==2 && hidden!=1;
}

static void aim_tick(addr_t base, pid_t pid, uint64_t now) {
    if (!aim_config.enabled || !base || pid<=0) { aim_reset(); return; }
    addr_t pm=player_manager(base),local=0,controller=0,data=0,cam_transform=0;
    aim::Angles current{};
    uint8_t team=0;
    if (!pm || !read_mem(pm+PM_LOCAL,local) || !pointer(local) || !healthy(local) ||
        !read_mem(local+PLAYER_TEAM,team) || team<1 || team>2 ||
        !read_mem(local+0x80,controller) || !pointer(controller) ||
        !read_mem(controller+0x90,data) || !pointer(data) ||
        !read_mem(data+0x18,current) || !aim::valid(current) ||
        !read_mem(controller+0x80,cam_transform) || !pointer(cam_transform)) {
        aim_report("Аим: ожидаю живого игрока и данные прицела 0.39.2"); aim_reset(); return;
    }
    if (aim_local!=local) { aim_reset(); aim_local=local; }
    auto read=[](uint64_t at,void* out,size_t size) {
        return pointer(at) && pread(mem_fd,out,size,(off_t)at)==(ssize_t)size;
    };
    chams::Cache cache{}; chams::Pose camera{};
    if (!chams::read_pose(cam_transform,camera,cache,read)) {
        aim_report("Аим: положение камеры недоступно"); aim_reset(); return;
    }
    float matrix[16];
    if (!view_matrix(pm,matrix)) { aim_reset(); return; }
    addr_t list[MAX_BOXES]{};
    int count=players(pm,local,list);
    addr_t best=0; aim::Angles wanted{}; float score=aim_config.radius;
    for (int i=0;i<count;i++) {
        uint8_t enemy_team=0;
        if (!read_mem(list[i]+PLAYER_TEAM,enemy_team) || enemy_team<1 || enemy_team>2 ||
            enemy_team==team || !healthy(list[i]) || !aim_visible(list[i])) continue;
        Vec3 feet{}; chams::Pose pose[chams::BONE_COUNT]{};
        if (!player_pos(list[i],feet)) continue;
        int bone = aim::selected_bone(aim_config, list[i], aim_cycle);
        // Read the selected joints plus feet for stale-pose validation, not all 22.
        chams::read_rig(list[i],feet,pose,read,aim::bone_mask(bone) | (1u << 17) | (1u << 21));
        int joint = bone == aim::Head ? 0 : bone == aim::Neck ? 1 : bone == aim::Body ? 3 :
                    pose[15].valid ? 15 : 19;
        if (!pose[joint].valid) continue;
        ClipPoint projected=clip_point(pose[joint].position,matrix);
        if (!finite_clip(projected) || projected.w<NEAR_W) continue;
        Point2 screen=screen_point(projected);
        if (screen.x<0 || screen.x>1 || screen.y<0 || screen.y>1) continue;
        aim::Angles angles{};
        if (!aim::direction(camera.position,pose[joint].position,angles)) continue;
        float error=aim::distance(current,angles);
        if (!std::isfinite(error) || error>aim_config.radius) continue;
        if (list[i]==aim_lock.target) { best=list[i]; wanted=angles; break; }
        if (error<=score) { best=list[i]; wanted=angles; score=error; }
    }
    float dt=aim_last && now>=aim_last ? float(now-aim_last)*.001f : 0.f;
    aim_last=now;
    if (!best && aim_lock.target) ++aim_cycle;
    if (!aim_lock.choose(best,now) || dt<=0 || dt>.1f) {
        aim_report(best ? "Аим: захват цели" : "Аим: видимых целей в секторе нет"); return;
    }
    // Revalidate identity and health immediately before the two narrow writes.
    addr_t check_local=0,check_controller=0,check_data=0;
    if (!read_mem(pm+PM_LOCAL,check_local) || check_local!=local || !healthy(local) ||
        !healthy(best) || !aim_visible(best) || !read_mem(local+0x80,check_controller) ||
        check_controller!=controller || !read_mem(controller+0x90,check_data) || check_data!=data ||
        !read_mem(data+0x18,current) || !aim::valid(current) ||
        aim::distance(current,wanted)>aim_config.radius) { aim_reset(); return; }
    if (aim_fd<0) {
        char path[64]; snprintf(path,sizeof path,"/proc/%d/mem",pid);
        aim_fd=open(path,O_WRONLY);
        if (aim_fd<0) { puts("Аим: нет доступа на запись"); aim_config.enabled=false; return; }
    }
    aim::Angles next=aim::step(current,wanted,dt,aim_config.smooth_ms);
    if (next.pitch==current.pitch && next.yaw==current.yaw) return;
    if (pwrite(aim_fd,&next,sizeof next,data+0x18)!=sizeof next ||
        pwrite(aim_fd,&next,sizeof next,data+0x24)!=sizeof next) {
        puts("Аим: запись углов не удалась"); aim_reset();
    } else aim_report("Аим: плавное наведение");
}
