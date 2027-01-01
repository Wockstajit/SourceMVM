// Lying snow and sand for the surfaces that rays hit (bounced light, reflections and glass).
//
// The surfaces the camera sees get the full snow look in the G-buffer (Environment SnowSurfacePS). A ray hit only
// needs its colour and roughness: covered where the surface faces up and nothing solid is above it.
//
// Include after RtLightingAbi.h.

static const float kGroundCoverSkyReach = 2048.0; // A roof higher than this does not keep snow off

float RtGroundCoverAt(RaytracingAccelerationStructure scene, float4 cover, uint instFlags, uint matFlags,
                      float3 pos, float3 normal) {
    if (cover.w <= 0.0 || (instFlags & (RT_INST_FLAG_DYNAMIC_ACTOR | RT_INST_FLAG_EMISSIVE_ONLY)) != 0u ||
        (matFlags & RT_MAT_FLAG_GLASS_STAINED) != 0u) return 0.0;
    float amount = saturate(cover.w) * smoothstep(0.45, 0.80, normal.z);
    if (amount <= 0.01) return 0.0;

    RayDesc up;
    up.Origin = pos + normal * 0.5;
    up.Direction = float3(0.0, 0.0, 1.0);
    up.TMin = 0.5;
    up.TMax = kGroundCoverSkyReach;
    // Leaves and fences let snow through, so only solid geometry counts.
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, RT_MASK_STATIC_OPAQUE, up);
    q.Proceed();
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : amount;
}
