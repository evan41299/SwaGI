#pragma once
#include "swaggi_math.h"
#include "sh.h"
#include "scene.h"
#include "light.h"
#include <vector>
#include <cstdint>
#include <functional>

namespace SwagGI {

// ---------------------------------------------------------------------------
// GIConfig — runtime-tunable quality knobs
// ---------------------------------------------------------------------------
struct GIConfig {
    // Probe grid (every clipmap level uses the same probe counts, >= 2 per axis)
    int   probeCountX     = 8;
    int   probeCountY     = 4;
    int   probeCountZ     = 8;
    float probeSpacing    = 2.f;   // world units between probes (finest level)

    // Probes sit at (cell + latticeOffset) * spacing. 0.5 = cell centres, which
    // keeps probes off the axis-aligned surfaces (floors at y=0, walls at
    // whole numbers) that most worlds are built from.
    float latticeOffset   = 0.5f;

    // Clipmap
    int   clipmapLevels   = 3;
    float clipmapScale    = 2.f;   // spacing multiplier per level

    // Ray budget
    int   raysPerProbe    = 64;
    int   maxDirtyPerFrame= 64;    // probes updated per frame
    float rayMaxDist      = 20.f;

    // Sampling: shift the lookup point along the surface normal (fraction of a
    // cell) so surfaces do not read probes sitting behind them.
    float normalBias      = 0.25f;

    // Width (in cells of the finer level) of the blend band at the edge of each
    // clipmap level. Inside the band the finer level fades into the next
    // coarser one, which hides level seams and cells that are still refreshing.
    float levelFadeCells  = 2.f;

    // Importance sampling (Innovation #2): when a probe is re-resolved, its
    // previous SH radiance is turned into a sampling pdf so rays go where the
    // light is (sun patch, window, lamps). `importanceMix` is the fraction of
    // the pdf that follows the old SH; the rest stays uniform, so the
    // estimator is unbiased and recovers when lighting changes.
    bool  importanceSampling = false;   // opt-in: pays off for concentrated light (sun patch, window)
    float importanceMix      = 0.5f;

    // Visibility weighting at lookup: corner probes that cannot see the shaded
    // point (their per-octant mean hit distance is shorter than the distance to
    // it) are down-weighted. Stops light leaking through thin walls.
    bool  visibilityWeighting = true;
    float visMargin           = 0.15f;   // soft edge, in cells of the level

    // Sky / sun: on hit surfaces, add sky irradiance (one visibility ray along the
    // normal). Requires ProbeGrid::setSky.
    bool  skyBounce = true;

    // Variance-adaptive ray budget (Innovation #1) — not wired up yet
    float varianceThreshHigh = 0.05f;
    float varianceThreshLow  = 0.005f;

    // Temporal accumulation: new SH = lerp(old, fresh, temporalAlpha) when a probe is
    // re-resolved. 1 = replace (no lag). ~0.3 averages away ray noise on static
    // lighting at low ray counts, at the price of lag when lights move.
    float temporalAlpha   = 1.f;

    // Per-ray radiance is clamped to this (per channel max) to tame fireflies
    // from tiny very bright hits (sun glints, emissive specks).
    float radianceClamp   = 64.f;

    // Shadows
    bool  shadowsEnabled  = true;

    int totalProbes() const { return probeCountX * probeCountY * probeCountZ; }

    // Same probe layout (so existing probe data and GPU atlas size stay valid)?
    bool sameLayout(const GIConfig& o) const {
        return probeCountX == o.probeCountX && probeCountY == o.probeCountY && probeCountZ == o.probeCountZ &&
               probeSpacing == o.probeSpacing && latticeOffset == o.latticeOffset &&
               clipmapLevels == o.clipmapLevels && clipmapScale == o.clipmapScale;
    }
};

// ---------------------------------------------------------------------------
// ClipMapLevel — one level of the clipmap.
//
// The level is a window of dimX*dimY*dimZ probes over an infinite world-aligned
// lattice. Lattice cell c (integer) sits at world position (c + offset) * spacing.
// The window's min cell is (baseX, baseY, baseZ).
//
// Storage is TOROIDAL: the probe for lattice cell c lives in slot (c mod dim).
// When the window scrolls, probes that stay inside keep their slot and their
// data untouched; only cells entering the window are re-assigned (and marked
// dirty). That is what makes scrolling O(border) instead of O(volume).
// ---------------------------------------------------------------------------
struct ClipMapLevel {
    Vec3  origin    = {};      // world pos of the window's min-corner probe (derived)
    float spacing   = 1.f;
    float offset    = 0.5f;
    int   dimX = 8, dimY = 4, dimZ = 8;
    int   baseX = 0, baseY = 0, baseZ = 0;

    std::vector<SH::Probe> probes; // slot order: x + dimX * (y + dimY * z)

    static int wrap(int v, int n) { int m = v % n; return m < 0 ? m + n : m; }

    int idx(int sx, int sy, int sz) const { return sx + dimX * (sy + dimY * sz); }
    SH::Probe&       at(int sx, int sy, int sz)       { return probes[idx(sx,sy,sz)]; }
    const SH::Probe& at(int sx, int sy, int sz) const { return probes[idx(sx,sy,sz)]; }

    // Probe holding lattice cell (cx,cy,cz). Cell must be inside the window.
    SH::Probe&       atCell(int cx, int cy, int cz)       { return at(wrap(cx,dimX), wrap(cy,dimY), wrap(cz,dimZ)); }
    const SH::Probe& atCell(int cx, int cy, int cz) const { return at(wrap(cx,dimX), wrap(cy,dimY), wrap(cz,dimZ)); }

    Vec3 cellToWorld(int cx, int cy, int cz) const {
        return { (cx + offset) * spacing, (cy + offset) * spacing, (cz + offset) * spacing };
    }

};

// ---------------------------------------------------------------------------
// ClipMap — multi-level clipmap that follows the player
// ---------------------------------------------------------------------------
struct ClipMap {
    std::vector<ClipMapLevel> levels;

    void init(const GIConfig& cfg);

    // Call every frame with the new player/camera position. Re-centres each
    // level when the player crosses a cell boundary; cells that enter the
    // window are reset and marked dirty, everything else is untouched.
    void scroll(Vec3 playerPos, const GIConfig& cfg);
};

// ---------------------------------------------------------------------------
// ProbeGrid — top-level GI data structure
// ---------------------------------------------------------------------------
struct ProbeGrid {
    GIConfig cfg;
    ClipMap  clipmap;

    // Scene callbacks — set by the engine adapter before use
    CastFn    cast    = nullptr;
    OccludeFn occlude = nullptr;

    // All active lights — populated by adapter each frame
    std::vector<Light> lights;

    int lastUpdated = 0;   // probes resolved by the most recent update()

    // Cost of the most recent updateProbes() call. The scene queries (cast/occlude) are
    // by far the biggest cost, so these are what to watch while tuning them.
    struct Stats {
        int    probes      = 0;     // probes resolved
        int    castRays    = 0;     // closest-hit rays: probe rays + sky-visibility rays
        int    occludeRays = 0;     // upper bound on shadow (any-hit) rays
        double updateMs    = 0.0;   // wall time of the whole update (all threads)
        double nsPerCast   = 0.0;   // updateMs / castRays: effective cost per closest-hit ray, shadow work included
    } stats;

    // Optional multithreading hook, shaped like a typical job-system parallel_for. If set, updateProbes calls
    //   parallelFor(first, last, grain, body)    // must run body(b, e) over disjoint sub-ranges covering [first, last),
    //                                            // in any order / on any threads, and return when all are done.
    // Unset (default): runs serially on the calling thread (also what you want on single-threaded web builds).
    // `cast` / `occlude` / `sky` must be safe to call concurrently (read-only scene queries); each probe writes
    // only its own data, so results do not depend on the thread count.
    //   quilt:  grid.parallelFor = [&](int f, int l, int g, const SwagGI::ProbeGrid::RangeFn& body) {
    //               quilt::parallel_for(f, l, g, [&](int b, int e, quilt::TaskContext&) { body(b, e); }, prio); };
    using RangeFn       = std::function<void(int begin, int end)>;
    using ParallelForFn = std::function<void(int first, int last, int grain, const RangeFn& body)>;
    ParallelForFn parallelFor = nullptr;
    int           parallelGrain = 4;    // probes per task (a probe costs ~15-20 us at 128 rays)

    // Update priority: dirty probes nearest to `focus` (finest level first) resolve first.
    // update() sets it to the player position.
    Vec3 focus = {};

    // Sky radiance for escaped rays (see SkyFn). Call setSky, not assign, so the
    // sky's own SH (used for sky bounce on hit surfaces) is rebuilt.
    void setSky(SkyFn fn);
    SkyFn sky = nullptr;
    SH::Probe skySH;            // L2 projection of `sky`, radiance coefficients
    uint32_t  resolveCounter = 0;   // varies the importance-sampling jitter per resolve

    void init(const GIConfig& inCfg);

    // Apply edited settings. Non-structural changes (rays, bias, noise control, ...) take
    // effect immediately; a changed probe layout rebuilds the grid (all probes dirty, callbacks
    // and lights are kept) and returns true: re-create any GPU atlas sized from the grid.
    bool setConfig(const GIConfig& newCfg);

    // Per-frame update: scrolls the clipmap, then resolves up to
    // cfg.maxDirtyPerFrame dirty probes (finest level first).
    void update(float dt, Vec3 playerPos);

    // Re-resolve every probe (lights moved, geometry changed). Old data stays
    // visible until each probe is refreshed, so there is no blackout.
    void invalidateAll();
    int  dirtyCount() const;

    // Irradiance E(n) at a world position (multiply by albedo * INV_PI for
    // diffuse radiance). Trilinear over the 8 surrounding probes of each level,
    // skipping invalid probes and renormalising, with finer levels fading into
    // coarser ones near their window edge.
    RGB sampleIrradiance(Vec3 worldPos, Vec3 normal) const;

    // Fire rays from one probe and rebuild its SH coefficients. `salt` varies the
    // importance-sampling jitter between resolves. Thread-safe across DIFFERENT
    // probes once prepareRays() has been called (updateProbes does this).
    // Returns the number of closest-hit rays it cast.
    // `occludeRays` (optional) receives an upper bound on the shadow rays it cast.
    int  resolveProbe(SH::Probe& probe, uint32_t salt = 0, int* occludeRays = nullptr);
    void prepareRays();                 // (re)builds the cached uniform ray directions
    std::vector<Vec3> rayDirs;          // fibSphere(i, raysPerProbe), cached
};

// ---------------------------------------------------------------------------
// Fibonacci sphere sampling — direction i of n, evenly distributed.
// ---------------------------------------------------------------------------
Vec3 fibSphere(int i, int n);

// ---------------------------------------------------------------------------
// updateProbes — CPU probe update loop (Minimal tier + reference path).
// ---------------------------------------------------------------------------
void updateProbes(ProbeGrid& grid, int maxUpdates);

} // namespace SwagGI
