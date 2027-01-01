// ============================================================================
// RtRestirDi.hlsl — Clustered Light Grids, ReSTIR DI & Unified Direct BRDF
// Target: SM 6.5 (-T cs_6_5 -O3, zero -enable-16bit-types)
//
// Entry Points:
//   1. ClearLightGrids         — Zeroes screen cluster, world light grid & VM nearby counts
//   2. BinLightsToGrids        — Bins UnifiedLight[] into screen clusters + world grid + VM list
//   3. RestirDiInitial         — Half-res (default) / full-res RIS (M=8) + initial visibility ray
//   4. RestirDiTemporalSpatial — MV temporal reuse (stable ID remap) + 4-tap Pairwise MIS spatial
//   5. RestirDiFinalShade      — Full-res final validation ray (or offline stratified area MIS) +
//                                unified multi-scattering GGX + dual-lobe wet clearcoat + foliage SSS
// ============================================================================

#include "RtLightingAbi.h"

static const float RT_PI       = 3.14159265358979323846;
static const float RT_INV_PI   = 0.31830988618379067154;
static const float RT_TWO_PI   = 6.28318530717958647692;
static const float RT_FP16_MAX = 65504.0;

// Grid capacity constants (total VRAM <= 3.0 MiB @ 1440p)
static const uint RT_SCREEN_TILE_SIZE     = 64u;
static const uint RT_SCREEN_Z_SLICES      = 32u;
static const uint RT_CLUSTER_MAX_LIGHTS   = 31u;  // +1 count = 32 uints/cell (prevents InterlockedAdd overflow drops in dense interiors)
static const uint RT_CLUSTER_STRIDE_U32   = 32u;

static const uint RT_WORLD_GRID_X         = 32u;
static const uint RT_WORLD_GRID_Y         = 32u;
static const uint RT_WORLD_GRID_Z         = 16u;
static const uint RT_WORLD_CELL_MAX       = 15u;  // +1 count = 16 uints/cell
static const uint RT_WORLD_CELL_STRIDE    = 16u;
static const uint RT_VM_NEARBY_MAX        = 63u;  // +1 count = 64 uints
static const float RT_VM_LIGHT_REACH      = 96.0; // Matches RelightClusterMath.h::FirstPersonLightReach

// DI control flags (RestirDiConstants::diConfig.w)
static const uint RT_DI_FLAG_HALF_RES         = 1u << 0;
static const uint RT_DI_FLAG_PARTICLE_FX      = 1u << 1;
static const uint RT_DI_FLAG_STAINED_GLASS    = 1u << 2;
static const uint RT_DI_FLAG_NRD_OCT_NORMAL   = 1u << 3;
static const uint RT_DI_FLAG_ENABLE_TEMPORAL  = 1u << 4;
static const uint RT_DI_FLAG_ENABLE_SPATIAL   = 1u << 5;
static const uint RT_DI_FLAG_OFFLINE_STRAT    = 1u << 6;
static const uint RT_DI_FLAG_ADDITIVE_TO_SUN  = 1u << 7;
static const uint RT_DI_FLAG_PREVIEW          = 1u << 8;

// 16 B auxiliary per-light metadata (keeps locked 64 B UnifiedLight untouched!)
struct LightAuxData {
    float housingClearance; // AuthoredShadowNearClip / FixtureShadowClearance (Hammer units)
    float softX;            // Rect/barn horizontal feather (0..1)
    float softY;            // Rect/barn vertical feather (0..1)
    uint  stableHash16_pad; // low16 = stable light ID hash for temporal remap, high16 = flags
};

// 24 B compact ReSTIR DI reservoir (2x ping-pong half-res = 23.73 MiB @ 1080p, 42.19 MiB @ 1440p)
struct DiReservoir {
    uint  lightIdAndHash;   // low16 = lightIdx (0xFFFF = none), high16 = stableHash16
    uint  sampleUvPacked;   // low16 = unorm16 u, high16 = unorm16 v
    float weightSum;        // W (unbiased contribution weight after Finalize)
    float targetPdf;        // p_hat(y)
    uint  mAndFlags;        // low16 = M, bit16 = isViewmodel, bits[24..31] = age
    float sampleDist;       // distance to light sample
};

cbuffer RestirDiConstants : register(b0, space0) {
    RtLightingFrameParams g_frame;
    // x = diWidth, y = diHeight, z = screenTilesX, w = screenTilesY
    uint4  g_gridDims;
    // xyz = worldGridOrigin (snapped to cellSize), w = worldCellSize (128 HU)
    float4 g_worldGridOriginAndSize;
    // x = zNear, y = zFar, z = logZScale = RT_SCREEN_Z_SLICES / log2(zFar / zNear), w = biasScale
    float4 g_depthSliceParams;
    // x = initialCandidates (8), y = spatialNeighbors (4), z = spatialRadiusPx (16), w = asfloat(RT_DI_FLAG_*)
    float4 g_diConfig;
    // x = unused, y = backlitSssStrength (1.0), z = maxTemporalM (20), w = offlineHeroLights (4)
    float4 g_diQuality;
    // x = interactiveHeroLights (Perf=1, Balanced=2, High=4), y = lampSoftnessScale (0..5), z = 1.0, w = 0.0
    float4 g_diTuning;
};

// Space 0: SRVs
RaytracingAccelerationStructure     g_scene           : register(t0, space0);
Texture2D<float>                    g_depth           : register(t1, space0);
Texture2D<float4>                   g_normalRoughness : register(t2, space0);
Texture2D<uint>                     g_matMetaNg       : register(t3, space0);
Texture2D<float4>                   g_diffuseAO        : register(t4, space0);
Texture2D<float4>                   g_specF0Metal      : register(t5, space0);
Texture2D<float4>                   g_coatNormalWeight : register(t6, space0); // xyz=signed world coatNormal, w=coatWeight (RtMaterialOverride u3)
Texture2D<float4>                   g_coatRoughF0Aniso : register(t7, space0); // x=coatRough, y=coatF0, z=modAniso, w=puddleMask (RtMaterialOverride u4)
Texture2D<float4>                   g_sssParams        : register(t8, space0);
Texture2D<float4>                   g_motionVectors    : register(t9, space0); // xy = screen UV delta (prev - curr), z = viewZ delta
Texture2D<float>                    g_prevDepth        : register(t10, space0);
Texture2D<uint>                     g_prevMatMetaNg    : register(t11, space0);
StructuredBuffer<RayInstanceInfo>   g_instances        : register(t12, space0);
StructuredBuffer<RayMaterial>       g_materials        : register(t13, space0);
StructuredBuffer<UnifiedLight>      g_lights           : register(t14, space0);
StructuredBuffer<LightAuxData>      g_lightAux         : register(t15, space0);
StructuredBuffer<uint>              g_prevToCurrLight  : register(t16, space0);
StructuredBuffer<uint>              g_screenClusters   : register(t17, space0);
StructuredBuffer<uint>              g_vmNearbyLights   : register(t18, space0);
StructuredBuffer<DiReservoir>       g_prevReservoirs   : register(t19, space0);
StructuredBuffer<DiReservoir>       g_initReservoirs   : register(t20, space0);

// Space 0: UAVs
RWStructuredBuffer<uint>            g_screenClustersUav : register(u0, space0);
RWStructuredBuffer<uint>            g_worldGridUav      : register(u1, space0);
RWStructuredBuffer<uint>            g_vmNearbyUav       : register(u2, space0);
RWStructuredBuffer<DiReservoir>     g_outReservoirs     : register(u3, space0);
RWTexture2D<float4>                 g_outDirectDiffuse  : register(u4, space0);
RWTexture2D<float4>                 g_outDirectSpecular : register(u5, space0);

// Space 1..4: Bindless SM 6.5 RayScene tables (#48)
Texture2D<float4>                   g_bindlessTex[]     : register(t0, space1);
StructuredBuffer<RayVertex>         g_bindlessVb[]      : register(t0, space2);
StructuredBuffer<uint>              g_bindlessIb[]      : register(t0, space3);
ByteAddressBuffer                   g_bindlessTriMat[]  : register(t0, space4);

SamplerState g_linearWrap   : register(s0, space0);
SamplerState g_linearClamp  : register(s1, space0);
SamplerState g_linearMirror : register(s2, space0);

// ----------------------------------------------------------------------------
// Random & Packing Helpers
// ----------------------------------------------------------------------------
uint WangHash(uint s) {
    s = (s ^ 61u) ^ (s >> 16u);
    s *= 9u;
    s = s ^ (s >> 4u);
    s *= 0x27d4eb2du;
    s = s ^ (s >> 15u);
    return s;
}

uint PcgHash(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float NextRand(inout uint state) {
    return float(PcgHash(state) & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

uint PackUnorm16Pair(float2 uv) {
    uint2 q = uint2(round(saturate(uv) * 65535.0));
    return (q.x & 0xFFFFu) | ((q.y & 0xFFFFu) << 16u);
}

float2 UnpackUnorm16Pair(uint p) {
    return float2(float(p & 0xFFFFu), float((p >> 16u) & 0xFFFFu)) * (1.0 / 65535.0);
}

float Luminance(float3 c) {
    return dot(max(c, float3(0.0, 0.0, 0.0)), float3(0.2126, 0.7152, 0.0722));
}

void BuildBasis(float3 n, out float3 t, out float3 b) {
    float s = (n.z >= 0.0) ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

float3 DecodeOctUnorm(float2 e) {
    float2 o = e * 2.0 - 1.0;
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    float len2 = dot(n, n);
    return (len2 > 1e-12) ? (n * rsqrt(len2)) : float3(0.0, 0.0, 1.0);
}

float3 DecodeGeoNormal(uint matMetaNg) {
    int qx = int(matMetaNg << 8u) >> 24;
    int qy = int(matMetaNg) >> 24;
    float2 o = max(float2(-1.0, -1.0), float2(qx, qy) * (1.0 / 127.0));
    float3 n = float3(o.x, o.y, 1.0 - abs(o.x) - abs(o.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    }
    float len2 = dot(n, n);
    return (len2 > 1e-12) ? (n * rsqrt(len2)) : float3(0.0, 0.0, 1.0);
}

bool IsDepthSky(float rawDepth) {
    bool rev = g_frame.depthParams.z > 0.5;
    float minD = g_frame.depthParams.x;
    float span = max(g_frame.depthParams.y, 1e-6);
    return rev ? (rawDepth <= minD + 1e-6) : (rawDepth >= minD + span - 1e-6);
}

bool ReconstructPos(uint2 px, float rawDepth, bool isVM, out float3 p) {
    float2 dims = max(float2(g_frame.renderDims.xy), float2(1.0, 1.0));
    float2 ndc = (float2(px) + 0.5) / dims * float2(2.0, -2.0) + float2(-1.0, 1.0);
    if (isVM) {
        float vmZ = saturate(rawDepth / max(g_frame.depthParams.w, 1e-4));
        float4 h = mul(g_frame.vmInvViewProj, float4(ndc, vmZ, 1.0));
        float4 eye = mul(g_frame.vmInvViewProj, float4(0.0, 0.0, 1.0, 0.0));
        if (abs(h.w) <= 1e-8 || abs(eye.w) <= 1e-8) { p = 0.0; return false; }
        p = g_frame.cameraPosAndTime.xyz + (h.xyz / h.w - eye.xyz / eye.w);
    } else {
        float zNorm = (rawDepth - g_frame.depthParams.x) / max(g_frame.depthParams.y, 1e-6);
        float4 h = mul(g_frame.invViewProj, float4(ndc, zNorm, 1.0));
        if (abs(h.w) <= 1e-8) { p = 0.0; return false; }
        p = h.xyz / h.w;
    }
    return all(isfinite(p));
}

float3 OffsetRayULP(float3 p, float3 n) {
    const float origin = 1.0 / 32.0;
    const float floatScale = 1.0 / 65536.0;
    const float intScale = 256.0;
    int3 of_i = int3(intScale * n.x, intScale * n.y, intScale * n.z);
    float3 p_i = float3(
        asfloat(asint(p.x) + ((p.x < 0.0) ? -of_i.x : of_i.x)),
        asfloat(asint(p.y) + ((p.y < 0.0) ? -of_i.y : of_i.y)),
        asfloat(asint(p.z) + ((p.z < 0.0) ? -of_i.z : of_i.z)));
    return float3(
        abs(p.x) < origin ? p.x + floatScale * n.x : p_i.x,
        abs(p.y) < origin ? p.y + floatScale * n.y : p_i.y,
        abs(p.z) < origin ? p.z + floatScale * n.z : p_i.z);
}

uint ComputeDepthSlice(float linearDist) {
    float zNear = max(g_depthSliceParams.x, 1.0);
    float ratio = max(linearDist / zNear, 1.0);
    uint slice = uint(log2(ratio) * g_depthSliceParams.z);
    return min(slice, RT_SCREEN_Z_SLICES - 1u);
}

// ----------------------------------------------------------------------------
// Surface Unpacking (Full-res pixel or half-res center pixel)
// ----------------------------------------------------------------------------
struct SurfaceSample {
    bool   valid;
    bool   isViewmodel;
    bool   isOwnBody;
    bool   isFoliage;
    uint   matClass;
    float  rawDepth;
    float  viewDist;
    float3 pos;
    float3 V;
    float3 N_s;
    float3 N_g;
    float3 diffuseColor;
    float3 specF0;
    float  roughness;
    float3 N_coat;
    float  coatWeight;
    float  coatRoughness;
    float  coatF0;
    float  puddleMask;
    float3 sssColor;
    float  sssWeight;
};

SurfaceSample LoadSurface(uint2 fullPx) {
    SurfaceSample s;
    s.valid = false;
    s.isViewmodel = false;
    s.isOwnBody = false;
    s.isFoliage = false;
    s.matClass = 0u;
    s.rawDepth = 0.0;
    s.viewDist = 1.0;
    s.pos = 0.0;
    s.V = float3(0.0, 0.0, 1.0);
    s.N_s = float3(0.0, 0.0, 1.0);
    s.N_g = float3(0.0, 0.0, 1.0);
    s.diffuseColor = 0.0;
    s.specF0 = float3(0.04, 0.04, 0.04);
    s.roughness = 0.5;
    s.N_coat = float3(0.0, 0.0, 1.0);
    s.coatWeight = 0.0;
    s.coatRoughness = 0.08;
    s.coatF0 = 0.0204;
    s.puddleMask = 0.0;
    s.sssColor = 0.0;
    s.sssWeight = 0.0;

    int2 px = int2(min(fullPx, g_frame.renderDims.xy - 1u));
    float rawDepth = g_depth.Load(int3(px, 0));
    uint meta = g_matMetaNg.Load(int3(px, 0));
    bool isVM = (meta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
    if (!isVM && IsDepthSky(rawDepth)) return s;

    float3 P;
    if (!ReconstructPos(uint2(px), rawDepth, isVM, P)) return s;

    uint diFlags = asuint(g_diConfig.w);
    float4 nr = g_normalRoughness.Load(int3(px, 0));
    bool useOctNormal = (diFlags & RT_DI_FLAG_NRD_OCT_NORMAL) != 0u;
    float3 N_s = useOctNormal
        ? DecodeOctUnorm(nr.xy)
        : ((dot(nr.xyz, nr.xyz) > 1e-10) ? normalize(nr.xyz) : float3(0.0, 0.0, 1.0));
    float linRough = clamp(useOctNormal ? nr.z : nr.w, 0.04, 1.0);

    float3 toCam = g_frame.cameraPosAndTime.xyz - P;
    float viewDist = max(length(toCam), 1e-4);
    float3 V = toCam / viewDist;

    float3 N_g = DecodeGeoNormal(meta);
    if (dot(N_g, V) < 0.0) N_g = -N_g;
    float gnAlign = dot(N_g, N_s);
    if (!all(isfinite(N_g)) || gnAlign < 0.25) {
        float w = saturate((gnAlign - 0.20) / 0.30);
        N_g = normalize(lerp(N_s, all(isfinite(N_g)) ? N_g : N_s, w));
    }

    float4 diffAo = g_diffuseAO.Load(int3(px, 0));
    float4 specM = g_specF0Metal.Load(int3(px, 0));
    float4 coatNW = g_coatNormalWeight.Load(int3(px, 0));
    float4 coatRF = g_coatRoughF0Aniso.Load(int3(px, 0));
    float4 sss = g_sssParams.Load(int3(px, 0));

    s.valid = true;
    s.isViewmodel = isVM;
    s.isOwnBody = RtIsOwnBodyPixel(meta, P, g_frame.cameraPosAndTime.xyz);
    s.matClass = meta & RT_GBUF_CLASS_MASK;
    s.isFoliage = ((meta & RT_GBUF_FLAG_FOLIAGE) != 0u) || (s.matClass == RT_MAT_CLASS_FOLIAGE_LEAF);
    s.rawDepth = rawDepth;
    s.viewDist = viewDist;
    s.pos = P;
    s.V = V;
    s.N_s = N_s;
    s.N_g = N_g;
    s.diffuseColor = diffAo.rgb;
    s.specF0 = specM.rgb;
    s.roughness = linRough;
    s.coatWeight = saturate(coatNW.w);
    s.coatRoughness = clamp(coatRF.x, 0.02, 0.5);
    s.N_coat = (s.coatWeight > 1e-4 && dot(coatNW.xyz, coatNW.xyz) > 1e-6) ? normalize(coatNW.xyz) : N_s;
    s.coatF0 = (coatRF.y > 1e-4)
        ? clamp(coatRF.y, 0.01, 0.25)
        : ((s.matClass == RT_MAT_CLASS_WEAPON_METAL || s.matClass == RT_MAT_CLASS_PLASTIC_TILE) ? 0.04 : 0.0204);
    s.puddleMask = saturate(coatRF.w);
    s.sssColor = sss.rgb;
    s.sssWeight = sss.a;
    return s;
}

float2 SampleLightDisk(uint2 px, uint frameIdx, uint lightSalt) {
    return RtDiskSample02(px, lightSalt, frameIdx);
}

uint2 DiPixelToFullPixel(uint2 diPx, bool halfRes) {
    if (!halfRes) return min(diPx, g_frame.renderDims.xy - 1u);
    // Deterministic sub-pixel avoids per-frame normal-map jitter across brick/wood texels
    return min(diPx * 2u, g_frame.renderDims.xy - 1u);
}

// ----------------------------------------------------------------------------
// Unified Analytic Area / Rect / Spot / Sphere Light Evaluation
// ----------------------------------------------------------------------------
struct LightSampleEval {
    bool   valid;
    float3 samplePos;
    float3 L;               // Unit direction from surface -> light sample
    float  dist;            // Distance to light sample
    float3 incidentRadiance; // L_e * G / pdf_area (irradiance-like contribution before BRDF*NdotL)
};

// Urena et al. (2013) exact spherical-rectangle solid-angle sampling for rect/doorway area lights
void SampleSphericalRectangle(
    float3 o, float3 rectCenter, float3 rectDir, float3 rectRight, float halfW, float halfH,
    float2 uv, out float3 samplePos, out float solidAngle)
{
    float3 rectUp = normalize(cross(rectDir, rectRight));
    float3 ex = rectRight * (2.0 * halfW);
    float3 ey = rectUp * (2.0 * halfH);
    float3 s0 = rectCenter - rectRight * halfW - rectUp * halfH;

    // Local frame (x=rectRight, y=rectUp, z=rectDir pointing into lit half-space)
    float3 d = s0 - o;
    float z0 = dot(d, rectDir);
    if (z0 > 0.0) {
        rectDir = -rectDir;
        z0 = -z0;
    }
    float x0 = dot(d, rectRight);
    float y0 = dot(d, rectUp);
    float x1 = x0 + 2.0 * halfW;
    float y1 = y0 + 2.0 * halfH;

    // Corner vectors projected to unit sphere
    float3 v00 = float3(x0, y0, z0);
    float3 v01 = float3(x0, y1, z0);
    float3 v10 = float3(x1, y0, z0);
    float3 v11 = float3(x1, y1, z0);

    float3 n0 = normalize(cross(v00, v10));
    float3 n1 = normalize(cross(v10, v11));
    float3 n2 = normalize(cross(v11, v01));
    float3 n3 = normalize(cross(v01, v00));

    float g0 = acos(clamp(-dot(n0, n1), -1.0, 1.0));
    float g1 = acos(clamp(-dot(n1, n2), -1.0, 1.0));
    float g2 = acos(clamp(-dot(n2, n3), -1.0, 1.0));
    float g3 = acos(clamp(-dot(n3, n0), -1.0, 1.0));

    solidAngle = max(g0 + g1 + g2 + g3 - RT_TWO_PI, 0.0);

    if (solidAngle < 1e-5 || abs(z0) < 1e-4) {
        // Fallback to uniform area sample at grazing angles
        samplePos = s0 + ex * uv.x + ey * uv.y;
        return;
    }

    float b0 = n0.z;
    float b1 = n2.z;
    float k = RT_TWO_PI - g2 - g3;
    float au = uv.x * solidAngle + k;
    float fu = (cos(au) * b0 - b1) / max(abs(sin(au)), 1e-6) * (sin(au) >= 0.0 ? 1.0 : -1.0);
    float cu = clamp(1.0 / sqrt(fu * fu + b0 * b0) * (fu >= 0.0 ? 1.0 : -1.0), -0.999999, 0.999999);
    float xu = clamp(-(cu * z0) / sqrt(max(1.0 - cu * cu, 1e-7)), x0, x1);

    float d2 = sqrt(xu * xu + z0 * z0);
    float h0 = y0 / sqrt(d2 * d2 + y0 * y0);
    float h1 = y1 / sqrt(d2 * d2 + y1 * y1);
    float hv = h0 + uv.y * (h1 - h0);
    float hv2 = hv * hv;
    float yv = (hv2 < 0.999999) ? (hv * d2 / sqrt(max(1.0 - hv2, 1e-7))) : y1;
    yv = clamp(yv, y0, y1);

    samplePos = s0 + rectRight * (xu - x0) + rectUp * (yv - y0);
}

LightSampleEval EvaluateUnifiedLightSample(uint lightIdx, float3 surfPos, float2 uv) {
    LightSampleEval ev;
    ev.valid = false;
    ev.samplePos = 0.0;
    ev.L = float3(0.0, 0.0, 1.0);
    ev.dist = 1.0;
    ev.incidentRadiance = 0.0;

    UnifiedLight lt = g_lights[lightIdx];
    LightAuxData aux = g_lightAux[lightIdx];
    uint typeAndFlags = asuint(lt.posAndType.w);
    // CS2 directlight=0 GI fill portals feed SHaRC/RTGI only — never shade as direct local lamps (#335)
    if ((typeAndFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) return ev;
    uint type = typeAndFlags & 0xFFu;
    bool twoSided = (typeAndFlags & RT_LIGHT_FLAG_TWO_SIDED) != 0u;

    float3 color = lt.colorAndRange.rgb;
    float range = max(lt.colorAndRange.a, 1.0);
    float3 lightPos = lt.posAndType.xyz;

    if (max(color.r, max(color.g, color.b)) <= 1e-6) return ev;

    if (type == RT_LIGHT_TYPE_RECT_AREA || type == RT_LIGHT_TYPE_EMISSIVE_CARD) {
        float3 lDir = normalize(lt.dirAndConeOrW.xyz);
        float3 lRight = normalize(lt.rightAndInnerOrH.xyz);
        float halfW = max(lt.dirAndConeOrW.w, 0.5);
        float halfH = max(lt.rightAndInnerOrH.w, 0.5);

        float3 centerToSurf = surfPos - lightPos;
        float centerDist = length(centerToSurf);
        if (centerDist > range + length(float2(halfW, halfH))) return ev;

        float frontDot = dot(centerToSurf, lDir);
        if (!twoSided && frontDot <= 0.0) return ev;

        // Inset panel sample away from recessed frame trim and lift slightly out of ceiling/wall plane
        float2 insetUv = lerp(float2(0.08, 0.08), float2(0.92, 0.92), uv);
        float fwdLift = (!twoSided) ? min(2.0, max(0.0, frontDot * 0.5)) : 0.0;
        float3 emitCenter = lightPos + lDir * fwdLift;

        float3 sp;
        float solidAngle;
        SampleSphericalRectangle(surfPos, emitCenter, lDir, lRight, halfW, halfH, insetUv, sp, solidAngle);

        float3 toLight = sp - surfPos;
        float dist = length(toLight);
        if (dist <= 1e-4 || dist >= range) return ev;
        float3 L = toLight / dist;

        float emitCos = twoSided ? abs(dot(-L, lDir)) : max(dot(-L, lDir), 0.0);
        if (emitCos <= 1e-4) return ev;

        // Smooth range window matching RelightMath.h
        float tRange = saturate(1.0 - dist / range);
        float window = tRange * tRange * (3.0 - 2.0 * tRange);

        // Soft edge feathering for rect/barn fixtures
        float3 localOff = sp - lightPos;
        float3 lUp = normalize(cross(lDir, lRight));
        float uNorm = abs(dot(localOff, lRight)) / halfW;
        float vNorm = abs(dot(localOff, lUp)) / halfH;
        float featherX = (aux.softX > 1e-3) ? (1.0 - smoothstep(1.0 - aux.softX, 1.0, uNorm)) : 1.0;
        float featherY = (aux.softY > 1e-3) ? (1.0 - smoothstep(1.0 - aux.softY, 1.0, vNorm)) : 1.0;

        float geomWeight = (solidAngle >= 1e-5)
            ? solidAngle
            : ((4.0 * halfW * halfH) * emitCos / max(dist * dist, 1.0));

        ev.valid = true;
        ev.samplePos = sp;
        ev.L = L;
        ev.dist = dist;
        // color stores linear surface radiance (emittance/PI) for rect/emissive cards
        ev.incidentRadiance = color * (geomWeight * window * featherX * featherY);
        return ev;
    }

    // Point / Sphere Area / Spot lights
    float3 centerDelta = lightPos - surfPos;
    float centerDist = length(centerDelta);
    if (centerDist >= range || centerDist <= 1e-4) return ev;

    // Near-field attenuation radius matches Relight::Power (default 16 HU); physical bulb shadow-disk
    // radius is packed separately in aux.stableHash16_pad[31:16] (8.8 HU, ~2 HU for ceiling bulbs) so
    // shadow rays stay inside the actual glowing bulb instead of poking into metal lamp shades/ceilings.
    float attenRadius = (type == RT_LIGHT_TYPE_SPOT)
        ? clamp(aux.softX, 1.0, 64.0)
        : clamp(lt.dirAndConeOrW.w, 1.0, 256.0);
    uint packedShadowRad = (aux.stableHash16_pad >> 16u) & 0xFFFFu;
    float baseShadowRadius = (packedShadowRad > 0u)
        ? clamp(float(packedShadowRad) * (1.0 / 256.0), 0.25, 16.0)
        : min(attenRadius, 2.5);
    float shadowRadius = clamp(baseShadowRadius * clamp(g_diTuning.y, 0.0, 5.0), 0.0, 16.0);

    float3 toCenterDir = centerDelta / centerDist;
    float3 samplePos = lightPos;
    if (shadowRadius > 0.25 && centerDist > max(shadowRadius * 2.0, 4.0) && uv.x > 1e-6) {
        // Uniform disk facing receiver bounded strictly to the physical bulb radius
        float3 t, b;
        BuildBasis(toCenterDir, t, b);
        float r = sqrt(uv.x) * shadowRadius;
        float phi = uv.y * RT_TWO_PI;
        samplePos = lightPos + (t * cos(phi) + b * sin(phi)) * r;
    }

    float3 toLight = samplePos - surfPos;
    float dist = max(length(toLight), 1e-3);
    float3 L = toLight / dist;

    float spotAtten = 1.0;
    if (type == RT_LIGHT_TYPE_SPOT) {
        float3 spotDir = normalize(lt.dirAndConeOrW.xyz);
        float cosOuter = lt.dirAndConeOrW.w;
        float cosInner = lt.rightAndInnerOrH.w;
        float cosTheta = dot(-L, spotDir);
        spotAtten = smoothstep(cosOuter, max(cosInner, cosOuter + 1e-4), cosTheta);
        if (spotAtten <= 1e-5) return ev;
    }

    float r2 = attenRadius * attenRadius;
    float invDist2 = r2 / max(r2, dist * dist); // Matches RelightMath.h near-field bounded 1/d^2
    float tRange = saturate(1.0 - dist / range);
    float window = tRange * tRange * (3.0 - 2.0 * tRange);

    ev.valid = true;
    ev.samplePos = samplePos;
    ev.L = L;
    ev.dist = dist;
    ev.incidentRadiance = color * (invDist2 * window * spotAtten);
    return ev;
}

// ----------------------------------------------------------------------------
// Unified Multi-Scattering GGX + Dual-Lobe Wet Clearcoat + Foliage/Skin SSS
// ----------------------------------------------------------------------------
float D_GGX(float NdotH, float alpha2) {
    float d = (NdotH * NdotH) * (alpha2 - 1.0) + 1.0;
    return alpha2 * RT_INV_PI / max(d * d, 1e-7);
}

float V_SmithGGXCorrelated(float NdotV, float NdotL, float alpha2) {
    float gv = NdotL * sqrt(NdotV * NdotV * (1.0 - alpha2) + alpha2);
    float gl = NdotV * sqrt(NdotL * NdotL * (1.0 - alpha2) + alpha2);
    return 0.5 / max(gv + gl, 1e-6);
}

float3 F_Schlick(float VdotH, float3 F0) {
    float f = pow(saturate(1.0 - VdotH), 5.0);
    return F0 + (1.0 - F0) * f;
}

float EvalGGXDirectionalAlbedo(float NdotV, float roughness) {
    float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    float4 c1 = float4( 1.0,  0.0425,  1.04, -0.04);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return saturate(ab.x + ab.y);
}

void EvalLocalBRDF(
    SurfaceSample s,
    float3 L,
    float3 incidentRadiance,
    out float3 outDemodDiff,
    out float3 outSpec)
{
    outDemodDiff = 0.0;
    outSpec = 0.0;

    float NdotL = dot(s.N_s, L);
    float NdotV = max(dot(s.N_s, s.V), 1e-4);

    // No N_g factor here: N_g is the flat triangle normal and would print triangles onto smooth meshes.
    float3 diffW = 0.0;
    if (s.matClass == RT_MAT_CLASS_SKIN) {
        float wrapL = saturate((NdotL + 0.18) / 1.18);
        diffW = float3(1.0, 1.0, 1.0) * (wrapL * RT_INV_PI);
    } else if (NdotL > 0.0) {
        // From the clamped N.V, as in RtDirectSun: a normal tipped away from the camera must not make 1/NdotH explode.
        float NdotH = (NdotV + NdotL) / max(length(s.V + L), 1e-3);
        float facing = 0.5 + 0.5 * dot(L, s.V);
        float r = s.roughness;
        float single = facing * (0.9 - 0.4 * facing) * ((0.5 + NdotH) / max(NdotH, 1e-3));
        float smoothDiff = 1.05 * (1.0 - pow(1.0 - NdotL, 5.0)) * (1.0 - pow(1.0 - NdotV, 5.0));
        float diffFactor = lerp(smoothDiff, single, r) + 0.3641 * r * max(s.diffuseColor.r, max(s.diffuseColor.g, s.diffuseColor.b));
        diffW = float3(1.0, 1.0, 1.0) * (max(diffFactor, 0.0) * NdotL * RT_INV_PI);
    }

    float3 baseSpec = 0.0;
    if (NdotL > 0.0) {
        float3 H = normalize(s.V + L);
        float NdotH = saturate(dot(s.N_s, H));
        float VdotH = saturate(dot(s.V, H));
        float alpha = s.roughness * s.roughness;
        float alpha2 = max(alpha * alpha, 1e-6);
        float D = D_GGX(NdotH, alpha2);
        float Vis = V_SmithGGXCorrelated(NdotV, NdotL, alpha2);
        float3 F = F_Schlick(VdotH, s.specF0);
        float Ess = max(EvalGGXDirectionalAlbedo(NdotV, s.roughness), 0.15);
        float3 Ems = 1.0 + s.specF0 * (1.0 / Ess - 1.0);
        baseSpec = (D * Vis) * F * Ems * NdotL;
    }

    float3 coatSpec = 0.0;
    float coatAtten = 1.0;
    if (s.coatWeight > 1e-4) {
        float NcDotL = dot(s.N_coat, L);
        float NcDotV = max(dot(s.N_coat, s.V), 1e-4);
        if (NcDotL > 0.0) {
            float3 Hc = normalize(s.V + L);
            float NcDotH = saturate(dot(s.N_coat, Hc));
            float VdotHc = saturate(dot(s.V, Hc));
            float ac = s.coatRoughness * s.coatRoughness;
            float ac2 = max(ac * ac, 1e-6);
            float Dc = D_GGX(NcDotH, ac2);
            float Visc = V_SmithGGXCorrelated(NcDotV, NcDotL, ac2);
            float Fc = s.coatF0 + (1.0 - s.coatF0) * pow(saturate(1.0 - VdotHc), 5.0);
            coatSpec = float3(1.0, 1.0, 1.0) * (s.coatWeight * Dc * Visc * Fc * NcDotL);
            coatAtten = 1.0 - s.coatWeight * Fc;
        }
    }

    // Backlit foliage local transmission (trust RtMaterialOverride sssWeight on non-glass surfaces;
    // exclude puddles coatRF.w >= 0.05 from the clearcoat-glass heuristic per #237 #3).
    float3 backDiff = 0.0;
    bool isGlassPx = (s.matClass == RT_MAT_CLASS_GLASS) || (s.coatWeight > 0.90 && s.coatRoughness < 0.04 && !s.isFoliage && s.puddleMask < 0.05);
    if (!isGlassPx && !s.isViewmodel && s.sssWeight > 1e-3 && NdotL < 0.35) {
        float wrapBack = saturate((-NdotL + 0.40) / 1.40);
        float viewFwd = pow(saturate(dot(s.V, normalize(-L + s.N_s * 0.35))), 4.0);
        float3 safeDiv = max(s.diffuseColor, float3(0.04, 0.04, 0.04));
        backDiff = (incidentRadiance * s.sssColor * (s.sssWeight * g_diQuality.y * (0.35 * wrapBack + 0.65 * viewFwd) * RT_INV_PI)) / safeDiv;
    }

    outDemodDiff = incidentRadiance * (diffW * coatAtten) + backDiff;
    outSpec = incidentRadiance * (baseSpec * coatAtten + coatSpec);
}

float EvalTargetPdf(SurfaceSample s, uint lightIdx, float2 uv) {
    LightSampleEval ev = EvaluateUnifiedLightSample(lightIdx, s.pos, uv);
    if (!ev.valid) return 0.0;
    float3 d, sp;
    EvalLocalBRDF(s, ev.L, ev.incidentRadiance, d, sp);
    return Luminance(d * max(s.diffuseColor, float3(0.05, 0.05, 0.05)) + sp);
}

// ----------------------------------------------------------------------------
// DXR Local Shadow Visibility (Housing Clearance + Alpha Foliage + VM Wall Guard)
// ----------------------------------------------------------------------------
float ApplyAddress(float c, uint mode, out bool borderOut) {
    borderOut = false;
    if (mode == 2u) return saturate(c);
    if (mode == 3u) { if (c < 0.0 || c > 1.0) { borderOut = true; return 0.0; } return c; }
    if (mode == 4u) return saturate(abs(c));
    if (mode == 1u) { float f = frac(c * 0.5) * 2.0; return f > 1.0 ? (2.0 - f) : f; }
    return frac(c);
}

#include "RtSmoothFacet.hlsli"

struct SegmentHit {
    float    t;
    uint     inst;
    uint     prim;
    float2   bary;
    float3x4 objToWorld;
};

bool TraceVisibilitySegmentHit(float3 origin, float3 dir, float tMin, float tMax, uint traceMask, bool closest, out SegmentHit hit) {
    hit = (SegmentHit)0;
    if (tMax <= tMin) return true;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = tMin;
    ray.TMax = tMax;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(g_scene, closest ? RAY_FLAG_NONE : RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, traceMask, ray);
    while (q.Proceed()) {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE) {
            uint instId = q.CandidateInstanceID();
            if (instId >= g_frame.sceneCounts.x || g_frame.sceneCounts.y == 0u) {
                continue;
            }
            RayInstanceInfo inst = g_instances[instId];
            if ((inst.flags & (RT_INST_FLAG_EMISSIVE_ONLY | RT_INST_FLAG_STAINED_GLASS | RT_INST_FLAG_PARTICLE_SMOKE)) != 0u) {
                continue;
            }
            uint matId = inst.uniformMatId;
            if (inst.triMatSrvIdx != RT_INVALID_INDEX) {
                matId = RtLoadTriMaterialId(g_bindlessTriMat[NonUniformResourceIndex(inst.triMatSrvIdx)], q.CandidatePrimitiveIndex());
            }
            matId = min(matId, g_frame.sceneCounts.y - 1u);
            RayMaterial mat = g_materials[matId];
            float cutoff = mat.albedoTint.w;
            if (cutoff <= 0.0 || inst.vbSrvIdx == RT_INVALID_INDEX) {
                q.CommitNonOpaqueTriangleHit();
            } else {
                uint pIdx = q.CandidatePrimitiveIndex();
                uint i0 = inst.vertexOffset + pIdx * 3u, i1 = i0 + 1u, i2 = i0 + 2u;
                if ((inst.flags & RT_INST_FLAG_INDEXED) != 0u && inst.ibSrvIdx != RT_INVALID_INDEX) {
                    StructuredBuffer<uint> ib = g_bindlessIb[NonUniformResourceIndex(inst.ibSrvIdx)];
                    i0 = inst.vertexOffset + ib[pIdx * 3u + 0u];
                    i1 = inst.vertexOffset + ib[pIdx * 3u + 1u];
                    i2 = inst.vertexOffset + ib[pIdx * 3u + 2u];
                }
                StructuredBuffer<RayVertex> vb = g_bindlessVb[NonUniformResourceIndex(inst.vbSrvIdx)];
                float2 bary = q.CandidateTriangleBarycentrics();
                float2 uv = vb[i0].uv * (1.0 - bary.x - bary.y) + vb[i1].uv * bary.x + vb[i2].uv * bary.y;
                uint texIdx = RtUnpackLo16(mat.albedo_normalTex);
                float alpha = 1.0;
                if (texIdx != RT_INVALID_TEX16) {
                    uint aU = RtMatAddrU(mat);
                    uint aV = RtMatAddrV(mat);
                    if (aU == 0u && aV == 0u) {
                        alpha = g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearWrap, uv, 0.0).a;
                    } else if (aU == 1u && aV == 1u) {
                        alpha = g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearMirror, uv, 0.0).a;
                    } else {
                        bool oU, oV;
                        float2 tc = float2(ApplyAddress(uv.x, aU, oU), ApplyAddress(uv.y, aV, oV));
                        alpha = (oU || oV) ? 0.0 : g_bindlessTex[NonUniformResourceIndex(texIdx)].SampleLevel(g_linearClamp, tc, 0.0).a;
                    }
                }
                if (alpha >= cutoff) {
                    q.CommitNonOpaqueTriangleHit();
                }
            }
        }
    }
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return true;
    hit.t = q.CommittedRayT();
    hit.inst = q.CommittedInstanceID();
    hit.prim = q.CommittedPrimitiveIndex();
    hit.bary = q.CommittedTriangleBarycentrics();
    hit.objToWorld = q.CommittedObjectToWorld3x4();
    return false;
}

bool TraceVisibilitySegment(float3 origin, float3 dir, float tMin, float tMax, uint traceMask) {
    SegmentHit hit;
    return TraceVisibilitySegmentHit(origin, dir, tMin, tMax, traceMask, false, hit);
}

// Same ray, but it carries on through the low-poly facets of the rounded surface it started on.
bool TraceVisibilitySegmentSmooth(float3 origin, float3 dir, float tMin, float tMax, uint traceMask, float3 shadeNormal) {
    SegmentHit hit;
    bool open = TraceVisibilitySegmentHit(origin, dir, tMin, tMax, traceMask, true, hit);
    [loop]
    for (uint skip = 0u; skip < kSmoothFacetMaxSkips && !open; ++skip) {
        if (!RtIsOwnSmoothFacet(hit.inst, hit.prim, hit.bary, hit.objToWorld, dir, hit.t, shadeNormal)) break;
        open = TraceVisibilitySegmentHit(origin, dir, hit.t + kSmoothFacetSkipEps, tMax, traceMask, true, hit);
    }
    return open;
}

float TraceLocalLightVisibility(SurfaceSample s, uint lightIdx, LightSampleEval ev) {
    UnifiedLight lt = g_lights[lightIdx];
    uint typeAndFlags = asuint(lt.posAndType.w);
    if ((typeAndFlags & RT_LIGHT_FLAG_CASTS_SHADOW) == 0u) return 1.0;

    uint type = typeAndFlags & 0xFFu;
    bool isTransient = (typeAndFlags & RT_LIGHT_FLAG_TRANSIENT_VFX) != 0u;
    LightAuxData aux = g_lightAux[lightIdx];
    // Pull tMax safely short of CS2 lamp bulbs, hanging metal shades & recessed housings so
    // fixture geometry never self-occludes or flickers while tables/props/walls cast crisp shadows.
    float minClearance = isTransient
        ? 2.0
        : ((type == RT_LIGHT_TYPE_RECT_AREA || type == RT_LIGHT_TYPE_EMISSIVE_CARD) ? 10.0 : 14.0);
    float clearance = max(aux.housingClearance, minClearance);
    float tMax = max(0.0, ev.dist - clearance);
    if (tMax <= 0.02) return 1.0;

    float biasScale = max(g_depthSliceParams.w, 0.25);
    float depthEps = biasScale * (s.isViewmodel ? 0.015 :
        RtShadowReceiverBias(s.viewDist, g_frame.depthParams.z > 0.5, 1.0));
    float3 nOff = (dot(s.N_g, ev.L) >= 0.0) ? s.N_g : -s.N_g;
    float3 origin = OffsetRayULP(s.pos, nOff) + nOff * depthEps;

    uint diFlags = asuint(g_diConfig.w);
    if (s.isViewmodel) {
        // 1) Crisp viewmodel self-shadow (0x10)
        if (!TraceVisibilitySegment(origin, ev.L, 0.003, min(tMax, 80.0), RT_TRACE_VM_SELF_SHADOW)) {
            return 0.0;
        }
        // 2) Authoritative camera->P_vm static wall-clip guard (0x01)
        float3 P_world = s.pos;
        RayDesc wallRay;
        wallRay.Origin = g_frame.cameraPosAndTime.xyz;
        wallRay.Direction = -s.V;
        wallRay.TMin = 0.25;
        wallRay.TMax = max(s.viewDist, 0.30);
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> wq;
        wq.TraceRayInline(g_scene, RAY_FLAG_NONE, RT_TRACE_VM_WALL_GUARD, wallRay);
        while (wq.Proceed()) {}
        if (wq.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            P_world = g_frame.cameraPosAndTime.xyz + (-s.V) * max(0.5, wq.CommittedRayT() - 1.5);
        }
        float3 wDelta = ev.samplePos - P_world;
        float wDist = length(wDelta);
        float wMax = max(0.0, wDist - clearance);
        if (wMax <= 0.02) return 1.0;
        uint vmWorldMask = ((diFlags & RT_DI_FLAG_PARTICLE_FX) != 0u)
            ? RT_TRACE_VM_WORLD_SHADOW
            : RT_TRACE_VM_WORLD_SHADOW_NO_FX;
        if ((diFlags & RT_DI_FLAG_STAINED_GLASS) == 0u) {
            vmWorldMask &= ~RT_MASK_STAINED_GLASS;
        }
        return TraceVisibilitySegment(OffsetRayULP(P_world, nOff) + nOff * 0.03, wDelta / max(wDist, 1e-4), 0.01, wMax, vmWorldMask) ? 1.0 : 0.0;
    }

    uint worldMask = ((diFlags & RT_DI_FLAG_PARTICLE_FX) != 0u)
        ? RT_TRACE_WORLD_SHADOW
        : RT_TRACE_WORLD_SHADOW_NO_FX;
    if ((diFlags & RT_DI_FLAG_STAINED_GLASS) == 0u) {
        worldMask &= ~RT_MASK_STAINED_GLASS;
    }
    if (s.isOwnBody) {
        worldMask &= ~RT_MASK_FP_BODY;
    }
    // Only near the edge of the light can the surface's own flat triangles be in the way
    bool ownFacets = !s.isFoliage && dot(s.N_s, ev.L) > 0.0 && dot(s.N_g, ev.L) < 0.25;
    bool lit;
    if (ownFacets) {
        lit = TraceVisibilitySegmentSmooth(origin, ev.L, 0.005, tMax, worldMask, s.N_s);
    } else {
        lit = TraceVisibilitySegment(origin, ev.L, 0.005, tMax, worldMask);
    }
    if (lit) {
        return 1.0;
    }

    // Soften stark black ceiling shadow rings cast directly above hanging pendant dish shades (#231 P2 #9):
    // When a downward-facing ceiling pixel immediately above a non-transient point bulb is occluded ONLY
    // inside the lamp's own [clearance .. 24 HU] enamel dish canopy (and NOT by any beam/arch/wall outside
    // 24 HU), allow soft warm fixture-rim glow instead of a razor-black circular halo.
    if (type == RT_LIGHT_TYPE_POINT && !isTransient && s.N_g.z < -0.45 && ev.L.z < -0.20 && ev.dist < 72.0) {
        float dishClearance = max(clearance + 10.0, 24.0);
        float tMaxDish = max(0.0, ev.dist - dishClearance);
        if (tMaxDish <= 0.02 || TraceVisibilitySegment(origin, ev.L, 0.005, tMaxDish, worldMask)) {
            return lerp(0.50, 0.22, smoothstep(18.0, 64.0, ev.dist));
        }
    }
    return 0.0;
}

// ----------------------------------------------------------------------------
// ReSTIR DI Reservoir Helpers
// ----------------------------------------------------------------------------
DiReservoir EmptyReservoir(bool isVM) {
    DiReservoir r;
    r.lightIdAndHash = 0xFFFFu;
    r.sampleUvPacked = 0u;
    r.weightSum = 0.0;
    r.targetPdf = 0.0;
    r.mAndFlags = isVM ? (1u << 16u) : 0u;
    r.sampleDist = 0.0;
    return r;
}

bool ReservoirValid(DiReservoir r) {
    return (r.lightIdAndHash & 0xFFFFu) != 0xFFFFu && r.weightSum > 0.0 && r.targetPdf > 0.0;
}

bool UpdateReservoir(inout DiReservoir r, uint lightIdx, uint hash16, float2 uv, float weight, float targetPdf, float dist, inout uint rng) {
    r.weightSum += weight;
    uint m = (r.mAndFlags & 0xFFFFu) + 1u;
    r.mAndFlags = (r.mAndFlags & 0xFFFF0000u) | min(m, 65535u);
    if (weight > 0.0 && NextRand(rng) * r.weightSum < weight) {
        r.lightIdAndHash = (lightIdx & 0xFFFFu) | ((hash16 & 0xFFFFu) << 16u);
        r.sampleUvPacked = PackUnorm16Pair(uv);
        r.targetPdf = targetPdf;
        r.sampleDist = dist;
        return true;
    }
    return false;
}

void FinalizeReservoir(inout DiReservoir r) {
    uint m = r.mAndFlags & 0xFFFFu;
    if (r.targetPdf > 1e-7 && m > 0u && (r.lightIdAndHash & 0xFFFFu) != 0xFFFFu) {
        r.weightSum = r.weightSum / (r.targetPdf * float(m));
    } else {
        r.weightSum = 0.0;
    }
}

// ============================================================================
// Entry Point 1: ClearLightGrids
// ============================================================================
[numthreads(64, 1, 1)]
void ClearLightGrids(uint3 id : SV_DispatchThreadID) {
    uint totalScreenClusters = g_gridDims.z * g_gridDims.w * RT_SCREEN_Z_SLICES;
    if (id.x < totalScreenClusters) {
        g_screenClustersUav[id.x * RT_CLUSTER_STRIDE_U32] = 0u;
    }
    uint totalWorldCells = RT_WORLD_GRID_X * RT_WORLD_GRID_Y * RT_WORLD_GRID_Z;
    if (id.x < totalWorldCells) {
        g_worldGridUav[id.x * RT_WORLD_CELL_STRIDE] = 0u;
    }
    if (id.x == 0u) {
        g_vmNearbyUav[0] = 0u;
    }
}

// ============================================================================
// Entry Point 2: BinLightsToGrids
//   - Threads [0 .. lightCount): bin direct UnifiedLight[] into VM nearby list
//   - Threads [0 .. totalWorldCells): 1 thread per 32x32x16 world cell (ZERO InterlockedAdd,
//     full GPU SM occupancy, deterministic top-15 importance eviction — fixes 4.14 ms atomic
//     storm on large-range maps like de_cache!)
//   - Threads [0 .. totalScreenClusters): 1 thread per 3D frustum cluster (tx, ty, slice)
//     computes exact world-space frustum AABB via invViewProj (zero atomics, top-31 priority)
// ============================================================================
[numthreads(64, 1, 1)]
void BinLightsToGrids(uint3 id : SV_DispatchThreadID) {
    uint lightCount = g_frame.modeAndFlags.w;

    // 1. Viewmodel nearby list (direct lamps only; <= 64 entries)
    if (id.x < lightCount) {
        uint lightIdx = id.x;
        UnifiedLight lt = g_lights[lightIdx];
        uint typeAndFlags = asuint(lt.posAndType.w);
        if ((typeAndFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) == 0u && Luminance(lt.colorAndRange.rgb) > 1e-6) {
            uint type = typeAndFlags & 0xFFu;
            float range = max(lt.colorAndRange.a, 1.0);
            float boundRadius = range;
            if (type == RT_LIGHT_TYPE_RECT_AREA || type == RT_LIGHT_TYPE_EMISSIVE_CARD) {
                boundRadius = range + length(float2(lt.dirAndConeOrW.w, lt.rightAndInnerOrH.w));
            }
            float3 toCam = lt.posAndType.xyz - g_frame.cameraPosAndTime.xyz;
            float reachVm = boundRadius + RT_VM_LIGHT_REACH;
            if (dot(toCam, toCam) <= reachVm * reachVm) {
                uint slot;
                InterlockedAdd(g_vmNearbyUav[0], 1u, slot);
                if (slot < RT_VM_NEARBY_MAX) {
                    g_vmNearbyUav[1u + slot] = lightIdx;
                }
            }
        }
    }

    // 2. Per-cell World-Space Uniform Light Grid (16,384 threads, ZERO atomics, Top-15 priority!)
    uint totalWorldCells = RT_WORLD_GRID_X * RT_WORLD_GRID_Y * RT_WORLD_GRID_Z;
    if (id.x < totalWorldCells) {
        uint cellIdx = id.x;
        uint wz = cellIdx / (RT_WORLD_GRID_X * RT_WORLD_GRID_Y);
        uint wRem = cellIdx - wz * (RT_WORLD_GRID_X * RT_WORLD_GRID_Y);
        uint wy = wRem / RT_WORLD_GRID_X;
        uint wx = wRem - wy * RT_WORLD_GRID_X;

        float cellSize = max(g_worldGridOriginAndSize.w, 16.0);
        float3 cellMin = g_worldGridOriginAndSize.xyz + float3(wx, wy, wz) * cellSize;
        float3 cellMax = cellMin + float3(cellSize, cellSize, cellSize);

        uint  wIdx[RT_WORLD_CELL_MAX];
        float wScore[RT_WORLD_CELL_MAX];
        uint  wCount = 0u;
        uint  wMinSlot = 0u;
        float wMinScore = 1e30;

        [loop]
        for (uint i = 0u; i < lightCount; ++i) {
            UnifiedLight lt = g_lights[i];
            uint typeAndFlags = asuint(lt.posAndType.w);
            if ((typeAndFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) continue;
            float lum = Luminance(lt.colorAndRange.rgb);
            if (lum <= 1e-6) continue;

            float3 lPos = lt.posAndType.xyz;
            float range = max(lt.colorAndRange.a, 1.0);
            uint type = typeAndFlags & 0xFFu;
            float boundRadius = range;
            if (type == RT_LIGHT_TYPE_RECT_AREA || type == RT_LIGHT_TYPE_EMISSIVE_CARD) {
                boundRadius = range + length(float2(lt.dirAndConeOrW.w, lt.rightAndInnerOrH.w));
            }

            float3 closest = clamp(lPos, cellMin, cellMax);
            float3 delta = lPos - closest;
            float distSq = dot(delta, delta);
            if (distSq > boundRadius * boundRadius) continue;

            float attenR = (type == RT_LIGHT_TYPE_SPOT)
                ? clamp(g_lightAux[i].softX, 1.0, 64.0)
                : ((type == RT_LIGHT_TYPE_RECT_AREA || type == RT_LIGHT_TYPE_EMISSIVE_CARD)
                    ? max(lt.dirAndConeOrW.w, lt.rightAndInnerOrH.w)
                    : clamp(lt.dirAndConeOrW.w, 1.0, 256.0));
            float r2 = attenR * attenR;
            float score = lum * (r2 / max(r2, distSq));

            if (wCount < RT_WORLD_CELL_MAX) {
                wIdx[wCount] = i;
                wScore[wCount] = score;
                if (score < wMinScore) {
                    wMinScore = score;
                    wMinSlot = wCount;
                }
                wCount += 1u;
            } else if (score > wMinScore) {
                wIdx[wMinSlot] = i;
                wScore[wMinSlot] = score;
                wMinScore = wScore[0];
                wMinSlot = 0u;
                [unroll]
                for (uint k = 1u; k < RT_WORLD_CELL_MAX; ++k) {
                    if (wScore[k] < wMinScore) {
                        wMinScore = wScore[k];
                        wMinSlot = k;
                    }
                }
            }
        }

        uint wBase = cellIdx * RT_WORLD_CELL_STRIDE;
        g_worldGridUav[wBase] = wCount;
        [loop]
        for (uint k = 0u; k < wCount; ++k) {
            g_worldGridUav[wBase + 1u + k] = wIdx[k];
        }
    }

    // 3. Per-cluster exact 3D frustum AABB binning (zero atomics, zero overflow dropout!)
    uint tilesX = g_gridDims.z;
    uint tilesY = g_gridDims.w;
    uint tilesXY = tilesX * tilesY;
    uint totalScreenClusters = tilesXY * RT_SCREEN_Z_SLICES;
    if (id.x >= totalScreenClusters) return;

    uint clusterIdx = id.x;
    uint slice = clusterIdx / tilesXY;
    uint rem = clusterIdx - slice * tilesXY;
    uint ty = rem / tilesX;
    uint tx = rem - ty * tilesX;

    float zNear = max(g_depthSliceParams.x, 1.0);
    float zFar  = max(g_depthSliceParams.y, zNear + 64.0);
    float invLogZ = 1.0 / max(g_depthSliceParams.z, 1e-4);
    float z0 = (slice == 0u) ? 0.0 : (zNear * exp2(float(slice) * invLogZ) * 0.98);
    float z1 = (slice + 1u >= RT_SCREEN_Z_SLICES)
        ? max(zFar, 16384.0)
        : (zNear * exp2(float(slice + 1u) * invLogZ) * 1.02);

    float2 dims = max(float2(g_frame.renderDims.xy), float2(1.0, 1.0));
    float px0 = float(tx * RT_SCREEN_TILE_SIZE);
    float px1 = min(float((tx + 1u) * RT_SCREEN_TILE_SIZE), dims.x);
    float py0 = float(ty * RT_SCREEN_TILE_SIZE);
    float py1 = min(float((ty + 1u) * RT_SCREEN_TILE_SIZE), dims.y);

    float ndcX0 = (px0 / dims.x) * 2.0 - 1.0;
    float ndcX1 = (px1 / dims.x) * 2.0 - 1.0;
    float ndcYTop = 1.0 - (py0 / dims.y) * 2.0;
    float ndcYBot = 1.0 - (py1 / dims.y) * 2.0;

    float3 camPos = g_frame.cameraPosAndTime.xyz;
    float3 camFwd = g_frame.cameraForwardAndFov.xyz;

    float2 cornersNdc[4] = {
        float2(ndcX0, ndcYTop),
        float2(ndcX1, ndcYTop),
        float2(ndcX0, ndcYBot),
        float2(ndcX1, ndcYBot),
    };

    float3 aabbMin = float3( 1e30,  1e30,  1e30);
    float3 aabbMax = float3(-1e30, -1e30, -1e30);
    [unroll]
    for (uint c = 0u; c < 4u; ++c) {
        float4 h = mul(g_frame.invViewProj, float4(cornersNdc[c], 0.5, 1.0));
        float3 pMid = h.xyz / (abs(h.w) > 1e-8 ? h.w : 1.0);
        float3 rayVec = pMid - camPos;
        float dz = dot(rayVec, camFwd);
        float3 pNear = (dz > 1e-3) ? (camPos + rayVec * (z0 / dz)) : pMid;
        float3 pFar  = (dz > 1e-3) ? (camPos + rayVec * (z1 / dz)) : pMid;
        aabbMin = min(aabbMin, min(pNear, pFar));
        aabbMax = max(aabbMax, max(pNear, pFar));
    }
    // Generous 2 HU boundary safety margin against FP rounding right on tile/slice borders
    aabbMin -= float3(2.0, 2.0, 2.0);
    aabbMax += float3(2.0, 2.0, 2.0);

    uint  localIdx[RT_CLUSTER_MAX_LIGHTS];
    float localScore[RT_CLUSTER_MAX_LIGHTS];
    uint  count = 0u;
    uint  minSlot = 0u;
    float minScore = 1e30;

    [loop]
    for (uint i = 0u; i < lightCount; ++i) {
        UnifiedLight lt = g_lights[i];
        uint typeAndFlags = asuint(lt.posAndType.w);
        // Never waste direct screen-cluster slots on RT_LIGHT_FLAG_INDIRECT_ONLY GI fill portals (#335)
        if ((typeAndFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) continue;
        float lum = Luminance(lt.colorAndRange.rgb);
        if (lum <= 1e-6) continue;

        float3 lPos = lt.posAndType.xyz;
        float range = max(lt.colorAndRange.a, 1.0);
        uint type = typeAndFlags & 0xFFu;
        float boundRadius = range;
        if (type == RT_LIGHT_TYPE_RECT_AREA || type == RT_LIGHT_TYPE_EMISSIVE_CARD) {
            boundRadius = range + length(float2(lt.dirAndConeOrW.w, lt.rightAndInnerOrH.w));
        }

        // Fast exact view-Z rejection before AABB clamp
        float lViewZ = dot(lPos - camPos, camFwd);
        if (lViewZ + boundRadius < z0 || lViewZ - boundRadius > z1) continue;

        // Exact 3D world-space frustum-AABB vs light-sphere distance check
        float3 closest = clamp(lPos, aabbMin, aabbMax);
        float3 delta = lPos - closest;
        float distSq = dot(delta, delta);
        if (distSq > boundRadius * boundRadius) continue;

        // Upper-bound cluster importance score (nearby bright lamps always beat distant hallway lights)
        float attenR = (type == RT_LIGHT_TYPE_SPOT)
            ? clamp(g_lightAux[i].softX, 1.0, 64.0)
            : ((type == RT_LIGHT_TYPE_RECT_AREA || type == RT_LIGHT_TYPE_EMISSIVE_CARD)
                ? max(lt.dirAndConeOrW.w, lt.rightAndInnerOrH.w)
                : clamp(lt.dirAndConeOrW.w, 1.0, 256.0));
        float r2 = attenR * attenR;
        float score = lum * (r2 / max(r2, distSq));

        if (count < RT_CLUSTER_MAX_LIGHTS) {
            localIdx[count] = i;
            localScore[count] = score;
            if (score < minScore) {
                minScore = score;
                minSlot = count;
            }
            count += 1u;
        } else if (score > minScore) {
            localIdx[minSlot] = i;
            localScore[minSlot] = score;
            minScore = localScore[0];
            minSlot = 0u;
            [unroll]
            for (uint k = 1u; k < RT_CLUSTER_MAX_LIGHTS; ++k) {
                if (localScore[k] < minScore) {
                    minScore = localScore[k];
                    minSlot = k;
                }
            }
        }
    }

    uint base = clusterIdx * RT_CLUSTER_STRIDE_U32;
    g_screenClustersUav[base] = count;
    [loop]
    for (uint k = 0u; k < count; ++k) {
        g_screenClustersUav[base + 1u + k] = localIdx[k];
    }
}

// ============================================================================
// Entry Point 3: RestirDiInitial — RIS Candidate Generation + Initial Visibility Ray
// ============================================================================
[numthreads(8, 8, 1)]
void RestirDiInitial(uint3 id : SV_DispatchThreadID) {
    if (id.x >= g_gridDims.x || id.y >= g_gridDims.y) return;
    uint diIdx = id.y * g_gridDims.x + id.x;

    uint diFlags = asuint(g_diConfig.w);
    bool halfRes = (diFlags & RT_DI_FLAG_HALF_RES) != 0u;
    uint2 fullPx = DiPixelToFullPixel(id.xy, halfRes);

    SurfaceSample s = LoadSurface(fullPx);
    if (!s.valid || g_frame.modeAndFlags.w == 0u) {
        g_outReservoirs[diIdx] = EmptyReservoir(false);
        return;
    }

    DiReservoir r = EmptyReservoir(s.isViewmodel);
    uint rng = WangHash(id.x * 1973u + id.y * 9277u + g_frame.renderDims.z * 26699u + g_frame.renderDims.w * 7919u);

    uint listBase = 0u;
    uint listCount = 0u;
    if (s.isViewmodel) {
        listCount = min(g_vmNearbyLights[0], RT_VM_NEARBY_MAX);
    } else {
        uint tx = min(fullPx.x / RT_SCREEN_TILE_SIZE, g_gridDims.z - 1u);
        uint ty = min(fullPx.y / RT_SCREEN_TILE_SIZE, g_gridDims.w - 1u);
        float zLin = max(dot(s.pos - g_frame.cameraPosAndTime.xyz, g_frame.cameraForwardAndFov.xyz), g_depthSliceParams.x);
        uint slice = ComputeDepthSlice(zLin);
        uint clusterIdx = slice * (g_gridDims.z * g_gridDims.w) + ty * g_gridDims.z + tx;
        listBase = clusterIdx * RT_CLUSTER_STRIDE_U32;
        listCount = min(g_screenClusters[listBase], RT_CLUSTER_MAX_LIGHTS);
    }

    if (listCount == 0u) {
        g_outReservoirs[diIdx] = r;
        return;
    }

    uint numCandidates = clamp(uint(g_diConfig.x + 0.5), 1u, 16u);
    float invSourcePdf = float(listCount); // uniform over cluster lights

    [loop]
    for (uint c = 0u; c < numCandidates; ++c) {
        uint pick = min(uint(NextRand(rng) * float(listCount)), listCount - 1u);
        uint lightIdx = s.isViewmodel ? g_vmNearbyLights[1u + pick] : g_screenClusters[listBase + 1u + pick];
        float2 uv = float2(NextRand(rng), NextRand(rng));
        LightSampleEval ev = EvaluateUnifiedLightSample(lightIdx, s.pos, uv);
        if (!ev.valid) {
            r.mAndFlags = (r.mAndFlags & 0xFFFF0000u) | min((r.mAndFlags & 0xFFFFu) + 1u, 65535u);
            continue;
        }
        float3 d, sp;
        EvalLocalBRDF(s, ev.L, ev.incidentRadiance, d, sp);
        float pHat = Luminance(d * max(s.diffuseColor, float3(0.05, 0.05, 0.05)) + sp);
        uint hash16 = g_lightAux[lightIdx].stableHash16_pad & 0xFFFFu;
        UpdateReservoir(r, lightIdx, hash16, uv, pHat * invSourcePdf, pHat, ev.dist, rng);
    }

    FinalizeReservoir(r);

    // Initial shadow visibility validation ray (zeroes W if occluded so shadows never bleed in reuse)
    if (ReservoirValid(r)) {
        uint winIdx = r.lightIdAndHash & 0xFFFFu;
        float2 winUv = UnpackUnorm16Pair(r.sampleUvPacked);
        LightSampleEval ev = EvaluateUnifiedLightSample(winIdx, s.pos, winUv);
        if (!ev.valid || TraceLocalLightVisibility(s, winIdx, ev) <= 0.0) {
            r.weightSum = 0.0;
        }
    }

    g_outReservoirs[diIdx] = r;
}

// ============================================================================
// Entry Point 4: RestirDiTemporalSpatial — MV Temporal Reuse + 4-Tap Pairwise MIS Spatial
// ============================================================================
[numthreads(8, 8, 1)]
void RestirDiTemporalSpatial(uint3 id : SV_DispatchThreadID) {
    if (id.x >= g_gridDims.x || id.y >= g_gridDims.y) return;
    uint diIdx = id.y * g_gridDims.x + id.x;

    uint diFlags = asuint(g_diConfig.w);
    bool halfRes = (diFlags & RT_DI_FLAG_HALF_RES) != 0u;
    uint2 fullPx = DiPixelToFullPixel(id.xy, halfRes);
    SurfaceSample s = LoadSurface(fullPx);
    DiReservoir center = g_initReservoirs[diIdx];

    if (!s.valid || g_frame.modeAndFlags.w == 0u) {
        g_outReservoirs[diIdx] = EmptyReservoir(false);
        return;
    }

    uint rng = WangHash(id.x * 2654435761u + id.y * 2246822519u + g_frame.renderDims.z * 3266489917u + 131u);
    uint maxM = max(uint(g_diQuality.z + 0.5), 1u);

    // 1. Temporal Reuse via per-pixel screen-space Motion Vectors + StableLightID remap
    bool cameraCut = (g_frame.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u;
    bool enableTemporal = ((diFlags & RT_DI_FLAG_ENABLE_TEMPORAL) != 0u) && !cameraCut && (g_frame.renderDims.z > 0u);
    if (enableTemporal) {
        float4 mv = g_motionVectors.Load(int3(fullPx, 0));
        float2 currUv = (float2(fullPx) + 0.5) / float2(g_frame.renderDims.xy);
        float2 prevUv = currUv + mv.xy;
        if (all(prevUv >= 0.0) && all(prevUv < 1.0)) {
            int2 prevFullPx = clamp(int2(prevUv * float2(g_frame.renderDims.xy)), int2(0, 0), int2(g_frame.renderDims.xy) - 1);
            uint prevMeta = g_prevMatMetaNg.Load(int3(prevFullPx, 0));
            bool prevVM = (prevMeta & RT_GBUF_FLAG_VIEWMODEL) != 0u;
            float3 prevNg = DecodeGeoNormal(prevMeta);
            float prevRawDepth = g_prevDepth.Load(int3(prevFullPx, 0));

            // Strict domain & geometry compatibility check (no VM<->world bleed!)
            bool geomOk = (prevVM == s.isViewmodel)
                       && (prevVM || !IsDepthSky(prevRawDepth))
                       && (abs(dot(prevNg, s.N_g)) > 0.90)
                       && (abs(mv.z) < max(0.05 * s.viewDist, 2.0));

            if (geomOk) {
                uint2 prevDiPx = halfRes ? (uint2(prevFullPx) >> 1u) : uint2(prevFullPx);
                prevDiPx = min(prevDiPx, g_gridDims.xy - 1u);
                DiReservoir prev = g_prevReservoirs[prevDiPx.y * g_gridDims.x + prevDiPx.x];
                bool prevResVM = ((prev.mAndFlags >> 16u) & 1u) != 0u;

                if (prevResVM == s.isViewmodel && (prev.lightIdAndHash & 0xFFFFu) != 0xFFFFu) {
                    uint oldIdx = prev.lightIdAndHash & 0xFFFFu;
                    uint oldHash = (prev.lightIdAndHash >> 16u) & 0xFFFFu;
                    uint remappedIdx = (oldIdx < 2048u) ? g_prevToCurrLight[oldIdx] : RT_INVALID_INDEX;
                    if (remappedIdx < g_frame.modeAndFlags.w &&
                        (g_lightAux[remappedIdx].stableHash16_pad & 0xFFFFu) == oldHash)
                    {
                        uint prevM = min(prev.mAndFlags & 0xFFFFu, min(maxM, 16u));
                        float2 prevLightUv = UnpackUnorm16Pair(prev.sampleUvPacked);
                        float pHatCurr = EvalTargetPdf(s, remappedIdx, prevLightUv);

                        DiReservoir merged = EmptyReservoir(s.isViewmodel);
                        uint centerM = center.mAndFlags & 0xFFFFu;
                        uint totalM = centerM + prevM;

                        // Pairwise MIS temporal combine: cancels tiny prev.targetPdf against large pHatCurr
                        // so grazing normal-map texels can never explode prev.weightSum into fireflies.
                        float misCenter = (totalM > 0u) ? (float(centerM) / float(totalM)) : 1.0;
                        float denomPrev = float(prevM) * prev.targetPdf + float(centerM) * pHatCurr;
                        float misPrev   = (denomPrev > 1e-7) ? ((float(prevM) * prev.targetPdf) / denomPrev) : 0.0;
                        float wCenter   = center.targetPdf * min(center.weightSum, 25.0) * misCenter;
                        float wPrev     = pHatCurr * min(prev.weightSum, 25.0) * misPrev;
                        UpdateReservoir(merged, center.lightIdAndHash & 0xFFFFu, center.lightIdAndHash >> 16u,
                                        UnpackUnorm16Pair(center.sampleUvPacked), wCenter, center.targetPdf, center.sampleDist, rng);
                        UpdateReservoir(merged, remappedIdx, oldHash, prevLightUv, wPrev, pHatCurr, prev.sampleDist, rng);
                        merged.mAndFlags = (merged.mAndFlags & 0xFFFF0000u) | min(totalM, min(maxM, 16u) + centerM);
                        if (merged.targetPdf > 1e-7 && (merged.lightIdAndHash & 0xFFFFu) != 0xFFFFu) {
                            merged.weightSum = min(merged.weightSum / merged.targetPdf, 25.0);
                        } else {
                            merged.weightSum = 0.0;
                        }
                        center = merged;
                    }
                }
            }
        }
    }

    // 2. Spatial Reuse (4 neighbors in 16px disk, Pairwise MIS — Lin et al. 2022)
    if ((diFlags & RT_DI_FLAG_ENABLE_SPATIAL) != 0u) {
        uint numNeighbors = clamp(uint(g_diConfig.y + 0.5), 1u, 6u);
        float radiusPx = max(g_diConfig.z, 2.0) * (halfRes ? 0.5 : 1.0);
        uint centerM = max(center.mAndFlags & 0xFFFFu, 1u);
        uint centerLight = center.lightIdAndHash & 0xFFFFu;
        float2 centerUv = UnpackUnorm16Pair(center.sampleUvPacked);

        DiReservoir combined = EmptyReservoir(s.isViewmodel);
        float canonicalMisWeight = 1.0;
        uint validNeighbors = 0u;
        uint totalM = centerM;

        [loop]
        for (uint n = 0u; n < numNeighbors; ++n) {
            float angle = (float(n) + NextRand(rng)) * (RT_TWO_PI / float(numNeighbors));
            float rad = sqrt(NextRand(rng)) * radiusPx;
            int2 qDi = int2(id.xy) + int2(round(float2(cos(angle), sin(angle)) * rad));
            if (qDi.x < 0 || qDi.y < 0 || qDi.x >= int(g_gridDims.x) || qDi.y >= int(g_gridDims.y)) continue;

            uint2 qFull = DiPixelToFullPixel(uint2(qDi), halfRes);
            SurfaceSample ns = LoadSurface(qFull);
            if (!ns.valid || ns.isViewmodel != s.isViewmodel) continue; // Strict VM isolation
            if (dot(ns.N_g, s.N_g) < 0.90 || dot(ns.N_s, s.N_s) < 0.75) continue;
            if (abs(ns.viewDist - s.viewDist) > max(0.08 * s.viewDist, 4.0)) continue;

            DiReservoir nr = g_initReservoirs[uint(qDi.y) * g_gridDims.x + uint(qDi.x)];
            uint nM = nr.mAndFlags & 0xFFFFu;
            if (nM == 0u) continue;
            validNeighbors += 1u;
            totalM += nM;

            // Pairwise MIS between canonical center & neighbor n
            float pHatCenterAtNeighbor = (centerLight != 0xFFFFu) ? EvalTargetPdf(ns, centerLight, centerUv) : 0.0;
            float mRatioC = float(centerM) / float(centerM + nM);
            float denomC = float(centerM) * center.targetPdf + float(nM) * pHatCenterAtNeighbor;
            canonicalMisWeight += (denomC > 1e-7) ? ((float(centerM) * center.targetPdf) / denomC) : mRatioC;

            uint nLight = nr.lightIdAndHash & 0xFFFFu;
            if (nLight != 0xFFFFu && nr.weightSum > 0.0) {
                float2 nUv = UnpackUnorm16Pair(nr.sampleUvPacked);
                float pHatNeighborAtCenter = EvalTargetPdf(s, nLight, nUv);
                float denomN = float(nM) * nr.targetPdf + float(centerM) * pHatNeighborAtCenter;
                float misN = (denomN > 1e-7) ? ((float(nM) * nr.targetPdf) / denomN) : 0.0;
                float wN = pHatNeighborAtCenter * nr.weightSum * misN;
                UpdateReservoir(combined, nLight, nr.lightIdAndHash >> 16u, nUv, wN, pHatNeighborAtCenter, nr.sampleDist, rng);
            }
        }

        float invK = (centerM > 0u) ? (1.0 / float(validNeighbors + 1u))
                                    : (validNeighbors > 0u ? (1.0 / float(validNeighbors)) : 1.0);
        combined.weightSum *= invK;
        if (centerLight != 0xFFFFu && center.weightSum > 0.0) {
            float wC = center.targetPdf * center.weightSum * (canonicalMisWeight * invK);
            UpdateReservoir(combined, centerLight, center.lightIdAndHash >> 16u, centerUv, wC, center.targetPdf, center.sampleDist, rng);
        }
        combined.mAndFlags = (combined.mAndFlags & 0xFFFF0000u) | min(totalM, maxM * 2u);
        if (combined.targetPdf > 1e-7 && (combined.lightIdAndHash & 0xFFFFu) != 0xFFFFu) {
            combined.weightSum = combined.weightSum / combined.targetPdf;
        } else {
            combined.weightSum = 0.0;
        }
        center = combined;
    }

    g_outReservoirs[diIdx] = center;
}

// ============================================================================
// Entry Point 5: RestirDiFinalShade — Full-Res Validation Ray (or Offline Stratified MIS) + Unified BRDF
// ============================================================================
[numthreads(8, 8, 1)]
void RestirDiFinalShade(uint3 id : SV_DispatchThreadID) {
    uint2 dims = g_frame.renderDims.xy;
    if (id.x >= dims.x || id.y >= dims.y) return;
    int2 px = int2(id.xy);

    SurfaceSample s = LoadSurface(id.xy);
    uint diFlags = asuint(g_diConfig.w);
    bool additive = (diFlags & RT_DI_FLAG_ADDITIVE_TO_SUN) != 0u;

    if (!s.valid || g_frame.modeAndFlags.w == 0u) {
        if (!additive) {
            g_outDirectDiffuse[px] = float4(0.0, 0.0, 0.0, 0.0);
            g_outDirectSpecular[px] = float4(0.0, 0.0, 0.0, 0.0);
        }
        return;
    }

    float3 localDiff = 0.0;
    float3 localSpec = 0.0;
    bool offlineMode = ((diFlags & RT_DI_FLAG_OFFLINE_STRAT) != 0u) || (g_frame.modeAndFlags.x == RT_QUALITY_OFFLINE);

    if (offlineMode) {
        // Offline Movie Mode: Unbiased Stratified Area-Light MIS over top-K lights in pixel cluster
        uint rng = WangHash(id.x * 747796405u + id.y * 2891336453u + g_frame.renderDims.w * 277803737u + g_frame.renderDims.z * 9277u);
        uint listBase = 0u;
        uint listCount = 0u;
        if (s.isViewmodel) {
            listCount = min(g_vmNearbyLights[0], RT_VM_NEARBY_MAX);
        } else {
            uint tx = min(id.x / RT_SCREEN_TILE_SIZE, g_gridDims.z - 1u);
            uint ty = min(id.y / RT_SCREEN_TILE_SIZE, g_gridDims.w - 1u);
            float zLin = max(dot(s.pos - g_frame.cameraPosAndTime.xyz, g_frame.cameraForwardAndFov.xyz), g_depthSliceParams.x);
            uint slice = ComputeDepthSlice(zLin);
            listBase = (slice * (g_gridDims.z * g_gridDims.w) + ty * g_gridDims.z + tx) * RT_CLUSTER_STRIDE_U32;
            listCount = min(g_screenClusters[listBase], RT_CLUSTER_MAX_LIGHTS);
        }

        uint evalCount = min(listCount, clamp(uint(g_diQuality.w + 0.5), 1u, RT_CLUSTER_MAX_LIGHTS));
        [loop]
        for (uint i = 0u; i < evalCount; ++i) {
            uint lightIdx = s.isViewmodel ? g_vmNearbyLights[1u + i] : g_screenClusters[listBase + 1u + i];
            // 2 stratified area samples per hero light per sub-frame
            [unroll]
            for (uint k = 0u; k < 2u; ++k) {
                float2 uv = float2((float(k) + NextRand(rng)) * 0.5, NextRand(rng));
                LightSampleEval ev = EvaluateUnifiedLightSample(lightIdx, s.pos, uv);
                if (!ev.valid) continue;
                float vis = TraceLocalLightVisibility(s, lightIdx, ev);
                if (vis > 0.0) {
                    float3 d, sp;
                    EvalLocalBRDF(s, ev.L, ev.incidentRadiance * (vis * 0.5), d, sp);
                    localDiff += d;
                    localSpec += sp;
                }
            }
        }
        // Remaining cluster tail lights via 1 unbiased stochastic pick
        if (listCount > evalCount) {
            uint tail = listCount - evalCount;
            uint pick = evalCount + min(uint(NextRand(rng) * float(tail)), tail - 1u);
            uint lightIdx = s.isViewmodel ? g_vmNearbyLights[1u + pick] : g_screenClusters[listBase + 1u + pick];
            float2 uv = float2(NextRand(rng), NextRand(rng));
            LightSampleEval ev = EvaluateUnifiedLightSample(lightIdx, s.pos, uv);
            if (ev.valid) {
                float vis = TraceLocalLightVisibility(s, lightIdx, ev);
                if (vis > 0.0) {
                    float3 d, sp;
                    EvalLocalBRDF(s, ev.L, ev.incidentRadiance * (vis * float(tail)), d, sp);
                    localDiff += d;
                    localSpec += sp;
                }
            }
        }
    } else {
        // Interactive Full-Res Local Lighting: Top-4 Deterministic Hero Lights + Exact pHat-Weighted
        // Tail RIS directly from the 31-light screen cluster (or VM nearby list).
        // Eliminates half-res reservoir upsample mottling, stochastic light-switching flicker, and
        // temporal ReSTIR W blowup while keeping outdoor cost at 0 rays and indoor cost <= 5 short rays.
        uint listBase = 0u;
        uint listCount = 0u;
        if (s.isViewmodel) {
            listCount = min(g_vmNearbyLights[0], RT_VM_NEARBY_MAX);
        } else {
            uint tx = min(id.x / RT_SCREEN_TILE_SIZE, g_gridDims.z - 1u);
            uint ty = min(id.y / RT_SCREEN_TILE_SIZE, g_gridDims.w - 1u);
            float zLin = max(dot(s.pos - g_frame.cameraPosAndTime.xyz, g_frame.cameraForwardAndFov.xyz), g_depthSliceParams.x);
            uint slice = ComputeDepthSlice(zLin);
            listBase = (slice * (g_gridDims.z * g_gridDims.w) + ty * g_gridDims.z + tx) * RT_CLUSTER_STRIDE_U32;
            listCount = min(g_screenClusters[listBase], RT_CLUSTER_MAX_LIGHTS);
        }

        if (listCount > 0u) {
            uint rng = WangHash(id.x * 747796405u + id.y * 2891336453u + g_frame.renderDims.z * 277803737u + 131u);
            uint maxHeroes = clamp(uint(g_diTuning.x + 0.5), 1u, 4u);
            bool allowBackfaceSss = (s.sssWeight > 1e-3 && !s.isViewmodel) || (s.matClass == RT_MAT_CLASS_SKIN) || (s.coatWeight > 1e-4);
            float diffReflLum = Luminance(max(s.diffuseColor, float3(0.05, 0.05, 0.05)));
            float specReflLum = max(Luminance(s.specF0), s.coatWeight * 0.12);
            float a2Rank = max(s.roughness * s.roughness, 0.025);

            uint  heroIdx[4]  = { 0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu };
            float heroPHat[4] = { 0.0, 0.0, 0.0, 0.0 };
            uint  tailIdx     = 0xFFFFu;
            float tailPHat    = 0.0;
            float tailSum     = 0.0;
            float2 tailUv     = float2(0.5, 0.5);

            // Fast analytic importance ranking (no acos/SampleSphericalRectangle or full GGX inside
            // the 31-light cluster scan; exact spherical-rect & EvalLocalBRDF run on top-K + RIS tail).
            [loop]
            for (uint i = 0u; i < listCount; ++i) {
                uint lightIdx = s.isViewmodel ? g_vmNearbyLights[1u + i] : g_screenClusters[listBase + 1u + i];
                if (lightIdx >= g_frame.modeAndFlags.w) continue;

                UnifiedLight lt = g_lights[lightIdx];
                uint typeAndFlags = asuint(lt.posAndType.w);
                if ((typeAndFlags & RT_LIGHT_FLAG_INDIRECT_ONLY) != 0u) continue;
                float ltLum = Luminance(lt.colorAndRange.rgb);
                if (ltLum <= 1e-6) continue;

                uint ltType = typeAndFlags & 0xFFu;
                bool isRect = (ltType == RT_LIGHT_TYPE_RECT_AREA || ltType == RT_LIGHT_TYPE_EMISSIVE_CARD);

                float3 toL = lt.posAndType.xyz - s.pos;
                float dist2 = dot(toL, toL);
                float range = max(lt.colorAndRange.a, 1.0);
                float halfW = isRect ? max(lt.dirAndConeOrW.w, 0.5) : 0.0;
                float halfH = isRect ? max(lt.rightAndInnerOrH.w, 0.5) : 0.0;
                float halfDiag = isRect ? length(float2(halfW, halfH)) : 0.0;
                float maxBound = range + halfDiag;
                if (dist2 > maxBound * maxBound || dist2 <= 1e-8) continue;

                float invDist = rsqrt(dist2);
                float dist = dist2 * invDist;
                float3 L = toL * invDist;

                float incLum = 0.0;
                if (isRect) {
                    float3 lDir = lt.dirAndConeOrW.xyz;
                    float frontCos = dot(-L, lDir);
                    bool twoSided = (typeAndFlags & RT_LIGHT_FLAG_TWO_SIDED) != 0u;
                    float emitCos = twoSided ? abs(frontCos) : frontCos;
                    if (emitCos <= 1e-4) continue;
                    float effDist = max(dist - halfDiag * 0.5, 1.0);
                    float tR = saturate(1.0 - effDist / range);
                    float win = tR * tR * (3.0 - 2.0 * tR);
                    float area = 4.0 * halfW * halfH;
                    float solidApprox = min(area * emitCos / max(dist2 + area * 0.25, 1.0), RT_TWO_PI);
                    incLum = ltLum * solidApprox * win;
                } else {
                    if (dist >= range) continue;
                    float spotAtten = 1.0;
                    float attenR = clamp(lt.dirAndConeOrW.w, 1.0, 256.0);
                    if (ltType == RT_LIGHT_TYPE_SPOT) {
                        float cosOuter = lt.dirAndConeOrW.w;
                        float cosInner = lt.rightAndInnerOrH.w;
                        spotAtten = smoothstep(cosOuter, max(cosInner, cosOuter + 1e-4), dot(-L, lt.dirAndConeOrW.xyz));
                        if (spotAtten <= 1e-5) continue;
                        attenR = clamp(g_lightAux[lightIdx].softX, 1.0, 64.0);
                    }
                    float tR = saturate(1.0 - dist / range);
                    float win = tR * tR * (3.0 - 2.0 * tR);
                    float r2 = attenR * attenR;
                    incLum = ltLum * (r2 / max(r2, dist2)) * win * spotAtten;
                }

                float ndl = dot(s.N_s, L);
                if (!allowBackfaceSss && ndl * dist <= -(halfDiag + 0.5)) continue;
                float ndlEff = isRect ? saturate(ndl + halfDiag * invDist) : max(ndl, 0.0);
                float diffResp = (s.matClass == RT_MAT_CLASS_SKIN) ? saturate((ndl + 0.18) / 1.18) : ndlEff;
                if (allowBackfaceSss && s.sssWeight > 1e-3 && ndl < 0.0) {
                    diffResp = max(diffResp, saturate(-ndl) * s.sssWeight * 0.35);
                }
                float specResp = 0.0;
                if (ndlEff > 0.0) {
                    float3 H = normalize(s.V + L);
                    float ndh = saturate(dot(s.N_s, H));
                    float dDen = (ndh * ndh) * (a2Rank - 1.0) + 1.0;
                    specResp = min((a2Rank * RT_INV_PI) / max(dDen * dDen, 1e-4), 4.0) * specReflLum;
                }
                float pHat = incLum * (diffResp * diffReflLum * RT_INV_PI + specResp);
                if (pHat <= 1.5e-3) continue;

                uint  evictIdx  = lightIdx;
                float evictPHat = pHat;
                [unroll]
                for (uint h = 0u; h < 4u; ++h) {
                    if (h >= maxHeroes) break;
                    if (evictPHat > heroPHat[h]) {
                        uint  tmpIdx  = heroIdx[h];
                        float tmpPHat = heroPHat[h];
                        heroIdx[h]    = evictIdx;
                        heroPHat[h]   = evictPHat;
                        evictIdx      = tmpIdx;
                        evictPHat     = tmpPHat;
                    }
                }
                if (evictIdx != 0xFFFFu && evictPHat > 1.5e-3) {
                    tailSum += evictPHat;
                    if (NextRand(rng) * tailSum < evictPHat) {
                        tailIdx  = evictIdx;
                        tailPHat = evictPHat;
                        tailUv   = SampleLightDisk(id.xy, g_frame.renderDims.z, evictIdx);
                    }
                }
            }

            // 1) Shade Top-K tiered hero lights (Perf=1, Balanced=2, High=4) with blue-noise bulb penumbra
            [unroll]
            for (uint h = 0u; h < 4u; ++h) {
                if (h >= maxHeroes) break;
                uint lightIdx = heroIdx[h];
                if (lightIdx == 0xFFFFu) break;
                // Keep the two area samples in Cycles preview but spend them on
                // the strongest lights, independent of cluster insertion order.
                uint samples = (diFlags & RT_DI_FLAG_PREVIEW) != 0u ? 2u : 1u;
                [loop]
                for (uint k = 0u; k < samples; ++k) {
                    float2 uv = SampleLightDisk(id.xy, g_frame.renderDims.z * samples + k, lightIdx);
                    if (samples == 2u) uv.x = 0.5 * (uv.x + float(k));
                    LightSampleEval ev = EvaluateUnifiedLightSample(lightIdx, s.pos, uv);
                    if (!ev.valid) continue;
                    float vis = TraceLocalLightVisibility(s, lightIdx, ev);
                    if (vis > 0.0) {
                        float3 d, sp;
                        EvalLocalBRDF(s, ev.L, ev.incidentRadiance * (vis / float(samples)), d, sp);
                        localDiff += d;
                        localSpec += sp;
                    }
                }
            }

            // 2) Shade 1 unbiased pHat-weighted RIS tail light when >K active lights contribute >= 2% (5% Perf)
            float minTailThresh = max(1.5e-3, heroPHat[0] * ((maxHeroes == 1u) ? 0.05 : 0.02));
            if (tailIdx != 0xFFFFu && tailPHat > 1.5e-3 && tailSum >= minTailThresh) {
                LightSampleEval ev = EvaluateUnifiedLightSample(tailIdx, s.pos, tailUv);
                if (ev.valid) {
                    float vis = TraceLocalLightVisibility(s, tailIdx, ev);
                    if (vis > 0.0) {
                        float wTail = min(tailSum / tailPHat, 8.0);
                        float3 d, sp;
                        EvalLocalBRDF(s, ev.L, ev.incidentRadiance * (vis * wTail), d, sp);
                        localDiff += d;
                        localSpec += sp;
                    }
                }
            }

            // Hue-preserving firefly ceiling so specular right beside bulbs never explodes Bloom
            float dLum = Luminance(localDiff);
            if (dLum > 32.0) localDiff *= (32.0 / dLum);
            float sLum = Luminance(localSpec);
            if (sLum > 16.0) localSpec *= (16.0 / sLum);
        }
    }

    if (additive) {
        float4 prevDiff = g_outDirectDiffuse[px];
        float4 prevSpec = g_outDirectSpecular[px];
        g_outDirectDiffuse[px] = float4(prevDiff.rgb + localDiff, prevDiff.a);
        g_outDirectSpecular[px] = float4(prevSpec.rgb + localSpec, prevSpec.a);
    } else {
        g_outDirectDiffuse[px] = float4(localDiff, 1.0);
        g_outDirectSpecular[px] = float4(localSpec, 1.0);
    }
}
