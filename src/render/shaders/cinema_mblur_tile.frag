#version 450
// Motion blur's tile velocities: the largest velocity per 16x16-pixel tile, then the largest among its neighbors.
//   mode 0: across 8 half-res pixels of half_vel_ -> mblur_tile_h_ (tw x hh, RG16F)
//   mode 1: down 8 rows of mblur_tile_h_          -> mblur_tile_   (tw x th, RG16F)
//   mode 2: the 3x3 tiles around each tile        -> mblur_neigh_  (tw x th, RG16F)
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_vel;

layout(set = 2, binding = 0) uniform sampler2D u_in;

layout(set = 3, binding = 0) uniform MblurTileUBO {
    vec4 params;    // x: shutter scale, y: largest blur (UV), z: mode, w: largest blur on cars (UV)
    vec4 size_info; // x: src_w, y: src_h, z: dst_w, w: dst_h
} u;

vec2 decode_vel(ivec2 coord) {
    vec4 vm = texelFetch(u_in, coord, 0);
    vec2 v = vm.xy * u.params.x;
    bool is_car = (vm.w >= 0.65);
    if (is_car) {
        v *= 0.24;
        float vl = length(v);
        float cap = min(u.params.y, u.params.w);
        if (vl > cap) v *= (cap / vl);
    } else {
        float vl = length(v);
        if (vl > u.params.y) v *= (u.params.y / vl);
    }
    return v;
}

void main() {
    float mode = u.params.z;
    ivec2 src_sz = ivec2(int(u.size_info.x), int(u.size_info.y));
    ivec2 p = ivec2(gl_FragCoord.xy);

    vec2 best = vec2(0.0);
    float best_l2 = 0.0;

    if (mode < 0.5) {
        // Mode 0: 8 half-res pixels, a 16-pixel tile's width.
        int base_x = p.x * 8;
        int y = clamp(p.y, 0, src_sz.y - 1);
        for (int i = 0; i < 8; ++i) {
            int x = min(base_x + i, src_sz.x - 1);
            vec2 v = texelFetch(u_in, ivec2(x, y), 0).xy;
            float l2 = dot(v, v);
            if (l2 > best_l2) {
                best_l2 = l2;
                best = v;
            }
        }
    } else if (mode < 1.5) {
        // Mode 1: 8 rows (tw x hh -> tw x th).
        int x = clamp(p.x, 0, src_sz.x - 1);
        int base_y = p.y * 8;
        for (int j = 0; j < 8; ++j) {
            int y = min(base_y + j, src_sz.y - 1);
            vec2 v = texelFetch(u_in, ivec2(x, y), 0).xy;
            float l2 = dot(v, v);
            if (l2 > best_l2) {
                best_l2 = l2;
                best = v;
            }
        }
    } else {
        // Mode 2: the 3x3 tiles around this one.
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                ivec2 c = clamp(p + ivec2(dx, dy), ivec2(0), src_sz - ivec2(1));
                vec2 v = texelFetch(u_in, c, 0).xy;
                float l2 = dot(v, v);
                if (l2 > best_l2) {
                    best_l2 = l2;
                    best = v;
                }
            }
        }
    }

    o_vel = vec4(best, 0.0, 0.0);
}
