// ===========================================================================
// swaggi.glsl - SwagGI probe-field sampling. Engine-agnostic GLSL 330 / ES 300.
//
// Usage: paste (or #include) this into your fragment shader, bind the atlas
// texture + set the uniforms below, then
//     vec3 E = sampleIrradiance(worldPos, worldNormal);          // irradiance
//     vec3 indirect = albedo * E * SWAGGI_INV_PI;                // diffuse radiance
// All uniforms must be set explicitly every frame (no initializers; web builds strip them). Names are prefixed
// `swaggi` / `SWAGGI_` so the file can be included next to any lighting code. Fragment-shader precision: the
// uniforms are declared highp, which GLSL ES 3.00 needs for an RGBA32F texelFetch.
// Mirrors ProbeGrid::sampleIrradiance in swaggi/probe_grid.cpp - keep in sync.
// ===========================================================================
// ---- SwagGI probe atlas ----
uniform highp sampler2D swaggiAtlas;
uniform highp int   swaggiLevelCount;
uniform highp ivec3 swaggiProbeDim;           // probes per axis (same for every level)
uniform highp float swaggiLevelSpacing[4];    // metres between probes, per level
uniform highp ivec3 swaggiLevelBase[4];       // lattice cell of each window's min corner
uniform highp float swaggiLatticeOffset;
uniform highp float swaggiLevelFade;          // blend band, in cells
uniform highp float swaggiNormalBias;         // fraction of a cell
uniform highp float swaggiVisMargin;          // visibility soft edge, fraction of a cell (<= 0 disables)


const float SWAGGI_PI     = 3.14159265358979;
const float SWAGGI_INV_PI = 0.31830988618;

// ---------------------------------------------------------------------------
// SH (L2) — must match swaggi/sh.h
// ---------------------------------------------------------------------------
const float SWAGGI_Y0 = 0.282095, SWAGGI_Y1 = 0.488603, SWAGGI_Y2 = 1.092548, SWAGGI_Y3 = 0.315392, SWAGGI_Y4 = 0.546274;

void swaggiShBasis(vec3 d, out float b[9])
{
    b[0] = SWAGGI_Y0;
    b[1] = SWAGGI_Y1 * d.y;
    b[2] = SWAGGI_Y1 * d.z;
    b[3] = SWAGGI_Y1 * d.x;
    b[4] = SWAGGI_Y2 * d.x * d.y;
    b[5] = SWAGGI_Y2 * d.y * d.z;
    b[6] = SWAGGI_Y3 * (3.0 * d.z * d.z - 1.0);
    b[7] = SWAGGI_Y2 * d.x * d.z;
    b[8] = SWAGGI_Y4 * (d.x * d.x - d.y * d.y);
}

// Lambertian convolution weights: l=0 -> pi, l=1 -> 2pi/3, l=2 -> pi/4
float swaggiShA(int i)
{
    return i == 0 ? SWAGGI_PI : (i < 4 ? 2.0 * SWAGGI_PI / 3.0 : SWAGGI_PI / 4.0);
}

// ---------------------------------------------------------------------------
// Atlas addressing
// ---------------------------------------------------------------------------
ivec2 swaggiAtlasTexel(int level, ivec3 slot, int coeff)
{
    return ivec2(slot.x * 13 + coeff,
                 level * swaggiProbeDim.y * swaggiProbeDim.z + slot.z * swaggiProbeDim.y + slot.y);
}

// Toroidal storage: lattice cell -> storage slot (safe for negative cells)
ivec3 swaggiWrapCell(ivec3 c)
{
    ivec3 q = ivec3(floor(vec3(c) / vec3(swaggiProbeDim)));
    return c - q * swaggiProbeDim;
}

// Continuous octahedral coordinates in cell units [0,4) (mirrors SH::swaggiOctUV)
vec2 swaggiOctUV(vec3 d)
{
    vec3 q = d / (abs(d.x) + abs(d.y) + abs(d.z) + 1e-12);
    vec2 o = q.xz;
    if (d.y < 0.0) o = (1.0 - abs(q.zx)) * vec2(q.x >= 0.0 ? 1.0 : -1.0, q.z >= 0.0 ? 1.0 : -1.0);
    return (o * 0.5 + 0.5) * 4.0;
}

float swaggiDistCell(int lv, ivec3 slot, ivec2 c)
{
    c = clamp(c, ivec2(0), ivec2(3));
    int cell = c.y * 4 + c.x;
    return texelFetch(swaggiAtlas, swaggiAtlasTexel(lv, slot, 9 + cell / 4), 0)[cell & 3];
}

// Bilinear free distance along v (mirrors SH::swaggiVisDistance)
float swaggiVisDistance(int lv, ivec3 slot, vec3 v)
{
    vec2  uv = swaggiOctUV(v) - 0.5;
    ivec2 c0 = ivec2(floor(uv));
    vec2  t  = uv - vec2(c0);
    float a  = mix(swaggiDistCell(lv, slot, c0),                swaggiDistCell(lv, slot, c0 + ivec2(1, 0)), t.x);
    float b  = mix(swaggiDistCell(lv, slot, c0 + ivec2(0, 1)),  swaggiDistCell(lv, slot, c0 + ivec2(1, 1)), t.x);
    return mix(a, b, t.y);
}

// ---------------------------------------------------------------------------
// One clipmap level: trilinear over 8 probes (invalid ones weigh 0, weights
// renormalised), blending SH coefficients first and evaluating SH once.
// ---------------------------------------------------------------------------
// returns (E, confidence): confidence = share of trilinear weight that survived visibility
vec4 swaggiSampleLevel(int lv, vec3 pos, vec3 n)
{
    float s   = swaggiLevelSpacing[lv];
    vec3  p   = pos + n * (swaggiNormalBias * s);
    vec3  lo  = vec3(swaggiLevelBase[lv]);
    vec3  hi  = lo + vec3(swaggiProbeDim) - 1.0;
    vec3  loc = clamp(p / s - swaggiLatticeOffset, lo, hi);
    vec3  f   = min(floor(loc), hi - 1.0);
    vec3  t   = loc - f;
    ivec3 i0  = ivec3(f);

    float b[9];
    swaggiShBasis(n, b);

    vec3  acc[9];
    for (int i = 0; i < 9; ++i) acc[i] = vec3(0.0);
    float wsum = 0.0, wgeo = 0.0, wvis = 0.0;

    for (int c = 0; c < 8; ++c)
    {
        ivec3 d    = ivec3(c & 1, (c >> 1) & 1, (c >> 2) & 1);
        vec3  w3   = mix(1.0 - t, t, vec3(d));
        float w    = w3.x * w3.y * w3.z;
        ivec3 slot = swaggiWrapCell(i0 + d);
        w *= texelFetch(swaggiAtlas, swaggiAtlasTexel(lv, slot, 0), 0).a;   // valid flag
        if (w <= 0.0) continue;
        wgeo += w;
        float vis = 1.0;
        if (swaggiVisMargin > 0.0)
        {
            // leak weighting: can this probe see the shaded point? (mirrors probe_grid.cpp)
            vec3  v   = p - (vec3(i0 + d) + swaggiLatticeOffset) * s;
            float md  = swaggiVisDistance(lv, slot, v);
            vis = clamp(1.0 - (length(v) - md) / max(swaggiVisMargin * s, 1e-3), 0.0, 1.0);
        }
        wvis += w * vis;
        w *= max(vis, 1e-3);
        wsum += w;
        for (int i = 0; i < 9; ++i)
            acc[i] += w * texelFetch(swaggiAtlas, swaggiAtlasTexel(lv, slot, i), 0).rgb;
    }
    float conf = wgeo > 1e-5 ? clamp((wvis / wgeo - 0.3) / 0.4, 0.0, 1.0) : 0.0;
    if (wsum < 1e-5) return vec4(0.0, 0.0, 0.0, conf);

    vec3 E = vec3(0.0);
    for (int i = 0; i < 9; ++i) E += swaggiShA(i) * b[i] * acc[i];
    return vec4(max(E / wsum, vec3(0.0)), conf);
}

// 0 outside the window, ramping to 1 over `swaggiLevelFade` cells in from its edge
float swaggiLevelWeight(int l, vec3 p)
{
    vec3 loc = p / swaggiLevelSpacing[l] - swaggiLatticeOffset;
    vec3 lo  = vec3(swaggiLevelBase[l]);
    vec3 hi  = lo + vec3(swaggiProbeDim) - 1.0;
    vec3 d   = min(loc - lo, hi - loc);
    return clamp(min(min(d.x, d.y), d.z) / max(swaggiLevelFade, 1e-3), 0.0, 1.0);
}

// Indirect irradiance E(n). Levels are blended coarsest -> finest; a coarse
// level that cannot see the point (low confidence) hands its share back to the
// next finer level. Mirrors ProbeGrid::sampleIrradiance.
vec3 swaggiIndirectIrradiance(vec3 pos, vec3 n)
{
    vec4 s = swaggiSampleLevel(swaggiLevelCount - 1, pos, n);
    vec3 r = s.rgb;
    float cPrev = s.a;
    for (int l = swaggiLevelCount - 2; l >= 0; --l)
    {
        vec4  sl = swaggiSampleLevel(l, pos, n);
        float w  = swaggiLevelWeight(l, pos);
        vec3  coarse = mix(sl.rgb, r, cPrev);
        r     = mix(coarse, sl.rgb, w);
        cPrev = sl.a;
    }
    return r;
}

// Public entry point: indirect irradiance (cosine-weighted, W/m^2-style) at a world position with surface normal n.
vec3 sampleIrradiance(vec3 pos, vec3 n)
{
    return swaggiIndirectIrradiance(pos, n);
}

// Multi-bounce ambient occlusion (Jimenez 2016); mirrors multiBounceAO in swaggi/gtao.h. Apply to the INDIRECT term only.
vec3 swaggiMultiBounceAO(float ao, vec3 albedo)
{
    vec3 a =  2.0404 * albedo - 0.3324;
    vec3 b = -4.7951 * albedo + 0.6417;
    vec3 c =  2.7552 * albedo + 0.6903;
    return max(vec3(ao), ((ao * a + b) * ao + c) * ao);
}
