#version 330
// SwagGI fragment shader for raylib.
//   final = emissive + albedo/pi * (direct irradiance + SwagGI indirect irradiance)
//
// The probe atlas is a plain RGBA32F 2D texture read with texelFetch (see
// swaggi/atlas.h for the layout) — raylib has no 3D textures, and a plain 2D
// fetch also works on GLES3 / WebGL2. The indirect lookup mirrors
// ProbeGrid::sampleIrradiance in swaggi/probe_grid.cpp; the direct light mirrors
// lightContrib in swaggi/light.cpp. Keep all three in sync.

in vec3 fragPos;
in vec3 fragNormal;
out vec4 finalColor;

// ---- raylib / per draw ----
uniform vec4 colDiffuse;      // albedo (material albedo colour)
uniform vec3 emissive;        // emitted radiance (colour * strength)

//#include "swaggi.glsl"   (replaced by the loader: uniforms + sampleIrradiance())
const float PI     = 3.14159265358979;
const float INV_PI = 0.31830988618;

// ---- direct light: one point OR directional light, hard shadows against the scene boxes ----
uniform int   lightType;          // 0 = directional (sun), 1 = point
uniform vec3  lightDir;           // directional: direction the light TRAVELS (normalised)
uniform vec3  lightPos;
uniform vec3  lightColor;
uniform float lightIntensity;
uniform float lightRange;
uniform int   boxCount;
uniform vec3  boxMin[16];
uniform vec3  boxMax[16];

uniform int   viewMode;           // 0 final, 1 GI only, 2 direct only, 3 AO buffer

// ---- GTAO (applied to the indirect term only) ----
uniform sampler2D aoTex;          // blurred AO in .r (may be half resolution)
uniform int   aoEnabled;
uniform int   aoMultiBounce;
uniform vec2  screenSize;

uniform float exposure;

// ---------------------------------------------------------------------------
// Direct light with analytic hard shadows (slab test against the scene boxes)
// ---------------------------------------------------------------------------
bool occluded(vec3 o, vec3 d, float len)
{
    vec3 inv = 1.0 / d;
    for (int i = 0; i < boxCount; ++i)
    {
        vec3  t0 = (boxMin[i] - o) * inv;
        vec3  t1 = (boxMax[i] - o) * inv;
        vec3  tn = min(t0, t1);
        vec3  tf = max(t0, t1);
        float tEnter = max(max(tn.x, tn.y), tn.z);
        float tExit  = min(min(tf.x, tf.y), tf.z);
        if (tExit >= max(tEnter, 0.0) && tEnter < len) return true;
    }
    return false;
}

vec3 directIrradiance(vec3 pos, vec3 n)
{
    vec3 o = pos + n * 0.002;

    if (lightType == 0)                       // directional: colour * intensity * N.L
    {
        vec3  L     = -lightDir;
        float ndotl = dot(n, L);
        if (ndotl <= 0.0 || occluded(o, L, 1000.0)) return vec3(0.0);
        return lightColor * (lightIntensity * ndotl);
    }

    vec3  delta = lightPos - pos;
    float dist  = length(delta);
    if (dist > lightRange) return vec3(0.0);

    vec3  L     = delta / (dist + 1e-6);
    float ndotl = dot(n, L);
    if (ndotl <= 0.0) return vec3(0.0);

    float atten = 1.0 / (dist * dist + 1e-4);
    atten *= clamp(1.0 - dist / lightRange, 0.0, 1.0);

    vec3  seg = lightPos - o;
    float len = length(seg);
    if (occluded(o, seg / len, len)) return vec3(0.0);

    return lightColor * (lightIntensity * ndotl * atten);
}

void main()
{
    vec3 n      = normalize(fragNormal);
    vec3 albedo = colDiffuse.rgb;

    vec3 direct = albedo * directIrradiance(fragPos, n) * INV_PI;
    vec3 gi     = albedo * sampleIrradiance(fragPos, n) * INV_PI;

    float ao = 1.0;
    if (aoEnabled != 0)
    {
        ao = texture(aoTex, gl_FragCoord.xy / screenSize).r;
        gi *= (aoMultiBounce != 0) ? swaggiMultiBounceAO(ao, albedo) : vec3(ao);
    }

    vec3 col;
    if (viewMode == 3)      col = vec3(ao);
    else if (viewMode == 1) col = gi;
    else if (viewMode == 2) col = emissive + direct;
    else                    col = emissive + direct + gi;

    if (viewMode == 3) { finalColor = vec4(vec3(ao), 1.0); return; }   // AO debug view, no tone map

    col = vec3(1.0) - exp(-col * exposure);   // simple filmic tone map
    col = pow(col, vec3(1.0 / 2.2));
    finalColor = vec4(col, 1.0);
}
