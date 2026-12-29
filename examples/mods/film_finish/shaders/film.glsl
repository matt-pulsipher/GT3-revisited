// The grade uses its option index.
void main() {
    vec3 original = gt_input(gt_uv).rgb;
    vec3 c = original;
    int grade = int(filmGrade);
    if (grade == 1) c *= vec3(1.08, 1.01, 0.91);
    if (grade == 2) c *= vec3(0.92, 1.02, 1.09);
    if (grade == 3) c = vec3(dot(c, vec3(0.2126, 0.7152, 0.0722)));
    if (filmContrast > 0.5) c = (c - 0.5) * 1.2 + 0.5;
    if (filmVignette > 0.5) c *= 1.0 - 0.26 * smoothstep(0.32, 0.72, length(gt_uv - 0.5));
    gt_out = vec4(mix(original, clamp(c, 0.0, 1.0), filmMix), 1.0);
}
