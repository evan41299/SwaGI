# SwaGI (swaggi)

Cheap diffuse global illumination for real-time engines: a CPU-resolved **L2 spherical-harmonics probe field**
(toroidal clipmap around the player) with a small GLSL sampling include and an optional **GTAO** pass.
Engine-agnostic C++17 core, no dependencies besides the vendored [tinybvh](third_party/tinybvh) for ray queries.

What it does: indirect diffuse light (bounce, emissive surfaces, sky) from your existing lights. What it does not do:
direct light/shadows, specular reflections, hardware ray tracing, GPU probe updates (CPU only, for now), mobile targets.

## Layout
| Path | What |
|---|---|
| `swaggi/` | The library: probe grid, SH, lights, settings/presets, GTAO reference, atlas packing, `TriScene` (tinybvh) |
| `shaders/` | GLSL to splice into your renderer: `swaggi.glsl` (probe sampling) and the GTAO passes |
| `third_party/tinybvh/` | Vendored BVH (MIT) |
| `example/` | raylib demo (lit shader, scene, main loop) |
| `tests/` | Headless tests (`swaggi_test`) and `swaggi_bench` |
| `docs/INTEGRATION.md` | How to wire it into an engine, settings, cast performance, known limits |

## Use it from your engine
```cmake
add_subdirectory(extern/swaggi)                       # git submodule; builds only the library (no tests, nothing fetched)
target_link_libraries(my_engine PRIVATE swaggi::swaggi)
```
```cpp
#include "swaggi/swaggi.h"
SwagGI::TriScene scene;  scene.addMesh(worldVerts, indices, material);  scene.build();   // or your own CastFn/OccludeFn
SwagGI::GISettings cfg = SwagGI::GISettings::preset(SwagGI::Quality::Medium);
SwagGI::ProbeGrid grid;  grid.init(cfg.gi);
grid.cast = scene.castFn();  grid.occlude = scene.occludeFn();  grid.lights = {sun};
grid.parallelFor = ...;                              // optional job-system hook (serial by default)
// every frame:  grid.update(dt, cameraPos);  SwagGI::packAtlas(grid, floats);  /* upload RGBA32F texture */
```
In GLSL: include `shaders/swaggi.glsl`, set its `swaggi*` uniforms (see `SwagGI::gpuLevels`), and call `vec3 sampleIrradiance(vec3 pos, vec3 n)`.
See [docs/INTEGRATION.md](docs/INTEGRATION.md) for the full steps.

## Build and test (CMake >= 3.21, presets need 3.28)
```
cmake --preset gcc-release && cmake --build --preset gcc-release && ctest --preset gcc-release
```
Presets: `gcc-debug`, `gcc-release`, `clang-release`, `msvc-release`, `emscripten` (core only), `example` (raylib demo, fetches raylib 5.5).
Library targets build warning-clean under `-Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Woverloaded-virtual`
(`SWAGGI_WARNINGS_AS_ERRORS=ON` in the presets); public headers are clean at C++17 through C++23.
Options: `SWAGGI_BUILD_TESTS`, `SWAGGI_BUILD_EXAMPLE`, `SWAGGI_FETCH_RAYLIB`, `SWAGGI_ENABLE_AVX2`, `SWAGGI_WARNINGS_AS_ERRORS`.
Tests/example default to ON only when this is the top-level project.

## Status
The C++ core, settings, GTAO reference and `TriScene` are covered by the headless tests. The GLSL and the raylib example
have been type-checked against a stub only: expect to fix small things on first run in your engine.

Known limits: visibility weighting trades light-leak protection for faint faceting on big flat walls (`gi.visibilityWeighting`,
see INTEGRATION.md); probes are coarse, so contact shadowing needs the GTAO pass.

License: MIT (see [LICENSE](LICENSE)); third-party notices in [THIRD_PARTY.md](THIRD_PARTY.md).
