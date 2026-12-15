#version 330
// Depth + normal aware blur of the raw GTAO. Mirrors blurAO in swaggi/gtao.cpp.
out vec4 finalColor;

uniform sampler2D texture0;      // raw AO (r)
uniform sampler2D texture1;      // G-buffer
uniform int   scale;
uniform int   aoBlurRadius;
uniform float aoMaxDepth;

//#include "swaggi_gbuf_common.glsl"

void main()
{
    ivec2 p     = ivec2(gl_FragCoord.xy);
    ivec2 asize = textureSize(texture0, 0);
    ivec2 gsize = textureSize(texture1, 0);

    ivec2 c  = clamp(p * scale + scale / 2, ivec2(0), gsize - 1);
    vec4  gc = texelFetch(texture1, c, 0);
    float zc = gbufDepth(gc);
    float raw = texelFetch(texture0, p, 0).r;
    if (zc <= 0.0) { finalColor = vec4(1.0); return; }
    if (aoBlurRadius <= 0) { finalColor = vec4(raw, raw, raw, 1.0); return; }
    vec3 nc = octDecode(gc.rg);

    float sum = 0.0, wsum = 0.0;
    for (int dy = -aoBlurRadius; dy <= aoBlurRadius; ++dy)
        for (int dx = -aoBlurRadius; dx <= aoBlurRadius; ++dx)
        {
            ivec2 q = p + ivec2(dx, dy);
            if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, asize))) continue;
            vec4  gs = texelFetch(texture1, clamp(q * scale + scale / 2, ivec2(0), gsize - 1), 0);
            float zs = gbufDepth(gs);
            if (zs <= 0.0) continue;
            float w = exp(-abs(zs - zc) / (0.02 * zc + 1e-4));
            w *= max(dot(nc, octDecode(gs.rg)), 0.0);
            sum += texelFetch(texture0, q, 0).r * w;
            wsum += w;
        }
    float ao = wsum > 1e-5 ? sum / wsum : raw;
    finalColor = vec4(ao, ao, ao, 1.0);
}
