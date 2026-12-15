#version 330
// G-buffer packing (RGBA8, no float render targets needed - works on WebGL2 too):
//   rg = octahedral world normal (8 bit each)    ba = linear view depth / aoMaxDepth as 16 bit (b = high byte, a = low byte)
// Draw with colour blending DISABLED (rlDisableColorBlend), alpha carries data.
in vec3  worldNormal;
in float viewDepth;
uniform float aoMaxDepth;
out vec4 finalColor;

vec2 octEncode(vec3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    vec2 e = n.xy;
    if (n.z < 0.0) e = (1.0 - abs(e.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return e * 0.5 + 0.5;
}

void main()
{
    float d  = clamp(viewDepth / aoMaxDepth, 0.0, 1.0) * 65535.0;
    float hi = floor(d / 256.0);
    float lo = floor(d - hi * 256.0 + 0.5);
    if (lo > 255.0) { lo = 0.0; hi = min(hi + 1.0, 255.0); }
    finalColor = vec4(octEncode(normalize(worldNormal)), hi / 255.0, lo / 255.0);
}
