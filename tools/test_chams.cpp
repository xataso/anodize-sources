// Portable: zig c++ -std=c++17 tools/test_chams.cpp -o build/test_chams.exe
// Run: build/test_chams.exe build/chams-fixture.bin
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../app/src/main/cpp/chams_geometry.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>
#include <chrono>

using namespace chams;
static constexpr uint64_t PLAYER=0x11000, VIEW=0x12000, RIG=0x13000;
static constexpr uint64_t MANAGED=0x20000, NATIVE=0x30000, HIERARCHY=0x40000;
static constexpr uint64_t MATRICES=0x50000, PARENTS=0x60000;
static constexpr Quat IDENTITY{0,0,0,1};
static constexpr Vec3 ONE{1,1,1};
static constexpr float S=.7071067812f;
struct Memory {
    std::vector<unsigned char> bytes=std::vector<unsigned char>(0x70000);
    mutable int matrix_reads=0, total_reads=0;
    bool reject_batches=false;
    uint64_t fail_at=0;
    template<class T> void put(uint64_t at,T value) {
        assert(at+sizeof value<=bytes.size());
        std::memcpy(bytes.data()+at,&value,sizeof value);
    }
    bool operator()(uint64_t at,void* out,size_t size) const {
        total_reads++;
        if (at<0x10000 || at>=bytes.size() || size>bytes.size()-at || at==fail_at) return false;
        if (reject_batches && at>=MATRICES && size>48) return false;
        if (at>=MATRICES && at<PARENTS) matrix_reads++;
        std::memcpy(out,bytes.data()+at,size); return true;
    }
    void bone(int index,Transform transform,int parent) {
        put(MANAGED+index*0x100+0x10,NATIVE+index*0x100);
        put(NATIVE+index*0x100+0x28,HIERARCHY);
        put(NATIVE+index*0x100+0x30,index);
        put(MATRICES+index*48,transform); put(PARENTS+index*4,parent);
    }
    Memory() { put(HIERARCHY+0x18,MATRICES); put(HIERARCHY+0x20,PARENTS); }
};
static bool near(float a,float b) { return std::fabs(a-b)<.0001f; }
static void same(Vec3 a,Vec3 b) { assert(near(a.x,b.x)&&near(a.y,b.y)&&near(a.z,b.z)); }
static void camera(float (&m)[16],float aspect=2.f) {
    std::memset(m,0,sizeof m); m[0]=1/aspect; m[5]=1; m[10]=1; m[11]=1;
}
static void pose_checks() {
    Memory mem;
    mem.bone(0,{{10,20,30},0,{0,0,S,S},{2,2,2},0},-1);
    mem.bone(1,{{1,0,0},0,{0,S,0,S},ONE,0},0);
    Cache cache{}; Pose pose{};
    assert(read_pose(MANAGED+0x100,pose,cache,mem));
    same(pose.position,{10,22,30}); same(pose.scale,{2,2,2});
    same(add(pose.position,rotate(pose.rotation,mul(pose.scale,{1,0,0}))),{10,22,28});
    assert(mem.matrix_reads==1);
    assert(read_pose(MANAGED,pose,cache,mem) && mem.matrix_reads==1);
    mem.reject_batches=true; cache={};
    assert(read_pose(MANAGED+0x100,pose,cache,mem)); same(pose.position,{10,22,30});
    mem.reject_batches=false;
    // A fresh frame must not reuse yesterday's transform snapshot.
    mem.bone(0,{{7,8,9},0,IDENTITY,ONE,0},-1);
    cache={}; assert(read_pose(MANAGED,pose,cache,mem)); same(pose.position,{7,8,9});

    auto rejected=[&]() { cache={}; assert(!read_pose(MANAGED,pose,cache,mem)&&!pose.valid); };
    mem.put(NATIVE+0x30,-1); rejected();
    mem.put(NATIVE+0x30,100001); rejected(); mem.put(NATIVE+0x30,0);
    mem.put(MANAGED+0x10,uint64_t{0}); rejected(); mem.put(MANAGED+0x10,NATIVE);
    mem.fail_at=PARENTS; rejected(); mem.fail_at=0;
    mem.put(PARENTS,0); rejected(); // Cycle: bounded, even when cached.
    mem.put(PARENTS,-2); rejected(); mem.put(PARENTS,-1);
    mem.bone(0,{{0,0,0},0,{0,0,0,0},ONE,0},-1); rejected();
    mem.bone(0,{{std::numeric_limits<float>::quiet_NaN(),0,0},0,IDENTITY,ONE,0},-1); rejected();
    mem.bone(0,{{0,0,0},0,IDENTITY,{0,1,1},0},-1); rejected();
    mem.put(HIERARCHY+0x18,uint64_t{0xffffffffffffffff}); rejected();
}
static void rig_checks(Pose (&pose)[BONE_COUNT]) {
    Memory mem;
    mem.put(PLAYER+0x48,VIEW); mem.put(VIEW+0x48,RIG);
    const Vec3 positions[BONE_COUNT]={{0,1.6f,0},{0,1.5f,0},{0,0,0},
        {0,1.13f,0},{0,1.27f,0},{-.17f,1.47f,0},{-.37f,1.47f,0},{-.67f,1.47f,0},
        {-.97f,1.47f,0},{.17f,1.47f,0},{.67f,1.47f,0},{.37f,1.47f,0},{.97f,1.47f,0},
        {0,.99f,0},{-.11f,.93f,0},{-.11f,.49f,0},{0,0,0},{-.11f,.08f,0},
        {.11f,.93f,0},{.11f,.49f,0},{0,0,0},{.11f,.08f,0}};
    mem.bone(22,{{0,0,6},0,IDENTITY,ONE,0},-1);
    for (int i=0;i<BONE_COUNT;i++) if (BONE_OFFSETS[i]>=0) {
        Quat q=i==14||i==15 ? Quat{0,0,S,S} : i==18||i==19 ? Quat{0,0,-S,S} : IDENTITY;
        mem.bone(i,{positions[i],0,q,ONE,0},22);
        mem.put(RIG+BONE_OFFSETS[i],MANAGED+i*0x100);
    }
    assert(read_rig(PLAYER,{0,0,6},pose,mem)==21 && !pose[2].valid);
    assert(mem.matrix_reads==2); // Two pages replace 22 separate transform reads.
    assert(mem.total_reads==50); // Previous reader needed 110 reads on this rig.
    std::printf("Rig read calls: %d (previous: 110), matrix batches: %d\n",mem.total_reads,mem.matrix_reads);
    same(pose[0].position,{0,1.6f,6});
    Pose invalid[BONE_COUNT]{};
    assert(read_rig(PLAYER,{1,0,6},invalid,mem)==0); // Culled animation left at the previous location.
    assert(read_rig(PLAYER,{0,0,-6},invalid,mem)==0);
    mem.put(VIEW+0x48,uint64_t{0});
    assert(read_rig(PLAYER,{0,0,6},invalid,mem)==0);
    for (auto& p:invalid) assert(!p.valid);
}
static void valid_parts(const EspPlayer& output) {
    for (uint32_t j=0;j<output.part_count;j++) {
        const auto& p=output.parts[j];
        assert(p.count>=3&&p.count<=MAX_CHAMS_POINTS);
        float area=0;
        for (uint32_t i=0;i<p.count;i++) {
            auto a=p.points[i],b=p.points[(i+1)%p.count];
            assert(std::isfinite(a.x)&&std::isfinite(a.y)&&std::fabs(a.x)<=4&&std::fabs(a.y)<=4);
            area+=a.x*b.y-a.y*b.x;
        }
        assert(area>0); // Same winding: Android fills overlapping parts once.
    }
}
static void close_camera_checks() {
    float matrix[16]; camera(matrix);
    Box bounds{};
    assert(standing_box({0,-.8f,.2f},matrix,bounds));
    assert(bounds.top<0 && bounds.bottom>1); // A large visible box used to disappear.
    matrix[5]=.5f; matrix[9]=-.8660254f; matrix[7]=.8660254f; matrix[11]=.5f;
    assert(standing_box({0,-1,.5f},matrix,bounds)); // Feet behind, head in front.
    camera(matrix);
    Segment s{};
    assert(project_segment({0,0,-1},{.2f,.2f,1},matrix,s));
    assert(near(s.x2,.55f) && near(s.y2,.4f));
    assert(!project_segment({0,0,-2},{1,1,-1},matrix,s));
    assert(!project_segment({100,0,1},{101,1,1},matrix,s));
    assert(project_segment({-100,0,1},{100,0,1},matrix,s));
    assert(near(s.x1,-1) && near(s.x2,2));
    matrix[0]=NAN;
    assert(!project_segment({0,0,1},{1,1,1},matrix,s));
    assert(!standing_box({0,0,1},matrix,bounds));
    camera(matrix);
    int visible=0;
    auto started=std::chrono::steady_clock::now();
    for (const auto& shape:SHAPES) for (int z=-10;z<=30;z++) for (int x=-3;x<=3;x++) {
        Pose pose{{x*.25f,-.1f,z*.02f},{0,0,S,S},ONE,true};
        EspPlayer out{};
        if (chams::part(shape,pose,matrix,out.parts[0])) {
            out.part_count=1; valid_parts(out); visible++;
            for (uint32_t i=0;i<out.parts[0].count;i++) {
                const auto p=out.parts[0].points[i];
                assert(p.x>=-1.0001f && p.x<=2.0001f && p.y>=-1.0001f && p.y<=2.0001f);
            }
        }
    }
    assert(visible>1000);
    double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
    std::printf("Close-camera sweep: %d visible parts in %.2f ms (host CPU, not device FPS)\n",visible,ms);
}
static void geometry_checks(const Pose (&pose)[BONE_COUNT],Frame& fixture) {
    float matrix[16]; camera(matrix);
    EspPlayer chams_only{},skeleton_only{},disabled{};
    build(pose,matrix,ESP_CHAMS,chams_only); valid_parts(chams_only);
    assert(chams_only.part_count==19&&chams_only.segment_count==0);
    build(pose,matrix,ESP_SKELETON,skeleton_only);
    assert(skeleton_only.part_count==0&&skeleton_only.segment_count==18);
    build(pose,matrix,0,disabled); assert(disabled.part_count==0&&disabled.segment_count==0);
    EspPlayer fallback{};
    chams::fallback({0,0,6},matrix,fallback);
    assert(fallback.part_count==6&&fallback.segment_count==0); valid_parts(fallback);
    float old_x=fallback.parts[0].points[0].x;
    fallback={}; chams::fallback({2,0,6},matrix,fallback);
    assert(fallback.part_count==6&&fallback.parts[0].points[0].x>old_x);
    for (float distance:{6.f,50.f,100.f,300.f}) {
        fallback={}; chams::fallback({0,0,distance},matrix,fallback);
        assert(fallback.part_count==6); valid_parts(fallback);
        // Every neutral body part retains an area, including at long range.
        for (uint32_t i=0;i<fallback.part_count;i++) assert(fallback.parts[i].count>=4);
    }
    fallback={}; chams::fallback({0,0,-6},matrix,fallback); assert(fallback.part_count==0);
    Shape box{0,0,{0,0,0},{1,2,.2f},0};
    Pose p{{0,0,6},IDENTITY,ONE,true}; ChamsPart part{};
    for (float aspect:{16.f/9,20.f/9,9.f/16}) {
        camera(matrix,aspect); assert(chams::part(box,p,matrix,part));
        float width=part.points[1].x-part.points[0].x, height=part.points[2].y-part.points[1].y;
        assert(near(width*aspect/height,.5f));
    }
    camera(matrix);
    p.rotation={0,0,S,S}; assert(chams::part(box,p,matrix,part));
    assert(near((part.points[1].x-part.points[0].x)*2/(part.points[2].y-part.points[1].y),2));
    p.position.z=-6; assert(!chams::part(box,p,matrix,part));
    p.position={0,0,.01f}; assert(chams::part(box,p,matrix,part));
    p.valid=false; assert(!chams::part(box,p,matrix,part));
    fixture.magic=FRAME_MAGIC; fixture.count=2; fixture.timestamp=1000; fixture.pid=42; fixture.features=7;
    assert(standing_box({0,0,6},matrix,fixture.players[0].box));
    build(pose,matrix,ESP_CHAMS|ESP_SKELETON,fixture.players[0]);
    Pose crouching[BONE_COUNT]; std::memcpy(crouching,pose,sizeof crouching);
    for (auto& bone:crouching) { bone.position.x+=1.5f; bone.position.y*=.65f; }
    // Rotate a forearm independently; all projected points should remain valid.
    crouching[10].rotation={0,0,S,S};
    assert(standing_box({1.5f,0,6},matrix,fixture.players[1].box));
    build(crouching,matrix,ESP_CHAMS|ESP_SKELETON,fixture.players[1]); valid_parts(fixture.players[1]);
    assert(fixture.players[1].part_count==19);
}
int main(int argc,char** argv) {
    pose_checks();
    Pose pose[BONE_COUNT]{}; rig_checks(pose);
    Frame fixture{}; geometry_checks(pose,fixture);
    close_camera_checks();
    if (argc==2) {
        FILE* f=std::fopen(argv[1],"wb"); assert(f);
        size_t size=FRAME_HEADER+fixture.count*sizeof(EspPlayer);
        assert(std::fwrite(&fixture,1,size,f)==size); assert(std::fclose(f)==0);
    }
    std::puts("Chams checks passed: transform hierarchy, cache, invalid memory, rig, projection, flags, ESP3 fixture");
}
