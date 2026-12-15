#pragma once
#include "swaggi_math.h"
#include <cstring>
#include <cmath>

namespace SwagGI {
namespace SH {

// ---------------------------------------------------------------------------
// L2 Spherical Harmonics — 9 basis functions, 3 colour channels
// 432 bytes per probe (9 * 3 * sizeof(float))
// ---------------------------------------------------------------------------

// Normalised SH basis constants
constexpr float Y0 = 0.282095f;   // l=0
constexpr float Y1 = 0.488603f;   // l=1
constexpr float Y2 = 1.092548f;   // l=2, m=+-1
constexpr float Y3 = 0.315392f;   // l=2, m=0
constexpr float Y4 = 0.546274f;   // l=2, m=2

// Lambertian ZH convolution weights — multiply coefficients by these at shade time
// l=0: pi, l=1: 2pi/3, l=2: pi/4
constexpr float A[9] = {
    PI,
    2.f*PI/3.f, 2.f*PI/3.f, 2.f*PI/3.f,
    PI/4.f,     PI/4.f,     PI/4.f,     PI/4.f, PI/4.f
};

// ---------------------------------------------------------------------------
// Probe — one GI sample point in world space
// ---------------------------------------------------------------------------
struct Probe {
    Vec3  pos      = {};
    float c[9][3]  = {};    // [basis index][rgb channel]
    bool  dirty    = true;
    bool  valid    = true;  // false = inside geometry, skip interpolation
    int   frameAge = 0;     // frames since last update — used by variance check
    bool  resolved = false; // has been resolved at least once (c[] holds real data)

    // Hit distance per direction cell on a 4x4 octahedral map (harmonic mean of
    // the rays in the cell, so near hits dominate; misses count as rayMaxDist). Used at lookup time to
    // down-weight probes that cannot "see" the shaded point, i.e. light that
    // would leak through a wall.
    float distD[16] = {1e9f,1e9f,1e9f,1e9f, 1e9f,1e9f,1e9f,1e9f, 1e9f,1e9f,1e9f,1e9f, 1e9f,1e9f,1e9f,1e9f};
    float dist[16] = {1e9f,1e9f,1e9f,1e9f, 1e9f,1e9f,1e9f,1e9f, 1e9f,1e9f,1e9f,1e9f, 1e9f,1e9f,1e9f,1e9f};
};

constexpr int DIST_CELLS = 16;

// Continuous octahedral coordinates of a direction, in cell units [0,4).
inline void octUV(Vec3 d, float& u, float& v) {
    float inv = 1.f / (std::fabs(d.x) + std::fabs(d.y) + std::fabs(d.z) + 1e-12f);
    float px = d.x * inv, pz = d.z * inv;
    if (d.y < 0.f) {
        float ox = (1.f - std::fabs(pz)) * (px >= 0.f ? 1.f : -1.f);
        float oz = (1.f - std::fabs(px)) * (pz >= 0.f ? 1.f : -1.f);
        px = ox; pz = oz;
    }
    u = (px * 0.5f + 0.5f) * 4.f;
    v = (pz * 0.5f + 0.5f) * 4.f;
}

// Expected free distance from the probe along direction v: bilinear over the
// 4x4 octahedral map (smooth, so visibility weights have no hard seams).
inline float visDistance(const float dist[16], Vec3 dir) {
    float u, w;
    octUV(dir, u, w);
    u = u - 0.5f; w = w - 0.5f;
    int x0 = static_cast<int>(std::floor(u)), z0 = static_cast<int>(std::floor(w));
    float tx = u - x0, tz = w - z0;
    auto at = [&](int x, int z) { x = x < 0 ? 0 : (x > 3 ? 3 : x); z = z < 0 ? 0 : (z > 3 ? 3 : z); return dist[z * 4 + x]; };
    float a = at(x0, z0) * (1.f - tx) + at(x0 + 1, z0) * tx;
    float b = at(x0, z0 + 1) * (1.f - tx) + at(x0 + 1, z0 + 1) * tx;
    return a * (1.f - tz) + b * tz;
}

// Radiance L(d) stored in the probe, reconstructed from the SH (can ring < 0).
inline RGB radiance(const float c[9][3], Vec3 d);

// ---------------------------------------------------------------------------
// Core math — all inline, called in the hot ray-update loop
// ---------------------------------------------------------------------------

// Evaluate all 9 SH basis values for a normalised direction d
inline void basis(Vec3 d, float b[9]) {
    b[0] = Y0;
    b[1] = Y1 * d.y;
    b[2] = Y1 * d.z;
    b[3] = Y1 * d.x;
    b[4] = Y2 * d.x * d.y;
    b[5] = Y2 * d.y * d.z;
    b[6] = Y3 * (3.f * d.z*d.z - 1.f);
    b[7] = Y2 * d.x * d.z;
    b[8] = Y4 * (d.x*d.x - d.y*d.y);
}

// Accumulate one radiance sample into probe coefficients.
// Call N times then normalize().
inline void accumulate(Probe& p, Vec3 dir, RGB radiance) {
    float b[9];
    basis(dir, b);
    for (int i = 0; i < 9; ++i) {
        p.c[i][0] += b[i] * radiance.r;
        p.c[i][1] += b[i] * radiance.g;
        p.c[i][2] += b[i] * radiance.b;
    }
}

// Call once after all samples for this probe are accumulated.
inline void normalize(Probe& p, int sampleCount) {
    float inv = (4.f * PI) / static_cast<float>(sampleCount);
    for (int i = 0; i < 9; ++i)
        for (int ch = 0; ch < 3; ++ch)
            p.c[i][ch] *= inv;
}

// Reconstruct IRRADIANCE E(n) = integral of L * max(0, n.w) dw for a surface
// normal. Multiply by albedo * INV_PI to get outgoing diffuse radiance.
inline RGB irradiance(const Probe& p, Vec3 normal) {
    float b[9];
    basis(normal, b);
    RGB result = {};
    for (int i = 0; i < 9; ++i) {
        float w = A[i] * b[i];
        result.r += w * p.c[i][0];
        result.g += w * p.c[i][1];
        result.b += w * p.c[i][2];
    }
    return result;
}

inline RGB radiance(const float c[9][3], Vec3 d) {
    float b[9];
    basis(d, b);
    RGB r = {};
    for (int i = 0; i < 9; ++i) { r.r += b[i] * c[i][0]; r.g += b[i] * c[i][1]; r.b += b[i] * c[i][2]; }
    return r;
}

// Lerp between two probes' coefficients (used for trilinear interpolation)
inline void lerpInto(Probe& out, const Probe& a, const Probe& b, float t) {
    for (int i = 0; i < 9; ++i)
        for (int ch = 0; ch < 3; ++ch)
            out.c[i][ch] = a.c[i][ch] + (b.c[i][ch] - a.c[i][ch]) * t;
}

// Probe-to-probe variance — used by adaptive ray budget (Innovation #1)
inline float variance(const Probe& prev, const Probe& curr) {
    float v = 0.f;
    for (int i = 0; i < 9; ++i)
        for (int ch = 0; ch < 3; ++ch)
            v += (prev.c[i][ch] - curr.c[i][ch]) * (prev.c[i][ch] - curr.c[i][ch]);
    return v / 27.f;
}

} // namespace SH
} // namespace SwagGI
