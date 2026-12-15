#pragma once
#include "swaggi_math.h"
#include "scene.h"
#include <cmath>

namespace SwagGI {

// ---------------------------------------------------------------------------
// Light — supports directional, point and spot. Engine-agnostic.
// Adapters convert their engine light types to this struct.
// ---------------------------------------------------------------------------
struct Light {
    enum class Type { Directional, Point, Spot };

    Type  type        = Type::Point;
    Vec3  pos         = {};
    Vec3  dir         = {0.f, -1.f, 0.f};  // normalised; used by Directional/Spot
    RGB   color       = {1.f,  1.f,  1.f};
    float intensity   = 1.f;
    float range       = 10.f;              // Point/Spot: world units
    float innerCos    = 0.966f;            // Spot: cos(inner half-angle) ~15 deg
    float outerCos    = 0.819f;            // Spot: cos(outer half-angle) ~35 deg
    bool  castShadows = true;
};

// ---------------------------------------------------------------------------
// lightContrib — evaluate one light's direct IRRADIANCE at a surface point.
// rgb[3] receives linear RGB (may be > 1 for bright lights). Multiply by
// albedo * INV_PI to get the diffuse radiance leaving the surface.
// occlude may be nullptr to skip shadow testing.
// ---------------------------------------------------------------------------
void lightContrib(const Light& l,
                  Vec3 pos, Vec3 normal,
                  const OccludeFn& occlude,
                  float rgb[3]);

} // namespace SwagGI
