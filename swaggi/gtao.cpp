#include "gtao.h"
#include <algorithm>
#include <cmath>

namespace SwagGI {

namespace {
constexpr float HALF_PI = 1.5707963267948966f;

inline float saturate(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }
inline float dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }

inline bool validDepth(const AOInput&, const AOSettings& s, float z) { return z > 1e-4f && z < s.maxDepth; }
}

float gtaoPixel(const AOInput& in, const AOSettings& s, int x, int y) {
    const int   idx = y * in.width + x;
    const float z   = in.viewZ[idx];
    if (!validDepth(in, s, z)) return 1.f;

    const Vec3 P = viewPosition(in, static_cast<float>(x), static_cast<float>(y), z);
    const Vec3 N = in.normal[idx];
    const Vec3 V = (P * -1.f).norm();

    // world radius -> pixels (at this depth)
    float radiusPx = s.radius * (in.height * 0.5f) / (in.tanHalfFovY * z);
    radiusPx = std::min(radiusPx, s.maxScreenRadius);
    if (radiusPx < 1.5f) return 1.f;            // sub-pixel: nothing to find

    const float falloffRange = std::max(s.falloff * s.radius, 1e-4f);
    const float falloffFrom  = s.radius - falloffRange;
    const float falloffMul   = -1.f / falloffRange;
    const float falloffAdd   = falloffFrom / falloffRange + 1.f;

    const float noiseSlice = interleavedGradientNoise(static_cast<float>(x), static_cast<float>(y));
    const float noiseStep  = interleavedGradientNoise(static_cast<float>(x) + 5.588238f, static_cast<float>(y) + 5.588238f);

    float visibility = 0.f;
    for (int slice = 0; slice < s.slices; ++slice) {
        const float phi = (slice + noiseSlice) / static_cast<float>(s.slices) * PI;
        const float cp = std::cos(phi), sp = std::sin(phi);
        const float omegaX = cp, omegaY = -sp;                      // screen direction (pixels, y down)
        const Vec3  dir3   = { cp, sp, 0.f };                       // same direction in view space (y up)

        const Vec3 ortho   = dir3 - V * dot(dir3, V);
        Vec3       axis    = Vec3{ dir3.y * V.z - dir3.z * V.y, dir3.z * V.x - dir3.x * V.z, dir3.x * V.y - dir3.y * V.x }.norm();
        const Vec3 projN   = N - axis * dot(N, axis);
        const float projNLen = projN.len();
        if (projNLen < 1e-5f) continue;

        const float signN = dot(ortho, projN) >= 0.f ? 1.f : -1.f;
        const float cosN  = saturate(dot(projN, V) / projNLen);
        const float n     = signN * std::acos(cosN);

        float hc0 = std::cos(n + HALF_PI);          // horizon cosines start at the tangent plane limits
        float hc1 = std::cos(n - HALF_PI);
        const float low0 = hc0, low1 = hc1;

        for (int step = 0; step < s.steps; ++step) {
            float t = (step + noiseStep) / static_cast<float>(s.steps);
            t *= t;                                         // denser near the pixel
            float off = std::max(t * radiusPx, static_cast<float>(step + 1) * 0.5f + 0.5f);   // never re-sample the centre pixel
            const int ox = static_cast<int>(std::lround(omegaX * off)), oy = static_cast<int>(std::lround(omegaY * off));

            for (int side = 0; side < 2; ++side) {
                const int sx = x + (side == 0 ? ox : -ox), sy = y + (side == 0 ? oy : -oy);
                if (sx < 0 || sy < 0 || sx >= in.width || sy >= in.height) continue;
                const float sz = in.viewZ[sy * in.width + sx];
                if (!validDepth(in, s, sz)) continue;                // background never occludes

                const Vec3  d    = viewPosition(in, static_cast<float>(sx), static_cast<float>(sy), sz) - P;
                const float dist = d.len();
                if (dist < 1e-5f) continue;
                float shc = dot(d, V) / dist;
                const float w = saturate(dist * falloffMul + falloffAdd);
                shc = (side == 0 ? low0 : low1) + (shc - (side == 0 ? low0 : low1)) * w;   // lerp(low, shc, w)
                if (side == 0) hc0 = std::max(hc0, shc); else hc1 = std::max(hc1, shc);
            }
        }

        float h0 = -std::acos(std::clamp(hc1, -1.f, 1.f));
        float h1 =  std::acos(std::clamp(hc0, -1.f, 1.f));
        h0 = n + std::clamp(h0 - n, -HALF_PI, HALF_PI);
        h1 = n + std::clamp(h1 - n, -HALF_PI, HALF_PI);

        const float iarc0 = (cosN + 2.f * h0 * std::sin(n) - std::cos(2.f * h0 - n)) * 0.25f;
        const float iarc1 = (cosN + 2.f * h1 * std::sin(n) - std::cos(2.f * h1 - n)) * 0.25f;
        visibility += projNLen * (iarc0 + iarc1);
    }
    visibility /= static_cast<float>(s.slices);
    visibility = std::pow(std::max(visibility, 0.f), s.power);
    visibility = std::clamp(visibility, 0.03f, 1.f);
    return 1.f + (visibility - 1.f) * s.strength;           // lerp(1, visibility, strength)
}

void blurAO(const AOInput& in, const AOSettings& s, const std::vector<float>& raw, std::vector<float>& out) {
    out.resize(raw.size());
    const int R = s.blurRadius;
    for (int y = 0; y < in.height; ++y)
        for (int x = 0; x < in.width; ++x) {
            const int i = y * in.width + x;
            if (R <= 0) { out[i] = raw[i]; continue; }
            const float zc = in.viewZ[i];
            if (!validDepth(in, s, zc)) { out[i] = 1.f; continue; }
            float sum = 0.f, wsum = 0.f;
            for (int dy = -R; dy <= R; ++dy)
                for (int dx = -R; dx <= R; ++dx) {
                    const int sx = x + dx, sy = y + dy;
                    if (sx < 0 || sy < 0 || sx >= in.width || sy >= in.height) continue;
                    const int j = sy * in.width + sx;
                    const float zs = in.viewZ[j];
                    if (!validDepth(in, s, zs)) continue;
                    float w = std::exp(-std::fabs(zs - zc) / (0.02f * zc + 1e-4f));                  // depth edge stop
                    w *= std::max(dot(in.normal[i], in.normal[j]), 0.f);                              // normal edge stop
                    sum += raw[j] * w; wsum += w;
                }
            out[i] = wsum > 1e-5f ? sum / wsum : raw[i];
        }
}

void computeGTAO(const AOInput& in, const AOSettings& s, std::vector<float>& out) {
    const size_t n = static_cast<size_t>(in.width) * in.height;
    if (!s.enabled) { out.assign(n, 1.f); return; }
    std::vector<float> raw(n);
    for (int y = 0; y < in.height; ++y)
        for (int x = 0; x < in.width; ++x)
            raw[static_cast<size_t>(y) * in.width + x] = gtaoPixel(in, s, x, y);
    blurAO(in, s, raw, out);
}

} // namespace SwagGI
