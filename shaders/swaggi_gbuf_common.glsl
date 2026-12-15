// Shared by the GTAO and blur passes: G-buffer decode (matches swaggi_gbuf.fs).
vec3 octDecode(vec2 f)
{
    f = f * 2.0 - 1.0;
    vec3 n = vec3(f.xy, 1.0 - abs(f.x) - abs(f.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

// Linear view depth in world units; 0 = background / invalid.
float gbufDepth(vec4 g)
{
    float z = (g.b * 255.0 * 256.0 + g.a * 255.0) / 65535.0 * aoMaxDepth;
    return (z > 1e-4 && z < aoMaxDepth * 0.9999) ? z : 0.0;
}
