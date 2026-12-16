#version 450
// The motion NVIDIA DLSS reads (render/dlss.h): aux_vm_'s, and where nothing was drawn (the sky, which aux_vm_ leaves at
// zero) the camera's own, as cinema_taa.frag works it out. Without it, DLSS would hold the sky still while the camera
// turns.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec2 o_motion; // this frame's position minus the last one's, in UV, without the jitter

layout(set = 2, binding = 0) uniform sampler2D u_vm;    // aux_vm_: xy the motion in UV, without the jitter
layout(set = 2, binding = 1) uniform sampler2D u_depth; // reversed-Z depth

layout(set = 3, binding = 0) uniform DlssMotionUniforms {
    mat4 reproject; // this frame's clip space -> the last one's (both without the jitter)
    vec4 params;    // xy: the jitter (UV)
} u;

void main() {
    ivec2 px = ivec2(gl_FragCoord.xy);
    if (texelFetch(u_depth, px, 0).r > 1e-7) {
        o_motion = texelFetch(u_vm, px, 0).xy;
        return;
    }
    vec2 uv = v_uv - u.params.xy;
    vec4 was = u.reproject * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o_motion = was.w > 1e-5 ? uv - vec2(was.x / was.w * 0.5 + 0.5, 0.5 - was.y / was.w * 0.5) : vec2(0.0);
}
