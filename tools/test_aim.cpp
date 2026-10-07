#include "../app/src/main/cpp/aim.hpp"
#include <cassert>
#include <cstdio>
#include <limits>
#include <initializer_list>

int main() {
    using namespace aim;
    Config config;
    assert(config.bone == Body && !config.random && !config.spray);
    unsigned seen = 0;
    config.random = true;
    for (uint32_t cycle = 1; cycle <= 100; cycle++) {
        int bone = selected_bone(config, 123, cycle);
        assert(bone >= Head && bone <= Leg);
        assert(selected_bone(config, 123, cycle) == bone);
        seen |= 1u << bone;
    }
    assert(seen == 15);
    config.random = false;
    for (int bone = Head; bone <= Leg; bone++) {
        config.bone = bone;
        assert(selected_bone(config, 123, 1) == bone && bone_mask(bone));
    }
    assert(!bone_mask(-1) && !bone_mask(4));
    Angles wanted{};
    assert(direction({0,0,0},{0,0,10},wanted) && wanted.pitch==0 && wanted.yaw==0);
    assert(direction({0,0,0},{10,10,0},wanted) && std::fabs(wanted.pitch+45)<.001f && wanted.yaw==90);
    assert(!direction({0,0,0},{0,0,0},wanted));
    float nan=std::numeric_limits<float>::quiet_NaN();
    assert(!direction({nan,0,0},{1,2,3},wanted));
    assert(std::fabs(distance({0,179},{0,-179})-2)<.001f);
    Angles next=step({0,179},{0,-179},.016f,260);
    assert(next.yaw>179 && next.yaw<180);
    next=step({0,0},{80,170},.016f,100);
    assert(distance({0,0},next)<=.4801f); // Combined angular speed cap, not per-axis.
    assert(step({0,0},{10,10},.2f,260).pitch==0); // No snap after a stall.
    assert(step({0,0},{10,10},nan,260).pitch==0);
    assert(step({0,0},{10,10},.016f,nan).pitch==0);
    assert(step({0,0},{nan,10},.016f,260).yaw==0);
    assert(step({0,0},{.01f,.01f},.016f,260).pitch==0);
    for (int hz : {30,60,120}) {
        Angles a{};
        for (int i=0;i<hz;i++) a=step(a,{2,3},1.f/hz,260);
        assert(distance(a,{2,3})<.1f && a.pitch<=2 && a.yaw<=3);
    }
    Lock lock;
    assert(!lock.choose(123,1000));
    assert(!lock.choose(123,1119));
    assert(lock.choose(123,1120));
    assert(!lock.choose(456,1150));
    assert(!lock.choose(456,1300));
    assert(lock.choose(456,1370));
    assert(!lock.choose(0,1400) && lock.target==0);
    assert(!lock.choose(789,1410));
    assert(!lock.choose(789,1550));
    assert(lock.choose(789,1620));
    std::puts("Aim: angle wrap, invalid inputs, FPS independence, speed cap, target delay passed");
}
