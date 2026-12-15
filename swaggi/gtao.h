#pragma once
// GTAO (Jimenez et al. 2016, "Practical Realtime Strategies for Accurate Indirect
// Occlusion"), after the XeGTAO formulation. This is the CPU REFERENCE of the
// raylib passes in example/shaders/swaggi_gtao.fs / swaggi_ao_blur.fs - the maths is
// identical, so the tests here pin down what the shaders must produce.
//
// View space: x right, y up, z FORWARD (positive distance along the view axis).
// Apply the result to the INDIRECT light only:   indirect *= multiBounceAO(ao, albedo)
#include "settings.h"
#include <cmath>
#include <vector>

namespace SwagGI {

struct AOInput {
    int   width = 0, height = 0;
    const float* viewZ   = nullptr;   // linear view depth per pixel (> maxDepth or <= 0: background)
    const Vec3*  normal  = nullptr;   // unit view-space normal per pixel
    float tanHalfFovY = 0.577f;       // tan(fovY / 2)
    float aspect      = 16.f / 9.f;   // width / height
};

// Raw (noisy) visibility in [0,1] for pixel (x,y). 1 = unoccluded.
float gtaoPixel(const AOInput& in, const AOSettings& s, int x, int y);

// Whole image: raw GTAO then the depth-aware blur. `out` gets width*height values.
void  computeGTAO(const AOInput& in, const AOSettings& s, std::vector<float>& out);
void  blurAO(const AOInput& in, const AOSettings& s, const std::vector<float>& raw, std::vector<float>& out);

// View-space position of pixel centre (x,y) at depth z.
inline Vec3 viewPosition(const AOInput& in, float x, float y, float z) {
    float ndcX = (x + 0.5f) / in.width  * 2.f - 1.f;
    float ndcY = 1.f - (y + 0.5f) / in.height * 2.f;
    return { ndcX * in.tanHalfFovY * in.aspect * z, ndcY * in.tanHalfFovY * z, z };
}

// Brighten AO on bright surfaces to mimic light bouncing between the occluders
// (Jimenez 2016, eq. 10). albedo 0 -> unchanged, albedo 1 -> noticeably lighter.
inline float multiBounceAO(float ao, float albedo) {
    float a =  2.0404f * albedo - 0.3324f;
    float b = -4.7951f * albedo + 0.6417f;
    float c =  2.7552f * albedo + 0.6903f;
    float mb = ((ao * a + b) * ao + c) * ao;
    return mb > ao ? mb : ao;
}
inline RGB multiBounceAO(float ao, RGB albedo) {
    return { multiBounceAO(ao, albedo.r), multiBounceAO(ao, albedo.g), multiBounceAO(ao, albedo.b) };
}

// ---------------------------------------------------------------------------
// G-buffer packing used by the raylib example (RGBA8 render target, so no float
// targets / extensions are needed - WebGL2 friendly). Mirrors swaggi_gbuf.fs and
// swaggi_gbuf_common.glsl:
//   rg = octahedral world normal, 8 bit each
//   ba = linear view depth / maxDepth as a 16 bit integer (b = high byte, a = low byte)
// ---------------------------------------------------------------------------
struct PackedGBuf { unsigned char r, g, b, a; };

inline PackedGBuf packGBuffer(Vec3 n, float viewDepth, float maxDepth) {
    float l1 = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    float ex = n.x / l1, ey = n.y / l1;
    if (n.z < 0.f) {
        float tx = (1.f - std::fabs(ey)) * (n.x >= 0.f ? 1.f : -1.f);
        float ty = (1.f - std::fabs(ex)) * (n.y >= 0.f ? 1.f : -1.f);
        ex = tx; ey = ty;
    }
    auto q = [](float v) { return static_cast<unsigned char>(std::lround(std::fmin(std::fmax(v * 0.5f + 0.5f, 0.f), 1.f) * 255.f)); };
    float d = std::fmin(std::fmax(viewDepth / maxDepth, 0.f), 1.f) * 65535.f;
    int   v = static_cast<int>(std::lround(d));                    // the shader floors then rounds the low byte: same integer
    return { q(ex), q(ey), static_cast<unsigned char>(v >> 8), static_cast<unsigned char>(v & 255) };
}

inline void unpackGBuffer(PackedGBuf p, float maxDepth, Vec3& n, float& viewDepth) {
    float fx = p.r / 255.f * 2.f - 1.f, fy = p.g / 255.f * 2.f - 1.f;
    n = { fx, fy, 1.f - std::fabs(fx) - std::fabs(fy) };
    if (n.z < 0.f) { float tx = (1.f - std::fabs(n.y)) * (n.x >= 0.f ? 1.f : -1.f), ty = (1.f - std::fabs(n.x)) * (n.y >= 0.f ? 1.f : -1.f); n.x = tx; n.y = ty; }
    n = n.norm();
    float z = ((p.b * 256.f + p.a)) / 65535.f * maxDepth;
    viewDepth = (z > 1e-4f && z < maxDepth * 0.9999f) ? z : 0.f;
}

// Interleaved gradient noise (Jimenez 2014) - cheap, blue-ish, shader friendly.
inline float interleavedGradientNoise(float x, float y) {
    float t = 0.06711056f * x + 0.00583715f * y;
    t = 52.9829189f * (t - std::floor(t));
    return t - std::floor(t);
}

} // namespace SwagGI
