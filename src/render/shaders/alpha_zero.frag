#version 450
// Writes constant 0 alpha (PipelineKey::alpha_zero: WetRoad's frame-alpha clear quad),
// with colour channels masked off by the pipeline's colour write mask.
layout(location = 0) out vec4 o_color;
void main() { o_color = vec4(0.0); }
