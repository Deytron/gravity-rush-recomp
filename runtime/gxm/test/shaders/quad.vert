#version 450
// Test vertex shader written against SHADER_ABI.md
layout(location = 0) in vec3 aPos;      // GXP attribute rank 0
layout(location = 1) in vec2 aUV;       // GXP attribute rank 1
layout(location = 3) out vec4 vUV;      // TEXCOORD0 = location 3
layout(std430, set = 0, binding = 0) readonly buffer GxmRing { uvec4 ring[]; };
layout(push_constant) uniform GxmPC { uint ub_base[16]; vec4 fb; vec4 zv; } pc;
void main() {
    // default uniform buffer (slot 7): vec4 {scaleX, scaleY, offX, offY}
    vec4 u = uintBitsToFloat(ring[pc.ub_base[7]]);
    vec4 p = vec4(aPos.xy * u.xy + u.zw, aPos.z, 1.0);
    p.z = (pc.zv.x + pc.zv.y * (p.z / p.w)) * p.w;      // GXM viewport depth transform
    gl_Position = p;
    vUV = vec4(aUV, 0.0, 0.0);
}
