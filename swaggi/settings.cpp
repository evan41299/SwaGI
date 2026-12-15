#include "settings.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace SwagGI {

const char* qualityName(Quality q) {
    switch (q) {
        case Quality::Low:    return "Low";
        case Quality::Medium: return "Medium";
        case Quality::High:   return "High";
        case Quality::Ultra:  return "Ultra";
        default:              return "Custom";
    }
}

static bool parseQuality(const std::string& s, Quality& out) {
    for (Quality q : {Quality::Low, Quality::Medium, Quality::High, Quality::Ultra, Quality::Custom}) {
        std::string n = qualityName(q);
        if (n.size() == s.size() && std::equal(n.begin(), n.end(), s.begin(), [](char a, char b) { return std::tolower(a) == std::tolower(b); })) {
            out = q; return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Presets
// ---------------------------------------------------------------------------
GISettings GISettings::preset(Quality q) {
    GISettings s;
    s.quality = (q == Quality::Custom) ? Quality::Medium : q;
    GIConfig&   g = s.gi;
    AOSettings& a = s.ao;

    g = GIConfig();
    g.clipmapScale = 2.5f; g.rayMaxDist = 30.f; g.shadowsEnabled = true;
    g.normalBias = 0.25f;  g.levelFadeCells = 2.f; g.radianceClamp = 64.f;
    a = AOSettings();

    switch (s.quality) {
    case Quality::Low:
        g.probeCountX = 8;  g.probeCountY = 4;  g.probeCountZ = 8;  g.probeSpacing = 1.2f; g.clipmapLevels = 2;
        g.raysPerProbe = 48;  g.maxDirtyPerFrame = 24;
        g.visibilityWeighting = false; g.skyBounce = false; g.importanceSampling = false;
        g.temporalAlpha = 0.5f;
        a.enabled = false;
        break;
    case Quality::Medium:   // == the demo configuration
        g.probeCountX = 12; g.probeCountY = 6;  g.probeCountZ = 12; g.probeSpacing = 0.8f; g.clipmapLevels = 2;
        g.raysPerProbe = 128; g.maxDirtyPerFrame = 96;
        g.visibilityWeighting = true; g.skyBounce = true; g.importanceSampling = false;
        g.temporalAlpha = 1.f;
        a.enabled = true; a.slices = 2; a.steps = 5; a.halfRes = true; a.blurRadius = 2;
        break;
    case Quality::High:
        g.probeCountX = 16; g.probeCountY = 8;  g.probeCountZ = 16; g.probeSpacing = 0.6f; g.clipmapLevels = 3;
        g.raysPerProbe = 192; g.maxDirtyPerFrame = 160;
        g.visibilityWeighting = true; g.skyBounce = true; g.importanceSampling = true; g.importanceMix = 0.5f;
        g.temporalAlpha = 0.5f;
        a.enabled = true; a.slices = 3; a.steps = 8; a.halfRes = false; a.blurRadius = 2;
        break;
    default: // Ultra
        g.probeCountX = 24; g.probeCountY = 10; g.probeCountZ = 24; g.probeSpacing = 0.5f; g.clipmapLevels = 3;
        g.raysPerProbe = 256; g.maxDirtyPerFrame = 256;
        g.visibilityWeighting = true; g.skyBounce = true; g.importanceSampling = true; g.importanceMix = 0.5f;
        g.temporalAlpha = 0.35f;
        a.enabled = true; a.slices = 4; a.steps = 10; a.halfRes = false; a.blurRadius = 2;
        break;
    }
    return s;
}

void GISettings::applyPreset(Quality q) { *this = preset(q); }

// ---------------------------------------------------------------------------
// Field table
// ---------------------------------------------------------------------------
std::vector<SettingField> GISettings::fields() {
    using K = SettingField::Kind;
    std::vector<SettingField> f;
    auto I = [&](const char* n, int& v, float lo, float hi, bool st, const char* h) { f.push_back({K::Int,   n, &v, lo, hi, st, h}); };
    auto F = [&](const char* n, float& v, float lo, float hi, bool st, const char* h) { f.push_back({K::Float, n, &v, lo, hi, st, h}); };
    auto B = [&](const char* n, bool& v, const char* h) { f.push_back({K::Bool,  n, &v, 0, 1, false, h}); };

    // --- probe layout (structural) ---
    I("gi.probeCountX", gi.probeCountX, 2, 64, true, "Probes per axis in every clipmap level (X)");
    I("gi.probeCountY", gi.probeCountY, 2, 32, true, "Probes per axis (Y). Keep level 0 taller than the rooms you are in");
    I("gi.probeCountZ", gi.probeCountZ, 2, 64, true, "Probes per axis (Z)");
    F("gi.probeSpacing", gi.probeSpacing, 0.1f, 16.f, true, "World units between probes on the finest level");
    F("gi.latticeOffset", gi.latticeOffset, 0.f, 1.f, true, "Probe offset inside a cell. 0.5 keeps probes off axis-aligned surfaces");
    I("gi.clipmapLevels", gi.clipmapLevels, 1, 4, true, "Number of nested levels (the shader supports up to 4)");
    F("gi.clipmapScale", gi.clipmapScale, 1.5f, 8.f, true, "Spacing multiplier per level");
    // --- update cost ---
    I("gi.raysPerProbe", gi.raysPerProbe, 8, 1024, false, "Rays per probe resolve: noise vs CPU cost");
    I("gi.maxDirtyPerFrame", gi.maxDirtyPerFrame, 1, 4096, false, "Probes re-resolved per frame: update latency vs CPU cost");
    F("gi.rayMaxDist", gi.rayMaxDist, 1.f, 500.f, false, "Max ray length; shorter is faster, longer sees farther bounce/sky");
    B("gi.shadowsEnabled", gi.shadowsEnabled, "Shadow rays for lights seen by probe rays");
    B("gi.skyBounce", gi.skyBounce, "Sky light on surfaces hit by probe rays (one extra ray per hit)");
    // --- lookup quality ---
    F("gi.normalBias", gi.normalBias, 0.f, 1.f, false, "Lookup offset along the normal, in cells");
    F("gi.levelFadeCells", gi.levelFadeCells, 0.f, 6.f, false, "Blend band at the edge of each clipmap level, in cells");
    B("gi.visibilityWeighting", gi.visibilityWeighting, "Down-weight probes that cannot see the shaded point (stops light leaks)");
    F("gi.visMargin", gi.visMargin, 0.01f, 1.f, false, "Soft edge of the visibility test, in cells");
    // --- noise control ---
    B("gi.importanceSampling", gi.importanceSampling, "Aim rays at known light (helps small bright sources)");
    F("gi.importanceMix", gi.importanceMix, 0.f, 0.95f, false, "Share of rays that follow the previous light estimate");
    F("gi.temporalAlpha", gi.temporalAlpha, 0.02f, 1.f, false, "Blend factor on re-resolve: 1 = replace, lower = smoother but laggier");
    F("gi.radianceClamp", gi.radianceClamp, 1.f, 10000.f, false, "Per-ray radiance clamp (fireflies)");
    // --- GTAO ---
    B("ao.enabled", ao.enabled, "GTAO on/off (applied to indirect light only)");
    F("ao.radius", ao.radius, 0.05f, 5.f, false, "AO world-space radius");
    F("ao.falloff", ao.falloff, 0.f, 1.f, false, "Fraction of the radius over which occlusion fades");
    I("ao.slices", ao.slices, 1, 8, false, "Directions per pixel");
    I("ao.steps", ao.steps, 2, 16, false, "Samples per side per slice");
    F("ao.strength", ao.strength, 0.f, 1.f, false, "Blend between no AO (0) and full AO (1)");
    F("ao.power", ao.power, 0.5f, 4.f, false, "Contrast curve");
    I("ao.blurRadius", ao.blurRadius, 0, 4, false, "Depth-aware blur radius in AO pixels");
    B("ao.halfRes", ao.halfRes, "Compute AO at half resolution");
    B("ao.multiBounce", ao.multiBounce, "Multi-bounce AO approximation (less dark on bright surfaces)");
    F("ao.maxScreenRadius", ao.maxScreenRadius, 8.f, 512.f, false, "Cap on the screen-space search radius in AO pixels");
    F("ao.maxDepth", ao.maxDepth, 5.f, 1000.f, false, "No AO beyond this view distance");
    return f;
}

void GISettings::sanitize() {
    for (auto& f : fields()) {
        switch (f.kind) {
        case SettingField::Kind::Int:   { int&   v = *static_cast<int*>(f.ptr);   v = std::clamp(v, static_cast<int>(f.min), static_cast<int>(f.max)); break; }
        case SettingField::Kind::Float: { float& v = *static_cast<float*>(f.ptr); if (!std::isfinite(v)) v = f.min; v = std::clamp(v, f.min, f.max); break; }
        case SettingField::Kind::Bool:  break;
        }
    }
}

bool GISettings::requiresRebuild(const GIConfig& a, const GIConfig& b) {
    return !a.sameLayout(b);
}

// ---------------------------------------------------------------------------
// Text round trip
// ---------------------------------------------------------------------------
static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string GISettings::serialize() {
    std::ostringstream o;
    o << "# SwagGI settings\n";
    o << "quality = " << qualityName(quality) << "\n";
    for (auto& f : fields()) {
        o << f.name << " = ";
        switch (f.kind) {
        case SettingField::Kind::Int:   o << *static_cast<int*>(f.ptr); break;
        case SettingField::Kind::Float: { char buf[32]; std::snprintf(buf, sizeof buf, "%.6g", *static_cast<float*>(f.ptr)); o << buf; break; }
        case SettingField::Kind::Bool:  o << (*static_cast<bool*>(f.ptr) ? "true" : "false"); break;
        }
        o << "\n";
    }
    return o.str();
}

bool GISettings::parse(const std::string& text, std::vector<std::string>* errors) {
    // Work on a copy so a bad file never leaves half-applied settings.
    GISettings work = *this;
    bool ok = true;
    auto err = [&](int line, const std::string& m) { ok = false; if (errors) errors->push_back("line " + std::to_string(line) + ": " + m); };

    struct KV { int line; std::string k, v; };
    std::vector<KV> kvs;
    std::istringstream in(text);
    std::string ln;
    for (int n = 1; std::getline(in, ln); ++n) {
        size_t c = ln.find_first_of("#;");
        if (c != std::string::npos) ln.erase(c);
        ln = trim(ln);
        if (ln.empty()) continue;
        size_t eq = ln.find('=');
        if (eq == std::string::npos) { err(n, "expected key = value"); continue; }
        kvs.push_back({n, trim(ln.substr(0, eq)), trim(ln.substr(eq + 1))});
    }

    Quality fileQuality = Quality::Custom;
    bool hasQuality = false;
    for (auto& kv : kvs) if (kv.k == "quality") {
        if (!parseQuality(kv.v, fileQuality)) err(kv.line, "unknown quality '" + kv.v + "'");
        else hasQuality = true;
    }
    if (hasQuality && fileQuality != Quality::Custom) work.applyPreset(fileQuality);   // preset first, explicit keys override

    auto table = work.fields();
    for (auto& kv : kvs) {
        if (kv.k == "quality") continue;
        auto it = std::find_if(table.begin(), table.end(), [&](const SettingField& f) { return f.name == kv.k; });
        if (it == table.end()) { err(kv.line, "unknown setting '" + kv.k + "'"); continue; }
        char* end = nullptr;
        switch (it->kind) {
        case SettingField::Kind::Int:   { long v = std::strtol(kv.v.c_str(), &end, 10); if (*end || kv.v.empty()) err(kv.line, "bad integer '" + kv.v + "'"); else *static_cast<int*>(it->ptr) = static_cast<int>(v); break; }
        case SettingField::Kind::Float: { float v = std::strtof(kv.v.c_str(), &end);    if (*end || kv.v.empty()) err(kv.line, "bad number '" + kv.v + "'");  else *static_cast<float*>(it->ptr) = v; break; }
        case SettingField::Kind::Bool:  {
            if (kv.v == "true" || kv.v == "1" || kv.v == "on")        *static_cast<bool*>(it->ptr) = true;
            else if (kv.v == "false" || kv.v == "0" || kv.v == "off") *static_cast<bool*>(it->ptr) = false;
            else err(kv.line, "bad boolean '" + kv.v + "'");
            break; }
        }
    }
    work.sanitize();
    if (hasQuality) work.quality = fileQuality;
    work.refreshQuality();
    *this = work;
    return ok;
}

void GISettings::refreshQuality() {
    if (quality == Quality::Custom) return;
    GISettings ref = preset(quality), me = *this;
    me.quality = ref.quality;
    if (me.serialize() != ref.serialize()) quality = Quality::Custom;
}

SettingsCost GISettings::estimateCost() const {
    SettingsCost c{};
    const int per = gi.probeCountX * gi.probeCountY * gi.probeCountZ;
    c.probes        = per * gi.clipmapLevels;
    c.probeMemoryMB = double(c.probes) * sizeof(SH::Probe) / (1024.0 * 1024.0);
    c.atlasWidth    = gi.probeCountX * 13;
    c.atlasHeight   = gi.clipmapLevels * gi.probeCountY * gi.probeCountZ;
    c.atlasMB       = double(c.atlasWidth) * c.atlasHeight * 16.0 / (1024.0 * 1024.0);
    c.rayBudgetPerFrame = gi.maxDirtyPerFrame * gi.raysPerProbe;
    c.fullRefreshFrames = (c.probes + gi.maxDirtyPerFrame - 1) / std::max(1, gi.maxDirtyPerFrame);
    return c;
}

} // namespace SwagGI
