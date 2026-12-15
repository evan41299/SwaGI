#include "light.h"

namespace SwagGI {

// Direct irradiance from one light:
//   Directional : colour * intensity * N.L
//   Point       : inverse-square falloff with a smooth range fade, times N.L
//   Spot        : point + squared smoothstep-ish cone mask on the cosine
// The raylib fragment shader (swaggi_lit.fs) mirrors this exactly — keep in sync.
void lightContrib(const Light& l,
                  Vec3 pos, Vec3 normal,
                  const OccludeFn& occlude,
                  float rgb[3])
{
    rgb[0] = rgb[1] = rgb[2] = 0.f;

    Vec3  toLight;
    float atten = 1.f;

    if (l.type == Light::Type::Directional) {
        toLight = -l.dir;
    }
    else {
        Vec3  delta = l.pos - pos;
        float dist  = delta.len();
        if (dist > l.range) return;

        toLight = delta * (1.f / (dist + 1e-6f));

        atten  = 1.f / (dist * dist + 1e-4f);
        atten *= clamp(1.f - dist / l.range, 0.f, 1.f);

        if (l.type == Light::Type::Spot) {
            float cosAngle = toLight.dot(-l.dir);
            if (cosAngle < l.outerCos) return;
            float cone     = l.innerCos - l.outerCos + 1e-5f;
            float spotMask = clamp((cosAngle - l.outerCos) / cone, 0.f, 1.f);
            atten *= spotMask * spotMask;
        }
    }

    float ndotl = normal.dot(toLight);
    if (ndotl <= 0.f) return;

    // Shadow test — nudge the origin off the surface to avoid self-intersection.
    if (occlude && l.castShadows) {
        Vec3 origin = pos + normal * 0.002f;
        Vec3 target = (l.type == Light::Type::Directional)
                          ? origin + toLight * 1000.f
                          : l.pos;
        if (occlude(origin, target)) return;
    }

    float scale = ndotl * atten * l.intensity;
    rgb[0] = l.color.r * scale;
    rgb[1] = l.color.g * scale;
    rgb[2] = l.color.b * scale;
}

} // namespace SwagGI
