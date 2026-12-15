#pragma once
// Demo scene for the raylib example: a Cornell-style room made of axis-aligned
// boxes. Pure C++ (no raylib) so the headless tests can build the exact same
// scene. The two SwagGI callbacks (CastFn / OccludeFn) are implemented here —
// this file IS the "raylib adapter" as far as the core is concerned.
#include "swaggi/scene.h"
#include "swaggi/bvh_scene.h"
#include "swaggi/light.h"
#include "swaggi/probe_grid.h"
#include "swaggi/settings.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace Demo {
// Explicit using-declarations instead of `using namespace SwagGI`: raylib has its
// own global ::Material, and a using-directive would make `Material` ambiguous.
using SwagGI::Vec3;
using SwagGI::RGB;
using SwagGI::Material;
using SwagGI::Hit;
using SwagGI::Light;
using SwagGI::CastFn;
using SwagGI::OccludeFn;
using SwagGI::GIConfig;

struct Box {
    Vec3  mn, mx;
    RGB   albedo      = {0.8f, 0.8f, 0.8f};
    RGB   emissive    = {0.f, 0.f, 0.f};
    float emissiveStr = 0.f;
    bool  occludes    = true;   // false: visible to GI rays but casts no direct shadow

    Vec3 center() const { return {(mn.x+mx.x)*.5f, (mn.y+mx.y)*.5f, (mn.z+mx.z)*.5f}; }
    Vec3 size()   const { return mx - mn; }
    Material material() const { return {albedo, emissive, emissiveStr}; }
};

// Slab test. tn/tf = entry/exit distance along the ray; axis/sign = entry face.
inline bool rayBox(const Box& b, Vec3 o, Vec3 d,
                   float& tn, float& tf, int& axis, float& sign)
{
    const float O[3]  = {o.x, o.y, o.z},       D[3]  = {d.x, d.y, d.z};
    const float mn[3] = {b.mn.x, b.mn.y, b.mn.z}, mx[3] = {b.mx.x, b.mx.y, b.mx.z};
    tn = -1e30f; tf = 1e30f; axis = -1; sign = 0.f;
    for (int a = 0; a < 3; ++a) {
        if (std::fabs(D[a]) < 1e-9f) {
            if (O[a] < mn[a] || O[a] > mx[a]) return false;
            continue;
        }
        float inv = 1.f / D[a];
        float t0 = (mn[a] - O[a]) * inv, t1 = (mx[a] - O[a]) * inv;
        float s = -1.f;                       // entering via the min face
        if (t0 > t1) { std::swap(t0, t1); s = 1.f; }
        if (t0 > tn) { tn = t0; axis = a; sign = s; }
        if (t1 < tf) tf = t1;
        if (tn > tf) return false;
    }
    return true;
}

inline bool strictlyInside(const Box& b, Vec3 p) {
    return p.x > b.mn.x && p.x < b.mx.x &&
           p.y > b.mn.y && p.y < b.mx.y &&
           p.z > b.mn.z && p.z < b.mx.z;
}

// "Inside" for probe rays: a probe within 1 mm of a face counts as inside, so
// probes that land exactly on a surface get masked instead of flickering.
inline bool insideSolid(const Box& b, Vec3 p, float eps = 1e-3f) {
    return p.x > b.mn.x - eps && p.x < b.mx.x + eps &&
           p.y > b.mn.y - eps && p.y < b.mx.y + eps &&
           p.z > b.mn.z - eps && p.z < b.mx.z + eps;
}

struct Scene {
    std::vector<Box> boxes;
    Light            light;     // one movable point light
    int              lampIndex = -1, rodIndex = -1;   // pendant lamp visuals follow the light

    // Units are metres, +Y up. Room interior is x,z in [-4,4], y in [0,4].
    void buildRoom() {
        boxes.clear();
        const RGB white = {0.80f, 0.80f, 0.80f};
        const RGB red   = {0.75f, 0.12f, 0.10f};
        const RGB green = {0.12f, 0.60f, 0.15f};
        const float T = 0.5f;   // wall thickness

        boxes.push_back({{-4-T,-T, -4-T}, { 4+T, 0,  4+T}, white});            // floor
        boxes.push_back({{-4-T, 4, -4-T}, { 4+T, 4+T, 4+T}, white});           // ceiling
        boxes.push_back({{-4-T,-T, -4-T}, { 4+T, 4+T, -4}, white});            // back  (-z)
        boxes.push_back({{-4-T,-T,  4},   { 4+T, 4+T, 4+T}, white});           // front (+z)
        boxes.push_back({{-4-T,-T, -4-T}, {-4,   4+T, 4+T}, red});             // left  (-x)
        boxes.push_back({{ 4,  -T, -4-T}, { 4+T, 4+T, 4+T}, green});           // right (+x)

        boxes.push_back({{-2.4f,0,-2.6f}, {-1.0f,2.6f,-1.2f}, white});         // tall box
        boxes.push_back({{ 0.9f,0,-1.0f}, { 2.3f,1.3f, 0.4f}, {0.55f,0.65f,0.90f}}); // short box

        Box glow{{2.2f,0,1.8f}, {2.9f,0.7f,2.5f}, {0.2f,0.2f,0.2f}};          // glowing cube
        glow.emissive = {1.0f, 0.45f, 0.10f}; glow.emissiveStr = 5.f;
        boxes.push_back(glow);

        // Pendant lamp: small emissive housing at the light position, hung from the
        // ceiling by a thin rod. Neither casts direct shadows (the light sits inside).
        Box lamp{{0,0,0}, {0,0,0}, {0.9f,0.9f,0.9f}};
        lamp.emissive = {1.f, 0.95f, 0.85f}; lamp.emissiveStr = 6.f; lamp.occludes = false;
        lampIndex = (int)boxes.size(); boxes.push_back(lamp);
        Box rod{{0,0,0}, {0,0,0}, {0.1f,0.1f,0.1f}};
        rod.occludes = false;
        rodIndex = (int)boxes.size(); boxes.push_back(rod);

        light = Light();
        light.type      = Light::Type::Point;
        light.pos       = {0.f, 2.8f, 0.f};
        light.color     = {1.f, 0.95f, 0.85f};
        light.intensity = 35.f;
        light.range     = 14.f;
        setLightPos(light.pos);
    }

    // Closed room lit ONLY by a directional "sun" entering through one small
    // window in the +x wall. A red rug sits where the sun patch lands, so the
    // bounce is visibly red. Interior x,z in [-3,3], y in [0,3.2].
    // Dark closed room, no lights at all: white walls lit only by coloured emissive cubes.
    // Interior x,z in [-4,4], y in [0,4]. Cube indices 6..8 = red, green, blue.
    void buildEmissiveRoom(float strength = 8.f) {
        boxes.clear();
        const RGB white = {0.80f, 0.80f, 0.80f};
        const float T = 0.5f;
        boxes.push_back({{-4-T,-T, -4-T}, { 4+T, 0,  4+T}, white});
        boxes.push_back({{-4-T, 4, -4-T}, { 4+T, 4+T, 4+T}, white});
        boxes.push_back({{-4-T,-T, -4-T}, { 4+T, 4+T, -4}, white});
        boxes.push_back({{-4-T,-T,  4},   { 4+T, 4+T, 4+T}, white});
        boxes.push_back({{-4-T,-T, -4-T}, {-4,   4+T, 4+T}, white});
        boxes.push_back({{ 4,  -T, -4-T}, { 4+T, 4+T, 4+T}, white});
        const RGB cols[3] = {{1.f, 0.08f, 0.05f}, {0.1f, 1.f, 0.15f}, {0.1f, 0.25f, 1.f}};
        const Vec3 at[3]  = {{-2.8f, 0.f, -2.2f}, {2.8f, 0.f, -2.2f}, {0.f, 0.f, 0.8f}};
        for (int i = 0; i < 3; ++i) {
            Box b{{at[i].x - 0.4f, 0.f, at[i].z - 0.4f}, {at[i].x + 0.4f, 0.8f, at[i].z + 0.4f}, {0.1f, 0.1f, 0.1f}};
            b.emissive = cols[i]; b.emissiveStr = strength;
            boxes.push_back(b);
        }
        light = {};                // type/colour irrelevant: zero intensity
        light.intensity = 0.f;
    }

    void buildSunRoom() {
        boxes.clear();
        lampIndex = rodIndex = -1;
        const RGB wall  = {0.80f, 0.80f, 0.78f};
        const RGB floor = {0.72f, 0.68f, 0.62f};
        const float T = 0.5f;

        boxes.push_back({{-30,-30,-30}, { 30, 0, 30}, floor});                      // ground: a thick slab, so nothing lies "under" the room
        boxes.push_back({{-3-T, 3.2f,-3-T}, { 3+T, 3.2f+T, 3+T}, wall});     // ceiling
        boxes.push_back({{-3-T,-T,-3-T}, { 3+T, 3.2f+T, -3}, wall});         // back  (-z)
        boxes.push_back({{-3-T,-T, 3},   { 3+T, 3.2f+T, 3+T}, wall});        // front (+z)
        boxes.push_back({{-3-T,-T,-3-T}, {-3,   3.2f+T, 3+T}, wall});        // left  (-x)
        // right wall (+x) with a 1.4 x 1.3 m window: z in [-0.7,0.7], y in [1.05,2.35]
        boxes.push_back({{3,-T,-3-T},   {3+T, 1.05f, 3+T}, wall});           // below window
        boxes.push_back({{3, 2.35f,-3-T},{3+T, 3.2f+T, 3+T}, wall});         // above window
        boxes.push_back({{3, 1.05f,-3-T},{3+T, 2.35f, -0.7f}, wall});        // beside window (-z)
        boxes.push_back({{3, 1.05f, 0.7f},{3+T, 2.35f, 3+T}, wall});         // beside window (+z)

        boxes.push_back({{-0.9f,0,-0.9f}, {1.5f,0.02f,1.5f}, {0.85f,0.22f,0.18f}});   // red rug
        boxes.push_back({{-2.8f,0,-2.8f}, {-1.8f,1.4f,-1.6f}, wall});                  // cabinet
        boxes.push_back({{1.9f,0,-2.7f},  { 2.7f,0.8f,-1.7f}, {0.45f,0.55f,0.75f}});   // blue box

        light = Light();
        light.type      = Light::Type::Directional;
        light.dir       = Vec3{-0.8f, -0.55f, 0.2f}.norm();   // direction the light TRAVELS
        light.color     = {1.0f, 0.93f, 0.80f};
        light.intensity = 9.f;
        light.castShadows = true;
    }

    // Move the light (kept inside the room) and its lamp + rod visuals.
    void setLightPos(Vec3 p) {
        light.pos = {std::clamp(p.x, -3.6f, 3.6f), std::clamp(p.y, 0.8f, 3.6f), std::clamp(p.z, -3.6f, 3.6f)};
        const float h = 0.15f;
        boxes[lampIndex].mn = {light.pos.x - h, light.pos.y - h, light.pos.z - h};
        boxes[lampIndex].mx = {light.pos.x + h, light.pos.y + h, light.pos.z + h};
        boxes[rodIndex].mn  = {light.pos.x - 0.02f, light.pos.y + h, light.pos.z - 0.02f};
        boxes[rodIndex].mx  = {light.pos.x + 0.02f, 4.0f,            light.pos.z + 0.02f};
    }

    // NOTE: the returned callbacks capture `this` — keep the Scene alive and
    // un-moved for as long as the ProbeGrid uses them.
    CastFn castFn() const {
        return [this](Vec3 ro, Vec3 rd, float maxDist) -> Hit {
            Hit best;
            best.t = maxDist;
            for (const Box& b : boxes) {
                if (insideSolid(b, ro)) {             // origin buried in solid geometry
                    Hit h; h.valid = true; h.inside = true; h.t = 0.f; h.pos = ro;
                    return h;
                }
                float tn, tf, sign; int axis;
                if (!rayBox(b, ro, rd, tn, tf, axis, sign)) continue;
                if (tn < 0.f || tn >= best.t) continue;
                best.valid = true;
                best.t     = tn;
                best.pos   = ro + rd * tn;
                best.normal = {axis == 0 ? sign : 0.f, axis == 1 ? sign : 0.f, axis == 2 ? sign : 0.f};
                best.mat   = b.material();
            }
            return best;
        };
    }

    OccludeFn occludeFn() const {
        return [this](Vec3 a, Vec3 b) -> bool {
            Vec3  seg = b - a;
            float len = seg.len();
            if (len < 1e-6f) return false;
            Vec3 d = seg * (1.f / len);
            for (const Box& box : boxes) {
                if (!box.occludes) continue;
                if (strictlyInside(box, a)) return true;
                float tn, tf, sign; int axis;
                if (rayBox(box, a, d, tn, tf, axis, sign) && tn >= 0.f && tn < len) return true;
            }
            return false;
        };
    }

    // Same geometry as triangles in a tinybvh-backed TriScene (drop-in replacement for castFn/occludeFn).
    void fillTriScene(SwagGI::TriScene& ts) const {
        ts.clear();
        for (const Box& b : boxes) ts.addBox(b.mn, b.mx, b.material(), b.occludes);
        ts.build();
    }

    // Boxes that cast direct shadows (uploaded to the fragment shader).
    std::vector<Box> occluders() const {
        std::vector<Box> out;
        for (const Box& b : boxes) if (b.occludes) out.push_back(b);
        return out;
    }
};

// Probe grid settings used by the demo and the headless tests.
// Level 0: 12x6x12 probes at 0.8 m (covers the whole 8 m room around the
// camera). Level 1: 2.0 m spacing. The 2.5x scale (instead of 2x) keeps level 1
// probes off the wall planes at +-4 m.
inline GIConfig demoConfig() { return SwagGI::GISettings::preset(SwagGI::Quality::Medium).gi; }

} // namespace Demo
