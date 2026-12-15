// Headless checks for the SwagGI core + the raylib example's non-GPU pieces.
// No raylib, no GPU. Usage: swaggi_test [output_dir_for_preview_ppm]
#include "swaggi/probe_grid.h"
#include "example/demo_scene.h"
#include "swaggi/atlas.h"
#include "swaggi/gtao.h"
#include <cstdio>
#include <cstdlib>
#include <climits>
#include <random>
#include <memory>
#include <string>

using namespace SwagGI;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, ...) do { if (cond) { ++g_pass; } else { ++g_fail; \
    std::printf("  FAIL %s:%d  %s\n       ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static bool approx(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

// ---------------------------------------------------------------------------
// CPU mirror of the GLSL sampling code (swaggi_lit.fs). Reads ONLY the packed
// atlas + level uniforms, exactly like the shader does, so it validates the
// atlas layout / toroidal wrap / clamp / validity-weighting logic.
// ---------------------------------------------------------------------------
static RGB mirrorLevel(float& confOut, const std::vector<float>& atlas, int W, const SwagGI::GpuLevels& U,
                       float normalBias, float visMargin, int lv, Vec3 pos, Vec3 n)
{
    auto fl = [](float v) { return std::floor(v); };
    float s = U.spacing[lv];
    Vec3 p = pos + n * (normalBias * s);
    float loc[3] = {p.x / s - U.offset, p.y / s - U.offset, p.z / s - U.offset};
    float lo[3], hi[3];
    for (int a = 0; a < 3; ++a) {
        lo[a] = (float)U.base[lv*3 + a];
        hi[a] = lo[a] + U.dim[a] - 1;
        loc[a] = clamp(loc[a], lo[a], hi[a]);
    }
    int   i0[3]; float t[3];
    for (int a = 0; a < 3; ++a) { i0[a] = (int)std::min(fl(loc[a]), hi[a] - 1.f); t[a] = loc[a] - i0[a]; }

    float b[9]; SH::basis(n, b);
    float acc[9][3] = {};
    float wsum = 0.f, wgeo = 0.f, wvis = 0.f;
    for (int c = 0; c < 8; ++c) {
        int d[3] = {c & 1, (c >> 1) & 1, (c >> 2) & 1};
        float w = 1.f;
        for (int a = 0; a < 3; ++a) w *= d[a] ? t[a] : 1.f - t[a];
        int slot[3];
        for (int a = 0; a < 3; ++a) {
            int cell = i0[a] + d[a];
            slot[a] = cell - U.dim[a] * (int)fl((float)cell / (float)U.dim[a]);   // safe mod
        }
        auto texel = [&](int coeff) -> const float* {
            int x = slot[0] * SwagGI::ATLAS_TEXELS + coeff;
            int y = lv * U.dim[1] * U.dim[2] + slot[2] * U.dim[1] + slot[1];
            return &atlas[((size_t)y * W + x) * 4];
        };
        w *= texel(0)[3];
        if (w <= 0.f) continue;
        wgeo += w;
        float vis = 1.f;
        if (visMargin > 0.f) {
            Vec3 pp = {(i0[0] + d[0] + U.offset) * s, (i0[1] + d[1] + U.offset) * s, (i0[2] + d[2] + U.offset) * s};
            Vec3 v = p - pp;
            float dd[16];
            for (int k = 0; k < 16; ++k) dd[k] = texel(9 + k / 4)[k & 3];
            float md = SH::visDistance(dd, v);
            vis = clamp(1.f - (v.len() - md) / std::max(visMargin * s, 1e-3f), 0.f, 1.f);
        }
        wvis += w * vis;
        w *= std::max(vis, 1e-3f);
        wsum += w;
        for (int i = 0; i < 9; ++i) for (int ch = 0; ch < 3; ++ch) acc[i][ch] += w * texel(i)[ch];
    }
    confOut = wgeo > 1e-5f ? clamp((wvis / wgeo - 0.3f) / 0.4f, 0.f, 1.f) : 0.f;
    if (wsum < 1e-5f) return {};
    RGB E = {};
    for (int i = 0; i < 9; ++i) {
        float k = SH::A[i] * b[i];
        E.r += k * acc[i][0]; E.g += k * acc[i][1]; E.b += k * acc[i][2];
    }
    E = E * (1.f / wsum);
    return { std::max(E.r, 0.f), std::max(E.g, 0.f), std::max(E.b, 0.f) };
}

static float mirrorLevelWeight(const SwagGI::GpuLevels& U, int l, Vec3 p) {
    float loc[3] = {p.x / U.spacing[l] - U.offset, p.y / U.spacing[l] - U.offset, p.z / U.spacing[l] - U.offset};
    float d = 1e30f;
    for (int a = 0; a < 3; ++a) {
        float lo = (float)U.base[l*3 + a], hi = lo + U.dim[a] - 1;
        d = std::min(d, std::min(loc[a] - lo, hi - loc[a]));
    }
    return clamp(d / U.fade, 0.f, 1.f);
}

static RGB mirrorSample(const std::vector<float>& atlas, int W, const SwagGI::GpuLevels& U,
                        float normalBias, float visMargin, Vec3 pos, Vec3 n)
{
    float c = 0.f;
    RGB r = mirrorLevel(c, atlas, W, U, normalBias, visMargin, U.count - 1, pos, n);
    float cPrev = c;
    for (int l = U.count - 2; l >= 0; --l) {
        float cl = 0.f;
        RGB sl = mirrorLevel(cl, atlas, W, U, normalBias, visMargin, l, pos, n);
        float w = mirrorLevelWeight(U, l, pos);
        RGB coarse = r * cPrev + sl * (1.f - cPrev);
        r = sl * w + coarse * (1.f - w);
        cPrev = cl;
    }
    return r;
}

static void resolveAll(ProbeGrid& g) { updateProbes(g, INT_MAX); }

static Vec3 randDir(std::mt19937& rng) {
    std::uniform_real_distribution<float> u(-1.f, 1.f);
    for (;;) { Vec3 v{u(rng), u(rng), u(rng)}; if (v.lenSq() > 0.01f && v.lenSq() <= 1.f) return v.norm(); }
}

// ---------------------------------------------------------------------------
static void testMathAndSH() {
    std::printf("[math + SH]\n");
    Vec3 c = Vec3{1,0,0}.cross(Vec3{0,1,0});
    CHECK(c.x == 0.f && c.y == 0.f && c.z == 1.f, "cross = (%g %g %g)", c.x, c.y, c.z);

    // fibSphere: unit vectors, centred
    Vec3 mean{}; bool unit = true;
    for (int i = 0; i < 256; ++i) { Vec3 d = fibSphere(i, 256); unit &= approx(d.len(), 1.f, 1e-4f); mean = mean + d * (1.f / 256.f); }
    CHECK(unit, "fibSphere not unit length");
    CHECK(mean.len() < 0.02f, "fibSphere mean |%g|", mean.len());

    // Uniform white radiance => irradiance = pi * L for every normal
    SH::Probe p; const int N = 2048;
    for (int i = 0; i < N; ++i) SH::accumulate(p, fibSphere(i, N), {1,1,1});
    SH::normalize(p, N);
    std::mt19937 rng(1);
    float worst = 0.f;
    for (int k = 0; k < 20; ++k) { RGB e = SH::irradiance(p, randDir(rng)); worst = std::max(worst, std::fabs(e.r / PI - 1.f)); }
    CHECK(worst < 0.01f, "uniform radiance: worst relative error %g", worst);

    // Upper-hemisphere light: E(+y) ~ pi, E(-y) ~ 0 (L2 truncation => a few % ringing)
    SH::Probe h;
    for (int i = 0; i < N; ++i) { Vec3 d = fibSphere(i, N); SH::accumulate(h, d, d.y > 0 ? RGB{1,1,1} : RGB{}); }
    SH::normalize(h, N);
    RGB up = SH::irradiance(h, {0,1,0}), dn = SH::irradiance(h, {0,-1,0});
    std::printf("  hemisphere light: E(+y)=%.3f (pi=%.3f)  E(-y)=%.3f\n", up.r, PI, dn.r);
    CHECK(approx(up.r, PI, 0.15f * PI), "E(+y)=%g", up.r);
    CHECK(std::fabs(dn.r) < 0.25f, "E(-y)=%g", dn.r);
}

static void testLights() {
    std::printf("[lights]\n");
    Light l; l.type = Light::Type::Point; l.pos = {0,2,0}; l.intensity = 10.f; l.range = 10.f;
    float e[3];
    lightContrib(l, {0,0,0}, {0,1,0}, nullptr, e);
    float expect = 10.f * (1.f / (4.f + 1e-4f)) * (1.f - 2.f / 10.f);
    CHECK(approx(e[0], expect, 1e-4f), "point light overhead: %g vs %g", e[0], expect);
    lightContrib(l, {0,0,0}, {0,-1,0}, nullptr, e);
    CHECK(e[0] == 0.f, "back-facing surface lit: %g", e[0]);
    OccludeFn block = [](Vec3, Vec3) { return true; };
    lightContrib(l, {0,0,0}, {0,1,0}, block, e);
    CHECK(e[0] == 0.f, "occluded light contributes %g", e[0]);
    l.type = Light::Type::Spot; l.dir = {0,-1,0};
    lightContrib(l, {0,0,0}, {0,1,0}, nullptr, e);
    CHECK(e[0] > 0.f, "spot centre should be lit");
    lightContrib(l, {5,0,0}, {0,1,0}, nullptr, e);
    CHECK(e[0] == 0.f, "spot outside cone lit: %g", e[0]);
    l.type = Light::Type::Directional; l.dir = {0,-1,0}; l.intensity = 2.f;
    lightContrib(l, {0,0,0}, {0,1,0}, nullptr, e);
    CHECK(approx(e[0], 2.f, 1e-5f), "directional: %g", e[0]);
}

static void testClipmapScroll() {
    std::printf("[clipmap toroidal scroll]\n");
    GIConfig cfg; cfg.probeCountX = 5; cfg.probeCountY = 4; cfg.probeCountZ = 6;
    cfg.probeSpacing = 1.f; cfg.clipmapLevels = 2; cfg.clipmapScale = 2.f;
    ProbeGrid g; g.init(cfg);

    auto marker = [](int cx, int cy, int cz) { return 1000.f * cx + 100.f * cy + cz + 0.5f; };
    for (auto& lvl : g.clipmap.levels)
        for (int cz = lvl.baseZ; cz < lvl.baseZ + lvl.dimZ; ++cz)
        for (int cy = lvl.baseY; cy < lvl.baseY + lvl.dimY; ++cy)
        for (int cx = lvl.baseX; cx < lvl.baseX + lvl.dimX; ++cx) {
            SH::Probe& p = lvl.atCell(cx, cy, cz);
            p.c[0][0] = marker(cx, cy, cz); p.dirty = false;
        }

    auto& L0 = g.clipmap.levels[0];
    int oldBx = L0.baseX, oldBy = L0.baseY, oldBz = L0.baseZ;
    // move +3 cells in x, -2 in z, 0 in y at level 0
    g.clipmap.scroll({3.f * L0.spacing, 0.f, -2.f * L0.spacing}, cfg);
    CHECK(L0.baseX == oldBx + 3 && L0.baseY == oldBy && L0.baseZ == oldBz - 2,
          "base moved to (%d %d %d) from (%d %d %d)", L0.baseX, L0.baseY, L0.baseZ, oldBx, oldBy, oldBz);

    int dirty = 0, kept = 0, badPos = 0, badKeep = 0;
    for (int cz = L0.baseZ; cz < L0.baseZ + L0.dimZ; ++cz)
    for (int cy = L0.baseY; cy < L0.baseY + L0.dimY; ++cy)
    for (int cx = L0.baseX; cx < L0.baseX + L0.dimX; ++cx) {
        const SH::Probe& p = L0.atCell(cx, cy, cz);
        Vec3 w = L0.cellToWorld(cx, cy, cz);
        if (p.pos.x != w.x || p.pos.y != w.y || p.pos.z != w.z) ++badPos;
        bool wasInside = cx >= oldBx && cx < oldBx + L0.dimX && cy >= oldBy && cy < oldBy + L0.dimY &&
                         cz >= oldBz && cz < oldBz + L0.dimZ;
        if (wasInside) { ++kept; if (p.dirty || p.c[0][0] != marker(cx, cy, cz)) ++badKeep; }
        else if (!p.dirty || p.c[0][0] != 0.f) ++badKeep;
        if (p.dirty) ++dirty;
    }
    int total = L0.dimX * L0.dimY * L0.dimZ;
    int expectDirty = total - (L0.dimX - 3) * L0.dimY * (L0.dimZ - 2);
    CHECK(badPos == 0, "%d probes at the wrong world position", badPos);
    CHECK(badKeep == 0, "%d probes kept/reset incorrectly", badKeep);
    CHECK(dirty == expectDirty, "dirty=%d expected %d (of %d) — only the entering border should be dirty", dirty, expectDirty, total);
    std::printf("  level 0: %d of %d probes dirty after a (+3,0,-2) cell move\n", dirty, total);
}

// Reference render with the same shading as the fragment shader:
//   emissive + albedo/pi * (direct + indirect), filmic tone map, gamma 2.2.
// Rays that leave the scene show `sky` (display only - the core has no sky term).
// Writes <prefix>_final / _gi_only / _direct_only .ppm into outDir.
// View-space G-buffer (linear depth + normals) for a camera, by ray casting the scene.
struct GBuf {
    int W = 0, H = 0;
    std::vector<float> z;           // view depth, 0 = background
    std::vector<Vec3>  n;           // view-space normal
    std::vector<Hit>   hit;
    float tanHalfFovY = 0.577f, aspect = 1.f;
    AOInput input() const { AOInput i; i.width = W; i.height = H; i.viewZ = z.data(); i.normal = n.data(); i.tanHalfFovY = tanHalfFovY; i.aspect = aspect; return i; }
};

static GBuf makeGBuffer(const Demo::Scene& scene, Vec3 eye, Vec3 target, float fovDeg, int W, int H) {
    GBuf g; g.W = W; g.H = H;
    g.z.assign((size_t)W * H, 0.f); g.n.assign((size_t)W * H, Vec3{0,0,1}); g.hit.resize((size_t)W * H);
    Vec3 f = (target - eye).norm(), r = f.cross({0,1,0}).norm(), u = r.cross(f);
    g.tanHalfFovY = std::tan(fovDeg * PI / 180.f * 0.5f); g.aspect = (float)W / H;
    CastFn cast = scene.castFn();
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        float px = (2.f * (x + 0.5f) / W - 1.f) * g.tanHalfFovY * g.aspect, py = (1.f - 2.f * (y + 0.5f) / H) * g.tanHalfFovY;
        Vec3 d = (f + r * px + u * py).norm();
        Hit h = cast(eye, d, 80.f);
        size_t i = (size_t)y * W + x; g.hit[i] = h;
        if (!h.valid) continue;
        Vec3 rel = h.pos - eye;
        g.z[i] = rel.x * f.x + rel.y * f.y + rel.z * f.z;
        g.n[i] = { h.normal.x * r.x + h.normal.y * r.y + h.normal.z * r.z,
                   h.normal.x * u.x + h.normal.y * u.y + h.normal.z * u.z,
                   h.normal.x * f.x + h.normal.y * f.y + h.normal.z * f.z };
    }
    return g;
}

static void writePPM(const std::string& path, int W, int H, const std::vector<unsigned char>& rgb) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) { std::printf("  cannot write %s\n", path.c_str()); return; }
    std::fprintf(fp, "P6\n%d %d\n255\n", W, H);
    std::fwrite(rgb.data(), 1, rgb.size(), fp);
    std::fclose(fp);
}

// Reference render with the same shading as the fragment shader:
//   emissive + albedo/pi * direct + indirect * AO,  filmic tone map, gamma 2.2.
// Rays that leave the scene show `sky` (display only). With `ao` given, GTAO is applied to the
// indirect light only and two extra images are written (<prefix>_final_noao, <prefix>_ao).
// Writes <prefix>_final / _gi_only / _direct_only .ppm into outDir.
static void renderReference(const Demo::Scene& scene, const ProbeGrid& g, Vec3 eye, Vec3 target,
                            float exposure, RGB sky, const std::string& outDir, const std::string& prefix,
                            float giBoost = 1.f, const AOSettings* ao = nullptr)
{
    const int W = 800, H = 450;
    GBuf gb = makeGBuffer(scene, eye, target, 60.f, W, H);
    OccludeFn occ = scene.occludeFn();

    std::vector<float> aoMap((size_t)W * H, 1.f);
    if (ao && ao->enabled) computeGTAO(gb.input(), *ao, aoMap);

    auto tone = [&](float v, float ex) { v = 1.f - std::exp(-v * ex); return (unsigned char)(255.f * std::pow(clamp(v,0.f,1.f), 1.f / 2.2f) + 0.5f); };
    const char* names[5] = {"final", "gi_only", "direct_only", "final_noao", "ao"};
    std::vector<unsigned char> img[5];
    for (auto& v : img) v.resize((size_t)W * H * 3);

    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        size_t i = (size_t)y * W + x;
        const Hit& h = gb.hit[i];
        RGB direct{}, gi{}, em{}, giAO{};
        float a = aoMap[i];
        if (h.valid) {
            float de[3]; lightContrib(scene.light, h.pos, h.normal, occ, de);
            RGB E = g.sampleIrradiance(h.pos, h.normal);
            direct = h.mat.albedo * RGB{de[0], de[1], de[2]} * INV_PI;
            gi     = h.mat.albedo * E * INV_PI;
            RGB m  = (ao && ao->multiBounce) ? multiBounceAO(a, h.mat.albedo) : RGB{a, a, a};
            giAO   = gi * m;
            em     = h.mat.emissive * h.mat.emissiveStr;
        } else { em = sky; }
        RGB col[5] = {em + direct + giAO, em + giAO, em + direct, em + direct + gi, {a, a, a}};
        for (int m = 0; m < 5; ++m) {
            unsigned char* o = &img[m][i * 3];
            if (m == 4) { unsigned char v = (unsigned char)(255.f * clamp(a, 0.f, 1.f) + 0.5f); o[0] = o[1] = o[2] = v; continue; }
            float ex = (m == 1) ? exposure * giBoost : exposure;   // panel 1 = GI only
            o[0] = tone(col[m].r, ex); o[1] = tone(col[m].g, ex); o[2] = tone(col[m].b, ex);
        }
    }
    const int count = ao ? 5 : 3;
    for (int m = 0; m < count; ++m) writePPM(outDir + "/" + prefix + "_" + names[m] + ".ppm", W, H, img[m]);
    std::printf("  wrote %s_{final,gi_only,direct_only%s}.ppm to %s\n", prefix.c_str(), ao ? ",final_noao,ao" : "", outDir.c_str());
}

static void testSceneAndGI(const std::string& outDir) {
    std::printf("[scene + GI]\n");
    Demo::Scene scene; scene.buildRoom();
    GIConfig cfg = Demo::demoConfig();
    ProbeGrid g; g.init(cfg);
    g.cast = scene.castFn(); g.occlude = scene.occludeFn(); g.lights = {scene.light};
    g.clipmap.scroll({0.f, 1.8f, 3.5f}, cfg);
    resolveAll(g);
    CHECK(g.dirtyCount() == 0, "dirty left: %d", g.dirtyCount());

    // validity masking: invalid <=> probe position strictly inside some box
    int wrongMask = 0, invalid = 0, total = 0;
    for (auto& lvl : g.clipmap.levels)
        for (auto& p : lvl.probes) {
            bool inside = false;
            for (auto& b : scene.boxes) inside |= Demo::insideSolid(b, p.pos);
            ++total; invalid += p.valid ? 0 : 1;
            if (inside == p.valid) ++wrongMask;
        }
    std::printf("  %d of %d probes masked out (inside walls/boxes)\n", invalid, total);
    CHECK(wrongMask == 0, "%d probes with the wrong validity", wrongMask);
    CHECK(invalid > 0, "no probes were masked");

    // colour bleeding: floor near the red wall is redder than floor near the green wall
    RGB left  = g.sampleIrradiance({-3.4f, 0.f, 0.5f}, {0,1,0});
    RGB right = g.sampleIrradiance({ 3.4f, 0.f, 0.5f}, {0,1,0});
    float rl = left.r / left.g, rr = right.r / right.g;
    std::printf("  floor GI near red wall  = (%.3f %.3f %.3f)  r/g=%.2f\n", left.r,  left.g,  left.b,  rl);
    std::printf("  floor GI near green wall= (%.3f %.3f %.3f)  r/g=%.2f\n", right.r, right.g, right.b, rr);
    CHECK(rl > rr * 1.3f, "no colour bleeding: r/g left %.2f vs right %.2f", rl, rr);
    CHECK(left.g > 0.01f && right.g > 0.01f, "GI is ~zero");

    // sanity: a probe-lit point must be darker than the direct light on the same point (one bounce)
    float e[3]; lightContrib(scene.light, {0,0,0}, {0,1,0}, scene.occludeFn(), e);
    RGB fl = g.sampleIrradiance({0.f, 0.f, 0.f}, {0,1,0});
    std::printf("  floor centre: direct E=%.3f  indirect E=%.3f\n", e[0], fl.r);
    CHECK(fl.r < e[0], "indirect %.3f should be less than direct %.3f", fl.r, e[0]);

    // atlas mirror == CPU sampler
    SwagGI::AtlasInfo ai = SwagGI::atlasInfo(g);
    std::vector<float> atlas; SwagGI::packAtlas(g, atlas);
    SwagGI::GpuLevels U = SwagGI::gpuLevels(g);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> ux(-5.f, 5.f), uy(0.f, 4.5f);
    float worst = 0.f;
    for (int k = 0; k < 2000; ++k) {
        Vec3 pos{ux(rng), uy(rng), ux(rng)}, n = randDir(rng);
        RGB a = g.sampleIrradiance(pos, n), b = mirrorSample(atlas, ai.width, U, cfg.normalBias, cfg.visibilityWeighting ? cfg.visMargin : 0.f, pos, n);
        worst = std::max(worst, std::fabs(a.r - b.r) + std::fabs(a.g - b.g) + std::fabs(a.b - b.b));
    }
    std::printf("  CPU sampler vs atlas-mirror (GLSL logic): worst abs diff %.2e over 2000 samples\n", worst);
    CHECK(worst < 1e-3f, "atlas mirror disagrees: %g", worst);

    if (!outDir.empty())
        {
        AOSettings ao = GISettings::preset(Quality::High).ao;
        renderReference(scene, g, {0.f, 1.8f, 3.5f}, {0.f, 1.5f, -2.f}, 1.2f, {}, outDir, "room", 1.f, &ao);
    }
}


// Sun through a small window: the only light source is a directional light, so
// everything the sun does not hit directly is lit by probe bounce light alone.
static void testSunRoom(const std::string& outDir) {
    std::printf("[sun through a window]\n");
    Demo::Scene scene; scene.buildSunRoom();
    GIConfig cfg = Demo::demoConfig();
    cfg.raysPerProbe = 512;   // the sun patch is a small bright target
    cfg.probeCountX = 14; cfg.probeCountY = 8; cfg.probeCountZ = 14;   // level 0 (11 m) spans the whole 6 m room
    ProbeGrid g; g.init(cfg);
    g.cast = scene.castFn(); g.occlude = scene.occludeFn(); g.lights = {scene.light};
    const RGB skyCol = {1.1f, 1.5f, 2.1f};
    g.setSky([skyCol](Vec3) { return skyCol; });   // uniform sky seen through the window
    const Vec3 eye{-2.5f, 1.6f, 2.5f}, target{1.0f, 0.9f, -0.5f};
    g.clipmap.scroll({0.f, 1.6f, 0.f}, cfg);   // window centred on the room (camera is only used for the picture)
    resolveAll(g);

    OccludeFn occ = scene.occludeFn();
    auto direct = [&](Vec3 p, Vec3 n) { float e[3]; lightContrib(scene.light, p, n, occ, e); return e[0]; };
    auto lum = [](RGB c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; };

    // 1) the sun only reaches the floor through the window
    float patchDirect = 0.f, patchX = 0.f, patchZ = 0.f;
    for (float x = -2.f; x <= 2.5f; x += 0.1f) for (float z = -2.f; z <= 2.5f; z += 0.1f) {
        float e = direct({x, 0.02f, z}, {0,1,0});
        if (e > patchDirect) { patchDirect = e; patchX = x; patchZ = z; }
    }
    std::printf("  sun patch peak on floor at (%.1f, 0, %.1f): direct E=%.2f\n", patchX, patchZ, patchDirect);
    CHECK(patchDirect > 3.f, "sun never reaches the floor (E=%.2f)", patchDirect);
    CHECK(direct({-2.5f, 0.02f, 0.f}, {0,1,0}) == 0.f, "floor far from the window should be in shadow");
    CHECK(direct({0.f, 3.2f, 0.f}, {0,-1,0}) == 0.f, "ceiling gets no direct sun");

    // 2) bounce light reaches places the sun never touches
    struct Spot { const char* name; Vec3 p, n; } spots[] = {
        {"ceiling above rug",        {0.f, 3.2f, 0.f},   {0,-1,0}},
        {"left wall",                {-3.f, 1.5f, 0.f},  {1,0,0}},
        {"back wall",                {0.f, 1.5f, -3.f},  {0,0,1}},
        {"cabinet face towards rug", {-1.8f, 0.7f, -2.2f}, {1,0,0}},
    };
        for (auto& sp : spots) {
        RGB e = g.sampleIrradiance(sp.p, sp.n);
        std::printf("  %-26s direct E=%.2f   indirect E=(%.2f %.2f %.2f)\n", sp.name, direct(sp.p, sp.n), e.r, e.g, e.b);
        CHECK(direct(sp.p, sp.n) == 0.f, "%s unexpectedly sunlit", sp.name);
        // one bounce off a ~2 m^2 patch: expect a fraction of a percent to a few percent of the sun's irradiance
        CHECK(lum(e) > 0.0008f * patchDirect, "%s gets no bounce light (%.4f vs sun E %.2f)", sp.name, lum(e), patchDirect);
    }

    // 3) the red rug tints the bounce: left wall is redder than the sun colour alone would make it
    RGB wallE = g.sampleIrradiance({-3.f, 1.5f, 0.f}, {1,0,0});
    float wallRG = wallE.r / wallE.g, sunRG = scene.light.color.r / scene.light.color.g;
    std::printf("  left wall bounce r/g = %.2f   (sun colour r/g = %.2f)\n", wallRG, sunRG);
    CHECK(wallRG > sunRG * 1.25f, "no red bounce: wall r/g %.2f vs sun %.2f", wallRG, sunRG);

    // 4) no light leaking in from the sunlit outside: the strip of back wall just under
    //    the ceiling must not be much brighter than the wall a metre lower
    {
        float hi = lum(g.sampleIrradiance({1.45f, 3.12f, -3.f}, {0,0,1}));
        float lo = lum(g.sampleIrradiance({1.45f, 2.30f, -3.f}, {0,0,1}));
        std::printf("  back wall under ceiling E=%.3f vs 0.8 m lower E=%.3f\n", hi, lo);
        CHECK(hi < 2.0f * lo + 0.02f, "light leak under the ceiling: %.3f vs %.3f", hi, lo);
    }

    if (!outDir.empty())
        {
        AOSettings ao = GISettings::preset(Quality::High).ao;
        renderReference(scene, g, eye, target, 0.9f, skyCol, outDir, "sun", 4.f, &ao);
    }
}

// Emissive surfaces and sky must enter the irradiance with the right magnitude:
//   uniform sky radiance L over the upper hemisphere  -> E(up)   = pi * L
//   emissive floor of radiance L below a surface      -> E(down) = pi * L
static void testEmissiveAndSky() {
    std::printf("[emissive + sky]\n");
    GIConfig cfg = Demo::demoConfig();
    cfg.raysPerProbe = 256;

    {   // sky only: black (albedo 0) floor
        Demo::Scene sc; sc.boxes.clear(); sc.lampIndex = sc.rodIndex = -1;
        sc.boxes.push_back({{-40,-1,-40}, {40,0,40}, {0,0,0}});
        ProbeGrid g; g.init(cfg); g.cast = sc.castFn(); g.occlude = sc.occludeFn();
        g.setSky([](Vec3) { return RGB{1.f, 1.f, 1.f}; });
        g.clipmap.scroll({0,1,0}, cfg); resolveAll(g);
        RGB e = g.sampleIrradiance({0.f, 1.f, 0.f}, {0,1,0});
        std::printf("  uniform sky L=1: E(up)=%.3f (expect pi=%.3f)\n", e.g, PI);
        CHECK(approx(e.g, PI, 0.12f), "sky irradiance %.3f", e.g);
        RGB d = g.sampleIrradiance({0.f, 1.f, 0.f}, {0,-1,0});
        CHECK(d.g < 0.15f, "sky leaking into the downward hemisphere: %.3f", d.g);
    }
    {   // emissive floor, no lights, no sky
        Demo::Scene sc; sc.boxes.clear(); sc.lampIndex = sc.rodIndex = -1;
        sc.boxes.push_back({{-40,-1,-40}, {40,0,40}, {0,0,0}, {1.f, 0.5f, 0.25f}, 2.f});
        ProbeGrid g; g.init(cfg); g.cast = sc.castFn(); g.occlude = sc.occludeFn();
        g.clipmap.scroll({0,1,0}, cfg); resolveAll(g);
        RGB e = g.sampleIrradiance({0.f, 1.f, 0.f}, {0,-1,0});
        std::printf("  emissive floor (2,1,0.5): E(down)=(%.2f %.2f %.2f) (expect %.2f %.2f %.2f)\n",
                    e.r, e.g, e.b, 2*PI, PI, PI/2);
        CHECK(approx(e.r, 2*PI, 0.35f) && approx(e.g, PI, 0.2f) && approx(e.b, PI/2, 0.12f), "emissive irradiance off");
    }
}

// Importance sampling. Unbiased always; it pays off when the light is concentrated.
// Scene: black open floor under a small, very bright sky patch (a "window"/sun glow).
// Same 48-ray budget, error vs a 4096-ray reference:
//   * uniform Fibonacci: a ~10 degree patch is hit by 0-2 rays -> aliasing
//   * importance sampling, re-resolving with the previous SH as pdf: rays follow the patch
static void testImportanceSampling() {
    std::printf("[importance sampling]\n");
    Demo::Scene sc; sc.boxes.clear(); sc.lampIndex = sc.rodIndex = -1;
    sc.boxes.push_back({{-40,-1,-40}, {40,0,40}, {0,0,0}});
    const Vec3 sunDir = Vec3{0.6f, 0.5f, 0.2f}.norm();
    auto sky = [sunDir](Vec3 d) { return d.dot(sunDir) > 0.985f ? RGB{60.f, 55.f, 45.f} : RGB{0.2f, 0.25f, 0.3f}; };

    auto build = [&](int rays, bool is) {
        GIConfig cfg = Demo::demoConfig();
        cfg.raysPerProbe = rays; cfg.importanceSampling = is; cfg.importanceMix = 0.5f;
        auto* g = new ProbeGrid; g->init(cfg);
        g->cast = sc.castFn(); g->occlude = sc.occludeFn(); g->setSky(sky);
        g->clipmap.scroll({0.f, 1.f, 0.f}, cfg);
        return g;
    };
    std::unique_ptr<ProbeGrid> ref(build(8192, false)); resolveAll(*ref);

    std::mt19937 rng(11);
    std::uniform_real_distribution<float> ux(-3.f, 3.f), uy(0.4f, 2.5f);
    std::vector<std::pair<Vec3, Vec3>> pts;
    while (pts.size() < 300) { Vec3 n = randDir(rng); if (n.y < -0.3f) n.y = -n.y; pts.push_back({{ux(rng), uy(rng), ux(rng)}, n}); }
    auto err = [&](const ProbeGrid& g) {
        double se = 0, sr = 0;
        for (auto& [p, n] : pts) {
            RGB a = g.sampleIrradiance(p, n), b = ref->sampleIrradiance(p, n);
            double da = a.r + a.g + a.b, db = b.r + b.g + b.b;
            se += (da - db) * (da - db); sr += db * db;
        }
        return std::sqrt(se / std::max(sr, 1e-9));
    };

    const int R = 48;
    std::unique_ptr<ProbeGrid> u(build(R, false)), s(build(R, true));
    resolveAll(*u); resolveAll(*s);                      // pass 1: no history -> both uniform
    double e1 = err(*s);
    for (int k = 0; k < 3; ++k) { s->invalidateAll(); resolveAll(*s); }   // re-resolves guided by the previous SH
    double eU = err(*u), eI = err(*s);
    std::printf("  %d rays/probe, rel. RMS error: uniform %.3f   importance (1st pass %.3f, 4th pass %.3f)\n", R, eU, e1, eI);
    CHECK(eI < 0.7 * eU, "importance sampling gain too small (%.3f vs %.3f)", eI, eU);
}

// Engine-integration behaviour: update budget + priority, parallelFor hook,
// temporal accumulation.
static void testEngineHooks() {
    std::printf("[engine hooks]\n");
    Demo::Scene scene; scene.buildSunRoom();
    auto make = [&](ProbeGrid& g, GIConfig cfg) {
        g.init(cfg); g.cast = scene.castFn(); g.occlude = scene.occludeFn(); g.lights = {scene.light};
        g.setSky([](Vec3) { return RGB{1.1f, 1.5f, 2.1f}; });
        g.clipmap.scroll({0.f, 1.6f, 0.f}, cfg);
    };

    // 1) budgeted update resolves the probes NEAREST the focus first
    {
        ProbeGrid g; make(g, Demo::demoConfig());
        g.focus = {2.f, 1.f, 2.f};
        updateProbes(g, 50);
        float worstDone = 0.f, bestPending = 1e30f;
        for (auto& p : g.clipmap.levels[0].probes) {
            float d = (p.pos - g.focus).len();
            if (!p.dirty) worstDone = std::max(worstDone, d); else bestPending = std::min(bestPending, d);
        }
        std::printf("  budget 50: farthest resolved %.2f m, nearest pending %.2f m\n", worstDone, bestPending);
        CHECK(g.lastUpdated == 50, "budget not honoured: %d", g.lastUpdated);
        CHECK(worstDone <= bestPending + 1e-4f, "probes were not resolved nearest-first");
    }
    // 2) parallelFor hook: same result as serial (order independent), body called once per probe
    {
        ProbeGrid a, b; make(a, Demo::demoConfig()); make(b, Demo::demoConfig());
        int calls = 0;
        b.parallelGrain = 3;
        b.parallelFor = [&](int first, int last, int grain, const ProbeGrid::RangeFn& body) {   // reversed chunk order, odd chunk size
            for (int e = last; e > first; e -= grain) { int s = std::max(first, e - grain); body(s, e); calls += e - s; } };
        updateProbes(a, INT_MAX); updateProbes(b, INT_MAX);
        float worst = 0.f;
        for (size_t l = 0; l < a.clipmap.levels.size(); ++l)
            for (size_t i = 0; i < a.clipmap.levels[l].probes.size(); ++i)
                for (int c = 0; c < 9; ++c) for (int ch = 0; ch < 3; ++ch)
                    worst = std::max(worst, std::fabs(a.clipmap.levels[l].probes[i].c[c][ch] - b.clipmap.levels[l].probes[i].c[c][ch]));
        std::printf("  parallelFor hook: %d calls, max coefficient diff vs serial %.2e\n", calls, worst);
        CHECK(calls == b.lastUpdated && calls == a.lastUpdated, "hook call count %d", calls);
        CHECK(worst < 1e-4f, "parallel result differs from serial: %g", worst);
    }
    // 3) temporal accumulation: re-resolving with alpha<1 converges to the reference
    //    (uniform rays are identical each pass, so use importance sampling's jitter)
    {
        GIConfig cfg = Demo::demoConfig(); cfg.raysPerProbe = 32; cfg.importanceSampling = true; cfg.importanceMix = 0.5f;
        GIConfig ref = Demo::demoConfig(); ref.raysPerProbe = 2048;
        ProbeGrid r; make(r, ref); updateProbes(r, INT_MAX);
        auto err = [&](const ProbeGrid& g) {
            double se = 0, sr = 0;
            for (size_t i = 0; i < g.clipmap.levels[0].probes.size(); ++i) {
                const auto &pa = g.clipmap.levels[0].probes[i], &pb = r.clipmap.levels[0].probes[i];
                if (!pa.valid) continue;
                for (int ch = 0; ch < 3; ++ch) { double d = pa.c[0][ch] - pb.c[0][ch]; se += d * d; sr += pb.c[0][ch] * pb.c[0][ch]; }
            }
            return std::sqrt(se / std::max(sr, 1e-9));
        };
        ProbeGrid one, acc; cfg.temporalAlpha = 1.f; make(one, cfg); cfg.temporalAlpha = 0.35f; make(acc, cfg);
        updateProbes(one, INT_MAX); updateProbes(acc, INT_MAX);
        for (int k = 0; k < 8; ++k) { one.invalidateAll(); updateProbes(one, INT_MAX); acc.invalidateAll(); updateProbes(acc, INT_MAX); }
        double eo = err(one), ea = err(acc);
        std::printf("  DC error vs 2048-ray ref after 9 passes @32 rays: replace %.3f   temporal(0.35) %.3f\n", eo, ea);
        CHECK(ea < eo, "temporal accumulation did not reduce error (%.3f vs %.3f)", ea, eo);
    }
}


// GTAO reference: no false occlusion on flat ground, strong darkening in a crease that
// fades out beyond the radius, bypass when disabled, multi-bounce monotonic.
static void testGTAO(const std::string& outDir) {
    std::printf("[GTAO]\n");
    AOSettings ao; ao.radius = 0.6f; ao.slices = 3; ao.steps = 8; ao.blurRadius = 2; ao.power = 1.f;

    {   // flat ground seen at a grazing angle
        Demo::Scene sc; sc.boxes.clear(); sc.lampIndex = sc.rodIndex = -1;
        sc.boxes.push_back({{-50,-1,-50}, {50,0,50}, {0.5f,0.5f,0.5f}});
        GBuf gb = makeGBuffer(sc, {0.f, 1.5f, 0.f}, {0.f, 0.3f, -4.f}, 60.f, 320, 180);
        std::vector<float> out; computeGTAO(gb.input(), ao, out);
        double sum = 0; float mn = 1.f; int n = 0;
        for (size_t i = 0; i < out.size(); ++i) if (gb.z[i] > 0.f) { sum += out[i]; mn = std::min(mn, out[i]); ++n; }
        std::printf("  flat ground: mean AO %.3f, min %.3f over %d px\n", sum / n, mn, n);
        CHECK(sum / n > 0.97, "flat ground is darkened: mean %.3f", sum / n);
        CHECK(mn > 0.88f, "flat ground has dark pixels: min %.3f", mn);
        std::vector<float> off; AOSettings dis = ao; dis.enabled = false; computeGTAO(gb.input(), dis, off);
        bool allOne = std::all_of(off.begin(), off.end(), [](float v) { return v == 1.f; });
        CHECK(allOne, "disabled AO must return exactly 1");
    }
    {   // floor meeting a wall at z = -3
        Demo::Scene sc; sc.boxes.clear(); sc.lampIndex = sc.rodIndex = -1;
        sc.boxes.push_back({{-50,-1,-50}, {50,0,50}, {0.5f,0.5f,0.5f}});
        sc.boxes.push_back({{-50,0,-3.5f}, {50,6,-3.f}, {0.5f,0.5f,0.5f}});
        GBuf gb = makeGBuffer(sc, {0.f, 1.6f, 1.0f}, {0.f, 0.6f, -3.f}, 60.f, 480, 270);
        std::vector<float> out; computeGTAO(gb.input(), ao, out);
        // average AO of floor pixels by distance to the wall
        const float edges[] = {0.f, 0.06f, 0.15f, 0.3f, 0.5f, 0.9f, 1.6f};
        double bin[6] = {}; int cnt[6] = {};
        for (size_t i = 0; i < out.size(); ++i) {
            const Hit& h = gb.hit[i];
            if (!h.valid || h.normal.y < 0.99f) continue;
            float d = h.pos.z + 3.f;
            for (int b = 0; b < 6; ++b) if (d >= edges[b] && d < edges[b + 1]) { bin[b] += out[i]; ++cnt[b]; }
        }
        std::printf("  crease, mean AO by distance to wall:");
        for (int b = 0; b < 6; ++b) { bin[b] = cnt[b] ? bin[b] / cnt[b] : -1; std::printf("  [%.2f-%.2f m] %.3f (%d px)", edges[b], edges[b+1], bin[b], cnt[b]); }
        std::printf("\n");
        CHECK(cnt[0] > 20 && cnt[5] > 200, "crease test saw too few pixels");
        CHECK(bin[0] > 0.3 && bin[0] < 0.8, "AO at the crease should be about 0.5, got %.3f", bin[0]);
        CHECK(bin[0] < bin[1] && bin[1] < bin[2] && bin[2] < bin[3] + 0.02 && bin[3] < bin[4] + 0.02, "AO not increasing away from the crease");
        CHECK(bin[5] > 0.97, "AO should vanish beyond the radius, got %.3f", bin[5]);
        if (!outDir.empty()) {
            std::vector<unsigned char> img(out.size() * 3);
            for (size_t i = 0; i < out.size(); ++i) { unsigned char v = (unsigned char)(255.f * clamp(out[i], 0.f, 1.f)); img[i*3] = img[i*3+1] = img[i*3+2] = v; }
            writePPM(outDir + "/gtao_crease.ppm", gb.W, gb.H, img);
        }
    }
    // multi-bounce
    CHECK(approx(multiBounceAO(0.4f, 0.f), 0.4f, 0.1f), "multibounce must not change black surfaces much");
    CHECK(multiBounceAO(0.4f, 0.9f) > multiBounceAO(0.4f, 0.1f) && multiBounceAO(0.4f, 0.9f) > 0.4f, "multi-bounce should brighten bright surfaces");
    CHECK(multiBounceAO(1.f, 0.8f) <= 1.0001f, "multi-bounce must not exceed 1 for ao=1");
}

// Dark room, no lights: three coloured emissive cubes must light the room by bounce alone.
static void testEmissiveRoom(const std::string& outDir) {
    std::printf("[emissive-only dark room]\n");
    Demo::Scene scene; scene.buildEmissiveRoom();
    SwagGI::TriScene ts; scene.fillTriScene(ts);
    GIConfig cfg = Demo::demoConfig(); cfg.raysPerProbe = 256;
    ProbeGrid g; g.init(cfg); g.cast = ts.castFn(); g.occlude = ts.occludeFn(); g.lights = {};
    g.clipmap.scroll({0.f, 1.8f, 0.f}, cfg);
    for (int i = 0; i < 3; ++i) { g.invalidateAll(); updateProbes(g, 1 << 30); }   // a few bounces' worth of passes

    auto E = [&](Vec3 p, Vec3 n) { return g.sampleIrradiance(p, n); };
    // Walls next to each cube, facing into the room, at the cube's height.
    RGB eR = E({-3.98f, 0.6f, -2.2f}, {1, 0, 0});     // left wall beside the red cube
    RGB eG = E({ 3.98f, 0.6f, -2.2f}, {-1, 0, 0});    // right wall beside the green cube
    RGB eFar = E({0.f, 0.6f, -3.98f}, {0, 0, 1});     // back wall centre
    std::printf("  wall beside red   E=(%.3f %.3f %.3f)\n", eR.r, eR.g, eR.b);
    std::printf("  wall beside green E=(%.3f %.3f %.3f)\n", eG.r, eG.g, eG.b);
    std::printf("  back wall middle  E=(%.3f %.3f %.3f)\n", eFar.r, eFar.g, eFar.b);
    CHECK(eR.r > 1.5f * eR.g && eR.r > 1.5f * eR.b, "wall beside the red cube should be red");
    CHECK(eG.g > 1.5f * eG.r && eG.g > 1.5f * eG.b, "wall beside the green cube should be green");
    CHECK(eR.r + eR.g + eR.b > 0.1f, "light must actually reach the wall");

    // falloff away from the red cube along the floor
    float prev = 1e9f; bool mono = true;
    for (float d : {0.8f, 1.6f, 2.8f}) {
        RGB e = E({-2.8f + d, 0.02f, -2.2f}, {0, 1, 0});
        std::printf("  floor %.1f m from red cube: R=%.3f\n", d, e.r);
        mono = mono && e.r < prev; prev = e.r;
    }
    CHECK(mono, "red irradiance should fall off with distance from the cube");

    // switching the cubes off must leave the room black
    for (int i = 6; i < 9; ++i) scene.boxes[i].emissiveStr = 0.f;
    scene.fillTriScene(ts);
    g.invalidateAll(); updateProbes(g, 1 << 30);
    RGB off = E({-3.98f, 0.6f, -2.2f}, {1, 0, 0});
    CHECK(off.r + off.g + off.b < 1e-3f, "room with no emitters and no lights must be black (%.4f)", off.r);
    for (int i = 6; i < 9; ++i) scene.boxes[i].emissiveStr = 8.f;
    scene.fillTriScene(ts);

    if (!outDir.empty()) {
        for (int mode = 0; mode < 2; ++mode) {
            GIConfig c2 = cfg; c2.visibilityWeighting = mode == 1;
            ProbeGrid h; h.init(c2); h.cast = ts.castFn(); h.occlude = ts.occludeFn(); h.lights = {};
            h.clipmap.scroll({0.f, 1.8f, 3.5f}, c2);
            for (int i = 0; i < 3; ++i) { h.invalidateAll(); updateProbes(h, 1 << 30); }
            AOSettings ao = GISettings::preset(Quality::High).ao;
            renderReference(scene, h, {0.f, 1.8f, 3.6f}, {0.f, 1.2f, -2.f}, 1.5f, {}, outDir, mode ? "emis_vis" : "emis_novis", 1.f, &ao);
        }
    }
}

// TriScene (tinybvh) must agree with the analytic box scene.
static void testTriScene() {
    std::printf("[TriScene / tinybvh vs analytic boxes]\n");
    Demo::Scene sc; sc.buildSunRoom();
    SwagGI::TriScene ts; sc.fillTriScene(ts);
    CastFn a = sc.castFn(), b = ts.castFn();
    OccludeFn oa = sc.occludeFn(), ob = ts.occludeFn();
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> up(-3.6f, 3.6f), uy(0.1f, 3.8f);
    int n = 20000, mism = 0, occMism = 0, insideMism = 0, insidePts = 0;
    for (int i = 0; i < n; ++i) {
        Vec3 o = {up(rng), uy(rng), up(rng)}, d = randDir(rng);
        Hit ha = a(o, d, 30.f), hb = b(o, d, 30.f);
        if (!ha.inside && !hb.inside) {
            bool same = ha.valid == hb.valid;
            if (same && ha.valid)
                same = std::fabs(ha.t - hb.t) < 1e-3f && (ha.normal - hb.normal).len() < 1e-4f &&
                       ha.mat.albedo.r == hb.mat.albedo.r && ha.mat.emissiveStr == hb.mat.emissiveStr;
            mism += !same;
        }
        Vec3 q = {up(rng), uy(rng), up(rng)};
        if (!ha.inside) occMism += oa(o, q) != ob(o, q);   // shadow rays start on surfaces, never inside solids
        if (i % 10 == 0) {          // probe-style masking: fraction of rays that start inside solid
            int ia = 0, ib = 0;
            for (int k = 0; k < 64; ++k) { Vec3 dd = randDir(rng); ia += a(o, dd, 30.f).inside; ib += b(o, dd, 30.f).inside; }
            insidePts += ia > 0;
            insideMism += (ia * 8 > 64) != (ib * 8 > 64);
        }
    }
    std::printf("  %zu triangles; %d rays: hit mismatches %d, shadow mismatches %d; probe-masking mismatches %d of %d points (%d inside solid)\n",
                ts.triangleCount(), n, mism, occMism, insideMism, n / 10, insidePts);
    CHECK(mism <= n / 1000, "cast mismatches %d", mism);
    CHECK(insideMism <= n / 1000 / 10 + 2, "inside mismatches %d", insideMism);
    CHECK(occMism <= n / 1000, "occlude mismatches %d", occMism);
}

// The RGBA8 G-buffer the raylib passes use must keep enough precision for AO.
static void testGBufferPacking() {
    std::printf("[GTAO G-buffer packing]\n");
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1.f, 1.f), ud(0.05f, 39.f);
    float worstDeg = 0.f, worstZ = 0.f;
    for (int i = 0; i < 20000; ++i) {
        Vec3 n = randDir(rng); float z = ud(rng);
        Vec3 n2; float z2; unpackGBuffer(packGBuffer(n, z, 40.f), 40.f, n2, z2);
        worstDeg = std::max(worstDeg, std::acos(clamp(n.x*n2.x + n.y*n2.y + n.z*n2.z, -1.f, 1.f)) * 180.f / PI);
        worstZ = std::max(worstZ, std::fabs(z - z2));
    }
    std::printf("  worst normal error %.2f deg, worst depth error %.2f mm\n", worstDeg, worstZ * 1000.f);
    CHECK(worstDeg < 1.0f, "normal packing error %.2f deg", worstDeg);
    CHECK(worstZ < 0.001f, "depth packing error %.4f m", worstZ);
    Vec3 n; float z;
    unpackGBuffer(packGBuffer({0,0,1}, 40.f, 40.f), 40.f, n, z);
    CHECK(z == 0.f, "max depth must decode as background");
    unpackGBuffer(packGBuffer({0,1,0}, 0.f, 40.f), 40.f, n, z);
    CHECK(z == 0.f, "zero depth must decode as background");

    // AO computed from the quantised buffer must match AO from the exact buffer
    Demo::Scene sc; sc.boxes.clear(); sc.lampIndex = sc.rodIndex = -1;
    sc.boxes.push_back({{-50,-1,-50}, {50,0,50}, {0.5f,0.5f,0.5f}});
    sc.boxes.push_back({{-50,0,-3.5f}, {50,6,-3.f}, {0.5f,0.5f,0.5f}});
    sc.boxes.push_back({{0.5f,0,-1.5f}, {1.5f,1.f,-0.5f}, {0.5f,0.5f,0.5f}});
    GBuf gb = makeGBuffer(sc, {0.f, 1.6f, 1.0f}, {0.f, 0.6f, -3.f}, 60.f, 320, 180);
    AOSettings ao; ao.slices = 3; ao.steps = 8; ao.blurRadius = 2;
    std::vector<float> exact; computeGTAO(gb.input(), ao, exact);
    GBuf q = gb;
    // the packing stores WORLD normals; ours are view space, so quantise those directly (same code path)
    for (size_t i = 0; i < q.z.size(); ++i) {
        if (q.z[i] <= 0.f) continue;
        Vec3 nn; float zz; unpackGBuffer(packGBuffer(gb.n[i], gb.z[i], ao.maxDepth), ao.maxDepth, nn, zz);
        q.n[i] = nn; q.z[i] = zz;
    }
    std::vector<float> quant; computeGTAO(q.input(), ao, quant);
    double diff = 0; int cnt = 0;
    for (size_t i = 0; i < exact.size(); ++i) if (gb.z[i] > 0.f) { diff += std::fabs(exact[i] - quant[i]); ++cnt; }
    std::printf("  mean |AO(exact) - AO(8-bit buffer)| = %.4f\n", diff / cnt);
    CHECK(diff / cnt < 0.01, "quantised G-buffer changes AO too much: %.4f", diff / cnt);
}


// Settings: presets, validation, text round trip, structural change detection.
static void testSettings() {
    std::printf("[settings]\n");
    using namespace SwagGI;
    // presets get strictly more expensive
    SettingsCost prev{};
    for (Quality q : {Quality::Low, Quality::Medium, Quality::High, Quality::Ultra}) {
        GISettings s = GISettings::preset(q); SettingsCost c = s.estimateCost();
        std::printf("  %-6s probes %5d  atlas %dx%d (%.2f MB)  rays/frame %6d  full refresh %3d frames  AO %s\n",
                    qualityName(q), c.probes, c.atlasWidth, c.atlasHeight, c.atlasMB, c.rayBudgetPerFrame, c.fullRefreshFrames, s.ao.enabled ? "on" : "off");
        CHECK(c.probes >= prev.probes && c.rayBudgetPerFrame >= prev.rayBudgetPerFrame, "%s is not more expensive than the previous preset", qualityName(q));
        CHECK(c.atlasHeight <= 4096 && c.atlasWidth <= 4096, "%s atlas too big for a texture", qualityName(q));
        prev = c;
    }
    CHECK(GISettings::preset(Quality::Medium).gi.sameLayout(Demo::demoConfig()), "Medium must equal the demo layout");

    // round trip
    GISettings a = GISettings::preset(Quality::High);
    a.gi.raysPerProbe = 77; a.ao.radius = 0.9f; a.ao.enabled = false; a.refreshQuality();
    CHECK(a.quality == Quality::Custom, "editing a field should make the quality Custom");
    GISettings b; std::vector<std::string> errs;
    bool ok = b.parse(a.serialize(), &errs);
    CHECK(ok && errs.empty(), "serialize -> parse failed");
    CHECK(b.serialize() == a.serialize(), "round trip changed the settings");
    // partial file on top of a preset
    GISettings c; ok = c.parse("quality = Ultra\n# comment\nao.enabled = off ; trailing comment\ngi.raysPerProbe = 100000\n", &errs);
    CHECK(ok, "valid partial file rejected");
    CHECK(c.gi.probeCountX == GISettings::preset(Quality::Ultra).gi.probeCountX && !c.ao.enabled, "preset + overrides not applied");
    CHECK(c.gi.raysPerProbe == 1024, "out-of-range value was not clamped (%d)", c.gi.raysPerProbe);
    CHECK(c.quality == Quality::Custom, "overridden preset should read as Custom");
    // bad input leaves a report and never half-applies
    GISettings d = GISettings::preset(Quality::Low); errs.clear();
    ok = d.parse("gi.nonsense = 3\nao.radius = abc\nquality = Bogus\nnot a line\n", &errs);
    std::printf("  bad file produced %zu error(s)\n", errs.size());
    CHECK(!ok && errs.size() == 4, "expected 4 errors, got %zu", errs.size());
    CHECK(d.serialize() == GISettings::preset(Quality::Low).serialize(), "bad parse must not change valid fields");
    // layout detection and live reconfigure
    GIConfig g1 = Demo::demoConfig(), g2 = g1; g2.raysPerProbe = 32; g2.temporalAlpha = 0.3f;
    CHECK(!GISettings::requiresRebuild(g1, g2), "rays/temporal must not require a rebuild");
    g2.probeSpacing = 1.f;
    CHECK(GISettings::requiresRebuild(g1, g2), "spacing change must require a rebuild");
    Demo::Scene sc; sc.buildRoom();
    ProbeGrid grid; grid.init(g1); grid.cast = sc.castFn(); grid.occlude = sc.occludeFn(); grid.lights = {sc.light};
    grid.clipmap.scroll({0.f, 1.6f, 0.f}, grid.cfg); updateProbes(grid, INT_MAX);
    GIConfig live = g1; live.raysPerProbe = 64;
    CHECK(!grid.setConfig(live) && grid.dirtyCount() == 0 && grid.cfg.raysPerProbe == 64, "live reconfigure disturbed the probes");
    GIConfig big = g1; big.probeCountX = 16;
    CHECK(grid.setConfig(big) && grid.cast && grid.lights.size() == 1 && grid.clipmap.levels[0].dimX == 16, "layout change did not rebuild cleanly");
    for (auto& f : GISettings().fields()) CHECK(f.min <= f.max && f.help && f.help[0], "field %s has bad metadata", f.name.c_str());
    // stats are reported
    GIConfig sc2 = g1; ProbeGrid g3; g3.init(sc2); g3.cast = sc.castFn(); g3.occlude = sc.occludeFn(); g3.lights = {sc.light};
    g3.clipmap.scroll({0.f, 1.6f, 0.f}, sc2); updateProbes(g3, 100);
    std::printf("  stats: %d probes, %d cast rays, <=%d shadow rays, %.2f ms, %.0f ns per cast ray\n",
                g3.stats.probes, g3.stats.castRays, g3.stats.occludeRays, g3.stats.updateMs, g3.stats.nsPerCast);
    CHECK(g3.stats.probes == 100 && g3.stats.castRays >= 100 * sc2.raysPerProbe && g3.stats.updateMs > 0, "stats not filled in");
}


// Scrolling must give the same data as computing the probes in place:
// probes are deterministic, so a grid that was converged somewhere else and
// then scrolled (several hops) must match a grid scrolled before any update.
static void testScrollEquivalence() {
    std::printf("[scroll equivalence]\n");
    Demo::Scene scene; scene.buildRoom();
    GIConfig cfg = Demo::demoConfig();
    auto make = [&](ProbeGrid& g) { g.init(cfg); g.cast = scene.castFn(); g.occlude = scene.occludeFn(); g.lights = {scene.light}; };

    ProbeGrid a, b; make(a); make(b);
    resolveAll(a);
    const Vec3 hops[] = {{2.1f, 1.8f, 1.0f}, {-1.3f, 1.8f, -2.2f}, {1.7f, 1.8f, 0.4f}};
    for (const Vec3& h : hops) { a.clipmap.scroll(h, cfg); resolveAll(a); }
    b.clipmap.scroll(hops[2], cfg); resolveAll(b);

    std::mt19937 rng(3);
    std::uniform_real_distribution<float> ux(-4.f, 4.f), uy(0.f, 4.f);
    float worst = 0.f;
    for (int k = 0; k < 1000; ++k) {
        Vec3 pos{ux(rng), uy(rng), ux(rng)}, n = randDir(rng);
        RGB ra = a.sampleIrradiance(pos, n), rb = b.sampleIrradiance(pos, n);
        worst = std::max(worst, std::fabs(ra.r - rb.r) + std::fabs(ra.g - rb.g) + std::fabs(ra.b - rb.b));
    }
    std::printf("  3 hops + incremental update vs direct: worst abs diff %.2e\n", worst);
    CHECK(worst < 1e-5f, "scrolled grid differs from fresh grid: %g", worst);
}

int main(int argc, char** argv) {
    std::string out = argc > 1 ? argv[1] : "";
    testMathAndSH();
    testLights();
    testClipmapScroll();
    testSceneAndGI(out);
    testSunRoom(out);
    testEmissiveAndSky();
    testImportanceSampling();
    testEngineHooks();
    testSettings();
    testGTAO(out);
    testGBufferPacking();
    testTriScene();
    testEmissiveRoom(out);
    testScrollEquivalence();
    std::printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
