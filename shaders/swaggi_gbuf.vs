#version 330
// SwagGI G-buffer pass (for GTAO): world normal + linear view depth, packed into RGBA8.
in vec3 vertexPosition;
in vec3 vertexNormal;

uniform mat4 mvp;
uniform mat4 matModel;

out vec3  worldNormal;
out float viewDepth;     // distance along the view axis (= clip w for a perspective projection)

void main()
{
    worldNormal = mat3(matModel) * vertexNormal;   // boxes are translated, never scaled
    gl_Position = mvp * vec4(vertexPosition, 1.0);
    viewDepth   = gl_Position.w;
}
