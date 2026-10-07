// Linux: c++ -std=c++17 tools/test_esp.cpp -o /tmp/test_esp && /tmp/test_esp
// Android: compile with the NDK clang++ for the device ABI, then adb push/run.
#include <unistd.h>
#include <cerrno>
static int write_limits[2]{}, limited_writes=0, write_index=0;
static int memory_reads=0;
static ssize_t test_pread(int fd, void* data, size_t size, off_t offset) {
    ++memory_reads;
    return pread(fd,data,size,offset);
}
static ssize_t test_pwrite(int fd, const void* data, size_t size, off_t offset) {
    if (write_index<limited_writes) {
        int limit=write_limits[write_index++];
        if (limit<0) { errno=EIO; return -1; }
        if (size>(size_t)limit) size=(size_t)limit;
    }
    ssize_t written=pwrite(fd,data,size,offset);
    // /proc/self/mem can change any fixture behind the optimizer's back.
    asm volatile("" ::: "memory");
    return written;
}
#define pwrite test_pwrite
#define pread test_pread
#define main esp_worker_main
#include "../app/src/main/cpp/esp.cpp"
#undef main
#undef pwrite
#undef pread
#include <cassert>
#include <initializer_list>

template <typename T>
static void put(unsigned char* object, size_t offset, T value) {
    memcpy(object + offset, &value, sizeof value);
}

int main() {
    mem_fd = open("/proc/self/mem", O_RDONLY);
    assert(mem_fd >= 0);

    unsigned char character[0x180]{}, photon[0x50]{}, properties[0x40]{}, entries[0x80]{};
    unsigned char key[0x30]{}, value[0x20]{}, occ[0x40]{};
    put(character,0x160,(addr_t)photon); put(photon,0x38,(addr_t)properties);
    put(properties,0x20,1); put(properties,0x18,(addr_t)entries);
    put(entries,0x28,(addr_t)key); put(entries,0x30,(addr_t)value);
    put(key,0x10,6); const uint16_t health_key[]={'h','e','a','l','t','h'};
    memcpy(key+0x14,health_key,sizeof health_key); put(value,0x10,100);
    assert(healthy((addr_t)character));
    // Health must stay fresh without rescanning all unrelated properties per tick.
    unsigned char many_entries[0x20+64*0x18]{}, other_key[0x30]{};
    put(other_key,0x10,3);
    for (int i=0;i<64;i++) put(many_entries,0x28+i*0x18,(addr_t)other_key);
    put(many_entries,0x28+63*0x18,(addr_t)key);
    put(many_entries,0x30+63*0x18,(addr_t)value);
    put(properties,0x18,(addr_t)many_entries); put(properties,0x20,64);
    assert(healthy((addr_t)character));
    memory_reads=0;
    for (int i=0;i<20;i++) assert(healthy((addr_t)character));
    assert(memory_reads<=20*10);
    printf("Repeated health checks: %.1f reads/check\n",memory_reads/20.f);
    put(value,0x10,0); assert(!healthy((addr_t)character));
    put(value,0x10,100);
    // Rehash/move, shorter count, recycled key address and entries replacement.
    put(many_entries,0x28+63*0x18,(addr_t)other_key);
    put(many_entries,0x28+5*0x18,(addr_t)key);
    put(many_entries,0x30+5*0x18,(addr_t)value);
    assert(healthy((addr_t)character));
    put(properties,0x20,6); assert(healthy((addr_t)character));
    unsigned char dead_value[0x20]{};
    put(many_entries,0x30+5*0x18,(addr_t)dead_value); assert(!healthy((addr_t)character));
    put(many_entries,0x30+5*0x18,(addr_t)value); assert(healthy((addr_t)character));
    put(key,0x14,uint16_t{'x'}); assert(!healthy((addr_t)character));
    put(key,0x14,uint16_t{'h'}); assert(healthy((addr_t)character));
    int health_fd=mem_fd; mem_fd=-1; assert(!healthy((addr_t)character)); mem_fd=health_fd;
    put(properties,0x18,(addr_t)entries); put(properties,0x20,1);
    assert(healthy((addr_t)character));
    put(value,0x10,0); assert(!healthy((addr_t)character));
    put(value,0x10,100); put(key,0x10,7); assert(!healthy((addr_t)character));
    put(key,0x10,6); put(properties,0x20,129); assert(!healthy((addr_t)character));
    put(character,0xB8,(addr_t)occ); put(occ,0x34,2); put(occ,0x38,0);
    assert(aim_visible((addr_t)character));
    put(occ,0x38,2); assert(aim_visible((addr_t)character)); // Visible state is not limited to zero.
    put(occ,0x38,1); assert(!aim_visible((addr_t)character));
    put(character,0xB8,addr_t{0}); assert(!aim_visible((addr_t)character));

    FILE* config=tmpfile(); assert(config);
    char config_path[64]; snprintf(config_path,sizeof config_path,"/proc/self/fd/%d",fileno(config));
    auto options=[&](const char* text,uint32_t expected_flags,bool expected_aim) {
        assert(ftruncate(fileno(config),0)==0); rewind(config); fputs(text,config); fflush(config);
        uint32_t flags=7; visual_options(config_path,flags);
        assert(flags==expected_flags && aim_config.enabled==expected_aim);
    };
    char settings[160];
    snprintf(settings,sizeof settings,"4 1 3 260 %llu",(unsigned long long)elapsed_ms()+2000);
    options(settings,4,true);
    snprintf(settings,sizeof settings,"4 1 nan 260 %llu",(unsigned long long)elapsed_ms()+2000);
    options(settings,4,false);
    options("4 1 3 260 0",0,false); options("garbage",0,false); options("3",3,false);
    options("3 garbage",0,false);
    snprintf(settings,sizeof settings,"4 1 3 260 %llu garbage",(unsigned long long)elapsed_ms()+2000);
    options(settings,0,false);
    snprintf(settings,sizeof settings,"0 0 3 260 %llu 0 1 1 70",(unsigned long long)elapsed_ms()+2000);
    options(settings,0,false);
    assert(aim_config.bone==aim::Head && aim_config.random && aim_config.spray && aim_config.spray_percent==70);
    snprintf(settings,sizeof settings,"4 1 3 260 %llu 9 0 1 70",(unsigned long long)elapsed_ms()+2000);
    options(settings,0,false); assert(!aim_config.spray);
    snprintf(settings,sizeof settings,"4 1 3 260 %llu 2 1",(unsigned long long)elapsed_ms()+2000);
    options(settings,0,false);
    snprintf(settings,sizeof settings,"4 1 3 260 %llu 2 0 1 nan",(unsigned long long)elapsed_ms()+2000);
    options(settings,0,false); assert(!aim_config.spray);
    snprintf(settings,sizeof settings,"4 1 3 260 %llu 2 0 1 70 trailing",(unsigned long long)elapsed_ms()+2000);
    options(settings,0,false);
    fclose(config); aim_reset();

    char maps[] =
        "10000000-20000000 r--p 00000000 00:00 1 /data/libunity.so\n"
        "30000000-30004000 r--p 00000000 00:00 1 /data/libunity.so\n"
        "30004000-31000000 r-xp 00004000 00:00 1 /data/libunity.so\n";
    FILE* map_file = fmemopen(maps, sizeof maps - 1, "r");
    assert(map_file && unity_base(map_file) == 0x30000000);
    fclose(map_file);

    unsigned char pm[0x100] = {}, list[0x40] = {}, items[0x100] = {};
    unsigned char local[0x180] = {}, enemy[0x180] = {};
    addr_t found[MAX_BOXES] = {};
    put(pm, PM_LIST, (addr_t)list);
    put(list, 0x10, (addr_t)items);
    put(list, 0x18, 1);
    put(items, 0x18, uint64_t{1});
    put(items, 0x20, (addr_t)enemy);
    assert(players((addr_t)pm, (addr_t)local, found) == 1);
    assert(found[0] == (addr_t)enemy); // A single enemy was previously lost in the array header.
    put(items, 0x20, (addr_t)local);
    assert(players((addr_t)pm, (addr_t)local, found) == 0);
    put(list, 0x18, 2);
    assert(players((addr_t)pm, (addr_t)local, found) == -1); // Count exceeds capacity.

    memset(list, 0, sizeof list);
    put(list, 0x18, (addr_t)items);
    put(list, 0x20, 1);
    put(items, 0x30, (addr_t)enemy);
    assert(players((addr_t)pm, (addr_t)local, found) == 1);
    assert(found[0] == (addr_t)enemy); // Keep the existing dictionary layout working.

    unsigned char root[0x100] = {}, statics[0x30] = {};
    unsigned char camera[0x40] = {}, component[0x30] = {}, native_camera[0x140] = {};
    unsigned char movement[0x100] = {}, transform[0x80] = {};
    addr_t root_pointer = (addr_t)root;
    addr_t base = (addr_t)&root_pointer - PLAYER_MANAGER;
    put(root, 0x90, (addr_t)statics);
    put(statics, 0x10, (addr_t)pm);
    put(pm, PM_LOCAL, (addr_t)local);
    put(local, PLAYER_CAMERA, (addr_t)camera);
    put(camera, 0x20, (addr_t)component);
    put(component, 0x10, (addr_t)native_camera);
    const float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0};
    memcpy(native_camera + CAMERA_MATRIX, matrix, sizeof matrix);
    put(local, PLAYER_TEAM, uint8_t{1});
    put(enemy, PLAYER_TEAM, uint8_t{2});
    put(enemy, PLAYER_MOVEMENT, (addr_t)movement);
    put(movement, MOVEMENT_TRANSFORM, (addr_t)transform);
    put(transform, TRANSFORM_POSITION, Vec3{0, 0, 10});
    const char* status = "";
    Frame frame = make_frame(base, status);
    assert(frame.magic == FRAME_MAGIC && frame.count == 1);
    assert(strcmp(status, "ESP: boxes active") == 0);
    assert(fabsf(frame.players[0].box.top - .4165f) < .0001f);
    assert(fabsf(frame.players[0].box.bottom - .5f) < .0001f);
    // A player without a readable rig still gets a current-position volume.
    Frame fallback = make_frame(base,status,ESP_CHAMS);
    assert(fallback.count==1 && fallback.players[0].part_count==6);
    assert((fallback.features&ESP_CHAMS) && fallback.players[0].segment_count==0);
    // Exercise the actual routing used by the worker: chams alone must produce
    // geometry without a payload, and recover when its success lease expires.
    const pid_t test_pid=getpid();
    model_attempt_pid=test_pid; model_chams_until=0;
    fallback=make_frame(base,status,model_overlay_flags(ESP_CHAMS,test_pid,100));
    assert(fallback.players[0].part_count==6);
    model_chams_until=200;
    frame=make_frame(base,status,model_overlay_flags(ESP_CHAMS|ESP_BOXES,test_pid,100));
    assert(frame.count==1 && frame.players[0].part_count==0);
    fallback=make_frame(base,status,model_overlay_flags(ESP_CHAMS,test_pid,200));
    assert(fallback.players[0].part_count==6);
    model_chams_until=0;

    // A readable rig with just one part in front of the camera must keep that
    // part, not switch to the standing fallback because two parts were clipped.
    unsigned char view[0x80]{}, rig[0xd0]{}, managed[3][0x20]{}, native[3][0x40]{}, hierarchy[0x30]{};
    chams::Transform transforms[16]{};
    int parents[16]; for (int& parent:parents) parent=-1;
    put(enemy,0x48,(addr_t)view); put(view,0x48,(addr_t)rig);
    put(hierarchy,0x18,(addr_t)transforms); put(hierarchy,0x20,(addr_t)parents);
    const int bones[]={0,1,5};
    const Vec3 locations[]={{0,0,.2f},{0,-.8f,-.2f},{-3,-.8f,-.2f}};
    for (int i=0;i<3;i++) {
        put(rig,chams::BONE_OFFSETS[bones[i]],(addr_t)managed[i]);
        put(managed[i],0x10,(addr_t)native[i]);
        put(native[i],0x28,(addr_t)hierarchy); put(native[i],0x30,i);
        transforms[i]={locations[i],0,{0,0,0,1},{1,1,1},0};
    }
    put(transform,TRANSFORM_POSITION,Vec3{0,-.8f,.2f});
    Frame closeup=make_frame(base,status,ESP_CHAMS);
    assert(closeup.count==1 && closeup.players[0].part_count==1);
    ChamsPart head{};
    assert(chams::part(chams::SHAPES[0],{locations[0],{0,0,0,1},{1,1,1},true},matrix,head));
    assert(memcmp(&closeup.players[0].parts[0],&head,sizeof head)==0);

    // A small projected model still has readable bones; distance alone must
    // never replace them with a single capsule.
    put(transform,TRANSFORM_POSITION,Vec3{0,0,100});
    transforms[0].position={0,1.6f,100};
    transforms[1].position={0,1.45f,100};
    transforms[2].position={-.2f,1.3f,100};
    Frame distant=make_frame(base,status,ESP_CHAMS);
    assert(distant.count==1 && distant.players[0].box.bottom-distant.players[0].box.top<.02f);
    assert(distant.players[0].part_count==3);
    VisualRigCache visual_cache;
    memory_reads=0;
    distant=make_frame(base,status,ESP_CHAMS,&visual_cache);
    int fresh_reads=memory_reads;
    assert(distant.players[0].part_count==3);
    float old_x=distant.players[0].parts[0].points[0].x;
    // Move only the root: the next projected frame must follow immediately,
    // without re-reading bones or waiting for the 32 ms pose interval.
    put(transform,TRANSFORM_POSITION,Vec3{.25f,0,100});
    visual_cache.rigs[0].sampled=elapsed_ms();
    memory_reads=0;
    Frame moved=make_frame(base,status,ESP_CHAMS,&visual_cache);
    int cached_reads=memory_reads;
    assert(cached_reads<fresh_reads && moved.players[0].part_count==3);
    assert(moved.players[0].parts[0].points[0].x>old_x);
    assert(chams::part(chams::SHAPES[0],{{.25f,1.6f,100},{0,0,0,1},{1,1,1},true},matrix,head));
    assert(moved.players[0].parts[0].count==head.count);
    assert(memcmp(moved.players[0].parts[0].points,head.points,head.count*sizeof(Point2))==0);
    // Camera movement is also projected immediately from the cached pose.
    float turned[16]; memcpy(turned,matrix,sizeof turned); turned[12]=-.5f;
    memcpy(native_camera+CAMERA_MATRIX,turned,sizeof turned);
    visual_cache.rigs[0].sampled=elapsed_ms();
    Frame camera_moved=make_frame(base,status,ESP_CHAMS,&visual_cache);
    assert(camera_moved.players[0].parts[0].points[0].x<moved.players[0].parts[0].points[0].x);
    memcpy(native_camera+CAMERA_MATRIX,matrix,sizeof matrix);
    // Expired poses and teleports must refresh, not keep translating old limbs.
    transforms[0].position={.25f,1.1f,100};
    visual_cache.rigs[0].sampled=0;
    moved=make_frame(base,status,ESP_CHAMS,&visual_cache);
    assert(chams::part(chams::SHAPES[0],{transforms[0].position,{0,0,0,1},{1,1,1},true},matrix,head));
    assert(moved.players[0].parts[0].count==head.count);
    assert(memcmp(moved.players[0].parts[0].points,head.points,head.count*sizeof(Point2))==0);
    put(transform,TRANSFORM_POSITION,Vec3{3,0,100});
    for (int i=0;i<3;i++) transforms[i].position.x=3;
    visual_cache.rigs[0].sampled=elapsed_ms();
    moved=make_frame(base,status,ESP_CHAMS,&visual_cache);
    assert(chams::part(chams::SHAPES[0],{transforms[0].position,{0,0,0,1},{1,1,1},true},matrix,head));
    assert(moved.players[0].parts[0].count==head.count);
    assert(memcmp(moved.players[0].parts[0].points,head.points,head.count*sizeof(Point2))==0);
    printf("Visual reads: fresh=%d cached=%d; distant bones, root/camera motion, expiry and teleport passed\n",
           fresh_reads,cached_reads);

    // Exercise the real aim worker, including acquisition and both writes.
    // Only the chest is animated/readable; missing limbs must not block aiming.
    unsigned char controller[0xa0]{}, aim_data[0x40]{};
    put(local,0x160,(addr_t)photon); put(enemy,0x160,(addr_t)photon);
    put(properties,0x20,1); put(value,0x10,100);
    put(enemy,0xB8,(addr_t)occ); put(occ,0x34,2); put(occ,0x38,2);
    put(local,0x80,(addr_t)controller); put(controller,0x90,(addr_t)aim_data);
    put(controller,0x80,(addr_t)managed[1]);
    memset(rig,0,sizeof rig); put(rig,0x30,(addr_t)managed[0]);
    transforms[0].position={.2f,1.f,10.f}; transforms[1].position={0,1.f,0};
    put(transform,TRANSFORM_POSITION,Vec3{0,0,10});
    put(aim_data,0x20,123.f); put(aim_data,0x2c,456.f);
    aim_reset(); aim_config={true,3,260};
    uint64_t aim_now=elapsed_ms();
    for (int i=0;i<12;i++) aim_tick(base,getpid(),aim_now+16*i);
    aim::Angles current{},target{};
    memcpy(&current,aim_data+0x18,sizeof current); memcpy(&target,aim_data+0x24,sizeof target);
    assert(current.yaw>0 && current.yaw<2 && current.pitch==0);
    assert(memcmp(&current,&target,sizeof current)==0);
    float guard=0; memcpy(&guard,aim_data+0x20,4); assert(guard==123.f);
    memcpy(&guard,aim_data+0x2c,4); assert(guard==456.f);
    unsigned char saved[sizeof aim_data]; memcpy(saved,aim_data,sizeof saved);
    put(occ,0x38,1); aim_tick(base,getpid(),aim_now+192);
    assert(memcmp(saved,aim_data,sizeof saved)==0 && aim_lock.target==0);
    put(occ,0x38,2); put(value,0x10,0); aim_tick(base,getpid(),aim_now+208);
    assert(memcmp(saved,aim_data,sizeof saved)==0 && aim_fd==-1);
    put(value,0x10,100); aim_config.enabled=false; aim_tick(base,getpid(),aim_now+224);
    assert(memcmp(saved,aim_data,sizeof saved)==0 && aim_fd==-1);
    aim_reset();
    // Every mode must use its selected bone, even with no chest/other limbs.
    const int joints[]={0,1,3,15};
    for (int mode=aim::Head; mode<=aim::Leg; mode++) {
        aim_config={true,3,260}; aim_config.bone=mode;
        memset(rig,0,sizeof rig); put(rig,chams::BONE_OFFSETS[joints[mode]],(addr_t)managed[0]);
        memset(aim_data,0,sizeof aim_data);
        for (int i=0;i<12;i++) aim_tick(base,getpid(),aim_now+1000+16*i);
        memcpy(&current,aim_data+0x18,sizeof current);
        assert(current.yaw>0 && aim_lock.target==(addr_t)enemy);
        aim_reset();
    }
    // Right leg is supported when the left leg was culled.
    memset(rig,0,sizeof rig); put(rig,chams::BONE_OFFSETS[19],(addr_t)managed[0]);
    memset(aim_data,0,sizeof aim_data);
    for (int i=0;i<12;i++) aim_tick(base,getpid(),aim_now+2000+16*i);
    memcpy(&current,aim_data+0x18,sizeof current); assert(current.yaw>0);
    aim_reset();
    // Independently enabled spray: no repeated scaling, restore on disable/switch.
    unsigned char weapon_root[0xb0]{}, weapon1[0x250]{}, weapon2[0x250]{}, weapon_props[0x20]{}, recoil[0x40]{};
    put(local,0x88,(addr_t)weapon_root); put(weapon_root,0xA0,(addr_t)weapon1);
    put(weapon_props,0x18,44);
    for (auto* w : {weapon1,weapon2}) {
        put(w,0,(addr_t)weapon_props); put(w,0xA8,(addr_t)weapon_props); put(w,0x160,(addr_t)recoil);
        put(w,0x240,1.f); put(w,0x244,2.f);
    }
    auto multiplier=[](unsigned char* w,int i) { float f; memcpy(&f,w+0x240+4*i,4); return f; };
    aim_config.enabled=false; aim_config.spray=true; aim_config.spray_percent=50;
    for (int i=0;i<10;i++) spray_tick(base,getpid());
    assert(multiplier(weapon1,0)==.5f && multiplier(weapon1,1)==1.f && aim_fd==-1);
    memory_reads=0; spray_tick(base,getpid());
    assert(memory_reads<=32); // No second validation pass when neither value changes.
    aim_config.spray_percent=75; spray_tick(base,getpid());
    // ARM64 may fuse 1 - percent * .01, differing by one ULP from x86.
    assert(fabsf(multiplier(weapon1,0)-.25f)<1e-6f && fabsf(multiplier(weapon1,1)-.5f)<1e-6f);
    put(weapon_root,0xA0,(addr_t)weapon2); spray_tick(base,getpid());
    assert(multiplier(weapon1,0)==1.f && multiplier(weapon1,1)==2.f);
    assert(fabsf(multiplier(weapon2,0)-.25f)<1e-6f);
    // Preserve game-owned changes while restoring the untouched slot.
    put(weapon2,0x240,3.f); aim_config.spray=false; spray_tick(base,getpid());
    assert(multiplier(weapon2,0)==3.f && multiplier(weapon2,1)==2.f && spray_fd==-1);
    aim_config.spray=true; spray_tick(base,getpid());
    put(value,0x10,0); spray_tick(base,getpid());
    assert(multiplier(weapon2,0)==3.f && multiplier(weapon2,1)==2.f && spray_fd==-1);
    put(value,0x10,100); put(weapon2,0x244,NAN); spray_tick(base,getpid());
    assert(multiplier(weapon2,0)==3.f && spray_fd==-1);
    // Failed strength changes must retain the last successful write for retry.
    put(weapon2,0x240,1.f); put(weapon2,0x244,2.f);
    aim_config.spray_percent=50; spray_tick(base,getpid());
    assert(multiplier(weapon2,0)==.5f && multiplier(weapon2,1)==1.f);
    close(spray_fd); spray_fd=open("/proc/self/mem",O_RDONLY); assert(spray_fd>=0);
    aim_config.spray_percent=75; spray_tick(base,getpid());
    assert(spray_state.weapon==(addr_t)weapon2 && spray_state.changed[0]);
    assert(multiplier(weapon2,0)==.5f && multiplier(weapon2,1)==1.f);
    close(spray_fd); spray_fd=open("/proc/self/mem",O_WRONLY); assert(spray_fd>=0);
    aim_config.spray=false; spray_tick(base,getpid());
    assert(multiplier(weapon2,0)==1.f && multiplier(weapon2,1)==2.f && spray_fd==-1);
    // A temporary read failure must not discard pending restoration either.
    aim_config.spray=true; spray_tick(base,getpid());
    int readable_fd=mem_fd; mem_fd=-1;
    assert(!spray_restore() && spray_state.weapon==(addr_t)weapon2);
    mem_fd=readable_fd; assert(spray_restore());
    assert(multiplier(weapon2,0)==1.f && multiplier(weapon2,1)==2.f);
    // Real short writes followed by an I/O failure keep exact bytes for retry.
    aim_config.spray_percent=33.3f;
    write_limits[0]=2; write_limits[1]=-1; write_index=0; limited_writes=2;
    spray_tick(base,getpid());
    assert(spray_state.changed[0] && memcmp(weapon2+0x240,&spray_state.applied[0],4)==0);
    assert(spray_restore());
    assert(multiplier(weapon2,0)==1.f && multiplier(weapon2,1)==2.f);
    spray_tick(base,getpid());
    write_limits[0]=2; write_index=0; limited_writes=1;
    assert(!spray_restore() && spray_state.changed[0]);
    assert(memcmp(weapon2+0x240,&spray_state.applied[0],4)==0 && spray_restore());
    assert(multiplier(weapon2,0)==1.f && multiplier(weapon2,1)==2.f);
    aim_config={}; spray_restore();
    put(enemy,0x48,addr_t{0});
    put(transform,TRANSFORM_POSITION,Vec3{0,0,10});

    // Pixel width must remain proportional to pixel height on every aspect ratio.
    for (float aspect : {16.f/9.f, 20.f/9.f, 9.f/16.f}) {
        float camera_matrix[16];
        memcpy(camera_matrix, matrix, sizeof matrix);
        camera_matrix[0] = 1.f/aspect;
        Box box;
        assert(standing_box(Vec3{0,0,10},camera_matrix,box));
        float pixel_ratio = (box.right-box.left)*aspect/(box.bottom-box.top);
        assert(fabsf(pixel_ratio - .72f/1.67f) < .0001f);
        assert(!standing_box(Vec3{0,0,-10},camera_matrix,box));
        assert(!standing_box(Vec3{100,0,10},camera_matrix,box));
        camera_matrix[0] = NAN;
        assert(!standing_box(Vec3{0,0,10},camera_matrix,box));
    }

    put(transform, TRANSFORM_POSITION, Vec3{0, 0, -10});
    assert(make_frame(base, status).count == 0); // Behind the camera.
    memset(native_camera + CAMERA_MATRIX, 0, sizeof matrix);
    assert(make_frame(base, status).count == 0);
    assert(strcmp(status, "ESP: camera matrix unavailable") == 0);

    char output[128], stop[128];
    snprintf(output, sizeof output, "esp-test-%d.bin", getpid());
    snprintf(stop, sizeof stop, "esp-test-%d.stop", getpid());
    assert(publish(output, frame));
    struct stat info{};
    assert(stat(output, &info) == 0 && info.st_size == FRAME_HEADER + sizeof(EspPlayer));
    // Empty, delayed, or broken model data must not replace the box snapshot.
    Frame boxes = frame, models{};
    models.magic = FRAME_MAGIC;
    models.pid = getpid();
    models.timestamp = elapsed_ms();
    assert(publish(output, models));
    Frame decoded{};
    assert(visual_frame(getpid(), decoded, output) && decoded.count == 0);
    assert(boxes.count == 1 && boxes.players[0].box.top == frame.players[0].box.top);
    models = boxes;
    models.pid = getpid();
    models.timestamp = elapsed_ms();
    models.features = ESP_SKELETON;
    models.players[0].segment_count = 1;
    models.players[0].segments[0] = {.4f, .3f, .5f, .7f};
    assert(publish(output, models) && visual_frame(getpid(), decoded, output));
    assert(decoded.count == 1 && decoded.players[0].segment_count == 1);
    assert(!visual_frame(getpid() + 1, decoded, output));
    models.timestamp = elapsed_ms() - 251;
    assert(publish(output, models) && !visual_frame(getpid(), decoded, output));
    models.timestamp = elapsed_ms();
    models.players[0].segments[0].x1 = NAN;
    assert(publish(output, models) && !visual_frame(getpid(), decoded, output));
    assert(decoded.players[0].segments[0].x1 == .4f);
    models.players[0].segments[0].x1 = 5.f;
    assert(publish(output, models) && !visual_frame(getpid(), decoded, output));
    char model_output[160];
    snprintf(model_output, sizeof model_output, "%s.models", output);
    assert(publish(model_output, boxes));
    int fd = open(stop, O_CREAT | O_WRONLY, 0600);
    assert(fd >= 0);
    close(fd);
    char program[] = "esp", package[] = "esp.test.absent";
    char* args[] = {program, package, output, stop};
    alarm(5);
    assert(esp_worker_main(4, args) == 0); // A stop during su startup must survive.
    alarm(0);
    assert(access(output, F_OK) != 0 && access(stop, F_OK) != 0);
    assert(access(model_output, F_OK) != 0);
    // Run the production loop without a game: one clear frame is sufficient;
    // repeated empty publications used to wake the Android UI indefinitely.
    char worker_config[160]; snprintf(worker_config,sizeof worker_config,"%s.cfg",output);
    fd=open(worker_config,O_CREAT|O_WRONLY|O_TRUNC,0600);
    assert(fd>=0 && write(fd,"1\n",2)==2); close(fd);
    pid_t worker=fork(); assert(worker>=0);
    if (!worker) { alarm(5); _exit(esp_worker_main(4,args)); }
    bool published=false;
    for (int i=0;i<20;i++) {
        if (stat(output,&info)==0) { published=true; break; }
        usleep(50000);
    }
    assert(published && info.st_size==FRAME_HEADER);
    struct stat unchanged{};
    usleep(600000);
    assert(stat(output,&unchanged)==0);
    assert(info.st_mtim.tv_sec==unchanged.st_mtim.tv_sec &&
           info.st_mtim.tv_nsec==unchanged.st_mtim.tv_nsec);
    fd=open(stop,O_CREAT|O_WRONLY,0600); assert(fd>=0); close(fd);
    int worker_status=0;
    assert(waitpid(worker,&worker_status,0)==worker && WIFEXITED(worker_status) && WEXITSTATUS(worker_status)==0);
    assert(unlink(worker_config)==0);
    puts("Idle visual worker: one empty frame, no repeated publications");
    puts("ESP regression checks passed");
}
