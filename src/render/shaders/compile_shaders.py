#!/usr/bin/env python3
"""Regenerates src/render/shaders/generated/*.h from the GLSL sources.

Shaders are authored once in Vulkan GLSL (model.vert, model.frag) and
compiled offline (model.vert twice: model_clip_vert with CLIPPED defined):

    GLSL --glslangValidator--> SPIR-V --spirv-opt (-O less redundancy elimination)--> SPIR-V (Vulkan: Linux, Android, Windows)
    SPIR-V --spirv-cross-----> MSL      (Metal: macOS, iOS)
    SPIR-V --spirv-cross-----> GLSL ES 3.00 (OpenGL ES 3.0: render/gpu_gles.*)

The optional passes of render/cinema_pass.* (CINEMA below, compute shaders among them) get
SPIR-V and MSL only: they do not run on OpenGL ES.

The outputs are committed, so normal builds (CI, Android Gradle) need no
shader tools. Only run this after editing a shader:

    brew install glslang spirv-tools spirv-cross        # or the Vulkan SDK
    python3 src/render/shaders/compile_shaders.py

See docs/dev/RENDERING.md.
"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
OUT = HERE / "generated"
# (name, source, preprocessor definitions, extra ones for the GLSL ES build): model_clip_vert is
# model.vert for the corners of the triangles GT3 clips at the guard band (render/guard_band.h);
# model_frag_plain is model.frag for most of a race's pixels (PipelineKey::plain), model_frag_filter
# the same with the GS's filter (PipelineKey::gs_filter), model_frag_resample the depth of field's
# pictures (PipelineKey::resample), model_frag_fx with its rare sampling (PipelineKey::fx); the
# _copy shaders draw the modelled rims' turned copies (DrawItem::spin_turn; OpenGL ES 3.0 has no
# sample masks); model_frag_half draws into half of each pixel's samples (DrawItem::half_samples, the ghost car).
SHADERS = [("model_vert", "model.vert", [], []), ("model_clip_vert", "model.vert", ["CLIPPED"], []),
           ("model_vert_fast", "model.vert", ["FAST_VERT"], []),
           ("model_vert_depth", "model.vert", ["DEPTH_ONLY"], []),
           ("model_frag", "model.frag", [], []), ("model_frag_plain", "model.frag", ["PLAIN"], []),
           ("model_frag_opaque", "model.frag", ["PLAIN", "NO_DISCARD"], []),
           ("model_frag_fast", "model.frag", ["FAST"], []),
           ("model_frag_fast_opaque", "model.frag", ["FAST", "NO_DISCARD"], []),
           ("model_frag_fast_uvr", "model.frag", ["FAST", "FAST_UVR"], []),
           ("model_frag_fast_uvr_opaque", "model.frag", ["FAST", "FAST_UVR", "NO_DISCARD"], []),
           ("model_frag_post", "model.frag", ["POST"], []),
           ("model_frag_env", "model.frag", ["ENV_REFL"], []),
           ("model_frag_filter", "model.frag", ["PLAIN", "GS_FILTER"], []),
           ("model_frag_resample", "model.frag", ["RESAMPLE"], []),
           ("model_frag_fx", "model.frag", ["FX"], []),
           ("model_vert_copy", "model.vert", ["SPIN_COPIES"], []),
           ("model_frag_copy", "model.frag", ["SPIN_COPIES", "FX"], ["NO_SAMPLE_MASK"]),
           ("model_frag_half", "model.frag", ["HALF_SAMPLES", "FX"], ["NO_SAMPLE_MASK"]),
           ("no_color_frag", "no_color.frag", [], []),
           ("alpha_fill_frag", "alpha_fill.frag", [], []),
           ("alpha_zero_frag", "alpha_zero.frag", [], []),
           ("present_vert", "present.vert", [], []), ("present_frag", "present.frag", [], []),
           ("present_grade_frag", "present_grade.frag", [], []),
           ("srgb_picture_frag", "srgb_picture.frag", [], []),
           ("gamma_vert", "gamma.vert", [], []), ("gamma_frag", "gamma.frag", [], []),
           ("texture_check_frag", "texture_check.frag", [], [])]
# The optional lighting, post-processing and spray passes (render/cinema_pass.*): (name, source, definitions).
# Vulkan and Metal only (CinemaPass is off on OpenGL ES), so no GLSL ES; compute shaders among them.
CINEMA = [("cinema_quad_vert", "cinema_quad.vert", []),
          ("cinema_aux_vert", "cinema_aux.vert", []), ("cinema_aux_frag", "cinema_aux.frag", []),
          ("cinema_aux_opaque_frag", "cinema_aux.frag", ["AUX_OPAQUE"]),
          ("cinema_aux_glass_frag", "cinema_aux.frag", ["GBUF_SHIFT"]),
          # The scene's own pass writing the lighting passes' G-buffer (View3D::draw, PipelineKey::gbuf 2): model.vert's and
          # model.frag's GBUF builds of the variants the G-buffer's primitives are drawn with. Vulkan and Metal only.
          ("model_vert_gbuf", "model.vert", ["GBUF"]), ("model_vert_fast_gbuf", "model.vert", ["FAST_VERT", "GBUF"]),
          ("model_clip_vert_gbuf", "model.vert", ["CLIPPED", "GBUF"]),
          ("model_vert_copy_gbuf", "model.vert", ["SPIN_COPIES", "GBUF"]),
          ("model_frag_gbuf", "model.frag", ["GBUF"]), ("model_frag_plain_gbuf", "model.frag", ["PLAIN", "GBUF"]),
          ("model_frag_opaque_gbuf", "model.frag", ["PLAIN", "NO_DISCARD", "GBUF"]),
          ("model_frag_fast_gbuf", "model.frag", ["FAST", "GBUF"]),
          ("model_frag_fast_opaque_gbuf", "model.frag", ["FAST", "NO_DISCARD", "GBUF"]),
          ("model_frag_fast_uvr_gbuf", "model.frag", ["FAST", "FAST_UVR", "GBUF"]),
          ("model_frag_fast_uvr_opaque_gbuf", "model.frag", ["FAST", "FAST_UVR", "NO_DISCARD", "GBUF"]),
          ("model_frag_fx_gbuf", "model.frag", ["FX", "GBUF"]),
          ("model_frag_copy_gbuf", "model.frag", ["SPIN_COPIES", "FX", "GBUF"]),
          ("cinema_emissive_vert", "cinema_emissive.vert", []), ("cinema_emissive_frag", "cinema_emissive.frag", []),
          ("cinema_shadow_vert", "cinema_shadow.vert", []), ("cinema_shadow_frag", "cinema_shadow.frag", []),
          ("cinema_shadow_eval_frag", "cinema_shadow_eval.frag", []),
          ("cinema_lighting_frag", "cinema_lighting.frag", []),
          ("cinema_lighting_nort_frag", "cinema_lighting.frag", ["NO_RT"]), ("cinema_ssgi_frag", "cinema_ssgi.frag", []),
          ("cinema_gtao_frag", "cinema_gtao.frag", []), ("cinema_veil_frag", "cinema_veil.frag", []),
          ("cinema_bilateral_frag", "cinema_bilateral.frag", []),
          ("cinema_half_prep_frag", "cinema_half_prep.frag", []), ("cinema_half_hdr_frag", "cinema_half_hdr.frag", []),
          ("cinema_dof_frag", "cinema_dof.frag", []), ("cinema_mblur_tile_frag", "cinema_mblur_tile.frag", []),
          ("cinema_mblur_half_frag", "cinema_mblur.frag", []),
          ("cinema_mblur_comp_frag", "cinema_mblur_comp.frag", []), ("cinema_taa_frag", "cinema_taa.frag", []),
          ("cinema_dlss_mv_frag", "cinema_dlss_mv.frag", []), ("frame_gen_ui_frag", "frame_gen_ui.frag", []),
          ("cinema_taau_frag", "cinema_taau.frag", []),
          # Their half-precision builds for Arm GPUs (GpuContext::half_precision_passes), with the passes after the upscaler.
          ("cinema_taau_half_frag", "cinema_taau.frag", ["HALF"]), ("cinema_rcas_half_frag", "cinema_rcas.frag", ["HALF"]),
          ("cinema_bloom_down_half_frag", "cinema_bloom_down.frag", ["HALF"]),
          ("cinema_bloom_up_half_frag", "cinema_bloom_up.frag", ["HALF"]),
          ("cinema_mblur_half_half_frag", "cinema_mblur.frag", ["HALF"]),
          ("cinema_mblur_comp_half_frag", "cinema_mblur_comp.frag", ["HALF"]),
          ("cinema_rcas_frag", "cinema_rcas.frag", []),
          ("cinema_bloom_down_frag", "cinema_bloom_down.frag", []), ("cinema_bloom_up_frag", "cinema_bloom_up.frag", []),
          ("cinema_composite_frag", "cinema_composite.frag", []),
          ("cinema_spray_vert", "cinema_spray.vert", []), ("cinema_spray_frag", "cinema_spray.frag", []),
          ("cinema_spray_drop_frag", "cinema_spray_drop.frag", []),
          ("cinema_spray_comp_frag", "cinema_spray_comp.frag", []),
          ("cinema_autoexp_comp", "cinema_autoexp.comp", []), ("cinema_light_cull_comp", "cinema_light_cull.comp", []),
          ("cinema_fluid_advect_comp", "cinema_fluid_advect.comp", []),
          ("cinema_fluid_curl_comp", "cinema_fluid_curl.comp", []),
          ("cinema_fluid_vort_comp", "cinema_fluid_vort.comp", []),
          ("cinema_fluid_div_comp", "cinema_fluid_div.comp", []),
          ("cinema_fluid_jacobi_comp", "cinema_fluid_jacobi.comp", []),
          ("cinema_fluid_project_comp", "cinema_fluid_project.comp", []),
          ("cinema_part_spawn_comp", "cinema_part_spawn.comp", []),
          ("cinema_part_step_comp", "cinema_part_step.comp", []),
          ("cinema_rt_shadow_comp", "cinema_rt_shadow.comp", []),
          ("cinema_rt_reflect_comp", "cinema_rt_reflect.comp", []),
          ("cinema_rt_gi_comp", "cinema_rt_gi.comp", []),
          ("cinema_rt_temporal_comp", "cinema_rt_temporal.comp", [])]
# The ray tracing passes on the GPU's ray tracing hardware (render/rt_hw.h, GT3R_VULKAN_EXT builds on Vulkan devices with
# ray queries): RAY_QUERY builds of the compute passes, SPIR-V 1.5 for Vulkan 1.2 only (no MSL: Metal keeps the compute
# traversal).
RAY_QUERY = [("cinema_rt_shadow_rq_comp", "cinema_rt_shadow.comp", ["RAY_QUERY"]),
             ("cinema_rt_reflect_rq_comp", "cinema_rt_reflect.comp", ["RAY_QUERY"]),
             ("cinema_rt_gi_rq_comp", "cinema_rt_gi.comp", ["RAY_QUERY"])]


def run(*args):
    subprocess.run(args, check=True)


def c_bytes(data: bytes) -> str:
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    return "\n".join(lines)


def c_string(text: str) -> str:
    # Raw string literals have a length limit on MSVC (~16 KB per piece); split by line.
    out = []
    for line in text.splitlines():
        esc = line.replace("\\", "\\\\").replace('"', '\\"')
        out.append(f'    "{esc}\\n"')
    return "\n".join(out) if out else '    ""'


def metal_bindings(spv: str, stage: str) -> bytes:
    """The SPIR-V with its Binding decorations renumbered to SDL_GPU's Metal slots, for
    spirv-cross --msl-decoration-binding.

    SDL_GPU's SPIR-V layout puts each stage's resources in descriptor sets: a compute shader's
    sampled textures, read-only storage textures and read-only storage buffers in set 0, its
    read-write storage textures and buffers in set 1, its uniform buffers in set 2; a vertex
    shader's textures and storage in set 0 and uniform buffers in set 1; a fragment shader's in
    sets 2 and 3. Its Metal backend numbers [[texture]] as the sampled textures, then the read-only
    storage textures, then the read-write ones; [[sampler]] as the sampled textures; [[buffer]] as
    the uniform buffers, then the read-only storage buffers, then the read-write ones (SDL_gpu.h,
    SDL_CreateGPUShader and SDL_CreateGPUComputePipeline). Shaders with textures and uniform buffers
    alone keep their bindings.
    """
    refl = json.loads(subprocess.run(["spirv-cross", spv, "--reflect"], check=True, capture_output=True,
                                     text=True).stdout)
    if stage == "comp":
        res_set, rw_set, ubo_set = 0, 1, 2
    else:
        res_set, ubo_set = (0, 1) if stage == "vert" else (2, 3)
        rw_set = None

    def by_binding(kind, wanted_set):
        return sorted((r for r in refl.get(kind, []) if r["set"] == wanted_set), key=lambda r: r["binding"])

    textures = by_binding("textures", res_set) + by_binding("images", res_set)
    buffers = by_binding("ubos", ubo_set) + by_binding("ssbos", res_set)
    if rw_set is not None:
        textures += by_binding("images", rw_set)
        buffers += by_binding("ssbos", rw_set)
    remap = {}
    for slots in (textures, buffers):
        for slot, r in enumerate(slots):
            remap[(r["set"], r["binding"])] = slot
    every = sum((refl.get(k, []) for k in ("textures", "images", "ubos", "ssbos")), [])
    if len(remap) != len(every):
        raise SystemExit(f"{spv}: resources outside SDL_GPU's descriptor sets for a {stage} shader")

    data = bytearray(pathlib.Path(spv).read_bytes())
    words = memoryview(data).cast("I")
    sets, binding_at = {}, {}
    i = 5  # (after the header)
    while i < len(words):
        count, opcode = words[i] >> 16, words[i] & 0xFFFF
        if opcode == 71 and count >= 4:  # OpDecorate <id> DescriptorSet (34) / Binding (33) <n>
            if words[i + 2] == 34:
                sets[words[i + 1]] = words[i + 3]
            elif words[i + 2] == 33:
                binding_at[words[i + 1]] = i + 3
        i += max(count, 1)
    for var, at in binding_at.items():
        key = (sets.get(var, 0), words[at])
        if key in remap:
            words[at] = remap[key]
    words.release()
    return bytes(data)


def gles(spv: str, vertex: bool):
    """GLSL ES 3.00 for OpenGL ES 3.0, plus the uniform block and sampler names in slot order.

    Vertex shaders flip y and remap z from [0, w] to [-w, w], so render targets keep SDL_GPU's
    layout (top row first) and depth range; gpu_gles.cpp flips the front face to match.
    """
    args = ["spirv-cross", spv, "--es", "--version", "300"]
    if vertex:
        args += ["--flip-vert-y", "--fixup-clipspace"]
    src = subprocess.run(args, check=True, capture_output=True, text=True).stdout
    src = src.replace("precision mediump float;", "precision highp float;")
    refl = json.loads(subprocess.run(["spirv-cross", spv, "--reflect"], check=True, capture_output=True,
                                     text=True).stdout)
    blocks = sorted(refl.get("ubos", []), key=lambda u: u["binding"])
    samplers = sorted(refl.get("textures", []), key=lambda t: t["binding"])
    block_names = ",".join(refl["types"][u["type"]]["name"] for u in blocks)
    sampler_names = ",".join(t["name"] for t in samplers)
    return src, block_names, sampler_names


# spirv-opt -O's passes (SPIRV-Tools 2025.1, `spirv-opt -O --print-all`), less
# --redundancy-elimination (its steps 22 and 41): the code it leaves, an Adreno 650 driver
# (Galaxy Tab S7, Vulkan) compiled wrong, the normals in model.frag off across whole triangles of
# a car (its reflection in patches; an Adreno 750 is fine). Found by running the first n passes.
# Keep the list: going back to -O brings the pass back. (SPIRV-Tools 2026.4's -O has
# --scalar-replacement=0, no size limit, in place of =100; the same code for these shaders.)
OPT_PASSES = [
    "--wrap-opkill", "--eliminate-dead-branches", "--merge-return", "--inline-entry-points-exhaustive",
    "--eliminate-dead-functions", "--eliminate-dead-code-aggressive", "--private-to-local",
    "--eliminate-local-single-block", "--eliminate-local-single-store", "--eliminate-dead-code-aggressive",
    "--scalar-replacement=100", "--convert-local-access-chains", "--eliminate-local-single-block",
    "--eliminate-local-single-store", "--eliminate-dead-code-aggressive", "--ssa-rewrite",
    "--eliminate-dead-code-aggressive", "--ccp", "--eliminate-dead-code-aggressive", "--loop-unroll",
    "--eliminate-dead-branches", "--combine-access-chains", "--simplify-instructions",
    "--scalar-replacement=100", "--convert-local-access-chains", "--eliminate-local-single-block",
    "--eliminate-local-single-store", "--eliminate-dead-code-aggressive", "--ssa-rewrite",
    "--eliminate-dead-code-aggressive", "--vector-dce", "--eliminate-dead-inserts", "--eliminate-dead-branches",
    "--simplify-instructions", "--if-conversion", "--copy-propagate-arrays", "--reduce-load-size",
    "--eliminate-dead-code-aggressive", "--merge-blocks", "--eliminate-dead-branches", "--merge-blocks",
    "--simplify-instructions",
]


def main():
    OUT.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        jobs = [(name, src, defines, es_defines, True) for name, src, defines, es_defines in SHADERS]
        jobs += [(name, src, defines, [], False) for name, src, defines in CINEMA]
        jobs += [(name, src, defines, [], False) for name, src, defines in RAY_QUERY]
        ray_query = {name for name, _, _ in RAY_QUERY}
        for name, src, defines, es_defines, with_gles in jobs:
            spv = os.path.join(tmp, name + ".spv")
            flags = [f"-D{d}" for d in defines] + (["--glsl-version", "460", "--target-env", "vulkan1.2"] if name in ray_query else [])
            run("glslangValidator", "-V", "--quiet", *flags, str(HERE / src), "-o", spv)
            msl = ""
            if name not in ray_query:
                msl_spv = spv + ".msl"
                pathlib.Path(msl_spv).write_bytes(metal_bindings(spv, src.rsplit(".", 1)[1]))
                msl = subprocess.run(["spirv-cross", msl_spv, "--msl", "--msl-version", "20000", "--msl-decoration-binding"],
                                     check=True, capture_output=True, text=True).stdout
            # (Phone drivers do not make up for an unoptimised module: 28 -> 22 ms a frame on an
            # Adreno 619. The MSL and GLSL ES come from the plain module, as readable as before.)
            opt = spv + ".opt"
            run("spirv-opt", *OPT_PASSES, spv, "-o", opt)
            spirv = pathlib.Path(opt).read_bytes()
            es_spv = spv
            if es_defines:
                es_spv = os.path.join(tmp, name + "_es.spv")
                run("glslangValidator", "-V", "--quiet", *flags, *[f"-D{d}" for d in es_defines], str(HERE / src),
                    "-o", es_spv)
            # (By the source's stage: names like model_vert_copy do not end in _vert.)
            es, es_blocks, es_samplers = gles(es_spv, src.endswith(".vert")) if with_gles else ("", "", "")
            built = src + (" with " + ", ".join(defines) if defines else "")
            header = f"""// Generated by src/render/shaders/compile_shaders.py from {built}. Do not edit.
#pragma once

#include <cstddef>

namespace gt3r::render::shaders {{

alignas(4) inline constexpr unsigned char {name}_spv[] = {{
{c_bytes(spirv)}
}};

// MSL entry point is "main0" (spirv-cross renames main).
inline constexpr char {name}_msl[] =
{c_string(msl)};

// GLSL ES 3.00 (OpenGL ES 3.0: render/gpu_gles.*), with its uniform block and sampler names in slot order.
inline constexpr char {name}_gles[] =
{c_string(es)};
inline constexpr char {name}_gles_blocks[] = "{es_blocks}";
inline constexpr char {name}_gles_samplers[] = "{es_samplers}";

}} // namespace gt3r::render::shaders
"""
            (OUT / f"{name}.h").write_text(header)
            print(f"{name}: {len(spirv)} bytes SPIR-V, {len(msl)} bytes MSL, {len(es)} bytes GLSL ES")


if __name__ == "__main__":
    sys.exit(main())
