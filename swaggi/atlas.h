#pragma once
// Packs the ProbeGrid into a flat RGBA32F image the GPU can read with
// texelFetch. Pure C++ — the raylib side only uploads the floats.
//
// Layout (must match shaders/swaggi_gi.glsl):
//   width  = dimX * 13   (ATLAS_TEXELS)
//   height = levels * dimY * dimZ
//   texel (x, y) of level L, probe SLOT (sx,sy,sz), SH coefficient i:
//       x = sx * 13 + i            (i = 0..8 SH coefficients)
//       y = L * dimY * dimZ + sz * dimY + sy
//   .rgb = coefficient i (R,G,B)
//   .a   = probe valid flag (only meaningful on coefficient 0: 1 valid, 0 masked)
//   texels 9..12 = hit distance, 4x4 octahedral cells (cell c -> texel 9 + c/4, channel c%4)
//   - used for leak-free weighting
// Probes are stored by toroidal SLOT, so the shader wraps lattice cells with mod.
#include "probe_grid.h"
#include <vector>

namespace SwagGI {

constexpr int MAX_GPU_LEVELS = 4;
constexpr int ATLAS_TEXELS    = 13;   // texels per probe

struct AtlasInfo { int width = 0, height = 0; };

inline AtlasInfo atlasInfo(const ProbeGrid& g) {
    const auto& l0 = g.clipmap.levels[0];
    return { l0.dimX * ATLAS_TEXELS, static_cast<int>(g.clipmap.levels.size()) * l0.dimY * l0.dimZ };
}

inline void packAtlas(const ProbeGrid& g, std::vector<float>& out) {
    AtlasInfo info = atlasInfo(g);
    out.assign(static_cast<size_t>(info.width) * info.height * 4, 0.f);

    for (size_t L = 0; L < g.clipmap.levels.size(); ++L) {
        const auto& lvl = g.clipmap.levels[L];
        for (int sz = 0; sz < lvl.dimZ; ++sz)
        for (int sy = 0; sy < lvl.dimY; ++sy)
        for (int sx = 0; sx < lvl.dimX; ++sx) {
            const SH::Probe& p = lvl.at(sx, sy, sz);
            int row = static_cast<int>(L) * lvl.dimY * lvl.dimZ + sz * lvl.dimY + sy;
            for (int i = 0; i < 9; ++i) {
                size_t texel = (static_cast<size_t>(row) * info.width + (sx * ATLAS_TEXELS + i)) * 4;
                out[texel + 0] = p.c[i][0];
                out[texel + 1] = p.c[i][1];
                out[texel + 2] = p.c[i][2];
                out[texel + 3] = (i == 0 && p.valid) ? 1.f : 0.f;
            }
            for (int t = 0; t < 4; ++t) {
                size_t texel = (static_cast<size_t>(row) * info.width + (sx * ATLAS_TEXELS + 9 + t)) * 4;
                for (int k = 0; k < 4; ++k) out[texel + k] = std::min(p.dist[t * 4 + k], 1e4f);
            }
        }
    }
}

// Clipmap description the fragment shader needs (uniforms).
struct GpuLevels {
    int   count = 0;
    int   dim[3] = {0, 0, 0};
    float offset = 0.5f;
    float fade   = 2.f;       // level blend band, in cells
    float spacing[MAX_GPU_LEVELS] = {};
    int   base[MAX_GPU_LEVELS * 3] = {};   // ivec3 per level
};

inline GpuLevels gpuLevels(const ProbeGrid& g) {
    GpuLevels u;
    u.count = static_cast<int>(g.clipmap.levels.size());
    if (u.count > MAX_GPU_LEVELS) u.count = MAX_GPU_LEVELS;
    const auto& l0 = g.clipmap.levels[0];
    u.dim[0] = l0.dimX; u.dim[1] = l0.dimY; u.dim[2] = l0.dimZ;
    u.offset = l0.offset;
    u.fade   = g.cfg.levelFadeCells;
    for (int l = 0; l < u.count; ++l) {
        const auto& lvl = g.clipmap.levels[l];
        u.spacing[l]     = lvl.spacing;
        u.base[l*3 + 0]  = lvl.baseX;
        u.base[l*3 + 1]  = lvl.baseY;
        u.base[l*3 + 2]  = lvl.baseZ;
    }
    return u;
}

} // namespace SwagGI
