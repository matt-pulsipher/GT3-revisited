#version 450
// Writes alpha 1 with colour masked off (PipelineKey::alpha_fill): a full-screen quad through
// model.frag costs a phone GPU nearly a millisecond.
layout(location = 0) out vec4 o_color;
void main() { o_color = vec4(0.0, 0.0, 0.0, 1.0); }
