// Micro-benchmark: probe resolve cost and lookup cost on the demo room.
#include "swaggi/probe_grid.h"
#include "swaggi/bvh_scene.h"
#include "example/demo_scene.h"
#include <chrono>
#include <climits>
#include <cstdio>
#include <random>
using namespace SwagGI;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); }

static void benchResolve(const char* name, Demo::Scene& scene, CastFn cast, OccludeFn occ) {
    GIConfig cfg = Demo::demoConfig();
    ProbeGrid g; g.init(cfg);
    g.cast = cast; g.occlude = occ; g.lights = {scene.light};
    g.setSky([](Vec3) { return RGB{1.1f, 1.5f, 2.1f}; });
    g.clipmap.scroll({0.f, 1.6f, 0.f}, cfg);
    auto t = Clock::now();
    updateProbes(g, INT_MAX);
    double full = ms(t);
    std::printf("%-8s resolve: %d probes x %d rays: %.1f ms  (%.1f us/probe, %.0f ns/cast ray)\n",
                name, g.lastUpdated, cfg.raysPerProbe, full, 1000 * full / g.lastUpdated, g.stats.nsPerCast);
}

// Raw cast cost vs scene size: brute-force boxes vs tinybvh, same rays.
static void benchScaling() {
    std::mt19937 rng(3); std::uniform_real_distribution<float> u(-20.f, 20.f), s(0.2f, 1.5f), uy(0.f, 8.f);
    std::printf("cast cost vs scene size (random rays from inside 40 m cube of boxes):\n");
    for (int nb : {12, 100, 1000, 10000}) {
        Demo::Scene sc; sc.boxes.clear();
        TriScene ts;
        for (int i = 0; i < nb; ++i) {
            Vec3 c = {u(rng), uy(rng), u(rng)}, h = {s(rng), s(rng), s(rng)};
            Demo::Box b; b.mn = c - h * 0.5f; b.mx = c + h * 0.5f; sc.boxes.push_back(b);
        }
        sc.fillTriScene(ts);
        CastFn a = sc.castFn(), t = ts.castFn();
        const int M = nb >= 1000 ? 20000 : 100000;
        std::vector<Vec3> o(M), d(M);
        for (int i = 0; i < M; ++i) { o[i] = {u(rng), uy(rng) + 9.f, u(rng)}; d[i] = Vec3{u(rng), u(rng) - 5.f, u(rng)}.norm(); }
        auto run = [&](CastFn& f) { auto t0 = Clock::now(); float acc = 0; for (int i = 0; i < M; ++i) acc += f(o[i], d[i], 30.f).t; return std::pair<double, float>(1e6 * ms(t0) / M, acc); };
        auto ra = run(a), rb = run(t);
        std::printf("  %5d boxes (%6zu tris): brute-force %8.0f ns/ray   tinybvh %6.0f ns/ray\n", nb, ts.triangleCount(), ra.first, rb.first);
    }
}

int main() {
    benchScaling();
    Demo::Scene scene; scene.buildSunRoom();
    GIConfig cfg = Demo::demoConfig();
    ProbeGrid g; g.init(cfg);
    g.cast = scene.castFn(); g.occlude = scene.occludeFn(); g.lights = {scene.light};
    g.setSky([](Vec3) { return RGB{1.1f, 1.5f, 2.1f}; });
    g.clipmap.scroll({0.f, 1.6f, 0.f}, cfg);

    auto t = Clock::now();
    updateProbes(g, INT_MAX);
    int n = g.lastUpdated;
    double full = ms(t);
    std::printf("resolve: %d probes x %d rays: %.1f ms  (%.1f us/probe)\n", n, cfg.raysPerProbe, full, 1000 * full / n);

    {
        TriScene ts; scene.fillTriScene(ts);
        benchResolve("boxes", scene, scene.castFn(), scene.occludeFn());
        benchResolve("tinybvh", scene, ts.castFn(), ts.occludeFn());
    }
    std::mt19937 rng(1); std::uniform_real_distribution<float> u(-2.8f, 2.8f), uy(0.1f, 3.f);
    const int M = 200000; std::vector<Vec3> p(M), nn(M);
    for (int i = 0; i < M; ++i) { p[i] = {u(rng), uy(rng), u(rng)}; nn[i] = Vec3{u(rng), u(rng), u(rng) + 0.01f}.norm(); }
    t = Clock::now(); float acc = 0;
    for (int i = 0; i < M; ++i) acc += g.sampleIrradiance(p[i], nn[i]).g;
    double look = ms(t);
    std::printf("lookup : %.0f ns/sample (checksum %.1f)\n", 1e6 * look / M, acc);
}
