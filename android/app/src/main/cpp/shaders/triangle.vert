#version 450

layout(push_constant) uniform Push {
    float angle;
    float aspect;
    float time;
} pc;

layout(location = 0) out vec3 vColor;

void main() {
    const vec2 pos[3] = vec2[3](
        vec2( 0.0,  -0.55),
        vec2( 0.48,  0.38),
        vec2(-0.48,  0.38)
    );
    const vec3 col[3] = vec3[3](
        vec3(0.20, 0.85, 1.00), // Gravity cyan
        vec3(1.00, 0.72, 0.18), // Kat gold
        vec3(0.85, 0.25, 0.75)  // Gravity shift magenta
    );

    vec2 p = pos[gl_VertexIndex];
    float c = cos(pc.angle);
    float s = sin(pc.angle);
    vec2 rot = vec2(p.x * c - p.y * s, p.x * s + p.y * c);
    rot.x /= max(pc.aspect, 0.1);

    gl_Position = vec4(rot, 0.0, 1.0);
    vColor = col[gl_VertexIndex];
}
