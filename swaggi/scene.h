#pragma once
#include "swaggi_math.h"
#include <functional>

namespace SwagGI {

// ---------------------------------------------------------------------------
// Material — surface properties used by the probe ray resolver
// ---------------------------------------------------------------------------
struct Material {
    RGB   albedo      = {0.8f, 0.8f, 0.8f};
    RGB   emissive    = {0.f,  0.f,  0.f };
    float emissiveStr = 0.f;   // 0 = non-emissive; >1 valid for bright sources
};

// ---------------------------------------------------------------------------
// Hit — result of a scene ray cast
// ---------------------------------------------------------------------------
struct Hit {
    bool     valid  = false;
    float    t      = 1e30f;  // distance along ray
    Vec3     pos    = {};
    Vec3     normal = {};     // outward, normalised
    Material mat    = {};

    // True when the ray ORIGIN is inside solid geometry (valid is also true,
    // may be detected per ray, e.g. back-face first hit - a probe is masked when over 1/8 of its rays say so;
    // t is 0). Probes use this to mask themselves out (geometry-aware validity).
    //
    bool     inside = false;
};

// ---------------------------------------------------------------------------
// Scene callbacks — the ONLY interface between SwagGI core and your engine.
// Each engine adapter (or swaggi/bvh_scene.h) implements these two functions.
// The core never calls anything else engine-specific.
// ---------------------------------------------------------------------------

// Cast a ray from ro in direction rd (normalised), up to maxDist world units.
// Return the closest Hit, or an invalid Hit if nothing was struck.
using CastFn = std::function<Hit(Vec3 ro, Vec3 rd, float maxDist)>;

// Return true if the straight line segment from a to b is occluded.
// Used for shadow rays. May be nullptr to disable shadow testing.
using OccludeFn = std::function<bool(Vec3 a, Vec3 b)>;

// Sky radiance for a world direction (linear RGB, NO sun disk - directional
// lights are handled analytically). Used for rays that escape the scene.
// May be nullptr: escaped rays then carry no light.
using SkyFn = std::function<RGB(Vec3 dir)>;

} // namespace SwagGI
