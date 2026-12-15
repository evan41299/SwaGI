#pragma once
// TriScene: triangle-mesh scene backed by tinybvh. Produces the CastFn / OccludeFn
// SwagGI needs. Engine agnostic: feed it any (proxy) geometry, build() once, query from any thread.
//
//   TriScene s;
//   s.addBox(mn, mx, mat);                       // or addMesh / addTriangle
//   s.addMesh(verts, indices, mat, /*occludes*/true);
//   s.build();
//   grid.cast = s.castFn();  grid.occlude = s.occludeFn();
//
// Meshes must be closed with OUTWARD (counter-clockwise seen from outside) winding: the probe
// "origin is inside solid" test is a back-face check on the first hit. The scene object must outlive
// the callbacks and must not move after castFn()/occludeFn().
#include "scene.h"
#include <memory>
#include <vector>

namespace SwagGI {

class TriScene {
public:
    TriScene();
    ~TriScene();
    TriScene(const TriScene&) = delete;
    TriScene& operator=(const TriScene&) = delete;

    // `occludes` = casts direct shadows via occlude(); every triangle always affects cast().
    void addTriangle(Vec3 a, Vec3 b, Vec3 c, const Material& m, bool occludes = true);
    void addBox(Vec3 mn, Vec3 mx, const Material& m, bool occludes = true);
    void addMesh(const std::vector<Vec3>& verts, const std::vector<unsigned>& indices,
                 const Material& m, bool occludes = true);
    void clear();

    // (Re)builds both acceleration structures. Call after changing geometry, before queries.
    void build();

    size_t triangleCount() const { return tris_.size(); }

    CastFn    castFn() const;
    OccludeFn occludeFn() const;

    // Direct (non-std::function) queries - use these in your own code, or to benchmark.
    Hit  cast(Vec3 ro, Vec3 rd, float maxDist) const;
    bool occluded(Vec3 a, Vec3 b) const;

private:
    struct Tri { Vec3 n; unsigned mat; };       // geometric normal (outward) + material index
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::vector<Tri>      tris_;
    std::vector<Material> mats_;
};

} // namespace SwagGI
