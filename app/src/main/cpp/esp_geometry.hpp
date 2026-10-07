#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <algorithm>

static constexpr uint32_t FRAME_MAGIC = 0x33505345; // ESP3
static constexpr int MAX_BOXES = 96, MAX_SEGMENTS = 64;
static constexpr int MAX_CHAMS_PARTS = 20, MAX_CHAMS_POINTS = 12;
static constexpr uint32_t ESP_BOXES = 1, ESP_SKELETON = 2, ESP_CHAMS = 4, ESP_TRACERS = 8, ESP_STEPS = 16;
struct Vec3 { float x, y, z; };
struct Box { float left, top, right, bottom; };
struct Segment { float x1, y1, x2, y2; };
struct Point2 { float x, y; };
struct ChamsPart { uint32_t count; Point2 points[MAX_CHAMS_POINTS]; };
struct EspPlayer {
    Box box;
    uint32_t segment_count;
    Segment segments[MAX_SEGMENTS];
    uint32_t part_count;
    ChamsPart parts[MAX_CHAMS_PARTS];
    int32_t health;   // 1..100, or -1 when the Photon property is unreadable
    float distance;   // metres from the local player, or -1 when unknown
    uint32_t info;    // bit0: player is moving fast enough to make footstep sounds
};
struct Frame {
    uint32_t magic, count;
    uint64_t timestamp;
    uint32_t pid, features;
    EspPlayer players[MAX_BOXES];
};
struct VisualConfig { uint32_t magic, flags; uint64_t expires; };
static constexpr size_t FRAME_HEADER = offsetof(Frame, players);
static_assert(FRAME_HEADER == 24 && sizeof(ChamsPart) == 100 && sizeof(EspPlayer) == 3060, "Java frame layout");

static bool finite_vec(const Vec3& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

static constexpr float NEAR_W = .01f;
static constexpr int MAX_CLOUD = 18, MAX_PROJECTED = MAX_CLOUD + MAX_CLOUD*MAX_CLOUD/4;
struct ClipPoint { float x, y, w; };
static ClipPoint clip_point(Vec3 p, const float m[16]) {
    return {m[0]*p.x + m[4]*p.y + m[8]*p.z + m[12],
            m[1]*p.x + m[5]*p.y + m[9]*p.z + m[13],
            m[3]*p.x + m[7]*p.y + m[11]*p.z + m[15]};
}
static bool finite_clip(ClipPoint p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.w);
}
static ClipPoint mix(ClipPoint a, ClipPoint b, float t) {
    return {a.x+(b.x-a.x)*t, a.y+(b.y-a.y)*t, a.w+(b.w-a.w)*t};
}
static Point2 screen_point(ClipPoint p) {
    return {(p.x/p.w+1.f)*.5f, (1.f-p.y/p.w)*.5f};
}

// Clip a convex cloud before dividing by w. Crossing chords lie inside its
// hull and include every crossing edge; no per-shape face table is needed.
static int project_cloud(const Vec3* world, int n, const float m[16], Point2* out) {
    if (n<1 || n>MAX_CLOUD) return 0;
    ClipPoint clip[MAX_CLOUD]; int count=0;
    for (int i=0;i<n;i++) {
        clip[i]=clip_point(world[i],m);
        if (!finite_clip(clip[i])) return 0;
        if (clip[i].w>=NEAR_W) out[count++]=screen_point(clip[i]);
    }
    if (!count) return 0;
    if (count<n) for (int i=0;i<n;i++) for (int j=i+1;j<n;j++) {
        if ((clip[i].w>=NEAR_W)==(clip[j].w>=NEAR_W)) continue;
        ClipPoint p=mix(clip[i],clip[j],(NEAR_W-clip[i].w)/(clip[j].w-clip[i].w));
        p.w=NEAR_W;
        out[count++]=screen_point(p);
    }
    for (int i=0;i<count;i++)
        if (!std::isfinite(out[i].x) || !std::isfinite(out[i].y)) return 0;
    return count;
}

// A one-screen guard band keeps artificial clip edges outside the Canvas.
[[maybe_unused]] static bool project_segment(Vec3 from, Vec3 to, const float m[16], Segment& out) {
    ClipPoint a=clip_point(from,m), b=clip_point(to,m);
    if (!finite_clip(a) || !finite_clip(b)) return false;
    const float da[]={a.w-NEAR_W, a.x+3*a.w, 3*a.w-a.x, a.y+3*a.w, 3*a.w-a.y};
    const float db[]={b.w-NEAR_W, b.x+3*b.w, 3*b.w-b.x, b.y+3*b.w, 3*b.w-b.y};
    float lo=0, hi=1;
    for (int i=0;i<5;i++) {
        if (da[i]<0 && db[i]<0) return false;
        if ((da[i]<0)==(db[i]<0)) continue;
        float t=da[i]/(da[i]-db[i]);
        if (da[i]<0) lo=std::max(lo,t); else hi=std::min(hi,t);
    }
    if (lo>=hi) return false;
    ClipPoint ca=mix(a,b,lo), cb=mix(a,b,hi);
    ca.w=std::max(ca.w,NEAR_W); cb.w=std::max(cb.w,NEAR_W);
    Point2 p=screen_point(ca), q=screen_point(cb);
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(q.x) || !std::isfinite(q.y)) return false;
    out={std::clamp(p.x,-1.f,2.f),std::clamp(p.y,-1.f,2.f),
         std::clamp(q.x,-1.f,2.f),std::clamp(q.y,-1.f,2.f)};
    return true;
}

static bool visible_box(const Box& b) {
    return std::isfinite(b.left) && std::isfinite(b.top) &&
           std::isfinite(b.right) && std::isfinite(b.bottom) &&
           b.right > b.left && b.bottom > b.top &&
           b.right >= 0.f && b.left <= 1.f && b.bottom >= 0.f && b.top <= 1.f &&
           std::fabs(b.left)<=4 && std::fabs(b.top)<=4 &&
           std::fabs(b.right)<=4 && std::fabs(b.bottom)<=4;
}

// Width comes from the horizontal projection scale, not normalized screen height.
// This remains correct on 16:9, 20:9, portrait, and zoomed cameras.
[[maybe_unused]] static bool standing_box(Vec3 feet, const float m[16], Box& out) {
    float scale = std::sqrt(m[0]*m[0] + m[4]*m[4] + m[8]*m[8]);
    if (!std::isfinite(scale) || scale < .0001f) return false;
    Vec3 corners[4];
    for (int i=0;i<4;i++) {
        float side=(i&1) ? .36f : -.36f;
        corners[i]={feet.x+side*m[0]/scale,feet.y+((i&2)?1.67f:0.f)+side*m[4]/scale,
                    feet.z+side*m[8]/scale};
    }
    Point2 points[MAX_PROJECTED];
    int n=project_cloud(corners,4,m,points);
    if (!n) return false;
    out={2,2,-1,-1};
    for (int i=0;i<n;i++) {
        out.left=std::min(out.left,points[i].x); out.right=std::max(out.right,points[i].x);
        out.top=std::min(out.top,points[i].y); out.bottom=std::max(out.bottom,points[i].y);
    }
    out={std::clamp(out.left,-1.f,2.f),std::clamp(out.top,-1.f,2.f),
         std::clamp(out.right,-1.f,2.f),std::clamp(out.bottom,-1.f,2.f)};
    return out.bottom-out.top >= .002f && visible_box(out);
}
