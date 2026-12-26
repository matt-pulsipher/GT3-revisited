void main() {
    gt_out = gt_input(gt_uv);
    // Leave the sky and other pixels with no depth write alone.
    if (!gt_has_depth || gt_depth_raw(gt_uv) == 0.0) return;
    float fog = smoothstep(fogStart, max(fogStart + 0.01, fogEnd), gt_depth(gt_uv));
    gt_out.rgb = mix(gt_out.rgb, vec3(0.75, 0.80, 0.85), fog * clamp(strength, 0.0, 1.0));
}
