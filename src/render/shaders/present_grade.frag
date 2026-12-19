#version 450
// Fused post-grade pass drawn directly by SDL's 2D GPU renderer onto the swapchain
// (SDL_GPURenderState: vertex colour at location 0, texture coordinates at 1, scene
// texture at set 2 binding 0, optional 256x1 grade LUT at set 2 binding 1).
// Eliminates the intermediate full-resolution post render pass and target copy.

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_tex;
layout(set = 2, binding = 1) uniform sampler2D u_table;

layout(set = 3, binding = 0) uniform PresentGradeUniforms {
    vec4 grade;  // rgb: curve g, w: inv = (white - black == 0 ? 0 : 1 / (white - black))
    vec4 levels; // x: black, y: use_table (> 1.5), z/w: unused
    vec4 diag;   // precomputed floor(clamp(sp + m * w, 0, 255))
    vec4 off;    // precomputed floor(m * w)
} u;

vec3 grade_table(float i) {
    if (u.levels.y > 1.5) return floor(texelFetch(u_table, ivec2(int(i), 0), 0).rgb * 255.0 + 0.5);
    float t = (i / 255.0 - u.levels.x) * u.grade.w;
    if (i > 0.5) t = clamp(t, 0.0, 1.0);
    return floor(clamp(255.0 * (t * t + 2.0 * u.grade.rgb * t * (1.0 - t)), 0.0, 255.0));
}

void main() {
    vec3 c = texture(u_tex, v_uv).rgb;
    vec3 b = floor(clamp(c, 0.0, 1.0) * 255.0 + 0.5);
    vec3 lr = grade_table(b.r), lg = grade_table(b.g), lb = grade_table(b.b);
    vec3 r = floor(lr * vec3(u.diag.r, u.off.r, u.off.r) / 128.0);
    vec3 gg = floor(lg * vec3(u.off.g, u.diag.g, u.off.g) / 128.0);
    vec3 bb = floor(lb * vec3(u.off.b, u.off.b, u.diag.b) / 128.0);
    o_color = vec4(min(r + gg + bb, vec3(255.0)) / 255.0, v_color.a);
}
