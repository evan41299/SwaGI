# Putting SwaGI into an engine

Quick checklist for a forward renderer with a depth+normal prepass: (1) add as a submodule and link `swaggi::swaggi`; (2) feed `TriScene`
world-space triangles (proxy geometry is fine) or write `cast`/`occlude` callbacks; they are read-only and thread safe; (3) set
`grid.parallelFor` from your job system (e.g. quilt, see below); (4) each frame `grid.update`, `packAtlas`, upload, set the `swaggi*`
uniforms; (5) in your `shade()` add `albedo * sampleIrradiance(pos, n) / PI` as the indirect term; (6) optional: GTAO from your depth+normal
prepass (`shaders/swaggi_gtao.fs` + `swaggi_ao_blur.fs` consume the packed RGBA8 prepass written by `swaggi_gbuf.*`; or compute AO your
own way) and multiply the indirect term only by `swaggiMultiBounceAO(ao, albedo)`.


SwagGI is a CPU-resolved L2-SH probe field (toroidal clipmap) plus a GLSL sampling include.
Core = `swaggi/` (C++17, no dependencies, no engine types). Everything engine specific is
five small pieces:

## 1. Scene queries (the only engine interface)
```cpp
#include "swaggi/swaggi.h"
using SwagGI::Vec3; using SwagGI::RGB; using SwagGI::Hit; using SwagGI::ProbeGrid;   // not `using namespace`: raylib's global ::Material clashes

grid.cast    = [&](Vec3 ro, Vec3 rd, float maxDist) -> Hit { ... };   // closest hit: pos, normal, t, Material{albedo, emissive, emissiveStr}
grid.occlude = [&](Vec3 a, Vec3 b) -> bool { ... };                   // segment blocked? (shadow rays)
grid.setSky  ([&](Vec3 dir) -> RGB { ... });                          // optional; sky radiance WITHOUT the sun disk
```
* Set `Hit::inside = true` when the ray origin lies in solid geometry (probes inside walls are masked).
* Ground and walls should be **thick solids** (a ground slab, not a zero-thickness plane): probes under or
  inside geometry are then masked instead of seeing the sky from below.
* Make `cast` use the physics/BVH you already have. It is ~95% of the update cost.

## 2. Lights
`grid.lights = { Light{...} }` (directional / point / spot, `lightContrib` in `light.cpp`). Refresh it when lights
change, then `grid.invalidateAll()` (old data stays visible until each probe is re-resolved - no blackout).
Emissive surfaces need nothing: return `Material::emissive * emissiveStr` from your `cast`.

## 3. Per frame
```cpp
grid.update(dt, cameraPos);   // scrolls the clipmap, resolves up to cfg.maxDirtyPerFrame dirty probes, nearest first
```
* Threads: `grid.parallelFor = [&](int first, int last, int grain, const ProbeGrid::RangeFn& body){ pool.parallel_for(first, last, grain, body); };` (unset = serial; fine for single-threaded web builds)
  (needs thread-safe `cast`/`occlude`/`sky`).
* Budget: `cfg.maxDirtyPerFrame` x `cfg.raysPerProbe` rays per frame. Demo: 96 x 128 = 12k rays.
* Noise: `cfg.temporalAlpha ~0.3` accumulates over re-resolves; `cfg.importanceSampling` helps for tiny bright
  sources (see tests); `cfg.radianceClamp` kills fireflies.

## 4. Upload (swaggi/atlas.h)
`SwagGI::packAtlas(grid, floats)` -> RGBA32F 2D texture, `width = dimX*13`, `height = levels*dimY*dimZ`,
point filtering, clamp. Re-upload each frame. Set the uniforms from `SwagGI::gpuLevels(grid)`
(see `main.cpp`: swaggiLevelCount, swaggiProbeDim, swaggiLevelSpacing[], swaggiLevelBase[], swaggiLatticeOffset, swaggiLevelFade, swaggiNormalBias, swaggiVisMargin, plus the atlas as `swaggiAtlas`).

## 5. Shader
Paste `shaders/swaggi.glsl` into your lit shader (self-contained: uniforms + functions), then
```glsl
vec3 indirect = albedo * sampleIrradiance(worldPos, worldNormal) * (1.0 / 3.14159265);
```
Add your **direct** light (sun, lamps, shadow maps) separately - SwagGI is the indirect term.
GLSL 330 core / GLSL ES 300 (WebGL2): plain `texelFetch` on an RGBA32F texture.

## Quality / cost knobs (GIConfig)
| knob | effect |
|---|---|
| `probeCount*`, `probeSpacing`, `clipmapLevels`, `clipmapScale` | coverage vs probe count (keep level 0 larger than the room you are in) |
| `raysPerProbe`, `maxDirtyPerFrame` | CPU cost vs noise / update latency |
| `visibilityWeighting`, `visMargin` | light-leak suppression (extra texel fetches per probe corner in the shader; `visMargin = 0` disables on low-end) |
| `normalBias`, `levelFadeCells` | self-shadowing / level seams |
| `importanceSampling`, `temporalAlpha`, `radianceClamp` | noise control |
| `skyBounce` | extra visibility ray per hit when a sky is set (~20% of update cost) |

## Not covered
Indirect specular, occlusion finer than the probe spacing (pair with GTAO, below), GPU-side probe updates.

## Settings and quality presets (swaggi/settings.h)
`GISettings { quality, GIConfig gi, AOSettings ao }` is the one struct your engine UI edits.
```cpp
GISettings s = GISettings::preset(Quality::High);   // Low / Medium / High / Ultra
s.gi.raysPerProbe = 96;                              // tune anything...
s.applyPreset(Quality::Low);                         // ...or jump to a preset
s.sanitize();  s.refreshQuality();                   // clamp ranges; quality becomes Custom if edited
if (grid.setConfig(s.gi)) { /* layout changed: rebuild atlas texture, rescroll, resolve */ }
auto& fields = s.fields();                           // reflected table: name, kind, ptr, min, max, structural, help -> drive an editor UI
std::string ini = s.serialize();   s.parse(text, &errors);   // text round-trip ("gi.raysPerProbe = 128")
SettingsCost c = s.estimateCost();                   // probes, MB, atlas size, rays/frame, frames per full refresh
```
`requiresRebuild(a, b)` tells you whether a change needs a new atlas (layout) or is live (everything else).
Presets: Low 512 probes / 48 rays, Medium 1728 / 128, High 6144 / 192, Ultra 17280 / 256.
`grid.stats` reports probes, castRays, occludeRays (upper bound), updateMs, nsPerCast for your profiler overlay.

## GTAO (swaggi/gtao.h + shaders)
`AOSettings.enabled` turns it off completely (the example skips all three passes). Pipeline in the raylib example:
G-buffer (RGBA8: octahedral normal + 16-bit linear depth) -> GTAO (optionally half res) -> depth/normal-aware blur ->
lit shader multiplies the **indirect term only** (`aoTex`, `aoEnabled`, `aoMultiBounce`).
`gtao.cpp` is the CPU reference with tests; the GLSL mirrors it, so if the GLSL looks wrong compare against it.
In your own renderer you can feed `computeGTAO` your own view-space depth + normals, or reuse an existing AO pass.

## Scene queries with tinybvh (swaggi/bvh_scene.h)
`TriScene` wraps [tinybvh](https://github.com/jbikker/tinybvh) (MIT, vendored in `third_party/tinybvh`) and hands you the two callbacks:
```cpp
SwagGI::TriScene scene;
scene.addBox(mn, mx, material);                    // or addMesh(verts, indices, material, occludes) / addTriangle
scene.build();                                     // once; rebuild after geometry changes
grid.cast = scene.castFn();  grid.occlude = scene.occludeFn();   // queries are read-only -> safe from grid.parallelFor
```
- Feed it **closed meshes with outward (CCW) winding**: "probe is inside solid" is a back-face check on the first hit.
  Overlapping solids are fine (probes are masked when over 1/8 of their rays start inside); open or inverted meshes are not.
- `occludes = false` keeps a triangle in `cast` but out of shadow rays (e.g. emissive lamps).
- Compile `bvh_scene.cpp` with `-mavx2 -mfma` (or `-march=native`) for the fast kernels; tinybvh warns otherwise.
- Measured here (ns per ray, brute-force boxes vs tinybvh): 144 tris 85 vs 35, 1.2k 673 vs 67, 12k 6915 vs 200, 120k 65620 vs 463.

## Visibility weighting: leaks vs facets
`gi.visibilityWeighting` (key **V** in the example) stops light leaking through thin walls, using a 4x4 octahedral distance map per probe.
That map is coarse, so on large flat walls it can print faint triangular facets, mostly where the coarse level supplies the lighting.
Rule of thumb: keep it ON for thin walls / sun through openings; turn it OFF for rooms with thick walls and no leaks to get the smoothest result.
(Tried and rejected: wider margins, relative slack, back-face weights, dilated maps - each smoothed the facets but brought the ceiling leak back.)

## Making `cast` fast (about 95% of probe update time)
Probe update cost is rays x cost per `cast`; the demo's 12 boxes already cost ~110-125 ns per ray. Check `grid.stats.nsPerCast`.
1. **Use one acceleration structure over simplified static geometry** (BVH, or a coarse voxel grid with DDA). Never raycast render meshes or every entity.
   Proxy/low-LOD meshes are fine: probes are 0.5-1.2 m apart.
2. **Shadow rays are any-hit.** `occlude` should stop at the first intersection, not find the closest.
3. **No texture sampling in `cast`.** Bake an average albedo (and emissive) per triangle, material or voxel and return that.
4. **No allocation, no `std::function` chains, no virtual calls per node.** Flat node arrays, stack traversal, `float` only. The two callbacks are the only indirection; keep them thin.
5. **`cast` must be thread safe (read-only)**, then set `grid.parallelFor` to your job system. Results are identical to serial (tested).
6. **Cap `rayMaxDist`** (20-30 m is plenty) and use a coarse "miss" test early; most rays from probes in rooms are short.
7. **Rays from one probe share an origin:** traverse the top of the tree once per probe if your structure allows, and keep ray order stable.
8. **Spend fewer rays, not fewer probes:** lower `raysPerProbe` and `maxDirtyPerFrame`, enable `temporalAlpha < 1` and `importanceSampling` (for concentrated lights) to keep noise down.
9. **Update only what changed:** probes are re-resolved only when dirty (scrolled in, light moved, `invalidateAll`). Do not call `invalidateAll` per frame; throttle it as the example does.
10. **Measure:** `swaggi_bench` isolates `cast` cost; `grid.stats` gives live numbers. Budget: rays/frame x nsPerCast / threads should stay under ~1-2 ms.

## Pair it with ambient occlusion
Probes are ~0.8 m apart, so contact darkening (creases, under props) is missing. Add GTAO/HBAO and apply it to the
**indirect term only** (never the direct light), using the multi-bounce form (Jimenez 2016):
`ao' = max(ao, ((ao*a + b)*ao + c)*ao)` with `a = 2.0404*albedo-0.3324, b = -4.7951*albedo+0.6417, c = 2.7552*albedo+0.6903`.
