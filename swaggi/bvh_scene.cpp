#define TINYBVH_IMPLEMENTATION
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX // tinybvh's implementation includes <windows.h> under MSVC
#endif
#include "tinybvh/tiny_bvh.h"   // found via the SYSTEM include dir third_party/ (warnings in it are not ours)
#ifdef _WIN32 // <windows.h> macros that collide with our names (SwagGI::RGB, near/far planes)
#undef RGB
#undef near
#undef far
#endif
#include "bvh_scene.h"
#include <cmath>
#include <cstring>

namespace SwagGI {

struct TriScene::Impl {
    std::vector<tinybvh::bvhvec4> allVerts, occVerts;   // 3 x bvhvec4 per triangle (tinybvh keeps pointers)
    tinybvh::BVH all, occ;
    bool hasOcc = false;
};

TriScene::TriScene() : impl_(new Impl) {}
TriScene::~TriScene() = default;

void TriScene::clear() { impl_.reset(new Impl); tris_.clear(); mats_.clear(); }

void TriScene::addTriangle(Vec3 a, Vec3 b, Vec3 c, const Material& m, bool occludes) {
    Vec3 n = (b - a).cross(c - a);
    float l = n.len();
    if (l < 1e-12f) return;                                     // degenerate
    n = n * (1.f / l);
    unsigned mi = static_cast<unsigned>(mats_.size());
    if (mats_.empty() || std::memcmp(&mats_.back(), &m, sizeof(Material)) != 0) mats_.push_back(m); else mi--;
    tris_.push_back({n, mi});
    auto push = [](std::vector<tinybvh::bvhvec4>& v, Vec3 p) { v.push_back({p.x, p.y, p.z, 0.f}); };
    push(impl_->allVerts, a); push(impl_->allVerts, b); push(impl_->allVerts, c);
    if (occludes) { push(impl_->occVerts, a); push(impl_->occVerts, b); push(impl_->occVerts, c); }
}

void TriScene::addMesh(const std::vector<Vec3>& v, const std::vector<unsigned>& idx, const Material& m, bool occludes) {
    for (size_t i = 0; i + 2 < idx.size(); i += 3) addTriangle(v[idx[i]], v[idx[i+1]], v[idx[i+2]], m, occludes);
}

void TriScene::addBox(Vec3 mn, Vec3 mx, const Material& m, bool occludes) {
    const Vec3 p[8] = {{mn.x,mn.y,mn.z},{mx.x,mn.y,mn.z},{mx.x,mx.y,mn.z},{mn.x,mx.y,mn.z},
                       {mn.x,mn.y,mx.z},{mx.x,mn.y,mx.z},{mx.x,mx.y,mx.z},{mn.x,mx.y,mx.z}};
    // CCW seen from outside
    static const unsigned f[12][3] = {{0,3,2},{0,2,1},  {4,5,6},{4,6,7},  {0,4,7},{0,7,3},
                                      {1,2,6},{1,6,5},  {0,1,5},{0,5,4},  {3,7,6},{3,6,2}};
    for (auto& t : f) addTriangle(p[t[0]], p[t[1]], p[t[2]], m, occludes);
}

void TriScene::build() {
    Impl& s = *impl_;
    if (!s.allVerts.empty()) s.all.Build(s.allVerts.data(), static_cast<uint32_t>(s.allVerts.size() / 3));
    s.hasOcc = !s.occVerts.empty();
    if (s.hasOcc) s.occ.Build(s.occVerts.data(), static_cast<uint32_t>(s.occVerts.size() / 3));
}

Hit TriScene::cast(Vec3 ro, Vec3 rd, float maxDist) const {
    Hit h;
    h.t = maxDist;
    if (tris_.empty()) return h;
    tinybvh::Ray ray(tinybvh::bvhvec3(ro.x, ro.y, ro.z), tinybvh::bvhvec3(rd.x, rd.y, rd.z), maxDist);
    impl_->all.Intersect(ray);
    if (ray.hit.t >= maxDist) return h;
    const Tri& tri = tris_[ray.hit.prim];
    if (tri.n.x * rd.x + tri.n.y * rd.y + tri.n.z * rd.z > 0.f) {      // first hit is a back face: origin is inside solid
        h.valid = true; h.inside = true; h.t = 0.f; h.pos = ro;
        return h;
    }
    h.valid  = true;
    h.t      = ray.hit.t;
    h.pos    = ro + rd * h.t;
    h.normal = tri.n;
    h.mat    = mats_[tri.mat];
    return h;
}

bool TriScene::occluded(Vec3 a, Vec3 b) const {
    if (!impl_->hasOcc) return false;
    Vec3 seg = b - a;
    float len = seg.len();
    if (len < 1e-6f) return false;
    tinybvh::Ray ray(tinybvh::bvhvec3(a.x, a.y, a.z), tinybvh::bvhvec3(seg.x / len, seg.y / len, seg.z / len), len);
    return impl_->occ.IsOccluded(ray);
}

CastFn    TriScene::castFn()    const { return [this](Vec3 ro, Vec3 rd, float d) { return cast(ro, rd, d); }; }
OccludeFn TriScene::occludeFn() const { return [this](Vec3 a, Vec3 b)          { return occluded(a, b); }; }

} // namespace SwagGI
