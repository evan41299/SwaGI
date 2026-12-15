#include "probe_grid.h"
#include <cmath>
#include <algorithm>
#include <utility>
#include <chrono>

namespace SwagGI {

// ---------------------------------------------------------------------------
// fibSphere — Fibonacci lattice for even sphere sampling
// ---------------------------------------------------------------------------
Vec3 fibSphere(int i, int n) {
    float cos_phi = 1.f - (2.f * i + 1.f) / static_cast<float>(n);
    float sin_phi = std::sqrt(std::max(0.f, 1.f - cos_phi * cos_phi));

    // theta = 2*pi*i/phi. Taking the fractional part first keeps float
    // precision for large i (1/phi == phi - 1).
    float u = i * (PHI_GOLDEN - 1.f);
    u -= std::floor(u);
    float theta = TWO_PI * u;

    return { sin_phi * std::cos(theta), cos_phi, sin_phi * std::sin(theta) };
}

// ---------------------------------------------------------------------------
// ClipMap helpers
// ---------------------------------------------------------------------------
namespace {

// Min lattice cell of a window of `dim` cells centred on `p`.
int windowBase(float p, float spacing, float offset, int dim) {
    int centre = static_cast<int>(std::floor(p / spacing - offset + 0.5f));
    return centre - dim / 2;
}

// Move the window so its min cell is (bx,by,bz). Cells that were already in
// the window keep their slot and data; cells entering get reset + dirty.
void relocate(ClipMapLevel& lvl, int bx, int by, int bz) {
    lvl.baseX = bx; lvl.baseY = by; lvl.baseZ = bz;
    lvl.origin = lvl.cellToWorld(bx, by, bz);

    for (int cz = bz; cz < bz + lvl.dimZ; ++cz)
    for (int cy = by; cy < by + lvl.dimY; ++cy)
    for (int cx = bx; cx < bx + lvl.dimX; ++cx) {
        SH::Probe& p  = lvl.atCell(cx, cy, cz);
        Vec3       wp = lvl.cellToWorld(cx, cy, cz);
        if (p.pos.x != wp.x || p.pos.y != wp.y || p.pos.z != wp.z) {
            p       = SH::Probe();   // new cell: drop the previous cell's data
            p.pos   = wp;
            p.dirty = true;
        }
    }
}

} // namespace

void ClipMap::init(const GIConfig& cfg) {
    levels.clear();
    levels.resize(cfg.clipmapLevels);

    float spacing = cfg.probeSpacing;
    for (auto& lvl : levels) {
        lvl.spacing = spacing;
        lvl.offset  = cfg.latticeOffset;
        lvl.dimX    = std::max(2, cfg.probeCountX);
        lvl.dimY    = std::max(2, cfg.probeCountY);
        lvl.dimZ    = std::max(2, cfg.probeCountZ);
        lvl.probes.assign(lvl.dimX * lvl.dimY * lvl.dimZ, SH::Probe());
        relocate(lvl,
                 windowBase(0.f, spacing, lvl.offset, lvl.dimX),
                 windowBase(0.f, spacing, lvl.offset, lvl.dimY),
                 windowBase(0.f, spacing, lvl.offset, lvl.dimZ));
        spacing *= cfg.clipmapScale;
    }
}

void ClipMap::scroll(Vec3 playerPos, const GIConfig&) {
    for (auto& lvl : levels) {
        int bx = windowBase(playerPos.x, lvl.spacing, lvl.offset, lvl.dimX);
        int by = windowBase(playerPos.y, lvl.spacing, lvl.offset, lvl.dimY);
        int bz = windowBase(playerPos.z, lvl.spacing, lvl.offset, lvl.dimZ);
        if (bx != lvl.baseX || by != lvl.baseY || bz != lvl.baseZ)
            relocate(lvl, bx, by, bz);
    }
}

// ---------------------------------------------------------------------------
// ProbeGrid
// ---------------------------------------------------------------------------
void ProbeGrid::init(const GIConfig& inCfg) {
    cfg = inCfg;
    clipmap.init(cfg);
}

bool ProbeGrid::setConfig(const GIConfig& newCfg) {
    if (cfg.sameLayout(newCfg)) { cfg = newCfg; return false; }
    init(newCfg);                 // callbacks, lights, sky stay; probes restart dirty
    return true;
}

void ProbeGrid::update(float /*dt*/, Vec3 playerPos) {
    focus = playerPos;
    clipmap.scroll(playerPos, cfg);
    updateProbes(*this, cfg.maxDirtyPerFrame);
}

void ProbeGrid::invalidateAll() {
    for (auto& lvl : clipmap.levels)
        for (auto& p : lvl.probes) p.dirty = true;
}

int ProbeGrid::dirtyCount() const {
    int n = 0;
    for (const auto& lvl : clipmap.levels)
        for (const auto& p : lvl.probes) n += p.dirty ? 1 : 0;
    return n;
}

void ProbeGrid::setSky(SkyFn fn) {
    sky = std::move(fn);
    skySH = SH::Probe();
    if (!sky) return;
    const int N = 512;
    for (int i = 0; i < N; ++i) { Vec3 d = fibSphere(i, N); SH::accumulate(skySH, d, sky(d)); }
    SH::normalize(skySH, N);
}

namespace {

constexpr int IS_CELLS = 512;   // importance-sampling cells (Fibonacci sphere)

struct IsTable {
    Vec3  dir[IS_CELLS];
    float basis[IS_CELLS][9];
    IsTable() { for (int k = 0; k < IS_CELLS; ++k) { dir[k] = fibSphere(k, IS_CELLS); SH::basis(dir[k], basis[k]); } }
};
const IsTable& isTable() { static const IsTable t; return t; }   // thread-safe init (C++11)

struct Rng {
    uint32_t s;
    float next() {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return (s & 0xFFFFFF) * (1.f / 16777216.f);
    }
};

inline float lum(RGB c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }
inline float frac(float v) { return v - std::floor(v); }

} // namespace

void ProbeGrid::prepareRays() {
    const int N = std::max(1, cfg.raysPerProbe);
    if (static_cast<int>(rayDirs.size()) == N) return;
    rayDirs.resize(N);
    for (int i = 0; i < N; ++i) rayDirs[i] = fibSphere(i, N);
}

// Fire rays from one probe, accumulate radiance into L2 SH.
//
// Per ray the probe records the radiance arriving along it:
//   * miss            -> sky(dir)                       (sun disk excluded)
//   * hit emissive    -> emissive * strength            (lamps, screens, lava)
//   * hit surface     -> albedo/pi * (direct lights E + sky E * visibility)
// i.e. one bounce. A probe whose rays mostly start inside geometry is masked out.
//
// Ray directions: uniform Fibonacci sphere, or (importance sampling) drawn from
// a pdf built from this probe's previous SH radiance mixed with uniform.
int ProbeGrid::resolveProbe(SH::Probe& probe, uint32_t salt, int* occludeRays) {
    if (occludeRays) *occludeRays = 0;
    probe.dirty = false;
    probe.frameAge = 0;
    if (!cast) return 0;

    const int N = std::max(1, cfg.raysPerProbe);
    if (static_cast<int>(rayDirs.size()) != N) prepareRays();   // single-threaded fallback
    const OccludeFn& occ = cfg.shadowsEnabled ? occlude : OccludeFn();
    const float K = static_cast<float>(IS_CELLS);

    // ---- sampling pdf over IS_CELLS cells (piecewise constant), no heap use ----
    float cdf[IS_CELLS];
    bool useIS = false;
    const IsTable* tab = nullptr;
    if (cfg.importanceSampling && probe.resolved && probe.valid) {
        tab = &isTable();
        float lc[9];                                   // luminance of each SH coefficient
        for (int i = 0; i < 9; ++i) lc[i] = lum({probe.c[i][0], probe.c[i][1], probe.c[i][2]});
        float total = 0.f;
        for (int k = 0; k < IS_CELLS; ++k) {
            float l = 0.f;
            for (int i = 0; i < 9; ++i) l += lc[i] * tab->basis[k][i];
            cdf[k] = std::max(l, 0.f);
            total += cdf[k];
        }
        if (total > 1e-6f) {
            useIS = true;
            const float mix = clamp(cfg.importanceMix, 0.f, 0.95f);
            const float invTotal = mix / total, base = (1.f - mix) / K;
            float acc = 0.f;
            for (int k = 0; k < IS_CELLS; ++k) { acc += base + cdf[k] * invTotal; cdf[k] = acc; }
            cdf[IS_CELLS - 1] = 1.f;
        }
    }

    Rng rng{ 2463534242u ^ (salt * 747796405u)
             ^ static_cast<uint32_t>(static_cast<int32_t>(probe.pos.x * 977.f))
             ^ (static_cast<uint32_t>(static_cast<int32_t>(probe.pos.y * 631.f)) << 8)
             ^ (static_cast<uint32_t>(static_cast<int32_t>(probe.pos.z * 389.f)) << 16) };
    for (int i = 0; i < 4; ++i) rng.next();
    // Low-discrepancy (Kronecker / R2) sequences, randomly offset per resolve.
    const float u0 = rng.next(), j0 = rng.next(), j1 = rng.next();

    SH::Probe tmp;
    tmp.pos = probe.pos;
    int   insideCount = 0;
    float dsum[SH::DIST_CELLS] = {}; int dn[SH::DIST_CELLS] = {};
    const float clampR = cfg.radianceClamp;
    const bool  skyUp  = cfg.skyBounce && sky;
    int   rays = 0, surfaceHits = 0;

    for (int i = 0; i < N; ++i) {
        Vec3  dir;
        float wgt = 1.f;                         // 1 / (K * pdf_k); 1 for uniform
        if (useIS) {
            float u = frac(u0 + i * 0.6180339887f);
            int   k = static_cast<int>(std::lower_bound(cdf, cdf + IS_CELLS, u) - cdf);
            k = std::min(k, IS_CELLS - 1);
            float pk = cdf[k] - (k ? cdf[k - 1] : 0.f);
            wgt = 1.f / (K * std::max(pk, 1e-9f));
            Vec3 c  = tab->dir[k];
            Vec3 t1 = (std::fabs(c.y) < 0.9f ? Vec3{0.f, 1.f, 0.f} : Vec3{1.f, 0.f, 0.f}).cross(c).norm();
            Vec3 t2 = c.cross(t1);
            const float r = 0.5f * std::sqrt(4.f * PI / K);
            float a = frac(j0 + i * 0.7548776662f), b = frac(j1 + i * 0.5698402910f);
            dir = (c + t1 * ((a * 2.f - 1.f) * r) + t2 * ((b * 2.f - 1.f) * r)).norm();
        } else {
            dir = rayDirs[i];
        }

        Hit hit = cast(probe.pos, dir, cfg.rayMaxDist);
        ++rays;

        RGB   radiance = {};
        float d = cfg.rayMaxDist;
        if (!hit.valid) {
            if (sky) radiance = sky(dir);
        } else if (hit.inside) {
            ++insideCount;
            d = -1.f;
        } else {
            d = hit.t;
            ++surfaceHits;
            radiance = hit.mat.emissive * hit.mat.emissiveStr;
            RGB E = {};
            for (const auto& light : lights) {
                float e[3];
                lightContrib(light, hit.pos, hit.normal, occ, e);
                E += RGB{e[0], e[1], e[2]};
            }
            if (skyUp) {
                Hit up = cast(hit.pos + hit.normal * 0.01f, hit.normal, cfg.rayMaxDist);
                ++rays;
                if (!up.valid) E += SH::irradiance(skySH, hit.normal);
            }
            radiance += hit.mat.albedo * E * INV_PI;
        }
        float mx = std::max(radiance.r, std::max(radiance.g, radiance.b));
        if (mx > clampR) radiance = radiance * (clampR / mx);

        if (d >= 0.f) {
            float cu, cv; SH::octUV(dir, cu, cv);
            int c = std::min(3, static_cast<int>(cv)) * 4 + std::min(3, static_cast<int>(cu));
            dsum[c] += 1.f / std::max(d, 1e-3f); ++dn[c];
        }
        SH::accumulate(tmp, dir, radiance * wgt);
    }

    // Mesh scenes flag "inside" per ray (back-face first hit), which misses some directions when solids
    // overlap, so a modest fraction is enough; box scenes flag all rays or none.
    if (insideCount * 8 > N) {
        probe.valid = false;
        probe.resolved = true;
        for (auto& row : probe.c) row[0] = row[1] = row[2] = 0.f;
        return rays;
    }

    SH::normalize(tmp, N);
    const float alpha = (probe.resolved && probe.valid) ? clamp(cfg.temporalAlpha, 0.01f, 1.f) : 1.f;
    for (int i = 0; i < 9; ++i)
        for (int ch = 0; ch < 3; ++ch)
            probe.c[i][ch] += (tmp.c[i][ch] - probe.c[i][ch]) * alpha;
    for (int c = 0; c < SH::DIST_CELLS; ++c) probe.dist[c] = dn[c] ? dn[c] / dsum[c] : cfg.rayMaxDist;
    probe.valid = true;
    probe.resolved = true;

    // TODO Innovation #1: variance-adaptive ray budget
    if (occludeRays) *occludeRays = cfg.shadowsEnabled ? surfaceHits * static_cast<int>(lights.size()) : 0;
    return rays;
}

// ---------------------------------------------------------------------------
// ProbeGrid::sampleIrradiance
//
// Per level: trilinear over the 8 surrounding probes. Blending the SH
// coefficients and evaluating once is identical to evaluating each corner and
// blending (SH is linear) but 8x cheaper. Invalid probes get weight 0 and the
// remaining weights are renormalised (no light leaking from inside walls).
//
// Across levels: finest first. A level's weight ramps 0 -> 1 over
// cfg.levelFadeCells cells in from its window edge; whatever weight is left
// goes to the next coarser level. The coarsest level always takes the rest.
// Visibility: a coarse level whose probes cannot see the point has low
// confidence and hands its share back to the next finer level.
// swaggi_lit.fs mirrors this — keep in sync.
// ---------------------------------------------------------------------------
namespace {

float levelWeight(const ClipMapLevel& L, Vec3 p, float fadeCells) {
    float lx = p.x / L.spacing - L.offset;
    float ly = p.y / L.spacing - L.offset;
    float lz = p.z / L.spacing - L.offset;
    float d = std::min(std::min(std::min(lx - L.baseX, L.baseX + L.dimX - 1 - lx),
                                std::min(ly - L.baseY, L.baseY + L.dimY - 1 - ly)),
                       std::min(lz - L.baseZ, L.baseZ + L.dimZ - 1 - lz));
    return clamp(d / std::max(fadeCells, 1e-3f), 0.f, 1.f);
}

// conf (0..1): share of the trilinear weight that survived visibility
// weighting. Low confidence means "this level cannot see the point" and the
// caller falls back to a finer level.
RGB sampleLevel(const ClipMapLevel& L, const GIConfig& cfg, Vec3 worldPos, Vec3 normal, float& conf) {
    Vec3  p  = worldPos + normal * (cfg.normalBias * L.spacing);
    float lx = clamp(p.x / L.spacing - L.offset, static_cast<float>(L.baseX), static_cast<float>(L.baseX + L.dimX - 1));
    float ly = clamp(p.y / L.spacing - L.offset, static_cast<float>(L.baseY), static_cast<float>(L.baseY + L.dimY - 1));
    float lz = clamp(p.z / L.spacing - L.offset, static_cast<float>(L.baseZ), static_cast<float>(L.baseZ + L.dimZ - 1));

    int ix = std::min(static_cast<int>(std::floor(lx)), L.baseX + L.dimX - 2);
    int iy = std::min(static_cast<int>(std::floor(ly)), L.baseY + L.dimY - 2);
    int iz = std::min(static_cast<int>(std::floor(lz)), L.baseZ + L.dimZ - 2);
    float tx = lx - ix, ty = ly - iy, tz = lz - iz;

    SH::Probe blend;
    float wsum = 0.f, wgeo = 0.f, wvis = 0.f;
    for (int c = 0; c < 8; ++c) {
        int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
        float w = (dx ? tx : 1.f - tx) * (dy ? ty : 1.f - ty) * (dz ? tz : 1.f - tz);
        const SH::Probe& pr = L.atCell(ix + dx, iy + dy, iz + dz);
        if (!pr.valid || w <= 0.f) continue;
        wgeo += w;
        float vis = 1.f;
        if (cfg.visibilityWeighting) {
            Vec3  v      = p - pr.pos;
            float margin = std::max(cfg.visMargin * L.spacing, 1e-3f);
            vis = clamp(1.f - (v.len() - SH::visDistance(pr.dist, v)) / margin, 0.f, 1.f);
        }
        wvis += w * vis;
        w *= std::max(vis, 1e-3f);   // tiny floor: never divide by zero when every corner is hidden
        wsum += w;
        for (int i = 0; i < 9; ++i)
            for (int ch = 0; ch < 3; ++ch)
                blend.c[i][ch] += w * pr.c[i][ch];
    }
    // remap: <30% of the weight visible = blind (0), >70% = fully trusted (1)
    conf = wgeo > 1e-5f ? clamp((wvis / wgeo - 0.3f) / 0.4f, 0.f, 1.f) : 0.f;
    if (wsum < 1e-5f) return {};

    float inv = 1.f / wsum;
    for (int i = 0; i < 9; ++i)
        for (int ch = 0; ch < 3; ++ch)
            blend.c[i][ch] *= inv;

    RGB e = SH::irradiance(blend, normal);
    return { std::max(e.r, 0.f), std::max(e.g, 0.f), std::max(e.b, 0.f) };
}

} // namespace

namespace {

struct LevelBlend { RGB e; float conf; };   // blended result from level l inwards/outwards + own confidence

// Level l blended with all coarser ones. Coarser levels are only evaluated when
// this level's window-edge fade leaves them weight, so most lookups touch one level.
LevelBlend blendFrom(const ProbeGrid& g, int l, Vec3 pos, Vec3 n) {
    const auto& levels = g.clipmap.levels;
    const int   last   = static_cast<int>(levels.size()) - 1;
    const ClipMapLevel& L = levels[l];
    float conf;
    RGB   e = sampleLevel(L, g.cfg, pos, n, conf);
    if (l == last) return {e, conf};
    float w = levelWeight(L, pos, g.cfg.levelFadeCells);
    if (w >= 1.f) return {e, conf};
    LevelBlend c = blendFrom(g, l + 1, pos, n);
    RGB coarse = c.e * c.conf + e * (1.f - c.conf);   // blind coarse level -> fall back to this one
    return {e * w + coarse * (1.f - w), conf};
}

} // namespace

RGB ProbeGrid::sampleIrradiance(Vec3 worldPos, Vec3 normal) const {
    if (clipmap.levels.empty()) return {};
    return blendFrom(*this, 0, worldPos, normal).e;
}

// ---------------------------------------------------------------------------
// updateProbes — CPU probe update loop, finest level first.
// ---------------------------------------------------------------------------
void updateProbes(ProbeGrid& grid, int maxUpdates) {
    grid.prepareRays();

    // Gather dirty probes; finest level first, nearest to the focus point first.
    struct Item { SH::Probe* p; float key; };
    std::vector<Item> items;
    for (size_t l = 0; l < grid.clipmap.levels.size(); ++l)
        for (auto& probe : grid.clipmap.levels[l].probes)
            if (probe.dirty) {
                Vec3 d = probe.pos - grid.focus;
                items.push_back({&probe, static_cast<float>(l) * 1e7f + std::min(d.lenSq(), 9e6f)});
            }

    int count = static_cast<int>(items.size());
    if (maxUpdates >= 0 && count > maxUpdates) {
        std::nth_element(items.begin(), items.begin() + maxUpdates, items.end(),
                         [](const Item& a, const Item& b) { return a.key < b.key; });
        count = maxUpdates;
    }

    const uint32_t base = grid.resolveCounter;
    grid.resolveCounter += static_cast<uint32_t>(count);
    // Every probe writes only its own slot (no shared accumulators), so results and stats do not depend
    // on thread count or scheduling.
    std::vector<int> castPer(static_cast<size_t>(count), 0), occPer(static_cast<size_t>(count), 0);
    auto body = [&](int begin, int end) {
        for (int i = begin; i < end; ++i)
            castPer[static_cast<size_t>(i)] = grid.resolveProbe(*items[static_cast<size_t>(i)].p,
                                                                base + static_cast<uint32_t>(i),
                                                                &occPer[static_cast<size_t>(i)]);
    };
    const auto t0 = std::chrono::steady_clock::now();
    if (grid.parallelFor && count > 0) grid.parallelFor(0, count, grid.parallelGrain, body);
    else body(0, count);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    grid.lastUpdated = count;
    int castRays = 0, occludeRays = 0;
    for (int i = 0; i < count; ++i) { castRays += castPer[static_cast<size_t>(i)]; occludeRays += occPer[static_cast<size_t>(i)]; }
    grid.stats = { count, castRays, occludeRays, ms, castRays ? ms * 1e6 / castRays : 0.0 };
}

} // namespace SwagGI
