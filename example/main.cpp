// SwagGI + raylib example.
//
// The engine-agnostic core (swaggi/) updates an SH probe clipmap on the CPU;
// this file is the raylib side of the seam:
//   * demo_scene.h  -> CastFn / OccludeFn (ray-vs-box scene queries)
//   * atlas.h       -> packs probe SH into a float texture each frame
//   * swaggi_lit.fs -> samples that texture per pixel and adds it to direct light
//   * GTAO          -> G-buffer pass + AO pass + blur pass; the result scales the INDIRECT light only
//
// Controls
//   WASD + mouse   fly (Space / Ctrl = up / down)
//   I J K L U O    move the light (z-, x-, z+, x+, up, down)
//   1 / 2 / 3 / 4  view: final / GI only / direct only / AO buffer
//   F1..F4         quality preset: Low / Medium / High / Ultra
//   G              GTAO on / off
//   V              GI visibility weighting on / off (on = no light leaks, off = smoother on thick walls)
//   F5 / F9        save / load swaggi_settings.ini (edit it in a text editor, F9 applies it live)
//   P              probe debug: off -> level 0 -> level 1
//   C              clipmap window bounds
//   - / =          exposure
//   Esc            quit
#include "raylib.h"
#include "rlgl.h"

#include "swaggi/swaggi.h"
#include "demo_scene.h"
#include "swaggi/atlas.h"
#include <string>

#include <algorithm>
#include <cmath>
#include <vector>

// Selective using-declarations: raylib has its own ::Material, and a PI macro.
using SwagGI::Vec3;
using SwagGI::RGB;
using SwagGI::ProbeGrid;
using SwagGI::ClipMapLevel;
using SwagGI::Light;
using SwagGI::GISettings;
using SwagGI::Quality;
using SwagGI::clamp;
using SwagGI::INV_PI;
using SwagGI::updateProbes;
namespace SH = SwagGI::SH;

namespace {

Vec3    toSG(Vector3 v)  { return {v.x, v.y, v.z}; }
Vector3 toRay(Vec3 v)    { return {v.x, v.y, v.z}; }

unsigned char toByte(float v) { return (unsigned char)(clamp(v, 0.f, 1.f) * 255.f + 0.5f); }
Color toColor(RGB c)          { return {toByte(c.r), toByte(c.g), toByte(c.b), 255}; }

// Same tone map as the fragment shader - used for the debug probe colours.
Color toneColor(RGB c, float exposure) {
    auto f = [&](float v) { return std::pow(1.f - std::exp(-v * exposure), 1.f / 2.2f); };
    return {toByte(f(c.r)), toByte(f(c.g)), toByte(f(c.b)), 255};
}

// Loads a shader from shaders/, expanding lines of the form  //#include "file.glsl"
std::string loadGLSL(const std::string& file) {
    char* text = LoadFileText(("shaders/" + file).c_str());
    if (!text) return "";
    std::string src = text;
    UnloadFileText(text);
    const std::string key = "//#include \"";
    for (size_t at; (at = src.find(key)) != std::string::npos; ) {
        size_t end  = src.find('"', at + key.size());
        std::string inc = loadGLSL(src.substr(at + key.size(), end - at - key.size()));
        size_t eol = src.find('\n', end);
        src.replace(at, (eol == std::string::npos ? src.size() : eol) - at, inc);
    }
    return src;
}

Shader loadShader(const char* vs, const char* fs) {
    std::string v = vs ? loadGLSL(vs) : "", f = loadGLSL(fs);
    return LoadShaderFromMemory(vs ? v.c_str() : nullptr, f.c_str());
}

struct Locs {
    int emissive, probeAtlas, levelCount, probeDim, levelSpacing, levelBase, latticeOffset,
        levelFade, normalBias, lightPos, lightColor, lightIntensity, lightRange,
        boxCount, boxMin, boxMax, viewMode, exposure, visMargin, lightType, lightDir,
        aoTex, aoEnabled, aoMultiBounce, screenSize;
};

const char* kSettingsFile = "swaggi_settings.ini";

} // namespace

int main()
{
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT);
    InitWindow(1280, 720, "SwagGI - raylib");
    ChangeDirectory(GetApplicationDirectory());     // shaders/ sits next to the executable
    DisableCursor();
    const int SW = GetScreenWidth(), SH_ = GetScreenHeight();

    // ---------------- scene + GI core ----------------
    Demo::Scene scene;
    scene.buildRoom();

    // One struct holds everything an engine would expose in its settings UI.
    GISettings settings = GISettings::preset(Quality::Medium);

    ProbeGrid grid;
    grid.init(settings.gi);
    // Scene queries go through tinybvh (SwagGI::TriScene). The analytic box scene is still available
    // as scene.castFn() / scene.occludeFn() for comparison. The BVH is rebuilt when the lamp moves.
    SwagGI::TriScene triScene;
    scene.fillTriScene(triScene);
    grid.cast    = triScene.castFn();      // the two callbacks are the only engine interface
    grid.occlude = triScene.occludeFn();
    grid.lights  = {scene.light};

    Camera3D camera = {};
    camera.position   = {0.f, 1.8f, 3.5f};
    camera.target     = {0.f, 1.5f, -2.f};
    camera.up         = {0.f, 1.f, 0.f};
    camera.fovy       = 60.f;
    camera.projection = CAMERA_PERSPECTIVE;

    // Resolve everything once so the first frame is not black.
    grid.clipmap.scroll(toSG(camera.position), grid.cfg);
    updateProbes(grid, 1 << 30);

    // ---------------- probe atlas texture ----------------
    SwagGI::AtlasInfo atlasInfo = SwagGI::atlasInfo(grid);
    std::vector<float> atlasData;
    Texture2D atlasTex = {};
    auto createAtlas = [&]() {
        atlasInfo = SwagGI::atlasInfo(grid);
        SwagGI::packAtlas(grid, atlasData);
        Image img = {};
        img.data = atlasData.data(); img.width = atlasInfo.width; img.height = atlasInfo.height;
        img.mipmaps = 1; img.format = PIXELFORMAT_UNCOMPRESSED_R32G32B32A32;
        atlasTex = LoadTextureFromImage(img);        // copies to the GPU; we keep ownership of the floats
        SetTextureFilter(atlasTex, TEXTURE_FILTER_POINT);
        SetTextureWrap(atlasTex, TEXTURE_WRAP_CLAMP);
    };
    createAtlas();

    // ---------------- shaders ----------------
    Shader shader = loadShader("swaggi_lit.vs", "swaggi_lit.fs");       // //#include "swaggi.glsl" is expanded here
    shader.locs[SHADER_LOC_MATRIX_MODEL]   = GetShaderLocation(shader, "matModel");
    shader.locs[SHADER_LOC_COLOR_DIFFUSE]  = GetShaderLocation(shader, "colDiffuse");
    // raylib binds material map i to texture unit i: atlas -> METALNESS slot, AO -> OCCLUSION slot.
    shader.locs[SHADER_LOC_MAP_METALNESS]  = GetShaderLocation(shader, "swaggiAtlas");
    shader.locs[SHADER_LOC_MAP_OCCLUSION]  = GetShaderLocation(shader, "aoTex");

    Shader gbufShader = loadShader("swaggi_gbuf.vs", "swaggi_gbuf.fs");
    Shader aoShader   = loadShader(nullptr, "swaggi_gtao.fs");            // default raylib vertex shader
    Shader blurShader = loadShader(nullptr, "swaggi_ao_blur.fs");

    Locs L = {
        GetShaderLocation(shader, "emissive"),      GetShaderLocation(shader, "swaggiAtlas"),
        GetShaderLocation(shader, "swaggiLevelCount"),    GetShaderLocation(shader, "swaggiProbeDim"),
        GetShaderLocation(shader, "swaggiLevelSpacing"),  GetShaderLocation(shader, "swaggiLevelBase"),
        GetShaderLocation(shader, "swaggiLatticeOffset"), GetShaderLocation(shader, "swaggiLevelFade"),
        GetShaderLocation(shader, "swaggiNormalBias"),    GetShaderLocation(shader, "lightPos"),
        GetShaderLocation(shader, "lightColor"),    GetShaderLocation(shader, "lightIntensity"),
        GetShaderLocation(shader, "lightRange"),    GetShaderLocation(shader, "boxCount"),
        GetShaderLocation(shader, "boxMin"),        GetShaderLocation(shader, "boxMax"),
        GetShaderLocation(shader, "viewMode"),      GetShaderLocation(shader, "exposure"),
        GetShaderLocation(shader, "swaggiVisMargin"),     GetShaderLocation(shader, "lightType"),
        GetShaderLocation(shader, "lightDir"),      GetShaderLocation(shader, "aoTex"),
        GetShaderLocation(shader, "aoEnabled"),     GetShaderLocation(shader, "aoMultiBounce"),
        GetShaderLocation(shader, "screenSize"),
    };

    // ---------------- GTAO render targets (RGBA8: no float targets needed) ----------------
    RenderTexture2D gbuf = LoadRenderTexture(SW, SH_);
    SetTextureFilter(gbuf.texture, TEXTURE_FILTER_POINT);
    RenderTexture2D aoRaw = {}, aoBlur = {};
    int aoScale = 0;
    auto createAORenderTargets = [&](int scale) {
        if (aoScale) { UnloadRenderTexture(aoRaw); UnloadRenderTexture(aoBlur); }
        aoScale = scale;
        aoRaw  = LoadRenderTexture(SW / scale, SH_ / scale);
        aoBlur = LoadRenderTexture(SW / scale, SH_ / scale);
        SetTextureFilter(aoRaw.texture, TEXTURE_FILTER_POINT);
        SetTextureFilter(aoBlur.texture, TEXTURE_FILTER_BILINEAR);   // smooth up-sampling when half-res
    };
    createAORenderTargets(settings.ao.halfRes ? 2 : 1);

    // One cube model per scene box (the rod is drawn flat, it is just decoration).
    std::vector<Model> models(scene.boxes.size());
    for (size_t i = 0; i < scene.boxes.size(); ++i) {
        if ((int)i == scene.rodIndex) continue;
        Vec3 s = scene.boxes[i].size();
        if ((int)i == scene.lampIndex) s = {0.3f, 0.3f, 0.3f};
        models[i] = LoadModelFromMesh(GenMeshCube(s.x, s.y, s.z));
        Material& m = models[i].materials[0];
        m.shader = shader;
        m.maps[MATERIAL_MAP_ALBEDO].color = toColor(scene.boxes[i].albedo);
    }
    auto bindTextures = [&]() {      // the atlas / AO render targets can be re-created at runtime
        for (size_t i = 0; i < models.size(); ++i) {
            if ((int)i == scene.rodIndex) continue;
            models[i].materials[0].maps[MATERIAL_MAP_METALNESS].texture = atlasTex;
            models[i].materials[0].maps[MATERIAL_MAP_OCCLUSION].texture = aoBlur.texture;
        }
    };
    bindTextures();

    // ---------------- settings plumbing ----------------
    // Apply edited settings: cheap changes are live; a changed probe layout rebuilds the grid + atlas.
    auto applySettings = [&]() {
        settings.sanitize();
        settings.refreshQuality();
        if (grid.setConfig(settings.gi)) {                           // layout changed
            grid.clipmap.scroll(toSG(camera.position), grid.cfg);
            updateProbes(grid, 1 << 30);
            UnloadTexture(atlasTex);
            createAtlas();
        }
        const int want = settings.ao.halfRes ? 2 : 1;
        if (want != aoScale) createAORenderTargets(want);
        bindTextures();
    };

    // ---------------- state ----------------
    int   viewMode = 0, probeDebug = 0;
    bool  showClipmap = false;
    float exposure = 1.2f;
    bool  lightMoved = false;
    float sinceInvalidate = 0.f;
    double giMs = 0.0;
    std::string toast; float toastTime = 0.f;
    auto say = [&](const std::string& s) { toast = s; toastTime = 3.f; };

    SetTargetFPS(120);
    while (!WindowShouldClose())
    {
        const float dt = GetFrameTime();

        // ---- input ----
        UpdateCamera(&camera, CAMERA_FREE);
        {   // keep the camera inside the room
            Vector3 p = camera.position;
            Vector3 c = { std::clamp(p.x, -3.8f, 3.8f), std::clamp(p.y, 0.3f, 3.8f), std::clamp(p.z, -3.8f, 3.8f) };
            Vector3 d = { c.x - p.x, c.y - p.y, c.z - p.z };
            camera.position = c;
            camera.target   = { camera.target.x + d.x, camera.target.y + d.y, camera.target.z + d.z };
        }
        if (IsKeyPressed(KEY_ONE))   viewMode = 0;
        if (IsKeyPressed(KEY_TWO))   viewMode = 1;
        if (IsKeyPressed(KEY_THREE)) viewMode = 2;
        if (IsKeyPressed(KEY_FOUR))  viewMode = 3;
        if (IsKeyPressed(KEY_P))     probeDebug = (probeDebug + 1) % 3;
        if (IsKeyPressed(KEY_C))     showClipmap = !showClipmap;
        if (IsKeyDown(KEY_MINUS))    exposure = std::max(0.1f, exposure - dt);
        if (IsKeyDown(KEY_EQUAL))    exposure += dt;

        const int presetKeys[4] = {KEY_F1, KEY_F2, KEY_F3, KEY_F4};
        const Quality presets[4] = {Quality::Low, Quality::Medium, Quality::High, Quality::Ultra};
        for (int i = 0; i < 4; ++i)
            if (IsKeyPressed(presetKeys[i])) { settings.applyPreset(presets[i]); applySettings(); say(std::string("preset: ") + SwagGI::qualityName(presets[i])); }
        if (IsKeyPressed(KEY_V)) { settings.gi.visibilityWeighting = !settings.gi.visibilityWeighting; applySettings(); say(settings.gi.visibilityWeighting ? "GI visibility weighting on (leak-proof)" : "GI visibility weighting off (smoother)"); }
        if (IsKeyPressed(KEY_G)) { settings.ao.enabled = !settings.ao.enabled; settings.refreshQuality(); say(settings.ao.enabled ? "GTAO on" : "GTAO off"); }
        if (IsKeyPressed(KEY_F5)) {
            std::string txt = settings.serialize();
            say(SaveFileText(kSettingsFile, txt.data()) ? std::string("saved ") + kSettingsFile : "could not save settings");
        }
        if (IsKeyPressed(KEY_F9)) {
            char* txt = LoadFileText(kSettingsFile);
            if (!txt) say(std::string("no ") + kSettingsFile + " here (F5 writes one)");
            else {
                std::vector<std::string> errs;
                bool ok = settings.parse(txt, &errs);
                UnloadFileText(txt);
                applySettings();
                say(ok ? "settings loaded" : "settings loaded with " + std::to_string(errs.size()) + " bad line(s): " + errs[0]);
            }
        }

        Vec3 mv = {};
        if (IsKeyDown(KEY_J)) mv.x -= 1.f;
        if (IsKeyDown(KEY_L)) mv.x += 1.f;
        if (IsKeyDown(KEY_I)) mv.z -= 1.f;
        if (IsKeyDown(KEY_K)) mv.z += 1.f;
        if (IsKeyDown(KEY_U)) mv.y += 1.f;
        if (IsKeyDown(KEY_O)) mv.y -= 1.f;
        if (mv.lenSq() > 0.f) {
            scene.setLightPos(scene.light.pos + mv * (3.f * dt));
            grid.lights[0] = scene.light;    // probes being refreshed see the new light
            scene.fillTriScene(triScene);    // lamp geometry moved (tiny scene: rebuild is microseconds)
            lightMoved = true;
        }
        // Re-resolve all probes at most every 0.2 s while the light moves (a full
        // refresh takes a few tenths of a second, so throttling lets it finish).
        sinceInvalidate += dt;
        if (lightMoved && sinceInvalidate > 0.2f) {
            grid.invalidateAll();
            sinceInvalidate = 0.f;
            lightMoved = false;
        }

        // ---- GI update (CPU) ----
        double t0 = GetTime();
        grid.update(dt, toSG(camera.position));
        giMs = (GetTime() - t0) * 1000.0;

        SwagGI::packAtlas(grid, atlasData);
        UpdateTexture(atlasTex, atlasData.data());

        // ---- per-frame shader uniforms (lit shader) ----
        const SwagGI::GpuLevels gl = SwagGI::gpuLevels(grid);
        SetShaderValue(shader, L.levelCount,    &gl.count,  SHADER_UNIFORM_INT);
        SetShaderValue(shader, L.probeDim,      gl.dim,     SHADER_UNIFORM_IVEC3);
        SetShaderValueV(shader, L.levelSpacing, gl.spacing, SHADER_UNIFORM_FLOAT, gl.count);
        SetShaderValueV(shader, L.levelBase,    gl.base,    SHADER_UNIFORM_IVEC3, gl.count);
        SetShaderValue(shader, L.latticeOffset, &gl.offset, SHADER_UNIFORM_FLOAT);
        SetShaderValue(shader, L.levelFade,     &gl.fade,   SHADER_UNIFORM_FLOAT);
        SetShaderValue(shader, L.normalBias,    &grid.cfg.normalBias, SHADER_UNIFORM_FLOAT);
        float visMargin = grid.cfg.visibilityWeighting ? grid.cfg.visMargin : 0.f;
        SetShaderValue(shader, L.visMargin,     &visMargin,           SHADER_UNIFORM_FLOAT);

        const Light& lt = scene.light;
        float lp[3] = {lt.pos.x, lt.pos.y, lt.pos.z}, lc[3] = {lt.color.r, lt.color.g, lt.color.b};
        int   lightType = lt.type == Light::Type::Directional ? 0 : 1;
        float ld[3] = {lt.dir.x, lt.dir.y, lt.dir.z};
        SetShaderValue(shader, L.lightType,      &lightType,    SHADER_UNIFORM_INT);
        SetShaderValue(shader, L.lightDir,       ld,            SHADER_UNIFORM_VEC3);
        SetShaderValue(shader, L.lightPos,       lp,            SHADER_UNIFORM_VEC3);
        SetShaderValue(shader, L.lightColor,     lc,            SHADER_UNIFORM_VEC3);
        SetShaderValue(shader, L.lightIntensity, &lt.intensity, SHADER_UNIFORM_FLOAT);
        SetShaderValue(shader, L.lightRange,     &lt.range,     SHADER_UNIFORM_FLOAT);

        const std::vector<Demo::Box> occ = scene.occluders();
        float bmin[16 * 3] = {}, bmax[16 * 3] = {};
        const int boxCount = (int)std::min<size_t>(occ.size(), 16);
        for (int i = 0; i < boxCount; ++i) {
            bmin[i*3+0] = occ[i].mn.x; bmin[i*3+1] = occ[i].mn.y; bmin[i*3+2] = occ[i].mn.z;
            bmax[i*3+0] = occ[i].mx.x; bmax[i*3+1] = occ[i].mx.y; bmax[i*3+2] = occ[i].mx.z;
        }
        SetShaderValue(shader, L.boxCount, &boxCount, SHADER_UNIFORM_INT);
        SetShaderValueV(shader, L.boxMin, bmin, SHADER_UNIFORM_VEC3, boxCount);
        SetShaderValueV(shader, L.boxMax, bmax, SHADER_UNIFORM_VEC3, boxCount);
        SetShaderValue(shader, L.viewMode, &viewMode, SHADER_UNIFORM_INT);
        SetShaderValue(shader, L.exposure, &exposure, SHADER_UNIFORM_FLOAT);

        const SwagGI::AOSettings& ao = settings.ao;
        int   aoOn = ao.enabled ? 1 : 0, aoMB = ao.multiBounce ? 1 : 0;
        float screen[2] = {(float)SW, (float)SH_};
        SetShaderValue(shader, L.aoEnabled,     &aoOn,  SHADER_UNIFORM_INT);
        SetShaderValue(shader, L.aoMultiBounce, &aoMB,  SHADER_UNIFORM_INT);
        SetShaderValue(shader, L.screenSize,    screen, SHADER_UNIFORM_VEC2);

        // ---- GTAO: G-buffer -> raw AO -> blurred AO (skipped entirely when off) ----
        if (ao.enabled) {
            // 1) G-buffer: world normal + linear depth. Alpha carries data, so colour blending must be off.
            BeginTextureMode(gbuf);
            ClearBackground({128, 128, 255, 255});               // depth = max -> "no geometry"
            rlDisableColorBlend();
            BeginMode3D(camera);
            SetShaderValue(gbufShader, GetShaderLocation(gbufShader, "aoMaxDepth"), &ao.maxDepth, SHADER_UNIFORM_FLOAT);
            for (size_t i = 0; i < scene.boxes.size(); ++i) {
                if ((int)i == scene.rodIndex) continue;
                models[i].materials[0].shader = gbufShader;
                DrawModel(models[i], toRay(scene.boxes[i].center()), 1.f, WHITE);
                models[i].materials[0].shader = shader;
            }
            EndMode3D();
            rlEnableColorBlend();
            EndTextureMode();

            // 2) raw GTAO at AO resolution
            const float tanHalf = std::tan(camera.fovy * 0.5f * 3.14159265f / 180.f);
            const float aspect  = (float)SW / (float)SH_;
            const Matrix view   = GetCameraMatrix(camera);
            auto loc = [&](Shader& s, const char* n) { return GetShaderLocation(s, n); };
            SetShaderValueMatrix(aoShader, loc(aoShader, "matView"), view);
            SetShaderValue(aoShader, loc(aoShader, "scale"),             &aoScale,           SHADER_UNIFORM_INT);
            SetShaderValue(aoShader, loc(aoShader, "tanHalfFovY"),       &tanHalf,           SHADER_UNIFORM_FLOAT);
            SetShaderValue(aoShader, loc(aoShader, "aspect"),            &aspect,            SHADER_UNIFORM_FLOAT);
            SetShaderValue(aoShader, loc(aoShader, "aoRadius"),          &ao.radius,         SHADER_UNIFORM_FLOAT);
            SetShaderValue(aoShader, loc(aoShader, "aoFalloff"),         &ao.falloff,        SHADER_UNIFORM_FLOAT);
            SetShaderValue(aoShader, loc(aoShader, "aoSlices"),          &ao.slices,         SHADER_UNIFORM_INT);
            SetShaderValue(aoShader, loc(aoShader, "aoSteps"),           &ao.steps,          SHADER_UNIFORM_INT);
            SetShaderValue(aoShader, loc(aoShader, "aoStrength"),        &ao.strength,       SHADER_UNIFORM_FLOAT);
            SetShaderValue(aoShader, loc(aoShader, "aoPower"),           &ao.power,          SHADER_UNIFORM_FLOAT);
            SetShaderValue(aoShader, loc(aoShader, "aoMaxScreenRadius"), &ao.maxScreenRadius, SHADER_UNIFORM_FLOAT);
            SetShaderValue(aoShader, loc(aoShader, "aoMaxDepth"),        &ao.maxDepth,       SHADER_UNIFORM_FLOAT);
            BeginTextureMode(aoRaw);
            BeginShaderMode(aoShader);
            DrawTexturePro(gbuf.texture, {0, 0, (float)SW, -(float)SH_}, {0, 0, (float)(SW / aoScale), (float)(SH_ / aoScale)}, {0, 0}, 0.f, WHITE);
            EndShaderMode();
            EndTextureMode();

            // 3) depth + normal aware blur
            SetShaderValue(blurShader, loc(blurShader, "scale"),        &aoScale,         SHADER_UNIFORM_INT);
            SetShaderValue(blurShader, loc(blurShader, "aoBlurRadius"), &ao.blurRadius,   SHADER_UNIFORM_INT);
            SetShaderValue(blurShader, loc(blurShader, "aoMaxDepth"),   &ao.maxDepth,     SHADER_UNIFORM_FLOAT);
            BeginTextureMode(aoBlur);
            BeginShaderMode(blurShader);
            SetShaderValueTexture(blurShader, loc(blurShader, "texture1"), gbuf.texture);
            DrawTexturePro(aoRaw.texture, {0, 0, (float)(SW / aoScale), -(float)(SH_ / aoScale)}, {0, 0, (float)(SW / aoScale), (float)(SH_ / aoScale)}, {0, 0}, 0.f, WHITE);
            EndShaderMode();
            EndTextureMode();
        }

        // ---- draw ----
        BeginDrawing();
        ClearBackground(BLACK);
        BeginMode3D(camera);

        for (size_t i = 0; i < scene.boxes.size(); ++i) {
            const Demo::Box& b = scene.boxes[i];
            if ((int)i == scene.rodIndex) {
                Vec3 sz = b.size(), c = b.center();
                DrawCubeV(toRay(c), toRay(sz), {25, 25, 25, 255});
                continue;
            }
            float em[3] = {b.emissive.r * b.emissiveStr, b.emissive.g * b.emissiveStr, b.emissive.b * b.emissiveStr};
            SetShaderValue(shader, L.emissive, em, SHADER_UNIFORM_VEC3);
            DrawModel(models[i], toRay(b.center()), 1.f, WHITE);
        }

        if (probeDebug > 0) {
            const ClipMapLevel& lvl = grid.clipmap.levels[std::min<size_t>(probeDebug - 1, grid.clipmap.levels.size() - 1)];
            for (const SH::Probe& p : lvl.probes) {
                if (!p.valid) { DrawSphere(toRay(p.pos), lvl.spacing * 0.04f, {90, 20, 20, 255}); continue; }
                RGB e = SH::irradiance(p, {0.f, 1.f, 0.f}) * (INV_PI * 0.8f);   // upward-facing radiance, albedo 0.8
                DrawSphere(toRay(p.pos), lvl.spacing * 0.09f, toneColor(e, exposure));
            }
        }
        if (showClipmap) {
            const Color cols[4] = {YELLOW, SKYBLUE, ORANGE, PINK};
            for (size_t l = 0; l < grid.clipmap.levels.size(); ++l) {
                const ClipMapLevel& lvl = grid.clipmap.levels[l];
                Vec3 lo = lvl.cellToWorld(lvl.baseX, lvl.baseY, lvl.baseZ);
                Vec3 hi = lvl.cellToWorld(lvl.baseX + lvl.dimX - 1, lvl.baseY + lvl.dimY - 1, lvl.baseZ + lvl.dimZ - 1);
                Vec3 c  = (lo + hi) * 0.5f, sz = hi - lo;
                DrawCubeWiresV(toRay(c), toRay(sz), cols[l % 4]);
            }
        }
        EndMode3D();

        static const char* modeNames[4] = {"final", "GI only", "direct only", "AO buffer"};
        DrawText(TextFormat("%d FPS   view: %s   exposure %.2f   quality: %s   GTAO: %s%s", GetFPS(), modeNames[viewMode], exposure,
                            SwagGI::qualityName(settings.quality), settings.ao.enabled ? "on" : "off",
                            settings.ao.enabled && settings.ao.halfRes ? " (half res)" : ""), 12, 10, 20, RAYWHITE);
        DrawText(TextFormat("GI update %.2f ms   %d probes, %d cast rays, %.0f ns/ray   %d dirty", giMs, grid.stats.probes,
                            grid.stats.castRays, grid.stats.nsPerCast, grid.dirtyCount()), 12, 34, 20, RAYWHITE);
        if (toastTime > 0.f) { toastTime -= dt; DrawText(toast.c_str(), 12, 58, 20, YELLOW); }
        DrawText("WASD+mouse fly | IJKLUO light | 1-4 view | F1-F4 quality | G AO | F5/F9 save/load settings | P probes | C clipmap", 12, GetScreenHeight() - 28, 18, LIGHTGRAY);
        EndDrawing();
    }

    // Models/shaders/textures are released with the process; unloading models here
    // would free the shared atlas texture and shader once per model.
    CloseWindow();
    return 0;
}
