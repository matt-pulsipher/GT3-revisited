#version 450
// One of our 8-bit pictures (render::wrap_texture: sRGB-encoded colour, as every target the game draws into holds it)
// drawn by SDL's 2D renderer onto an HDR output (GpuContext::hdr_output), which composes in linear light (scRGB, 1.0 =
// 80 nits). SDL decodes its own textures as it samples them (an sRGB texture format) but takes a texture it did not
// create as linear: this decodes ours and scales them to the display's SDR white, as SDL scales its own
// (SDL_SetGPURenderState: vertex colour at location 0, texture coordinates at 1, the picture at set 2 binding 0).

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_tex;

layout(set = 3, binding = 0) uniform SrgbPictureUniforms {
    vec4 scale; // x: SDR white in scRGB units (the renderer's SDR white point times its colour scale)
} u;

vec3 srgb_to_linear(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

void main() {
    vec4 t = texture(u_tex, v_uv);
    o_color = vec4(srgb_to_linear(t.rgb) * v_color.rgb * u.scale.x, t.a * v_color.a);
}
