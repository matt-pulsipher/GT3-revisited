// First pass: the bright parts of the picture, blurred across.
vec3 bright(vec2 uv) {
    vec3 c = gt_input(uv).rgb;
    return max(c - threshold, 0.0) / max(1.0 - threshold, 1e-3);
}

void main() {
    float step = radius * (gt_resolution.y / 1080.0) / 4.0 * gt_texel_size.x;
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (int i = -4; i <= 4; ++i) {
        float w = exp(-float(i * i) / 8.0);
        sum += bright(gt_uv + vec2(float(i) * step, 0.0)) * w;
        total += w;
    }
    gt_out = vec4(sum / total, 1.0);
}
