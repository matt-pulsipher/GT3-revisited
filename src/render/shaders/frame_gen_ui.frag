#version 450
// Where the interface is, for NVIDIA frame generation (render/frame_gen.h): the frame as drawn, wherever it differs
// from the same frame without the interface (View3D's picture alone), opaque; transparent elsewhere. Streamline then
// shows the interface as the game drew it instead of moving it between pictures. SDL's GPU renderer draws the frame
// with this as its fragment shader (SDL_GPURenderState: its vertex colour at location 0, its texture coordinates at 1,
// the frame in slot 0, the picture without the interface in slot 1). Sampled at the pixels' centres, one to one.

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 o_ui; // premultiplied: the colour times the alpha

layout(set = 2, binding = 0) uniform sampler2D u_frame;
layout(set = 2, binding = 1) uniform sampler2D u_scene;

void main() {
    vec3 f = texture(u_frame, v_uv).rgb;
    vec3 s = texture(u_scene, v_uv).rgb;
    float ui = any(greaterThan(abs(f - s), vec3(0.5 / 255.0))) ? 1.0 : 0.0;
    o_ui = vec4(f * ui, ui);
}
