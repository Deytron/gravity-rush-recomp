#version 450
// Programmable blending test: reads the destination colour through a subpass input (ABI: set 1, binding 32)
layout(location = 3) in vec4 vUV;
layout(location = 0) out vec4 outColor;
layout(std430, set = 0, binding = 0) readonly buffer GxmRing { uvec4 ring[]; };
layout(push_constant) uniform GxmPC { uint ub_base[16]; vec4 fb; vec4 zv; } pc;
layout(set = 1, binding = 0) uniform sampler2D tex0;
layout(input_attachment_index = 0, set = 1, binding = 32) uniform subpassInput fb_in;
void main() {
    vec4 tint = uintBitsToFloat(ring[pc.ub_base[8 + 7]]);
    outColor = 0.5 * subpassLoad(fb_in) + 0.5 * texture(tex0, vUV.xy) * tint;
}
