#version 330
// GTAO pass. Mirrors swaggi/gtao.cpp (gtaoPixel) - keep in sync.
// View space here: x right, y up, z FORWARD (positive distance). The raw pass output is
// noisy; swaggi_ao_blur.fs cleans it up. With scale = 2 the AO target is half resolution:
// each AO pixel works on the G-buffer texel at its centre.
out vec4 finalColor;

uniform sampler2D texture0;      // G-buffer
uniform mat4  matView;           // camera view matrix (world -> OpenGL view space, looking down -z)
uniform int   scale;             // 1 or 2
uniform float tanHalfFovY;
uniform float aspect;
uniform float aoRadius;
uniform float aoFalloff;
uniform int   aoSlices;
uniform int   aoSteps;
uniform float aoStrength;
uniform float aoPower;
uniform float aoMaxScreenRadius;
uniform float aoMaxDepth;

const float PI = 3.14159265358979323846;
const float HALF_PI = 1.57079632679489661923;

//#include "swaggi_gbuf_common.glsl"

ivec2 gsize;

vec3 viewPos(ivec2 p, float z)
{
    vec2 ndc = (vec2(p) + 0.5) / vec2(gsize) * 2.0 - 1.0;
    return vec3(ndc.x * tanHalfFovY * aspect * z, ndc.y * tanHalfFovY * z, z);
}

float ign(vec2 p)
{
    float t = 0.06711056 * p.x + 0.00583715 * p.y;
    t = 52.9829189 * fract(t);
    return fract(t);
}

void main()
{
    gsize = textureSize(texture0, 0);
    ivec2 c = clamp(ivec2(gl_FragCoord.xy) * scale + scale / 2, ivec2(0), gsize - 1);

    vec4  g = texelFetch(texture0, c, 0);
    float z = gbufDepth(g);
    if (z <= 0.0) { finalColor = vec4(1.0); return; }

    vec3 nw = octDecode(g.rg);
    vec3 nv = mat3(matView) * nw;  nv.z = -nv.z;            // GL view space (-z forward) -> ours (+z forward)

    vec3 P = viewPos(c, z);
    vec3 N = nv;
    vec3 V = normalize(-P);

    float radiusPx = aoRadius * (float(gsize.y) * 0.5) / (tanHalfFovY * z);
    radiusPx = min(radiusPx, aoMaxScreenRadius);
    if (radiusPx < 1.5) { finalColor = vec4(1.0); return; }

    float falloffRange = max(aoFalloff * aoRadius, 1e-4);
    float falloffFrom  = aoRadius - falloffRange;
    float falloffMul   = -1.0 / falloffRange;
    float falloffAdd   = falloffFrom / falloffRange + 1.0;

    // C++ uses image rows counted from the top; texel rows here count from the bottom. The noise
    // is only a decorrelation pattern, so the flip does not matter.
    float noiseSlice = ign(vec2(c));
    float noiseStep  = ign(vec2(c) + 5.588238);

    float visibility = 0.0;
    for (int slice = 0; slice < aoSlices; ++slice)
    {
        float phi = (float(slice) + noiseSlice) / float(aoSlices) * PI;
        float cp = cos(phi), sp = sin(phi);
        vec2  omega = vec2(cp, sp);                  // texel space has y up, like view space
        vec3  dir3  = vec3(cp, sp, 0.0);

        vec3  ortho    = dir3 - V * dot(dir3, V);
        vec3  axis     = normalize(cross(dir3, V));
        vec3  projN    = N - axis * dot(N, axis);
        float projNLen = length(projN);
        if (projNLen < 1e-5) continue;

        float signN = dot(ortho, projN) >= 0.0 ? 1.0 : -1.0;
        float cosN  = clamp(dot(projN, V) / projNLen, 0.0, 1.0);
        float n     = signN * acos(cosN);

        float low0 = cos(n + HALF_PI), low1 = cos(n - HALF_PI);
        float hc0 = low0, hc1 = low1;

        for (int stepIdx = 0; stepIdx < aoSteps; ++stepIdx)
        {
            float t = (float(stepIdx) + noiseStep) / float(aoSteps);
            t *= t;
            float off = max(t * radiusPx, float(stepIdx + 1) * 0.5 + 0.5);
            ivec2 o = ivec2(round(omega * off));

            for (int side = 0; side < 2; ++side)
            {
                ivec2 sp2 = side == 0 ? c + o : c - o;
                if (any(lessThan(sp2, ivec2(0))) || any(greaterThanEqual(sp2, gsize))) continue;
                float sz = gbufDepth(texelFetch(texture0, sp2, 0));
                if (sz <= 0.0) continue;

                vec3  d    = viewPos(sp2, sz) - P;
                float dist = length(d);
                if (dist < 1e-5) continue;
                float shc = dot(d, V) / dist;
                float w   = clamp(dist * falloffMul + falloffAdd, 0.0, 1.0);
                float low = side == 0 ? low0 : low1;
                shc = mix(low, shc, w);
                if (side == 0) hc0 = max(hc0, shc); else hc1 = max(hc1, shc);
            }
        }

        float h0 = -acos(clamp(hc1, -1.0, 1.0));
        float h1 =  acos(clamp(hc0, -1.0, 1.0));
        h0 = n + clamp(h0 - n, -HALF_PI, HALF_PI);
        h1 = n + clamp(h1 - n, -HALF_PI, HALF_PI);

        float iarc0 = (cosN + 2.0 * h0 * sin(n) - cos(2.0 * h0 - n)) * 0.25;
        float iarc1 = (cosN + 2.0 * h1 * sin(n) - cos(2.0 * h1 - n)) * 0.25;
        visibility += projNLen * (iarc0 + iarc1);
    }
    visibility /= float(aoSlices);
    visibility = pow(max(visibility, 0.0), aoPower);
    visibility = clamp(visibility, 0.03, 1.0);
    float ao = mix(1.0, visibility, aoStrength);
    finalColor = vec4(ao, ao, ao, 1.0);
}
