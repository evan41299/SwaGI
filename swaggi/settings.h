#pragma once
// SwagGI settings: one struct an engine can own, edit at runtime, save/load, and
// switch between quality presets.
//
//   SwagGI::GISettings s = SwagGI::GISettings::preset(SwagGI::Quality::High);
//   s.gi.raysPerProbe = 96;                 // tweak -> quality becomes Custom
//   s.sanitize();                           // clamp everything to its valid range
//   if (grid.setConfig(s.gi)) { /* grid was rebuilt: re-upload atlas */ }
//   writeFile("gi.ini", s.serialize());     // ... and later s.parse(text)
//
// Every field is described by fields() (name, range, help, structural?), so an
// in-engine debug UI (ImGui, raygui, ...) can be generated instead of hand-written.
#include "probe_grid.h"
#include <string>
#include <vector>

namespace SwagGI {

enum class Quality { Low, Medium, High, Ultra, Custom };
const char* qualityName(Quality q);

// ---------------------------------------------------------------------------
// GTAO (ground-truth ambient occlusion) - screen-space contact shadowing that
// is multiplied into the INDIRECT light only. See swaggi/gtao.h.
// ---------------------------------------------------------------------------
struct AOSettings {
    bool  enabled         = true;
    float radius          = 0.6f;    // world units: how far occluders can be and still darken
    float falloff         = 0.6f;    // 0..1: fraction of the radius over which occlusion fades out
    int   slices          = 2;       // directions per pixel (more = less noise, cost linear)
    int   steps           = 6;       // samples per side per slice
    float strength        = 1.f;     // 0 = no AO, 1 = full
    float power           = 1.4f;    // contrast: ao = pow(ao, power)
    int   blurRadius      = 2;       // depth-aware blur radius in AO pixels (0 = off)
    bool  halfRes         = false;   // compute at half resolution (about 3x cheaper)
    bool  multiBounce     = true;    // brighten AO on bright surfaces (Jimenez 2016)
    float maxScreenRadius = 160.f;   // clamp of the search radius in AO pixels (bounds the cost of near geometry)
    float maxDepth        = 40.f;    // view distance (world units) beyond which AO is skipped; also the depth encoding range
};

// ---------------------------------------------------------------------------
// Everything in one place
// ---------------------------------------------------------------------------
struct SettingField {
    enum class Kind { Int, Float, Bool } kind;
    std::string name;        // "gi.raysPerProbe", "ao.radius", ...
    void*       ptr;         // points into the owning GISettings
    float       min, max;    // valid range (ints/bools: inclusive)
    bool        structural;  // changing it rebuilds the probe grid (GISettings::requiresRebuild)
    const char* help;
};

struct SettingsCost {
    int    probes;               // total across levels
    double probeMemoryMB;        // CPU-side probe storage
    double atlasMB;              // GPU atlas (RGBA32F)
    int    atlasWidth, atlasHeight;
    int    rayBudgetPerFrame;    // primary rays resolved per frame (maxDirty * rays)
    int    fullRefreshFrames;    // frames to re-resolve every probe at that budget
};

struct GISettings {
    Quality    quality = Quality::Medium;
    GIConfig   gi;
    AOSettings ao;

    static GISettings preset(Quality q);        // Quality::Custom returns Medium
    void applyPreset(Quality q);

    // Clamp every field into its valid range (call after editing / loading).
    void sanitize();

    // Editable field table (for UIs, serialization, validation).
    std::vector<SettingField> fields();

    // Text round-trip: "key = value" lines, '#' comments. parse() keeps unknown/invalid
    // lines out of the settings and reports them in `errors` (may be null).
    std::string serialize();
    bool        parse(const std::string& text, std::vector<std::string>* errors = nullptr);

    // Marks the quality as Custom if the values no longer match the named preset.
    void refreshQuality();

    // True if going from `a` to `b` needs ProbeGrid to be rebuilt (probe layout changed).
    static bool requiresRebuild(const GIConfig& a, const GIConfig& b);

    SettingsCost estimateCost() const;
};

} // namespace SwagGI
