#version 450
// The check of a block-compressed texture format (GpuContext::check_block_format), drawn with
// gamma.vert: a column of 64 x 64 tiles, one per mip level of a square picture from the full size
// down, each pixel one texel's middle. Levels over 64 a side are covered evenly, with every
// place in a 4 x 4 block; smaller ones repeat. render/block_compress.cpp check_texel is the same.
// SDL_GPU binding rules: sampled textures in set 2, uniform buffers in set 3.

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_picture;

layout(set = 3, binding = 0) uniform CheckUniforms {
    vec4 check; // x = mip levels, y = the picture's side
};

void main() {
    vec2 p = floor(v_uv * vec2(64.0, 64.0 * check.x));
    float level = floor((p.y + 0.5) / 64.0);
    p.y -= level * 64.0;
    float side = check.y;
    for (int i = 0; i < int(level + 0.5); ++i) side *= 0.5;
    float stride = max(side / 64.0, 1.0);
    vec2 texel = side > 64.0 ? p * stride + mod(p, stride) : mod(p, side);
    o_color = textureLod(u_picture, (texel + 0.5) / side, level) * v_color;
}
