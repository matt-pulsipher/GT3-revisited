// The ray tracing passes' rays on the GPU's ray tracing hardware (the RAY_QUERY builds of cinema_rt_*.comp, run when the
// device has ray queries: render/rt_hw.h). The scene is the same as the compute traversal's: one top-level acceleration
// structure holds the instances of RtScene's TLAS buffer, each with its index in tlas_insts as its custom index and a
// mask for the TLAS roots it belongs to (1: the full TLAS, root 0; 2: the cars' root; 4: the shadow casters' root; 8:
// the full TLAS's instances seen in reflections, kRtInstReflect); a triangle's index in blas_tris is its instance's
// blas_tri_offset plus its primitive index. Triangles are two-sided, as hit_tri's are; an instance that leaves out its
// glass (kRtInstHideGlass) has its triangles tested here (non-opaque), the others are opaque.
// Uniform slot 1: the top-level structure's device address and the roots of RtScene with their masks.

layout(set = 2, binding = 1) uniform RtQueryUBO {
    uvec4 tlas;  // xy: the top-level acceleration structure's device address (low, high)
    uvec4 roots; // x: car_tlas_root, y: shadow_tlas_root (as RtScene gives them), z: the shadow root's mask, w: the car root's
} rq_u;

// The mask of the instances under a root of RtScene's TLAS (another root: the full TLAS's).
uint rq_root_mask(uint root) {
    return root == rq_u.roots.x ? rq_u.roots.w : (root == rq_u.roots.y ? rq_u.roots.z : 1u);
}

// A candidate triangle (non-opaque instances only) is a hit unless it is glass its instance leaves out.
bool rq_candidate_hits(rayQueryEXT rq) {
    uint inst = rayQueryGetIntersectionInstanceCustomIndexEXT(rq, false);
    uvec4 meta = tlas_insts[inst].meta;
    if ((meta.z & kRtInstHideGlass) == 0u) return true;
    uint tri = meta.y + uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, false));
    return (blas_tris[tri].n12_aux.z & kRtTriGlass) == 0u;
}

// Any hit within [t_min, t_max] among the instances of `mask`; out_t: its distance (t_max without one).
bool rq_any(vec3 orig, vec3 dir, float t_min, float t_max, uint mask, out float out_t) {
    out_t = t_max;
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, accelerationStructureEXT(rq_u.tlas.xy), gl_RayFlagsTerminateOnFirstHitEXT, mask, orig, t_min,
                          dir, t_max);
    while (rayQueryProceedEXT(rq)) {
        if (rq_candidate_hits(rq)) rayQueryConfirmIntersectionEXT(rq);
    }
    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionNoneEXT) return false;
    out_t = rayQueryGetIntersectionTEXT(rq, true);
    return true;
}

#ifdef RQ_CLOSEST
// The nearest hit within [t_min, t_max] among the instances seen in reflections (HitInfo as the compute traversal's).
HitInfo rq_closest(vec3 orig, vec3 dir, float t_min, float t_max) {
    HitInfo best;
    best.hit = false;
    best.t = t_max;
    best.u = 0.0;
    best.v = 0.0;
    best.inst_idx = 0u;
    best.tri_idx = 0u;
    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, accelerationStructureEXT(rq_u.tlas.xy), gl_RayFlagsNoneEXT, 8u, orig, t_min, dir, t_max);
    while (rayQueryProceedEXT(rq)) {
        if (rq_candidate_hits(rq)) rayQueryConfirmIntersectionEXT(rq);
    }
    if (rayQueryGetIntersectionTypeEXT(rq, true) == gl_RayQueryCommittedIntersectionNoneEXT) return best;
    vec2 bary = rayQueryGetIntersectionBarycentricsEXT(rq, true);
    best.hit = true;
    best.t = rayQueryGetIntersectionTEXT(rq, true);
    best.u = bary.x;
    best.v = bary.y;
    best.inst_idx = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(rq, true));
    best.tri_idx = tlas_insts[best.inst_idx].meta.y + uint(rayQueryGetIntersectionPrimitiveIndexEXT(rq, true));
    return best;
}
#endif
