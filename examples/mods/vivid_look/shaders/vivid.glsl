// One pass: saturation and contrast around mid grey, then a vignette darkening the corners.
void main() {
    vec3 c = gt_input(gt_uv).rgb;
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = mix(vec3(luma), c, saturation);
    c = (c - 0.5) * contrast + 0.5;
    // Distance from the centre with the picture's aspect, so the vignette is round.
    vec2 d = (gt_uv - 0.5) * vec2(gt_resolution.x / gt_resolution.y, 1.0);
    c *= 1.0 - vignette * smoothstep(0.35, 1.0, length(d));
    gt_out = vec4(clamp(c, 0.0, 1.0), 1.0);
}
