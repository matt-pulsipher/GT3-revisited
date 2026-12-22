// Second pass: the first pass's picture blurred down, added over the view's own picture.
void main() {
    float step = radius * (gt_resolution.y / 1080.0) / 4.0 * gt_texel_size.y;
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (int i = -4; i <= 4; ++i) {
        float w = exp(-float(i * i) / 8.0);
        sum += gt_input(gt_uv + vec2(0.0, float(i) * step)).rgb * w;
        total += w;
    }
    vec3 c = gt_scene(gt_uv).rgb + strength * sum / total;
    gt_out = vec4(min(c, 1.0), 1.0);
}
