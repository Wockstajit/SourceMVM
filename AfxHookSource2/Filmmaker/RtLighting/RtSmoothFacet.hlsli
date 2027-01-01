// Shadow rays against smooth-shaded low-poly meshes.
//
// A pillar or arch is a few flat triangles shaded with rounded normals. Near the edge of the light the flat
// triangle already faces away while the shading still faces the light, so the shadow ray runs into the very
// surface it left and every triangle shows up as a dark step. RtIsOwnSmoothFacet recognises that hit, and the
// caller carries on past it: the shading normal alone then fades the light out, as it would on a real curve.
//
// Include after g_instances, g_bindlessVb, g_bindlessIb and g_frame are declared.

static const uint  kSmoothFacetMaxSkips = 4u;
static const float kSmoothFacetSkipEps  = 0.01;
static const float kSmoothFacetMaxReach = 64.0;   // Hammer units
static const float kSmoothFacetFlatCos  = 0.9995; // All corners within 1.8 degrees of the face: really flat
static const float kSmoothFacetCreaseCos = 0.77;  // A corner over 40 degrees off the face is a hard edge (box corners are 45+)

bool RtIsOwnSmoothFacet(uint instId, uint primIdx, float2 bary, float3x4 objToWorld,
                        float3 worldDir, float hitT, float3 shadeNormal) {
    if (hitT > kSmoothFacetMaxReach || instId >= g_frame.sceneCounts.x) return false;
    RayInstanceInfo inst = g_instances[instId];
    if (inst.vbSrvIdx == RT_INVALID_INDEX) return false;

    uint i0 = inst.vertexOffset + primIdx * 3u;
    uint i1 = i0 + 1u;
    uint i2 = i0 + 2u;
    if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
        StructuredBuffer<uint> ib = g_bindlessIb[NonUniformResourceIndex(inst.ibSrvIdx)];
        i0 = inst.vertexOffset + ib[primIdx * 3u + 0u];
        i1 = inst.vertexOffset + ib[primIdx * 3u + 1u];
        i2 = inst.vertexOffset + ib[primIdx * 3u + 2u];
    }
    StructuredBuffer<RayVertex> vb = g_bindlessVb[NonUniformResourceIndex(inst.vbSrvIdx)];
    RayVertex v0 = vb[i0];
    RayVertex v1 = vb[i1];
    RayVertex v2 = vb[i2];

    // The curved surface can only be in its own way over about the size of one triangle.
    float3 e1 = v1.pos - v0.pos;
    float3 e2 = v2.pos - v0.pos;
    float3 w1 = mul((float3x3)objToWorld, e1);
    float3 w2 = mul((float3x3)objToWorld, e2);
    float3 w3 = w2 - w1;
    float longestSq = max(dot(w1, w1), max(dot(w2, w2), dot(w3, w3)));
    if (hitT * hitT > 2.25 * longestSq) return false;

    float3 face = cross(e1, e2);
    float faceLenSq = dot(face, face);
    if (faceLenSq < 1e-12) return false;
    face *= rsqrt(faceLenSq);

    float3 n0 = RtUnpackOctNormal(v0.octNormal);
    float3 n1 = RtUnpackOctNormal(v1.octNormal);
    float3 n2 = RtUnpackOctNormal(v2.octNormal);
    float bend = min(abs(dot(n0, face)), min(abs(dot(n1, face)), abs(dot(n2, face))));
    if (bend > kSmoothFacetFlatCos || bend < kSmoothFacetCreaseCos) return false;

    // Meshes come in both windings, so the pixel's own normal says which way is out. The hit has to belong to the
    // same rounded patch and face the light; a side facing away is a real blocker.
    float3 smoothN = mul((float3x3)objToWorld, n0 * (1.0 - bary.x - bary.y) + n1 * bary.x + n2 * bary.y);
    float smoothLenSq = dot(smoothN, smoothN);
    if (smoothLenSq < 1e-10) return false;
    smoothN *= rsqrt(smoothLenSq);
    float same = dot(smoothN, shadeNormal);
    if (abs(same) < 0.5) return false;
    return dot(smoothN, worldDir) * sign(same) > 0.0;
}
