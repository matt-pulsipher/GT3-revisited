#version 450
// The game's own smoke, dust and spray over the lit picture. Lighting a surface
// through already blended smoke would paint its silhouette back onto the cloud.
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;

layout(set = 2, binding = 0) uniform sampler2D u_tex;
layout(set = 2, binding = 1) uniform sampler2D u_depth; // full-resolution auxiliary depth, reversed Z
layout(set = 3, binding = 0) uniform VeilUniforms {
    vec4 blend; // x: 1 for normal blending, 0 for additive spray
} u;

layout(location = 0) out vec4 o_color;

void main() {
    if (gl_FragCoord.z < texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r) discard;
    vec4 t = texture(u_tex, v_uv);
    // Unlit modulation as in model.frag, premultiplied for the two blend modes.
    vec3 rgb = floor(floor(t.rgb * 255.0 + 0.05) * v_color.rgb + 0.001) / 255.0;
    float a = t.a * v_color.a;
    o_color = vec4(rgb * a, a * u.blend.x);
}
