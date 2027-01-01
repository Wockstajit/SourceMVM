// Comprehensive Unit & Real D3D11 WARP GPU Integration Tests for
// Filmmaker::RtLighting G-Buffer Math, 1-Variant SM5.0 DXBC MRT Rewriter,
// Persistent Disk Cache, IndependentBlendEnable Decals, MSAA Nearest-Depth
// Resolve, Exact Metal Recovery, and Static + Dynamic Motion Vectors.
//
// Compile & run with MSVC x64:
//   cl /nologo /std:c++17 /EHsc /W4 /WX /DUNICODE /D_UNICODE
//      Automation/tests/rt-gbuffer-math-tests.cpp
//      AfxHookSource2/Filmmaker/RtLighting/RtGBuffer.cpp
//      /Fe:rt-gbuffer-math-tests.exe
//      d3d11.lib dxgi.lib d3dcompiler.lib dxguid.lib
#define NOMINMAX
#include "../../AfxHookSource2/Filmmaker/RtLighting/RtLightingAbi.h"
#include "../../AfxHookSource2/Filmmaker/RtLighting/RtGBufferMath.h"
#include "../../AfxHookSource2/Filmmaker/RtLighting/RtGBufferShaders.h"
#include "../../AfxHookSource2/Filmmaker/RtLighting/RtGBuffer.h"
#include "../../AfxHookSource2/Filmmaker/Environment/EnvironmentNativePostMath.h"

#include <windows.h>
#include <d3d11_1.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace Filmmaker::RtLighting;

namespace {

int g_failures = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool Near(float a, float b, float eps = 1e-3f) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

RtFloat4x4 MakeOrthoWorldToClip(float halfW, float halfH, float nearZ, float farZ, bool reversed) {
    // Camera at origin looking down +Z, X right, Y up.
    RtFloat4x4 m{};
    m.m[0][0] = 1.0f / halfW;
    m.m[1][1] = 1.0f / halfH;
    if (!reversed) {
        m.m[2][2] = 1.0f / (farZ - nearZ);
        m.m[2][3] = -nearZ / (farZ - nearZ);
    } else {
        m.m[2][2] = -1.0f / (farZ - nearZ);
        m.m[2][3] = farZ / (farZ - nearZ);
    }
    m.m[3][3] = 1.0f;
    return m;
}

// ============================================================================
// 1. Exact (DiffuseColor, SpecularF0) -> (BaseColor, Metallic) Solver Tests
// ============================================================================
void TestReflectionStability() {
    Check(RtReflectionSlopeScale(.015f, false) == 0.0f &&
          RtReflectionSlopeScale(.045f, false) == 0.0f &&
          Near(RtReflectionSlopeScale(.0825f, false), .5f) &&
          RtReflectionSlopeScale(.12f, false) == 1.0f &&
          RtReflectionSlopeScale(.02f, true) == 1.0f,
          "flat water is stable, rough and offline reflections retain their spread");
    Check(RtReflectionSelfShell(.99f, .2f, .22f) &&
          !RtReflectionSelfShell(0, .2f, .22f) &&
          !RtReflectionSelfShell(-1, .2f, .22f) &&
          !RtReflectionSelfShell(1, .5f, .35f) &&
          !RtReflectionSelfShell(1, .1f, 2.4f),
          "adjacent, opposite and separate locker panels stay opaque");
    const float pi = 3.14159265f;
    Check(Near(RtGiResolveGain(true, .9f, pi / .3f), 1.0f) &&
          Near(RtGiResolveGain(true, .1f, pi / .8f), 1.0f) &&
          Near(RtGiResolveGain(false, .25f, pi / .5f), .5f) &&
          Near(RtGiResolveGain(false, .9f, pi / .3f), 1.5f),
          "unshifted GI does not reweight a close hit by the displaced ray origin");
    for (float floorLum : {.06f, .16f}) {
        Check(RtIsolatedRayScale(4, .002f, .002f, floorLum) < .09f &&
              RtIsolatedRayScale(4, 4, .002f, floorLum) == 1 &&
              RtIsolatedRayScale(4, .002f, 3, floorLum) == 1 &&
              RtIsolatedRayScale(0, 0, 0, floorLum) == 1 &&
              RtIsolatedRayScale(floorLum, 0, 0, floorLum) == 1,
              "suppress isolated flashes but preserve continuous light and supported glints");
        float last = 0;
        for (int i = 0; i < 1024; ++i) {
            float x = float(i) / 16;
            float y = x * RtIsolatedRayScale(x, .005f, .012f, floorLum);
            Check(y >= last && y <= x, "single-ray response is monotone and never adds light");
            last = y;
        }
    }
}

void TestStillFramesAndPathTracing() {
    Check(Near(RtShadowReceiverBias(18, true, 1), 0.015f) &&
          Near(RtShadowReceiverBias(1000, true, 1), 0.12f) &&
          Near(RtShadowReceiverBias(8192, true, 1), 0.25f) &&
          RtShadowReceiverBias(8192, false, 1) > 8.0f, "reversed depth keeps distant map shadows attached");
    // 64 threads/ray group or one 8x8 glass tile per group, including the D3D12 boundary.
    for (uint32_t groups : {0u, 1u, 1024u, 65535u, 65536u, 77400u, 129600u, 518400u}) {
        const uint32_t x = RtQueueGroupsX(groups), y = RtQueueGroupsY(groups);
        Check(x <= 65535u && y <= 65535u && x * y >= groups, "indirect dispatch fits D3D12");
        Check(groups == 0u || x * (y - 1u) < groups, "no redundant queue rows");
        for (uint32_t i = 0; i < groups; ++i) {
            if (RtQueueIndex(i % x, i / x, 1u) != i ||
                RtQueueIndex(64u * (i % x) + 63u, i / x, 64u) != i * 64u + 63u) {
                Check(false, "indirect dispatch covers every tile and ray group exactly once");
                break;
            }
        }
    }
    Check(RtEffectiveFramePreset(RT_QUALITY_OFFLINE, false) == RT_QUALITY_BALANCED &&
          RtEffectiveFramePreset(RT_QUALITY_OFFLINE, true) == RT_QUALITY_OFFLINE &&
          RtEffectiveFramePreset(RT_QUALITY_HIGH, true) == RT_QUALITY_HIGH &&
          RtEffectiveFramePreset(RT_QUALITY_PERF, false) == RT_QUALITY_PERF, "Cycles preview preserves capture presets");
    Check(!RtRenderJobWantsRawSamples(32u, 1u) && RtRenderJobWantsRawSamples(64u, 1u) &&
          RtRenderJobWantsRawSamples(8u, 8u), "a default Cycles job is denoised, 64 samples or shutter blur stay raw");

    // Recover an asymmetric reversed-Z projection at a displaced camera facing +X.
    RtLightingFrameParams f{};
    f.cameraPosAndTime = {3000.0f, -2000.0f, 100.0f, 0.0f};
    RtFloat4x4 wv{};
    wv.m[0][0] = wv.m[1][1] = wv.m[2][2] = 0.0f;
    wv.m[0][2] = 1.0f; wv.m[1][0] = -1.0f; wv.m[2][1] = 1.0f;
    RtFloat4x4 p{};
    Check(!RtCapturedViewToClip(f, wv, p), "synthetic identity falls back to derived projection");
    const float captured[4][4] = {
        {0.125f, -1.25f, 0, -2875.0f},
        {-0.25f, 0, 2.0f, 550.0f},
        {0, 0, 0, 2.5f},
        {1.0f, 0, 0, -3000.0f}
    };
    std::memcpy(f.viewProj.m, captured, sizeof(captured));
    Check(RtCapturedViewToClip(f, wv, p) && Near(p.m[0][0], 1.25f) && Near(p.m[1][1], 2.0f) &&
          Near(p.m[2][0], 0.125f) && Near(p.m[2][1], -0.25f) && Near(p.m[3][2], 2.5f) &&
          Near(p.m[2][3], 1.0f) && Near(p.m[3][0], 0.0f), "RR uses exact captured lens and depth");
    Check(!RtStationaryProjection(f), "moving camera requires actual reprojection");
    const auto pan = RtDlssHistoryForFrame(f, true, 22u, 23u, false);
    Check(pan.reprojectRays && !pan.blendStillColor, "panning retains ray rejection without blending color");
    f.prevViewProj = f.viewProj;
    Check(RtStationaryProjection(f), "identical camera has zero world motion");
    const auto still = RtDlssHistoryForFrame(f, true, 23u, 24u, false);
    Check(still.reprojectRays && still.blendStillColor, "both histories are usable after stopping");
    Check(!RtDlssHistoryForFrame(f, false, 23u, 24u, false).reprojectRays &&
          !RtDlssHistoryForFrame(f, true, 23u, 25u, false).reprojectRays &&
          !RtDlssHistoryForFrame(f, true, 23u, 24u, true).reprojectRays,
          "missing data, skipped frame and explicit reset invalidate ray history");
    f.modeAndFlags.z = RT_DIRTY_LIGHTS;
    const auto relit = RtDlssHistoryForFrame(f, true, 23u, 24u, false);
    Check(!relit.reprojectRays && !relit.blendStillColor, "lighting changes take effect immediately");
    f.modeAndFlags.z = 0u;
    f.jitterAndShutter.x = 0.25f;
    Check(!RtStationaryProjection(f), "preserve subpixel jitter differences");
    const auto jittered = RtDlssHistoryForFrame(f, true, 0xffffffffu, 0u, false);
    Check(jittered.reprojectRays && !jittered.blendStillColor, "jitter and frame counter wrap permit reprojection");
    Check(RtSameViewmodelPoseStream(1, 1, true, true, true) && !RtSameViewmodelPoseStream(1, 2, true, true, true) &&
          !RtSameViewmodelPoseStream(1, 1, true, false, true) && !RtSameViewmodelPoseStream(1, 1, false, true, true),
          "weapon swap, missing pose and camera cut break hand history");

    Check(Near(RtStillHistoryWeight(0, 0, 24, 0.01f), 0.78f) &&
          RtStillHistoryWeight(0.25f, 0, 24, 0) == 0 &&
          RtStillHistoryWeight(0, 0.2f, 24, 0) == 0 &&
          RtStillHistoryWeight(0, 0, 24, 0.26f) == 0 &&
          RtStillHistoryWeight(0, 48, 24, 0) == 0, "reject motion, disocclusion, lighting and domain changes");
    float filtered = 0.5f;
    double energy = 0.0;
    for (int i = 0; i < 100; ++i) {
        float current = i % 2 ? 0.51f : 0.49f;
        filtered += (current - filtered) * (1.0f - RtStillHistoryWeight(0, 0, 24, std::fabs(current-filtered)/0.5f));
        energy += (filtered - 0.5f) * (filtered - 0.5f);
    }
    Check(energy < 0.0005, "stable pixel suppresses small alternating noise");

    // Sample two axes even at indices too large for float(frameIndex) to advance.
    for (uint32_t axis = 0; axis < 2; ++axis) {
        double mean = 0.0, correlation = 0.0;
        for (uint32_t i = 0u; i < 8192u; ++i) {
            const uint32_t frame = 0x40000000u + i;
            double a = RtDiskPhase(88, 234, 4, frame, axis) / 16777216.0;
            mean += a;
            double s = RtDiskPhase(i % 128, i / 128, 4, frame, axis) / 16777216.0;
            double t = RtDiskPhase(i % 128 + 1, i / 128 + 1, 4, frame, axis) / 16777216.0;
            correlation += (s - 0.5) * (t - 0.5);
        }
        Check(std::abs(mean / 8192 - 0.5) < 0.001 && std::abs(correlation * 12 / 8192) < 0.05,
              "shadow samples remain distributed without diagonal correlation in long sessions");
    }
}

void TestMetalSolver() {
    // Case A: Pure gold metal (M = 1, DiffuseColor = 0, SpecularF0 = (1.0, 0.78, 0.34))
    {
        auto r = RecoverBaseColorAndMetallic({0.0f, 0.0f, 0.0f}, {1.0f, 0.78f, 0.34f}, false);
        Check(Near(r.metallic, 1.0f, 1e-4f), "Pure gold metal recovers Metallic=1.0 without div-by-zero");
        Check(Near(r.baseColor.x, 1.0f) && Near(r.baseColor.y, 0.78f) && Near(r.baseColor.z, 0.34f),
              "Pure gold metal recovers BaseColor=SpecularF0");
    }
    // Case B: Pure black iron (M = 1, DiffuseColor = 0, SpecularF0 = (0.03, 0.03, 0.03) < 0.04!)
    {
        auto r = RecoverBaseColorAndMetallic({0.0f, 0.0f, 0.0f}, {0.03f, 0.03f, 0.03f}, false);
        Check(Near(r.metallic, 1.0f, 1e-4f), "Pure black iron recovers Metallic=1.0");
        Check(Near(r.baseColor.x, 0.03f) && Near(r.baseColor.y, 0.03f) && Near(r.baseColor.z, 0.03f),
              "Pure black iron recovers BaseColor=0.03");
    }
    // Case C: Pure white dielectric plaster (M = 0, BaseColor = 0.8, F0 = 0.04)
    {
        auto r = RecoverBaseColorAndMetallic({0.8f, 0.8f, 0.8f}, {0.04f, 0.04f, 0.04f}, false);
        Check(Near(r.metallic, 0.0f, 1e-4f), "White dielectric recovers Metallic=0.0");
        Check(Near(r.baseColor.x, 0.8f) && Near(r.baseColor.y, 0.8f) && Near(r.baseColor.z, 0.8f),
              "White dielectric recovers BaseColor=0.8");
    }
    // Case D: Dark charcoal dielectric (M = 0, BaseColor = 0.03 < F0_diel = 0.04!)
    {
        auto r = RecoverBaseColorAndMetallic({0.03f, 0.025f, 0.02f}, {0.04f, 0.04f, 0.04f}, false);
        Check(Near(r.metallic, 0.0f, 1e-4f), "Dark charcoal dielectric (B < F0_diel) recovers Metallic=0.0");
        Check(Near(r.baseColor.x, 0.03f) && Near(r.baseColor.y, 0.025f) && Near(r.baseColor.z, 0.02f),
              "Dark charcoal dielectric recovers exact dark BaseColor");
    }
    // Case E: Half-metallic copper (M = 0.5, B = (0.6, 0.35, 0.2), F0_diel = 0.04)
    {
        const RtFloat3 B{0.6f, 0.35f, 0.2f};
        const float M = 0.5f;
        const RtFloat3 D{B.x * (1.0f - M), B.y * (1.0f - M), B.z * (1.0f - M)};
        const RtFloat3 F{0.04f * (1.0f - M) + B.x * M, 0.04f * (1.0f - M) + B.y * M, 0.04f * (1.0f - M) + B.z * M};
        auto r = RecoverBaseColorAndMetallic(D, F, false);
        Check(Near(r.metallic, 0.5f, 1e-3f), "Half-metallic copper recovers Metallic=0.5");
        Check(Near(r.baseColor.x, 0.6f, 2e-3f) && Near(r.baseColor.y, 0.35f, 2e-3f) && Near(r.baseColor.z, 0.2f, 2e-3f),
              "Half-metallic copper recovers BaseColor");
    }
    // Case F: csgo_weapon F0_diel = 0.02 (both dielectric polymer grip and brushed steel slide)
    {
        auto grip = RecoverBaseColorAndMetallic({0.12f, 0.12f, 0.13f}, {0.02f, 0.02f, 0.02f}, true);
        Check(Near(grip.metallic, 0.0f, 1e-4f) && Near(grip.baseColor.x, 0.12f),
              "csgo_weapon F0=0.02 polymer grip recovers M=0");
        const RtFloat3 B{0.72f, 0.70f, 0.68f};
        const float M = 0.85f;
        const RtFloat3 D{B.x * (1.0f - M), B.y * (1.0f - M), B.z * (1.0f - M)};
        const RtFloat3 F{0.02f * (1.0f - M) + B.x * M, 0.02f * (1.0f - M) + B.y * M, 0.02f * (1.0f - M) + B.z * M};
        auto slide = RecoverBaseColorAndMetallic(D, F, true);
        Check(Near(slide.metallic, 0.85f, 1e-3f) && Near(slide.baseColor.x, 0.72f, 2e-3f),
              "csgo_weapon F0=0.02 brushed steel recovers M=0.85 and BaseColor");
    }
    // Case G: Dense sweep over M in [0,1] x B in [0.06, 1.0] for both F0=0.04 and F0=0.02
    for (int wf = 0; wf < 2; ++wf) {
        const bool weapon = (wf == 1);
        const float f0 = weapon ? 0.02f : 0.04f;
        for (int mi = 0; mi <= 10; ++mi) {
            const float M = float(mi) * 0.1f;
            for (int bi = 1; bi <= 10; ++bi) {
                const float bx = 0.06f + 0.09f * float(bi);
                const float by = bx * 0.7f;
                const float bz = bx * 0.4f;
                const RtFloat3 D{bx * (1.0f - M), by * (1.0f - M), bz * (1.0f - M)};
                const RtFloat3 F{f0 * (1.0f - M) + bx * M, f0 * (1.0f - M) + by * M, f0 * (1.0f - M) + bz * M};
                auto r = RecoverBaseColorAndMetallic(D, F, weapon);
                Check(Near(r.metallic, M, 2e-3f), "Dense sweep metallic recovery");
                Check(Near(r.baseColor.x, bx, 3e-3f) && Near(r.baseColor.y, by, 3e-3f) && Near(r.baseColor.z, bz, 3e-3f),
                      "Dense sweep BaseColor recovery");
            }
        }
    }
    // Case H: NaN / negative inputs do not produce NaN
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        auto r = RecoverBaseColorAndMetallic({nan, -1.0f, 0.0f}, {nan, 0.0f, -2.0f}, false);
        Check(std::isfinite(r.metallic) && std::isfinite(r.baseColor.x), "Metal solver sanitizes NaN/negative inputs");
    }
}

// ============================================================================
// 2. 16-Bit snorm8x2 Octahedral N_g & o4 Bit-Layout Tests
// ============================================================================
void TestOctNormalAndMetaPacking() {
    const RtFloat3 dirs[] = {
        { 1.0f,  0.0f,  0.0f}, {-1.0f,  0.0f,  0.0f},
        { 0.0f,  1.0f,  0.0f}, { 0.0f, -1.0f,  0.0f},
        { 0.0f,  0.0f,  1.0f}, { 0.0f,  0.0f, -1.0f},
        { 1.0f,  1.0f,  1.0f}, {-1.0f,  1.0f,  1.0f},
        { 1.0f, -1.0f,  1.0f}, {-1.0f, -1.0f,  1.0f},
        { 1.0f,  1.0f, -1.0f}, {-1.0f,  1.0f, -1.0f},
        { 1.0f, -1.0f, -1.0f}, {-1.0f, -1.0f, -1.0f},
        { 0.31f, -0.87f, -0.38f}, {-0.62f, 0.21f, -0.75f},
        { 0.99f,  0.10f, -0.02f}, {-0.05f, -0.99f, -0.04f}
    };
    float maxAngleDeg = 0.0f;
    for (const auto& d : dirs) {
        const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const RtFloat3 n{d.x / len, d.y / len, d.z / len};
        const uint32_t o4 = RtPackGBufferMeta(
            RT_MAT_CLASS_WEAPON_METAL,
            RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_WEAPON_F0_02 | RT_GBUF_FLAG_HAS_EMISSIVE,
            n.x, n.y, n.z);
        Check(RtGBufferMatClass(o4) == RT_MAT_CLASS_WEAPON_METAL, "o4[3:0] preserves MaterialClass");
        Check(RtGBufferFlags(o4) == (RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_WEAPON_F0_02 | RT_GBUF_FLAG_HAS_EMISSIVE),
              "o4[15:4] preserves RT_GBUF_FLAG_*");
        const RtFloat3 u = RtGBufferGeoNormal(o4);
        const float dotp = std::clamp(n.x * u.x + n.y * u.y + n.z * u.z, -1.0f, 1.0f);
        const float angleDeg = std::acos(dotp) * (180.0f / 3.14159265f);
        maxAngleDeg = std::max(maxAngleDeg, angleDeg);
        Check(angleDeg < 1.0f, "snorm8x2 octahedral N_g angular error < 1 deg");
    }
    std::printf("  [OK] snorm8x2 octahedral N_g max error = %.3f deg\n", maxAngleDeg);

    // Degenerate zero vector maps cleanly to +Z
    const RtFloat3 defN = RtUnpackOctNormal8x2Bits(RtPackOctNormal8x2Bits(0.0f, 0.0f, 0.0f));
    Check(Near(defN.z, 1.0f, 1e-2f), "Zero N_g maps cleanly to +Z");
}

// ============================================================================
// 3. Reversible HDR Uncompression, Depth Polarity & Dynamic Draw Matching
// ============================================================================
void TestHdrDepthAndDynamicMatcher() {
    // Reversible HDR roundtrip across 0.01 .. 100.0 nits
    for (float peak : {0.0f, 0.01f, 0.5f, 2.0f, 15.0f, 100.0f}) {
        const RtFloat3 lin{peak, peak * 0.45f, peak * 0.12f};
        const RtFloat3 comp = CompressNativeHdr(lin);
        const RtFloat3 dec  = UncompressNativeHdr(comp, true);
        Check(Near(dec.x, lin.x, std::max(1e-3f, lin.x * 1e-3f)) &&
              Near(dec.y, lin.y, std::max(1e-3f, lin.y * 1e-3f)) &&
              Near(dec.z, lin.z, std::max(1e-3f, lin.z * 1e-3f)),
              "Reversible HDR compress/uncompress roundtrip");
    }

    // Polarity-aware glass comparison & depth bias
    Check(GlassDepthComparisonFunc(false) == D3D11_COMPARISON_LESS_EQUAL, "Forward-Z glass uses LESS_EQUAL");
    Check(GlassDepthComparisonFunc(true)  == D3D11_COMPARISON_GREATER_EQUAL, "Reverse-Z glass uses GREATER_EQUAL");
    Check(DynamicVelocityDepthBias(false) < 0 && DynamicVelocityDepthBias(true) > 0, "Depth bias polarity matches Z direction");
    Check(IsViewmodelViewport(0.0f, 0.1f, false) && IsViewmodelViewport(0.0f, 0.1f, true),
          "CS2 hardware viewmodel viewport is always [0, 0.1]");
    Check(IsSkybox3DViewport(0.95f, 1.0f, false) && IsSkybox3DViewport(0.0f, 0.05f, true), "3D skybox viewport detection");

    // Cross-frame dynamic matching survives frustum culling index shifts & detects teleportation
    std::vector<DynamicDrawSignature> prev = {
        {101, 0, 1, 10, 20, 300, 0, 150, {100.0f, 0.0f, 50.0f}},   // Player A (culled in curr)
        {102, 0, 1, 11, 21, 300, 0, 150, {200.0f, 0.0f, 50.0f}},   // Player B (shifted from idx 1 -> idx 0!)
        {0,   0, 2, 30, 40, 120, 0,  60, {300.0f, 0.0f, 50.0f}},   // Unmodeled prop C (moved 5 HU)
        {0,   0, 2, 31, 41, 120, 0,  60, {400.0f, 0.0f, 50.0f}},   // Prop D (teleported 500 HU -> disoccluded)
    };
    std::vector<DynamicDrawSignature> curr = {
        {102, 0, 1, 11, 21, 300, 0, 150, {204.0f, 0.0f, 50.0f}},   // Player B at idx 0
        {0,   0, 2, 30, 40, 120, 0,  60, {305.0f, 0.0f, 50.0f}},   // Prop C at idx 1
        {0,   0, 2, 31, 41, 120, 0,  60, {900.0f, 0.0f, 50.0f}},   // Prop D teleported
    };
    auto matches = MatchDynamicDraws(prev, curr, 1.0f / 64.0f);
    Check(matches.size() == 3 && !matches[0].disoccluded && matches[0].prevIndex == 1,
          "Tier-1 entityHandle match survives frustum-culling index shift");
    Check(!matches[1].disoccluded && matches[1].prevIndex == 2,
          "Fallback VB/IB + nearest-centroid match survives index shift");
    Check(matches[2].disoccluded && matches[2].prevIndex == -1,
          "Teleported draw exceeds displacement gate and flags disoccluded");
}

// Eye-relative world position of a viewmodel clip point, as the RT shaders compute it.
static RtFloat3 ViewmodelOffset(const RtFloat4x4& m, float x, float y, float z) {
    float h[4], e[4];
    for (int r = 0; r < 4; ++r) {
        h[r] = m.m[r][0] * x + m.m[r][1] * y + m.m[r][2] * z + m.m[r][3];
        e[r] = m.m[r][2];
    }
    return {h[0] / h[3] - e[0] / e[3], h[1] / h[3] - e[1] / e[3], h[2] / h[3] - e[2] / e[3]};
}

void TestLateViewmodelMatrixFollowsTheCamera() {
    // A clip-to-view unprojection (x right, y up, z forward): w = 0 is the eye at z = 1, and z = 1 lands
    // on a plane ahead.
    RtFloat4x4 unproject{};
    const float rows[4][4] = {{0.9f, 0, 0, 0}, {0, 0.5f, 0, 0}, {0, 0, 0, 1}, {0, 0, -0.999f, 1}};
    std::memcpy(unproject.m, rows, sizeof(rows));
    const auto yawed = [](float degrees) {
        const float a = degrees * 3.14159265f / 180.0f;
        return RtCameraBasis{{std::sin(a), -std::cos(a), 0}, {0, 0, 1}, {std::cos(a), std::sin(a), 0}};
    };
    const RtCameraBasis then = yawed(10.0f), now = yawed(55.0f);
    // The game's matrix as it was when the camera stood at `then`, with the eye somewhere in the world.
    RtFloat4x4 captured = RtViewmodelClipToWorld(unproject, then);
    const float eyeAt[3] = {800.0f, -350.0f, 64.0f};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) captured.m[r][c] += eyeAt[r] * captured.m[3][c];

    RtFloat4x4 view{};
    Check(RtViewmodelViewFromClip(captured, then, view), "A viewmodel matrix with an eye converts to view space");
    const RtFloat3 got = ViewmodelOffset(RtViewmodelClipToWorld(view, now), 0.3f, -0.4f, 0.5f);
    const RtFloat3 want = ViewmodelOffset(RtViewmodelClipToWorld(unproject, now), 0.3f, -0.4f, 0.5f);
    const RtFloat3 stale = ViewmodelOffset(captured, 0.3f, -0.4f, 0.5f);
    Check(Near(got.x, want.x) && Near(got.y, want.y) && Near(got.z, want.z),
          "Weapon positions follow this frame's camera, not the one the matrix was drawn with");
    Check(!Near(stale.x, want.x) || !Near(stale.y, want.y), "The late matrix alone would have misplaced them");

    // Weapon motion between two frames of a turn: last frame's projection in this frame's axes gives the
    // same point for the same pixel, so the weapon does not move on screen. In last frame's axes it would.
    const RtFloat3 thisFrame = ViewmodelOffset(RtViewmodelClipToWorld(view, now), 0.3f, -0.4f, 0.5f);
    const RtFloat3 lastInThisAxes = ViewmodelOffset(RtViewmodelClipToWorld(unproject, now), 0.3f, -0.4f, 0.5f);
    const RtFloat3 lastInOldAxes = ViewmodelOffset(RtViewmodelClipToWorld(unproject, then), 0.3f, -0.4f, 0.5f);
    Check(Near(thisFrame.x, lastInThisAxes.x) && Near(thisFrame.y, lastInThisAxes.y) &&
              Near(thisFrame.z, lastInThisAxes.z),
          "A camera turn leaves the weapon still on screen");
    Check(!Near(thisFrame.x, lastInOldAxes.x) || !Near(thisFrame.y, lastInOldAxes.y),
          "Last frame's axes would have made the weapon slide during a turn");

    // Recoil: the weapon turns and shifts in front of a camera that also turned. A point of the weapon that
    // unprojects from this clip position now must come from the same clip position last frame once the
    // weapon carried it, measured in the pose it had then.
    const auto quatZ = [](float degrees, float (&q)[4]) {
        const float a = degrees * 3.14159265f / 360.0f;
        q[0] = 0; q[1] = 0; q[2] = std::sin(a); q[3] = std::cos(a);
    };
    const auto viewPoint = [](const RtWeaponPose& p, const RtFloat3& local) {
        const float l[3] = {local.x, local.y, local.z};
        float v[3];
        for (int r = 0; r < 3; ++r)
            v[r] = p.axes[r][0] * l[0] + p.axes[r][1] * l[1] + p.axes[r][2] * l[2] + p.pos[r];
        return RtFloat3{v[0], v[1], v[2]};
    };
    const auto fromEyeAt = [](const RtCameraBasis& b, float right, float up, float forward) {
        return RtFloat3{b.right.x * right + b.up.x * up + b.forward.x * forward,
                        b.right.y * right + b.up.y * up + b.forward.y * forward,
                        b.right.z * right + b.up.z * up + b.forward.z * forward};
    };
    float qThen[4], qNow[4], qRecoil[4];
    quatZ(10.0f, qThen);
    quatZ(55.0f, qNow);
    quatZ(61.0f, qRecoil);
    const RtWeaponPose heldThen = RtWeaponPoseInView(fromEyeAt(then, 4, -5, 12), qThen, then);
    const RtWeaponPose heldNow = RtWeaponPoseInView(fromEyeAt(now, 4, -5, 12), qNow, now);
    const RtWeaponPose kicked = RtWeaponPoseInView(fromEyeAt(now, 4.5f, -4.6f, 10), qRecoil, now);
    RtFloat4x4 steady = unproject;
    Check(RtCarryWithWeapon(steady, heldThen, heldNow), "A steady weapon has a pose to follow");
    bool still = true;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) still = still && std::fabs(steady.m[r][c] - unproject.m[r][c]) < 1e-3f;
    Check(still, "A camera turn alone gives the weapon no motion");
    // The clip column (x, y, z, 1) of last frame's matrix is a view point; carried, it is that weapon point now.
    RtFloat4x4 carried = unproject;
    Check(RtCarryWithWeapon(carried, heldThen, kicked), "Recoil is followed");
    const RtFloat3 before = ViewmodelOffset(unproject, 0.2f, -0.3f, 0.5f);
    const float rel[3] = {before.x - heldThen.pos[0], before.y - heldThen.pos[1], before.z - heldThen.pos[2]};
    const RtFloat3 local{heldThen.axes[0][0] * rel[0] + heldThen.axes[1][0] * rel[1] + heldThen.axes[2][0] * rel[2],
                         heldThen.axes[0][1] * rel[0] + heldThen.axes[1][1] * rel[1] + heldThen.axes[2][1] * rel[2],
                         heldThen.axes[0][2] * rel[0] + heldThen.axes[1][2] * rel[1] + heldThen.axes[2][2] * rel[2]};
    const RtFloat3 after = viewPoint(kicked, local);
    float h[4];
    for (int r = 0; r < 4; ++r)
        h[r] = carried.m[r][0] * 0.2f + carried.m[r][1] * -0.3f + carried.m[r][2] * 0.5f + carried.m[r][3];
    Check(std::fabs(h[0] / h[3] - after.x) < 1e-3f && std::fabs(h[1] / h[3] - after.y) < 1e-3f &&
              std::fabs(h[2] / h[3] - after.z) < 1e-3f,
          "Recoil moves last frame's weapon point to where it is now");
    RtWeaponPose swapped = heldNow;
    swapped.pos[1] -= 20.0f;
    RtFloat4x4 untouched = unproject;
    Check(!RtCarryWithWeapon(untouched, heldThen, swapped) &&
              std::memcmp(untouched.m, unproject.m, sizeof(untouched.m)) == 0,
          "A jump, such as drawing another weapon, is not motion");

    RtFloat4x4 noEye{};
    noEye.m[3][2] = 0.0f;
    Check(!RtViewmodelViewFromClip(noEye, then, view), "A matrix without a perspective eye is refused");
}

// ============================================================================
// 4. Real SM5.0 DXBC NativeGBufferProgram + WARP Debug-Layer MRT GPU Tests
// ============================================================================

// Realistic CS2-ABI forward PS mimicking csgo_environment / csgo_complex / csgo_weapon / csgo_foliage:
//   - cb3[1990]: cb3[19].x = lampCount, cb3[1945].xyz = sunDir, cb3[1946].xyz = sunRadiance
//   - cb2[3600]: probe table
//   - cb4[40]:   cb4[1].x = ssaoEnabled, cb4[25] = fogParams
//   - t1..t3:    Texture2DArray lightmaps
//   - t5:        Texture2D g_tBRDFLookup (sample_l LOD 0, RG)
//   - t7:        Texture2D SSAO
//   - t8:        TextureCube envCube (sample_l LOD = roughness * 6)
//   - t10:       StructuredBuffer<480B> clustered lights + loop..endloop with uge cb3[19].x
//   - s0:        linear sampler, s1: SamplerComparisonState shadow sampler
//   - Optional F_DISCARD (alpha cutout) and F_CB10_COLLISION (tests automatic free-slot bump to cb11!)
const char* kCs2MockForwardPsHlsl = R"HLSL(
cbuffer PerMaterial : register(b0) {
    float4 g_baseColorAndAo;       // rgb = BaseColor, a = MaterialAO
    float4 g_roughMetalEmisAlpha;  // x = Roughness, y = Metallic, z = EmissiveScale, w = AlphaCutoff
    float4 g_normalAndFlags;       // xyz = ShadingNormal, w = FogEnable
    float4 g_emissiveColor;        // rgb = IllumColor, a = WeaponF0 (0.04 or 0.02)
};
#if F_CB10_COLLISION
cbuffer ExtraCollision : register(b10) {
    float4 g_extraTint;
};
#endif
cbuffer ProbeTable : register(b2) {
    float4 g_probes[3600];
};
cbuffer LightingCB : register(b3) {
    float4 g_lightHeader[19];
    uint4  g_lightCounts;          // cb3[19].x
    float4 g_lightPad[1925];
    float4 g_sunDir;               // cb3[1945].xyz
    float4 g_sunRadiance;          // cb3[1946].xyz
    float4 g_lightTail[43];        // total 1990 float4s
};
cbuffer ViewCB : register(b4) {
    float4 g_view0;
    float4 g_viewFlags;            // cb4[1].x = ssaoEnable
    float4 g_viewPad[23];
    float4 g_fogParams;            // cb4[25]
    float4 g_viewTail[14];
};

struct LightRec480 { float4 rows[30]; };

Texture2DArray<float4>        g_tLightmapDir : register(t1);
Texture2DArray<float4>        g_tLightmapIrr : register(t2);
Texture2DArray<float4>        g_tBentNormal  : register(t3);
Texture2D<float4>             g_tBrdfLut     : register(t5);
Texture2D<float4>             g_tSsao        : register(t7);
#if F_HIGH_CUBE_SLOT
TextureCubeArray<float4>      g_tEnvCube     : register(t51);
#else
TextureCube<float4>           g_tEnvCube     : register(t8);
#endif
Texture3D<float4>             g_tProbeVol    : register(t9);
StructuredBuffer<LightRec480> g_lights       : register(t10);

SamplerState           g_sLinear : register(s0);
SamplerComparisonState g_sShadow : register(s1);

struct PsIn {
    float4 pos   : SV_Position;
    float3 wpos  : TEXCOORD0;
    float3 wnorm : TEXCOORD1;
    float2 uv    : TEXCOORD2;
};

#if F_OMASK
struct PsOutCov {
    float4 color : SV_Target0;
    uint   cov   : SV_Coverage;
};
PsOutCov main(PsIn i) {
#else
float4 main(PsIn i) : SV_Target0 {
#endif
#if F_DISCARD
    if (i.uv.x < g_roughMetalEmisAlpha.w) discard;
#endif
    float3 baseColor = g_baseColorAndAo.rgb;
#if F_CB10_COLLISION
    baseColor *= g_extraTint.rgb;
#endif
    float  matAo     = g_baseColorAndAo.a;
    float  roughness = g_roughMetalEmisAlpha.x;
    float  metallic  = g_roughMetalEmisAlpha.y;
    float3 N         = normalize(g_normalAndFlags.xyz + i.wnorm * 1e-6);

    float  f0Diel       = g_emissiveColor.a;
    float3 diffuseColor = baseColor * (1.0 - metallic);
    float3 specF0       = lerp(float3(f0Diel, f0Diel, f0Diel), baseColor, metallic);

    // Sun direct diffuse (anchors N via cb3[1945] DP3 and sun radiance via cb3[1946] MUL)
    float ndotl = saturate(dot(N, g_sunDir.xyz));
    float shadow = g_tLightmapDir.SampleCmpLevelZero(g_sShadow, float3(i.uv, 0.0), 0.5);
    float3 sunLight = (ndotl * shadow) * g_sunRadiance.xyz;

    // Indirect lightmap irradiance (t2) * Material AO (pre-SSAO)
    float3 irr = g_tLightmapIrr.Sample(g_sLinear, float3(i.uv, 0.0)).rgb;
    float3 bent = g_tBentNormal.Sample(g_sLinear, float3(i.uv, 0.0)).rgb;
    irr *= matAo;
    if (g_viewFlags.x != 0.0) {
        irr *= g_tSsao.Sample(g_sLinear, i.uv).r;
    }

    // Clustered local lamp loop (must match loop / uge cb3[19].x / breakc_nz!)
    float3 localSum = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint li = 0u; li < g_lightCounts.x; ++li) {
        LightRec480 rec = g_lights[li];
        float3 toL = rec.rows[1].xyz - i.wpos;
        localSum += rec.rows[0].rgb * saturate(dot(N, normalize(toL)));
    }

    float3 totalDiffLight = sunLight + irr + localSum + bent * 0.001 + g_probes[0].rgb * 0.0001;
    float3 diffuseOut = diffuseColor * totalDiffLight;

    // Specular IBL (g_tEnvCube sample_l with roughness*6 + g_tBrdfLut sample_l with uv=(roughness, 0.5))
    float2 brdf = g_tBrdfLut.SampleLevel(g_sLinear, float2(roughness, 0.5), 0.0).xy;
#if F_HIGH_CUBE_SLOT
    float3 envSpec = g_tEnvCube.SampleLevel(g_sLinear, float4(N, 0.0), roughness * 6.0).rgb;
#else
    float3 envSpec = g_tEnvCube.SampleLevel(g_sLinear, N, roughness * 6.0).rgb;
#endif
    float3 specOut = envSpec * (specF0 * brdf.x + brdf.y);

    float3 color = diffuseOut + specOut;

    // Tail additive Emissive (IllumColor) — MUST survive untouched into o0.rgb!
    color += g_emissiveColor.rgb * g_roughMetalEmisAlpha.z;

    // Native fog guard (branched like real CS2 shaders; must be neutralized by NativeGBufferProgram!)
    [branch]
    if (g_normalAndFlags.w != 0.0) {
        float fogAmt = saturate(dot(i.wpos, i.wpos) * g_fogParams.w);
        color = lerp(color, float3(0.7, 0.8, 0.9), fogAmt);
    }

    // Alpha: 1.0 when alphaCutoff == 0, else (1.0 - alphaCutoff) for blended decal testing!
    float outAlpha = (g_roughMetalEmisAlpha.w > 0.0 && g_roughMetalEmisAlpha.w < 1.0)
        ? (1.0 - g_roughMetalEmisAlpha.w) : 1.0;
#if F_OMASK
    PsOutCov outCov;
    outCov.color = float4(color, outAlpha);
    outCov.cov   = 0xFu;
    return outCov;
#else
    return float4(color, outAlpha);
#endif
}
)HLSL";

const char* kTestQuadVsHlsl = R"HLSL(
struct VsOut {
    float4 pos   : SV_Position;
    float3 wpos  : TEXCOORD0;
    float3 wnorm : TEXCOORD1;
    float2 uv    : TEXCOORD2;
};
VsOut main(uint id : SV_VertexID) {
    // Fullscreen quad in world plane z = 50, x in [-10, 10], y in [-10, 10]
    // ddx(wpos) = (+dx, 0, 0), ddy(wpos) = (0, -dy, 0) -> cross(dx, dy) = (0, 0, -1)!
    float2 uv = float2((id << 1) & 2, id & 2);
    VsOut o;
    o.pos   = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.5, 1.0);
    o.wpos  = float3((uv.x * 2.0 - 1.0) * 10.0, (1.0 - uv.y * 2.0) * 10.0, 50.0);
    o.wnorm = float3(0.0, 0.0, -1.0);
    o.uv    = uv;
    return o;
}
)HLSL";

bool CompileShaderStr(const char* src, const char* profile, const D3D_SHADER_MACRO* macros, ComPtr<ID3DBlob>& blob) {
    ComPtr<ID3DBlob> err;
    const HRESULT hr = ::D3DCompile(
        src, std::strlen(src), "test", macros, nullptr, "main", profile,
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0, blob.ReleaseAndGetAddressOf(), err.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
        if (err) std::fprintf(stderr, "D3DCompile error:\n%s\n", static_cast<const char*>(err->GetBufferPointer()));
        return false;
    }
    return blob != nullptr;
}

template <typename T>
std::vector<T> ReadbackTex2D(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex) {
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.Usage          = D3D11_USAGE_STAGING;
    td.BindFlags      = 0u;
    td.MiscFlags      = 0u;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stg;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg))) return {};
    ctx->CopyResource(stg.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(ctx->Map(stg.Get(), 0u, D3D11_MAP_READ, 0u, &map))) return {};
    std::vector<T> out(size_t(td.Width) * size_t(td.Height));
    const auto* src = static_cast<const uint8_t*>(map.pData);
    for (UINT y = 0; y < td.Height; ++y) {
        std::memcpy(out.data() + size_t(y) * td.Width, src + size_t(y) * map.RowPitch, size_t(td.Width) * sizeof(T));
    }
    ctx->Unmap(stg.Get(), 0u);
    return out;
}

void TestDxbcRewriterAndWarpGpuPipeline() {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl{};
    UINT flags = D3D11_CREATE_DEVICE_DEBUG;
    HRESULT hr = ::D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0,
        D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        // Fallback if Graphics Tools debug layer isn't installed on this Windows machine
        hr = ::D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &dev, &fl, &ctx);
    }
    Check(SUCCEEDED(hr) && dev && ctx, "Create D3D11 WARP device");
    if (!dev || !ctx) return;

    // ---- Test 4A: Compile mock CS2 forward PS variants & patch via NativeGBufferProgram ----
    struct VariantCase {
        const char* label;
        bool hasDiscard;
        bool hasCb10Collision;
        bool hasHighCubeSlot;
        bool hasOMask;
    };
    const VariantCase cases[] = {
        {"opaque-standard",     false, false, false, false},
        {"foliage-discard",     true,  false, false, false},
        {"cb10-slot-collision", false, true,  false, false},
        {"t51-cubemap-array",   false, false, true,  false},
        {"character-omask",     true,  false, false, true },
    };

    ComPtr<ID3DBlob> quadVsBlob;
    Check(CompileShaderStr(kTestQuadVsHlsl, "vs_5_0", nullptr, quadVsBlob), "Compile test quad VS");
    ComPtr<ID3D11VertexShader> quadVs;
    Check(SUCCEEDED(dev->CreateVertexShader(quadVsBlob->GetBufferPointer(), quadVsBlob->GetBufferSize(), nullptr, &quadVs)),
          "Create test quad VS");

    std::vector<uint8_t> opaqueOrigDxbc;
    std::vector<uint8_t> opaquePatchedDxbc;
    NativeGBufferInfo opaqueInfo{};

    for (const auto& vc : cases) {
        const D3D_SHADER_MACRO macros[] = {
            {"F_DISCARD", vc.hasDiscard ? "1" : "0"},
            {"F_CB10_COLLISION", vc.hasCb10Collision ? "1" : "0"},
            {"F_HIGH_CUBE_SLOT", vc.hasHighCubeSlot ? "1" : "0"},
            {"F_OMASK", vc.hasOMask ? "1" : "0"},
            {nullptr, nullptr}
        };
        ComPtr<ID3DBlob> psBlob;
        Check(CompileShaderStr(kCs2MockForwardPsHlsl, "ps_5_0", macros, psBlob), vc.label);
        if (!psBlob) continue;

        std::vector<uint8_t> patched;
        NativeGBufferInfo info{};
        const bool ok = NativeGBufferProgram(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), patched, &info);
        Check(ok, "NativeGBufferProgram succeeds on CS2-ABI shader");
        if (!ok) continue;

        Check(info.capturedNormal == 1u, "Captured World Shading Normal N from cb3[1945] DP3");
        Check(info.capturedDiffuse == 1u, "Captured DiffuseColor from diffuse light multiply");
        Check(info.capturedRoughness == 1u, "Captured Roughness from BRDF LUT / EnvCube sample_l");
        Check(info.capturedSpecF0 == 1u, "Captured SpecularF0 from IBL BRDF mad");
        Check(info.capturedMatAo == 1u, "Captured pre-SSAO Material AO");
        Check(info.stubbedLampLoops >= 1u, "Stubbed clustered lamp loop with immediate break");
        Check(info.stubbedSamples >= 3u, "Stubbed lightmap/cubemap samples");
        Check(info.strippedFogGuard == 1u, "Stripped native fog guard");
        Check(info.emitsGeoNormal == 1u, "Emits ddx_fine/ddy_fine 16-bit octahedral N_g");
        Check(info.hasDiscard == (vc.hasDiscard ? 1u : 0u), "Preserves discard presence");
        Check(info.metaCbSlot == (vc.hasCb10Collision ? 11u : 10u),
              "Picks cb10 when free and bumps cleanly to cb11 on cb10 collision");

        // Verify D3DDisassemble succeeds cleanly on patched DXBC!
        ComPtr<ID3DBlob> disasm;
        Check(SUCCEEDED(::D3DDisassemble(patched.data(), patched.size(), 0, nullptr, &disasm)) && disasm,
              "D3DDisassemble succeeds on patched MRT DXBC");
        if (disasm) {
            const std::string asmText(static_cast<const char*>(disasm->GetBufferPointer()), disasm->GetBufferSize());
            Check(asmText.find("deriv_rtx_fine") != std::string::npos &&
                  asmText.find("deriv_rty_fine") != std::string::npos,
                  "Disassembly contains deriv_rtx_fine & deriv_rty_fine");
            Check(asmText.find("dcl_output o4.x") != std::string::npos, "Disassembly declares o4.x");
            Check(asmText.find("break") != std::string::npos, "Disassembly contains immediate break in lamp loop");
        }

        // Verify D3DReflect sees exact 5-RTV OSGN (SV_Target0..3 FLOAT32, SV_Target4 UINT32)!
        ComPtr<ID3D11ShaderReflection> refl;
        Check(SUCCEEDED(::D3DReflect(patched.data(), patched.size(), IID_PPV_ARGS(&refl))) && refl,
              "D3DReflect succeeds on patched MRT DXBC");
        if (refl) {
            D3D11_SHADER_DESC sd{};
            refl->GetDesc(&sd);
            const UINT expectedOuts = vc.hasOMask ? 6u : 5u;
            Check(sd.OutputParameters == expectedOuts, "OSGN reflects 5 SV_Target outputs (+ optional SV_Coverage)");
            for (UINT oi = 0; oi < std::min(sd.OutputParameters, 5u); ++oi) {
                D3D11_SIGNATURE_PARAMETER_DESC pd{};
                refl->GetOutputParameterDesc(oi, &pd);
                Check(pd.SemanticIndex == oi && pd.Register == oi, "OSGN target semanticIndex == register");
                if (oi < 4u) {
                    Check(pd.ComponentType == D3D_REGISTER_COMPONENT_FLOAT32 && pd.Mask == 0xFu,
                          "OSGN SV_Target0..3 are FLOAT32 .xyzw");
                } else {
                    Check(pd.ComponentType == D3D_REGISTER_COMPONENT_UINT32 && pd.Mask == 0x1u,
                          "OSGN SV_Target4 is UINT32 .x");
                }
            }
            if (vc.hasOMask && sd.OutputParameters == 6u) {
                D3D11_SIGNATURE_PARAMETER_DESC covPd{};
                refl->GetOutputParameterDesc(5u, &covPd);
                Check(covPd.SystemValueType == D3D_NAME_COVERAGE, "OSGN preserves SV_Coverage (oMask) at index 5");
            }
        }

        // Verify D3D11 WARP CreatePixelShader validates & accepts the patched bytecode!
        ComPtr<ID3D11PixelShader> patchedPs;
        Check(SUCCEEDED(dev->CreatePixelShader(patched.data(), patched.size(), nullptr, &patchedPs)) && patchedPs,
              "D3D11 WARP CreatePixelShader accepts patched MRT DXBC");

        // Fail-closed test: running NativeGBufferProgram a second time on already-MRT bytecode MUST fail!
        std::vector<uint8_t> doublePatched;
        Check(!NativeGBufferProgram(patched.data(), patched.size(), doublePatched),
              "NativeGBufferProgram fails closed on existing MRT shader");

        if (!vc.hasDiscard && !vc.hasCb10Collision && !vc.hasHighCubeSlot && !vc.hasOMask) {
            const auto* b = static_cast<const uint8_t*>(psBlob->GetBufferPointer());
            opaqueOrigDxbc.assign(b, b + psBlob->GetBufferSize());
            opaquePatchedDxbc = patched;
            opaqueInfo = info;
        }
        std::printf("  [OK] DXBC variant '%s': metaCb=b%u, loops=%u, samples=%u, bytes=%zu\n",
                    vc.label, info.metaCbSlot, info.stubbedLampLoops, info.stubbedSamples, patched.size());
    }

    // ---- Test 4B: End-to-End GPU Draw + Readback Through RtGBuffer (1x + Disk Cache + Resolve) ----
    const auto tmpCacheDir = std::filesystem::temp_directory_path() / L"mvm_rt_gbuffer_test_cache";
    std::error_code ec;
    std::filesystem::remove_all(tmpCacheDir, ec);

    RtGBuffer gbuf;
    Check(gbuf.Initialize(dev.Get(), tmpCacheDir), "RtGBuffer::Initialize succeeds on WARP");
    Check(gbuf.EnsureTargets(16u, 16u, 1u, 0u), "RtGBuffer::EnsureTargets(16x16, 1x) succeeds");

    // Register original CS2 PS -> async worker derives + writes disk cache!
    ComPtr<ID3D11PixelShader> origPs;
    Check(SUCCEEDED(dev->CreatePixelShader(opaqueOrigDxbc.data(), opaqueOrigDxbc.size(), nullptr, &origPs)),
          "Create original CS2-ABI PS");
    gbuf.NotePixelShader(origPs.Get(), opaqueOrigDxbc.data(), opaqueOrigDxbc.size());
    gbuf.PrioritizePixelShader(origPs.Get());
    gbuf.WaitForPendingDerivations();

    ComPtr<ID3D11PixelShader> derivedPs;
    NativeGBufferInfo lookupInfo{};
    Check(gbuf.LookupDerivedPixelShader(origPs.Get(), derivedPs, &lookupInfo) && derivedPs,
          "Async worker derived & attached NativeGBufferProgram PS");
    Check(gbuf.GetStats().cacheMisses == 1 && gbuf.GetStats().derivedCount == 1, "First run records 1 cache miss + 1 derive");

    // Verify persistent disk cache reload on a second RtGBuffer instance!
    {
        RtGBuffer gbufReload;
        Check(gbufReload.Initialize(dev.Get(), tmpCacheDir), "Second RtGBuffer init for cache-hit test");
        ComPtr<ID3D11PixelShader> origPs2;
        dev->CreatePixelShader(opaqueOrigDxbc.data(), opaqueOrigDxbc.size(), nullptr, &origPs2);
        gbufReload.NotePixelShader(origPs2.Get(), opaqueOrigDxbc.data(), opaqueOrigDxbc.size());
        gbufReload.WaitForPendingDerivations();
        ComPtr<ID3D11PixelShader> fromCache;
        Check(gbufReload.LookupDerivedPixelShader(origPs2.Get(), fromCache) && fromCache, "Disk cache reload succeeds");
        Check(gbufReload.GetStats().cacheHits == 1 && gbufReload.GetStats().cacheMisses == 0,
              "Second run hits persistent gbuffer_dxbc disk cache");
    }

    // Verify corrupted disk cache blob is cleanly rejected!
    {
        std::vector<uint8_t> blob;
        Check(SerializeGBufferCacheBlob(opaqueInfo, opaquePatchedDxbc, blob), "Serialize cache blob");
        blob[blob.size() - 1u] ^= 0xFFu; // flip 1 byte in DXBC payload
        NativeGBufferInfo badInfo{};
        std::vector<uint8_t> badDxbc;
        Check(!DeserializeGBufferCacheBlob(blob.data(), blob.size(), opaqueInfo.programHash, badInfo, badDxbc),
              "Corrupted cache blob rejected by FNV-1a payload checksum");
    }

    // Create 16x16 CS2-like RTV0 (R16G16B16A16_FLOAT) + DSV (R32_TYPELESS / D32_FLOAT)
    D3D11_TEXTURE2D_DESC ctd{};
    ctd.Width = 16; ctd.Height = 16; ctd.MipLevels = 1; ctd.ArraySize = 1;
    ctd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; ctd.SampleDesc.Count = 1;
    ctd.Usage = D3D11_USAGE_DEFAULT; ctd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> sceneColor; ComPtr<ID3D11RenderTargetView> sceneRtv;
    Check(SUCCEEDED(dev->CreateTexture2D(&ctd, nullptr, &sceneColor)) &&
          SUCCEEDED(dev->CreateRenderTargetView(sceneColor.Get(), nullptr, &sceneRtv)), "Create 16x16 sceneColor RTV0");

    D3D11_TEXTURE2D_DESC dtd{};
    dtd.Width = 16; dtd.Height = 16; dtd.MipLevels = 1; dtd.ArraySize = 1;
    dtd.Format = DXGI_FORMAT_R32_TYPELESS; dtd.SampleDesc.Count = 1;
    dtd.Usage = D3D11_USAGE_DEFAULT; dtd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> sceneDepth; ComPtr<ID3D11DepthStencilView> sceneDsv;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{}; dsvd.Format = DXGI_FORMAT_D32_FLOAT; dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    Check(SUCCEEDED(dev->CreateTexture2D(&dtd, nullptr, &sceneDepth)) &&
          SUCCEEDED(dev->CreateDepthStencilView(sceneDepth.Get(), &dsvd, &sceneDsv)), "Create 16x16 sceneDepth DSV");

    // Upload mock material CBs:
    //   BaseColor = (0.80, 0.50, 0.25), Metallic = 0.75, Roughness = 0.28, MaterialAO = 0.65,
    //   ShadingNormal = normalize(0.2, 0.4, -0.8944), Emissive = (2.0, 0.5, 0.1) (linear),
    //   SunRadiance = (100, 100, 100) [MUST BE STUBBED TO 0!], FogEnable = 1.0 [MUST BE STRIPPED!]
    struct MatCb0 {
        float baseColorAndAo[4];
        float roughMetalEmisAlpha[4];
        float normalAndFlags[4];
        float emissiveColor[4];
    };
    const float nx = 0.2f, ny = 0.4f, nz = -0.89442719f;
    const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
    MatCb0 mat0{
        {0.80f, 0.50f, 0.25f, 0.65f},
        {0.28f, 0.75f, 1.00f, 0.00f},
        {nx / nLen, ny / nLen, nz / nLen, 1.0f},
        {2.00f, 0.50f, 0.10f, 0.04f}
    };
    std::vector<float> lightCbData(1990u * 4u, 0.0f);
    // cb3[19].x = 4 lamps (must be skipped by break!)
    const uint32_t lampCount = 4u;
    std::memcpy(&lightCbData[19u * 4u], &lampCount, 4u);
    // cb3[1945] = sunDir, cb3[1946] = huge bright sun radiance (100, 100, 100)
    lightCbData[1945u * 4u + 0] = 0.0f; lightCbData[1945u * 4u + 1] = 0.0f; lightCbData[1945u * 4u + 2] = -1.0f;
    lightCbData[1946u * 4u + 0] = 100.0f; lightCbData[1946u * 4u + 1] = 100.0f; lightCbData[1946u * 4u + 2] = 100.0f;

    std::vector<float> viewCbData(40u * 4u, 0.0f);
    viewCbData[25u * 4u + 3] = 1.0f; // strong fog!

    auto makeInitCb = [&](const void* initData, UINT bytes) -> ComPtr<ID3D11Buffer> {
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = bytes; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = initData;
        ComPtr<ID3D11Buffer> b; dev->CreateBuffer(&bd, &sd, &b); return b;
    };
    auto cb0 = makeInitCb(&mat0, sizeof(mat0));
    auto cb3 = makeInitCb(lightCbData.data(), UINT(lightCbData.size() * 4u));
    auto cb4 = makeInitCb(viewCbData.data(), UINT(viewCbData.size() * 4u));

    // Draw fullscreen quad through RtGBuffer::BeginDraw -> Draw -> EndDraw!
    // Use CS2's REAL world viewport depth band [0.0, 0.95] so rawDepth = 0.5 * 0.95 = 0.475 -> normD = 0.50 -> ViewZ = 50.0!
    const float clearBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
    ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    gbuf.BeginFrame(ctx.Get());

    ID3D11RenderTargetView* rtv0 = sceneRtv.Get();
    ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
    D3D11_VIEWPORT vp{0, 0, 16, 16, 0.0f, 0.95f};
    ctx->RSSetViewports(1u, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
    ctx->PSSetShader(origPs.Get(), nullptr, 0u);
    ID3D11Buffer* cbs[5] = {cb0.Get(), nullptr, nullptr, cb3.Get(), cb4.Get()};
    ctx->PSSetConstantBuffers(0u, 5u, cbs);

    RtGBufferDrawDesc ddesc{};
    ddesc.vsDebugName = "csgo_complex.vfx_vs";
    ddesc.matClassHint = RT_MAT_CLASS_METAL;
    RtGBuffer::DrawScopeState dstate{};
    Check(gbuf.BeginDraw(ctx.Get(), ddesc, dstate), "RtGBuffer::BeginDraw attaches 5 MRTs + derived PS");
    ctx->Draw(3u, 0u);
    gbuf.EndDraw(ctx.Get(), dstate);
    Check(gbuf.GetStats().nativePatchedDraws == 1 && gbuf.GetStats().fallbackDraws == 0,
          "Draw used native patched G-Buffer PS (100% coverage)");

    // Run Sync A ResolveAndExport (GBufferResolvePS + StaticVelocityPS)!
    RtLightingFrameParams frame{};
    const RtFloat4x4 proj = MakeOrthoWorldToClip(10.0f, 10.0f, 0.0f, 100.0f, false);
    RtFloat4x4 invProj{};
    Check(InvertMatrix4x4(proj, invProj), "InvertMatrix4x4 succeeds");
    // Simulate slight camera pan in prevViewProj (+2 units in X -> prevUv shifted left by +0.1!)
    RtFloat4x4 prevProj = proj;
    prevProj.m[0][3] = 0.2f; // +2 world units / 10 halfW = +0.2 NDC = +0.1 UV!
    frame.viewProj             = proj;
    frame.invViewProj          = invProj;
    frame.prevViewProj         = prevProj;
    frame.vmInvViewProj        = invProj;
    frame.prevVmViewProj       = prevProj;
    frame.cameraPosAndTime     = {0.0f, 0.0f, 0.0f, 1.0f};
    frame.cameraForwardAndFov  = {0.0f, 0.0f, 1.0f, 1.0f};
    frame.depthParams          = {0.0f, 0.95f, 0.0f, 0.1f};
    frame.renderDims           = {16u, 16u, 1u, 0u};

    Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
          "RtGBuffer::ResolveAndExport succeeds on WARP");

    // Read back all resolved 1x shared textures and verify center pixel (8, 8)!!
    auto handles = gbuf.GetSharedHandles();
    ComPtr<ID3D11Resource> rViewZ, rNormR, rDiffAo, rSpecM, rEmis, rMeta, rMv;
    handles.viewZSrv->GetResource(&rViewZ);
    handles.normalRoughnessSrv->GetResource(&rNormR);
    handles.diffuseAOSrv->GetResource(&rDiffAo);
    handles.specularF0MetallicSrv->GetResource(&rSpecM);
    handles.emissiveSrv->GetResource(&rEmis);
    handles.matMetaNgSrv->GetResource(&rMeta);
    handles.motionVectorsSrv->GetResource(&rMv);

    auto pxViewZ = ReadbackTex2D<float>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rViewZ.Get()));
    auto pxMeta  = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMeta.Get()));
    auto pxSpecM = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()));
    auto pxDiff  = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
    struct Half4 { uint16_t x, y, z, w; };
    struct Half2 { uint16_t x, y; };
    auto pxNormR = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rNormR.Get()));
    auto pxEmis  = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rEmis.Get()));
    auto pxMv    = ReadbackTex2D<Half2>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMv.Get()));

    auto fp16ToF32 = [](uint16_t h) -> float {
        const uint32_t sign = (uint32_t(h & 0x8000u)) << 16u;
        const uint32_t exp  = (h >> 10u) & 0x1Fu;
        const uint32_t mant = h & 0x03FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) bits = sign;
            else {
                uint32_t e = 127u - 14u;
                uint32_t m = mant;
                while ((m & 0x0400u) == 0u) { m <<= 1u; --e; }
                bits = sign | (e << 23u) | ((m & 0x03FFu) << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
        }
        float out; std::memcpy(&out, &bits, 4); return out;
    };
    auto half4ToRgb = [&](const Half4& v) -> RtFloat3 {
        return {fp16ToF32(v.x), fp16ToF32(v.y), fp16ToF32(v.z)};
    };

    const size_t cIdx = 8u * 16u + 8u;
    // 1. ViewZ == 50.0 (depth=0.5 in [0, 100] ortho)
    Check(Near(pxViewZ[cIdx], 50.0f, 0.25f), "Resolved ViewZ matches 50.0 HU");

    // 2. Normal & Roughness: (0.2, 0.4, -0.8944) normalized, Roughness = 0.28
    const float rNx = fp16ToF32(pxNormR[cIdx].x), rNy = fp16ToF32(pxNormR[cIdx].y),
                rNz = fp16ToF32(pxNormR[cIdx].z), rRough = fp16ToF32(pxNormR[cIdx].w);
    Check(Near(rNx, nx / nLen, 0.02f) && Near(rNy, ny / nLen, 0.02f) && Near(rNz, nz / nLen, 0.02f),
          "Resolved shading normal matches normal-mapped N captured from sun DP3");
    Check(Near(rRough, 0.28f, 0.02f), "Resolved roughness matches 0.28 captured from BRDF LUT");

    // 3. DiffuseColor + Material AO: DiffuseColor = 0.25 * (0.8, 0.5, 0.25) = (0.20, 0.125, 0.0625), AO = 0.65
    auto srgbToLin = [](uint8_t u) -> float {
        const float s = float(u) / 255.0f;
        return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
    };
    const float dR = srgbToLin(uint8_t(pxDiff[cIdx] & 0xFFu));
    const float dG = srgbToLin(uint8_t((pxDiff[cIdx] >> 8u) & 0xFFu));
    const float dB = srgbToLin(uint8_t((pxDiff[cIdx] >> 16u) & 0xFFu));
    const float dAo = float((pxDiff[cIdx] >> 24u) & 0xFFu) / 255.0f;
    Check(Near(dR, 0.20f, 0.02f) && Near(dG, 0.125f, 0.02f) && Near(dB, 0.0625f, 0.02f),
          "Resolved DiffuseColor (sRGB-encoded) matches exact BaseColor*(1-M)");
    Check(Near(dAo, 0.65f, 0.02f), "Resolved Material AO matches pre-SSAO 0.65");

    // 4. SpecularF0 & Exact Solved Metallic: F0 = lerp(0.04, (0.8,0.5,0.25), 0.75) = (0.61, 0.385, 0.1975), M = 0.75!
    const float sR = float(pxSpecM[cIdx] & 0xFFu) / 255.0f;
    const float sG = float((pxSpecM[cIdx] >> 8u) & 0xFFu) / 255.0f;
    const float sB = float((pxSpecM[cIdx] >> 16u) & 0xFFu) / 255.0f;
    const float sM = float((pxSpecM[cIdx] >> 24u) & 0xFFu) / 255.0f;
    Check(Near(sR, 0.61f, 0.02f) && Near(sG, 0.385f, 0.02f) && Near(sB, 0.1975f, 0.02f),
          "Resolved SpecularF0 matches lerp(0.04, BaseColor, 0.75)");
    Check(Near(sM, 0.75f, 0.02f), "GBufferResolvePS Citardauq quadratic solver recovers exact Metallic=0.75!");

    // 5. Emissive (RGBA16F): exact IllumColor (2.0, 0.5, 0.1, 1.0) with ZERO sun(100)/fog/lamp bleed!
    const RtFloat3 em = half4ToRgb(pxEmis[cIdx]);
    Check(Near(em.x, 2.0f, 0.04f) && Near(em.y, 0.5f, 0.03f) && Near(em.z, 0.1f, 0.02f) &&
          Near(fp16ToF32(pxEmis[cIdx].w), 1.0f, 0.01f),
          "Resolved RGBA16F Emissive equals exact IllumColor (2.0, 0.5, 0.1, 1.0) with 0 sun/fog/lamp leak!");

    // 6. MatMeta_Ng: Class == METAL, HAS_EMISSIVE set, and ddx_fine/ddy_fine N_g == (0, 0, -1)!
    const uint32_t metaWord = pxMeta[cIdx];
    Check(RtGBufferMatClass(metaWord) == RT_MAT_CLASS_METAL, "Resolved o4[3:0] preserves RT_MAT_CLASS_METAL");
    Check((RtGBufferFlags(metaWord) & RT_GBUF_FLAG_HAS_EMISSIVE) != 0u, "Resolve sets RT_GBUF_FLAG_HAS_EMISSIVE");
    const RtFloat3 geoN = RtGBufferGeoNormal(metaWord);
    Check(Near(geoN.x, 0.0f, 0.05f) && Near(geoN.y, 0.0f, 0.05f) && Near(geoN.z, -1.0f, 0.05f),
          "o4[31:16] carries exact deriv_rtx_fine/deriv_rty_fine geometric normal N_g=(0,0,-1)!");

    // 7. Static Motion Vector: prevUv.x - currUv.x == +0.10, prevUv.y - currUv.y == 0.0
    const float mvX = fp16ToF32(pxMv[cIdx].x), mvY = fp16ToF32(pxMv[cIdx].y);
    Check(Near(mvX, 0.10f, 0.01f) && Near(mvY, 0.0f, 0.01f),
          "StaticVelocityPS computes exact screen-space UV motion vector (+0.10, 0.0)");

    std::printf("  [OK] Full WARP 5-RTV MRT -> Resolve -> MV readback verified:\n"
                "       ViewZ=%.2f N=(%.2f,%.2f,%.2f) R=%.2f Diff=(%.2f,%.2f,%.2f) AO=%.2f\n"
                "       F0=(%.2f,%.2f,%.2f) M=%.2f Emis=(%.2f,%.2f,%.2f) Ng=(%.2f,%.2f,%.2f) MV=(%.3f,%.3f)\n",
                pxViewZ[cIdx], rNx, rNy, rNz, rRough, dR, dG, dB, dAo,
                sR, sG, sB, sM, em.x, em.y, em.z, geoN.x, geoN.y, geoN.z, mvX, mvY);

    // ---- Test 4C: Verify DynamicVelocityPass overwrites dynamic pixels with exact object velocity ----
    const float currTri[9] = {
        -10.0f, -10.0f, 50.0f,
        -10.0f,  30.0f, 50.0f,
         30.0f, -10.0f, 50.0f
    };
    // Object moved +4 units in X since prev frame -> prevPos = currPos - (4, 0, 0) -> delta NDC = -0.4 -> delta UV = -0.2!
    const float prevTri[9] = {
        -14.0f, -10.0f, 50.0f,
        -14.0f,  30.0f, 50.0f,
         26.0f, -10.0f, 50.0f
    };
    auto makeVb = [&](const float* v, UINT bytes) -> ComPtr<ID3D11Buffer> {
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth = bytes; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = v;
        ComPtr<ID3D11Buffer> b; dev->CreateBuffer(&bd, &sd, &b); return b;
    };
    auto currVb = makeVb(currTri, sizeof(currTri));
    auto prevVb = makeVb(prevTri, sizeof(prevTri));
    // Static camera (prevViewProj == viewProj) so ONLY object motion contributes (-0.20 in U)!
    frame.prevViewProj = proj;
    std::vector<RtGBufferDynamicStream> dynStreams = {{currVb.Get(), prevVb.Get(), 3u, false}};
    Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false, 0, 0, dynStreams),
          "ResolveAndExport with DynamicVelocityPass succeeds");
    auto pxDynMv = ReadbackTex2D<Half2>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMv.Get()));
    const float dMvX = fp16ToF32(pxDynMv[cIdx].x), dMvY = fp16ToF32(pxDynMv[cIdx].y);
    Check(Near(dMvX, -0.20f, 0.01f) && Near(dMvY, 0.0f, 0.01f),
          "DynamicVelocityPass overwrites dynamic pixel with exact object velocity (-0.20, 0.0)");

    // ---- Test 4D: Alpha-Blended Decal uses TRUE o0.a (0.5) on RT1.rgb, preserves AO & RT4,
    //               and skips MRT attachment on uncompiled fallback decals! ----
    {
        D3D11_BLEND_DESC alphaBd{};
        alphaBd.RenderTarget[0].BlendEnable = TRUE;
        alphaBd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        alphaBd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        alphaBd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        alphaBd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        alphaBd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        alphaBd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        alphaBd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ComPtr<ID3D11BlendState> alphaBs;
        Check(SUCCEEDED(dev->CreateBlendState(&alphaBd, &alphaBs)), "Create alpha blend state for decal test");

        // Decal: DiffuseColor = (0.80, 0.80, 0.80) [M=0], AO = 0.10 [MUST NOT overwrite 0.65!], o0.a = 0.50!
        // Expected linear blend over base (0.20, 0.125, 0.0625): 0.5*0.80 + 0.5*(0.20, 0.125, 0.0625) = (0.50, 0.4625, 0.43125)!
        MatCb0 decalMat{
            {0.80f, 0.80f, 0.80f, 0.10f},
            {0.90f, 0.00f, 0.00f, 0.50f}, // alphaCutoff=0.50 -> outAlpha = 0.50 (non-discard variant!)
            {0.0f, 0.0f, -1.0f, 0.0f},
            {0.0f, 0.0f, 0.0f, 0.04f}
        };
        auto cbDecal = makeInitCb(&decalMat, sizeof(decalMat));

        // Decals draw with DepthFunc=LESS_EQUAL, DepthWriteMask=ZERO so they pass on coplanar surface depth!
        D3D11_DEPTH_STENCIL_DESC decalDsd{};
        decalDsd.DepthEnable = TRUE;
        decalDsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        decalDsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ComPtr<ID3D11DepthStencilState> decalDss;
        Check(SUCCEEDED(dev->CreateDepthStencilState(&decalDsd, &decalDss)), "Create decal LESS_EQUAL DSS");

        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        ctx->RSSetViewports(1u, &vp);
        ctx->OMSetDepthStencilState(decalDss.Get(), 0u);
        ctx->OMSetBlendState(alphaBs.Get(), nullptr, 0xFFFFFFFFu);
        ctx->PSSetShader(origPs.Get(), nullptr, 0u);
        ID3D11Buffer* cbsDecal[5] = {cbDecal.Get(), nullptr, nullptr, cb3.Get(), cb4.Get()};
        ctx->PSSetConstantBuffers(0u, 5u, cbsDecal);

        RtGBufferDrawDesc decalDesc{};
        decalDesc.vsDebugName = "csgo_projected_decals.vfx_vs";
        decalDesc.matClassHint = RT_MAT_CLASS_CONCRETE; // MUST NOT overwrite RT4's RT_MAT_CLASS_METAL!
        decalDesc.isDecal = true;
        RtGBuffer::DrawScopeState decalState{};
        Check(gbuf.BeginDraw(ctx.Get(), decalDesc, decalState), "BeginDraw applies IndependentBlendEnable on decal");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), decalState);

        // Also test uncompiled PS + blended decal -> BeginDraw MUST return false (skip fallback box!)
        ComPtr<ID3D11PixelShader> unknownPs;
        dev->CreatePixelShader(opaqueOrigDxbc.data(), opaqueOrigDxbc.size(), nullptr, &unknownPs);
        ctx->PSSetShader(unknownPs.Get(), nullptr, 0u);
        RtGBuffer::DrawScopeState skipState{};
        Check(!gbuf.BeginDraw(ctx.Get(), decalDesc, skipState),
              "Blended decal with uncompiled PS skips FallbackGBufferPS (never stamps opaque gray box)");
        ctx->OMSetDepthStencilState(nullptr, 0u);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        ctx->PSSetConstantBuffers(0u, 5u, cbs);

        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
              "Resolve after 50% alpha decal draw succeeds");
        auto pxMetaAfter = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMeta.Get()));
        auto pxDiffAfter = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
        const float blendR  = srgbToLin(uint8_t(pxDiffAfter[cIdx] & 0xFFu));
        const float blendG  = srgbToLin(uint8_t((pxDiffAfter[cIdx] >> 8u) & 0xFFu));
        const float blendB  = srgbToLin(uint8_t((pxDiffAfter[cIdx] >> 16u) & 0xFFu));
        const float keptAo  = float((pxDiffAfter[cIdx] >> 24u) & 0xFFu) / 255.0f;
        Check(Near(blendR, 0.50f, 0.03f) && Near(blendG, 0.4625f, 0.03f) && Near(blendB, 0.43125f, 0.03f),
              "50% alpha decal blends DiffuseColor by true o0.a=0.5 (not opaque AO=1.0 box!)");
        Check(Near(keptAo, 0.65f, 0.02f), "Decal preserves underlying Material AO (0.65) via RGB-only WriteMask");
        Check(RtGBufferMatClass(pxMetaAfter[cIdx]) == RT_MAT_CLASS_METAL,
              "Decal with IndependentBlendEnable preserves underlying RT4 R32_UINT MaterialClass & N_g!");
        std::printf("  [OK] 50%% alpha decal blend verified: RGB=(%.2f,%.2f,%.2f) AO=%.2f\n",
                    blendR, blendG, blendB, keptAo);
    }

    // ---- Test 4D2: D3D11.1 CB1 Sub-Range Offset Preservation (FirstConstant = 16) ----
    {
        ComPtr<ID3D11DeviceContext1> ctx1;
        if (SUCCEEDED(ctx.As(&ctx1))) {
            std::vector<float> bigRing(64u * 4u, 0.0f);
            auto ringCb = makeInitCb(bigRing.data(), UINT(bigRing.size() * 4u));
            ID3D11Buffer* ringRaw = ringCb.Get();
            const UINT firstC = 16u, numC = 16u;
            ctx1->PSSetConstantBuffers1(0u, 1u, &ringRaw, &firstC, &numC);
            ctx1->VSSetConstantBuffers1(0u, 1u, &ringRaw, &firstC, &numC);

            Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
                  "ResolveAndExport under D3D11.1 CB1 sub-range binding succeeds");

            ID3D11Buffer* outPsBuf = nullptr; UINT outPsFirst = 999u, outPsNum = 999u;
            ID3D11Buffer* outVsBuf = nullptr; UINT outVsFirst = 999u, outVsNum = 999u;
            ctx1->PSGetConstantBuffers1(0u, 1u, &outPsBuf, &outPsFirst, &outPsNum);
            ctx1->VSGetConstantBuffers1(0u, 1u, &outVsBuf, &outVsFirst, &outVsNum);
            Check(outPsBuf == ringRaw && outPsFirst == 16u && outPsNum == 16u,
                  "ResolveAndExport preserves D3D11.1 PS b0 FirstConstant=16 ring offset!");
            Check(outVsBuf == ringRaw && outVsFirst == 16u && outVsNum == 16u,
                  "ResolveAndExport preserves D3D11.1 VS b0 FirstConstant=16 ring offset!");
            if (outPsBuf) outPsBuf->Release();
            if (outVsBuf) outVsBuf->Release();
            ctx->PSSetConstantBuffers(0u, 5u, cbs);
            std::printf("  [OK] D3D11.1 CB1 ring-offset save/restore verified (FirstConstant=16)!\n");
        }
    }

    // ---- Test 4D3: Reversed-Z Viewmodel [0, 0.1] + Perspective Camera-Relative Eye Rebase ----
    {
        // Build a perspective camera-relative viewmodel projection with camera shifted to (1000, 500, 200):
        // Forward-Z viewmodel NDC z = 0.5 at viewZ = 8.0 (near = 4.0, far = infinity -> z_ndc = (1 - near/Z) -> 0.5 at Z=8)
        // Raw hardware depth in [0, 0.1] viewport: rawDepth = 0.5 * 0.1 = 0.05!
        // Test with reversedDepth = 1, world depth band [0.05, 1.0]: rawDepth = 0.04 <= 0.05 MUST NOT be treated as sky!
        RtFloat4x4 vmProj{};
        // Perspective looking down +Z (camera-relative origin at (0,0,0) while world camera is at (1000,500,200)!):
        // x_clip = x, y_clip = y, z_clip = z - 4.0, w_clip = z  =>  z_ndc = 1 - 4/z (z=4 -> 0, z=8 -> 0.5, z=inf -> 1)
        // Wait: if rawDepth = 0.04, normVm = 0.04 / 0.1 = 0.4 -> 1 - 4/z = 0.4 -> z = 4 / 0.6 = 6.6667 HU!
        vmProj.m[0][0] = 1.0f;
        vmProj.m[1][1] = 1.0f;
        vmProj.m[2][2] = 1.0f; vmProj.m[2][3] = -4.0f;
        vmProj.m[3][2] = 1.0f; vmProj.m[3][3] =  0.0f;
        RtFloat4x4 vmInv{};
        Check(InvertMatrix4x4(vmProj, vmInv), "Invert perspective viewmodel matrix");
        // Verify CPU LinearizeDepthToViewZ matches 4 / (1 - 0.4) = 6.6667 HU with camera at (1000,500,200)!
        const float cpuVmZ = LinearizeDepthToViewZ(
            0.0f, 0.0f, 0.04f, vmInv, {1000.0f, 500.0f, 200.0f}, {0.0f, 0.0f, 1.0f},
            0.05f, 0.95f, true, 0.1f);
        Check(Near(cpuVmZ, 6.6667f, 0.05f), "CPU viewmodel [0,0.1] eye-rebased ViewZ == 6.67 HU");

        // Render viewmodel quad at z_ndc = 0.4 into [0, 0.1] viewport (rawDepth = 0.04) under reversedDepth=1!
        ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0); // reverse-Z sky clear = 0
        gbuf.BeginFrame(ctx.Get());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        D3D11_VIEWPORT vmVp{0, 0, 16, 16, 0.0f, 0.1f};
        ctx->RSSetViewports(1u, &vmVp);
        // quadVs writes pos.z = 0.5 -> in [0, 0.1] viewport rawDepth = 0.05!
        // With vmProj (z_ndc = 1 - 4/z), normVm = 0.05 / 0.1 = 0.5 -> expected ViewZ = 4 / (1 - 0.5) = 8.0 HU!
        D3D11_DEPTH_STENCIL_DESC revDs{};
        revDs.DepthEnable = TRUE; revDs.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        revDs.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
        ComPtr<ID3D11DepthStencilState> revDss;
        dev->CreateDepthStencilState(&revDs, &revDss);
        ctx->OMSetDepthStencilState(revDss.Get(), 0u);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origPs.Get(), nullptr, 0u);
        ctx->PSSetConstantBuffers(0u, 5u, cbs);

        RtGBufferDrawDesc vmDesc{};
        vmDesc.vsDebugName = "csgo_weapon.vfx_vs";
        vmDesc.isViewmodel = true;
        RtGBuffer::DrawScopeState vmState{};
        Check(gbuf.BeginDraw(ctx.Get(), vmDesc, vmState), "BeginDraw on viewmodel [0,0.1] succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), vmState);
        ctx->OMSetDepthStencilState(nullptr, 0u);

        RtLightingFrameParams vmFrame = frame;
        vmFrame.vmInvViewProj     = vmInv;
        vmFrame.prevVmViewProj    = vmProj;
        vmFrame.cameraPosAndTime  = {1000.0f, 500.0f, 200.0f, 1.0f};
        vmFrame.depthParams       = {0.05f, 0.95f, 1.0f, 0.1f}; // reversed-Z world [0.05, 1.0], VM [0, 0.1]!
        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), vmFrame, false),
              "ResolveAndExport on reversed-Z viewmodel [0,0.1] succeeds");
        auto pxVmZ    = ReadbackTex2D<float>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rViewZ.Get()));
        auto pxVmMeta = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMeta.Get()));
        Check((pxVmMeta[cIdx] & RT_GBUF_FLAG_VIEWMODEL) != 0u, "Viewmodel pixel carries RT_GBUF_FLAG_VIEWMODEL");
        Check(Near(pxVmZ[cIdx], 8.0f, 0.15f),
              "Reversed-Z viewmodel (rawDepth=0.05 <= world minDepth) NOT classified as sky & eye-rebased ViewZ==8.0 HU!");
        // A bent finger moves independently of the rigid weapon. The last camera
        // was rolled by 90 degrees. Both vertex streams are relative to their own eye.
        const float hand[] = {-8,-8,8, -8,24,8, 24,-8,8};
        const float oldHand[] = {8,-10,8, -24,-10,8, 8,22,8};
        auto handVb = makeVb(hand, sizeof(hand));
        auto oldHandVb = makeVb(oldHand, sizeof(oldHand));
        std::vector<RtGBufferDynamicStream> handStream{{handVb.Get(), oldHandVb.Get(), 3u, true}};
        RtFloat4x4 oldVmInv = vmInv;
        oldVmInv.m[0][0] = oldVmInv.m[1][1] = 0.f;
        oldVmInv.m[0][1] = -1.f;
        oldVmInv.m[1][0] = 1.f;
        auto checkHand = [&](const RtFloat4x4* prior, float dx, const char* message) {
            Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), vmFrame, false,
                                        0, 0, handStream, prior), "Resolve paired hand motion");
            auto mv = ReadbackTex2D<Half2>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMv.Get()));
            Check(Near(fp16ToF32(mv[cIdx].x), dx, 0.001f) && Near(fp16ToF32(mv[cIdx].y), 0.f, 0.001f), message);
        };
        checkHand(&oldVmInv, -0.125f, "Finger motion survives camera roll and a distant world origin");
        checkHand(nullptr, 0.f, "Unmatched pose keeps rigid fallback");
        vmFrame.modeAndFlags.z |= RT_DIRTY_CAMERA_CUT;
        checkHand(&oldVmInv, 0.f, "Camera cut discards paired viewmodel history");
        vmFrame.modeAndFlags.z &= ~RT_DIRTY_CAMERA_CUT;
        const float hidden[] = {-9,-9,9, -9,27,9, 27,-9,9};
        auto hiddenVb = makeVb(hidden, sizeof(hidden));
        handStream[0].currVertices = hiddenVb.Get();
        checkHand(&oldVmInv, 0.f, "A hidden sleeve cannot write through the front finger");
        std::printf("  [OK] Reversed-Z viewmodel [0,0.1] + eye rebase and independent finger motion: ViewZ=%.2f HU\n", pxVmZ[cIdx]);
    }

    // ---- Test 4E: Verify Alpha-Test Discard Preserved on Patched Foliage Shader ----
    {
        const D3D_SHADER_MACRO discardMacros[] = {
            {"F_DISCARD", "1"}, {"F_CB10_COLLISION", "0"}, {"F_HIGH_CUBE_SLOT", "0"}, {"F_OMASK", "0"}, {nullptr, nullptr}
        };
        ComPtr<ID3DBlob> discBlob;
        Check(CompileShaderStr(kCs2MockForwardPsHlsl, "ps_5_0", discardMacros, discBlob), "Compile discard foliage PS");
        ComPtr<ID3D11PixelShader> origDiscPs;
        Check(SUCCEEDED(dev->CreatePixelShader(discBlob->GetBufferPointer(), discBlob->GetBufferSize(), nullptr, &origDiscPs)),
              "Create original discard foliage PS");
        gbuf.NotePixelShader(origDiscPs.Get(), discBlob->GetBufferPointer(), discBlob->GetBufferSize());
        gbuf.WaitForPendingDerivations();

        // AlphaCutoff = 0.5: left half (uv.x < 0.5, x < 8) MUST discard; right half (x >= 8) writes!
        MatCb0 matCutout = mat0;
        matCutout.roughMetalEmisAlpha[3] = 0.5f;
        auto cbCutout = makeInitCb(&matCutout, sizeof(matCutout));

        ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        ctx->RSSetViewports(1u, &vp);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origDiscPs.Get(), nullptr, 0u);
        ID3D11Buffer* cbsCut[5] = {cbCutout.Get(), nullptr, nullptr, cb3.Get(), cb4.Get()};
        ctx->PSSetConstantBuffers(0u, 5u, cbsCut);

        RtGBufferDrawDesc folDesc{};
        folDesc.vsDebugName = "csgo_foliage.vfx_vs";
        RtGBuffer::DrawScopeState folState{};
        Check(gbuf.BeginDraw(ctx.Get(), folDesc, folState), "BeginDraw on alpha-tested foliage PS succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), folState);

        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
              "Resolve after foliage cutout draw succeeds");
        auto pxFolMeta = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMeta.Get()));
        auto pxFolZ    = ReadbackTex2D<float>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rViewZ.Get()));
        // Pixel (2, 8) has uv.x = 2.5/16 < 0.5 -> MUST be discarded (sky ViewZ == 1e6, meta == 0)!
        Check(pxFolZ[8u * 16u + 2u] > 1e5f && pxFolMeta[8u * 16u + 2u] == 0u,
              "Discarded foliage pixel (uv.x < cutoff) writes neither depth nor G-Buffer MRTs");
        // Pixel (12, 8) has uv.x = 12.5/16 > 0.5 -> MUST pass (ViewZ == 50, class == FOLIAGE_LEAF)!
        Check(Near(pxFolZ[8u * 16u + 12u], 50.0f, 0.25f) &&
              RtGBufferMatClass(pxFolMeta[8u * 16u + 12u]) == RT_MAT_CLASS_FOLIAGE_LEAF,
              "Non-discarded foliage pixel writes depth and RT_MAT_CLASS_FOLIAGE_LEAF");
        std::printf("  [OK] Alpha-tested foliage discard preserved across all 5 MRTs!\n");

        // Verify fallback safety (#159):
        //   1. Non-lit discard PS (like CS2 FP body-clip shader) NEVER binds fallbackMinimalPs!
        //   2. Uncompiled lit discard PS NEVER binds fallbackMinimalPs!
        //   3. Depth-only (RenderTargetWriteMask == 0) draw NEVER attaches MRTs!
        const char* kBodyClipPsHlsl = R"HLSL(
float4 main(float4 p : SV_Position) : SV_Target0 {
    if (p.x >= 0.0) discard;
    return float4(1, 1, 1, 1);
}
)HLSL";
        ComPtr<ID3DBlob> clipBlob;
        Check(CompileShaderStr(kBodyClipPsHlsl, "ps_5_0", nullptr, clipBlob), "Compile mock FP body-clip discard PS");
        ComPtr<ID3D11PixelShader> clipPs;
        Check(SUCCEEDED(dev->CreatePixelShader(clipBlob->GetBufferPointer(), clipBlob->GetBufferSize(), nullptr, &clipPs)),
              "Create mock FP body-clip discard PS");
        gbuf.NotePixelShader(clipPs.Get(), clipBlob->GetBufferPointer(), clipBlob->GetBufferSize());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        ctx->PSSetShader(clipPs.Get(), nullptr, 0u);
        RtGBufferDrawDesc bodyDesc{}; bodyDesc.vsDebugName = "csgo_character.vfx_vs";
        RtGBuffer::DrawScopeState bodyState{};
        Check(!gbuf.BeginDraw(ctx.Get(), bodyDesc, bodyState),
              "Non-lit / discard FP body-clip shader skips fallbackMinimalPs (no grey head silhouette!)");

        // Uncompiled lit discard PS (not noted or not yet derived) MUST also skip fallbackMinimalPs!
        ComPtr<ID3D11PixelShader> uncompiledDiscPs;
        dev->CreatePixelShader(discBlob->GetBufferPointer(), discBlob->GetBufferSize(), nullptr, &uncompiledDiscPs);
        ctx->PSSetShader(uncompiledDiscPs.Get(), nullptr, 0u);
        RtGBuffer::DrawScopeState uncompState{};
        Check(!gbuf.BeginDraw(ctx.Get(), folDesc, uncompState),
              "Uncompiled discard PS skips fallbackMinimalPs instead of un-discarding geometry");

        // Depth-only blend state (RenderTargetWriteMask == 0) skips MRT attachment!
        D3D11_BLEND_DESC depthOnlyBd{};
        depthOnlyBd.RenderTarget[0].RenderTargetWriteMask = 0u;
        ComPtr<ID3D11BlendState> depthOnlyBs;
        dev->CreateBlendState(&depthOnlyBd, &depthOnlyBs);
        ctx->OMSetBlendState(depthOnlyBs.Get(), nullptr, 0xFFFFFFFFu);
        ctx->PSSetShader(origPs.Get(), nullptr, 0u);
        RtGBuffer::DrawScopeState depthOnlyState{};
        Check(!gbuf.BeginDraw(ctx.Get(), ddesc, depthOnlyState),
              "Depth-only draw (RenderTargetWriteMask == 0) skips G-Buffer MRT attachment");
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);

        // Auxiliary RTV with mismatched dimensions (32x32 vs active 16x16) MUST skip cleanly
        // WITHOUT destroying or reallocating active G-Buffer / SHARED_NTHANDLE targets (#167)!
        {
            const auto beforeHandles = gbuf.GetSharedHandles();
            D3D11_TEXTURE2D_DESC auxC = ctd; auxC.Width = 32; auxC.Height = 32;
            D3D11_TEXTURE2D_DESC auxD = dtd; auxD.Width = 32; auxD.Height = 32;
            ComPtr<ID3D11Texture2D> auxColor, auxDepth;
            ComPtr<ID3D11RenderTargetView> auxRtv; ComPtr<ID3D11DepthStencilView> auxDsv;
            dev->CreateTexture2D(&auxC, nullptr, &auxColor);
            dev->CreateRenderTargetView(auxColor.Get(), nullptr, &auxRtv);
            dev->CreateTexture2D(&auxD, nullptr, &auxDepth);
            dev->CreateDepthStencilView(auxDepth.Get(), &dsvd, &auxDsv);
            ID3D11RenderTargetView* auxRtvRaw = auxRtv.Get();
            ctx->OMSetRenderTargets(1u, &auxRtvRaw, auxDsv.Get());
            ctx->PSSetShader(origPs.Get(), nullptr, 0u);
            RtGBuffer::DrawScopeState auxState{};
            Check(!gbuf.BeginDraw(ctx.Get(), ddesc, auxState),
                  "Auxiliary mismatched-size RTV draw skips G-Buffer MRT attachment (#167)");
            const auto afterHandles = gbuf.GetSharedHandles();
            Check(afterHandles.width == beforeHandles.width &&
                  afterHandles.height == beforeHandles.height &&
                  afterHandles.viewZSrv == beforeHandles.viewZSrv &&
                  afterHandles.viewZ == beforeHandles.viewZ,
                  "Auxiliary RTV draw NEVER destroys or reallocates active shared G-Buffer handles (#167)!");
            ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        }
        // MSAA-only change at matching (width, height) MUST preserve all 8 1x SHARED_NTHANDLE
        // outputs untouched (only recreating the 4 internal D3D11 raster MRTs)!
        {
            const auto beforeHandles = gbuf.GetSharedHandles();
            Check(gbuf.EnsureTargets(16u, 16u, 4u, 0u), "EnsureTargets 1x -> 4x MSAA at same dims succeeds");
            const auto midHandles = gbuf.GetSharedHandles();
            Check(midHandles.viewZ == beforeHandles.viewZ &&
                  midHandles.normalRoughness == beforeHandles.normalRoughness &&
                  midHandles.diffuseAO == beforeHandles.diffuseAO &&
                  midHandles.specularF0Metallic == beforeHandles.specularF0Metallic &&
                  midHandles.emissive == beforeHandles.emissive &&
                  midHandles.matMetaNg == beforeHandles.matMetaNg &&
                  midHandles.rawDepth == beforeHandles.rawDepth &&
                  midHandles.motionVectors == beforeHandles.motionVectors &&
                  midHandles.viewZSrv == beforeHandles.viewZSrv &&
                  midHandles.normalRoughnessSrv == beforeHandles.normalRoughnessSrv &&
                  midHandles.diffuseAOSrv == beforeHandles.diffuseAOSrv &&
                  midHandles.specularF0MetallicSrv == beforeHandles.specularF0MetallicSrv &&
                  midHandles.emissiveSrv == beforeHandles.emissiveSrv &&
                  midHandles.matMetaNgSrv == beforeHandles.matMetaNgSrv &&
                  midHandles.rawDepthSrv == beforeHandles.rawDepthSrv &&
                  midHandles.motionVectorsSrv == beforeHandles.motionVectorsSrv,
                  "MSAA-only change preserves ALL 8 1x SHARED_NTHANDLE handles & SRVs untouched (#167)!");
            // First eligible 1x draw on a fresh frame adapts D3D11 raster MRTs 4x -> 1x without touching shared handles!
            gbuf.BeginFrame(ctx.Get());
            ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
            ctx->PSSetShader(origPs.Get(), nullptr, 0u);
            RtGBuffer::DrawScopeState adaptState{};
            Check(gbuf.BeginDraw(ctx.Get(), ddesc, adaptState),
                  "First eligible 1x draw adapts raster MRTs cleanly from 4x -> 1x without reallocating shared handles");
            gbuf.EndDraw(ctx.Get(), adaptState);
            const auto afterAdaptHandles = gbuf.GetSharedHandles();
            Check(afterAdaptHandles.viewZ == beforeHandles.viewZ &&
                  afterAdaptHandles.viewZSrv == beforeHandles.viewZSrv,
                  "BeginDraw MSAA raster adaptation preserves ALL 8 1x SHARED_NTHANDLE handles untouched (#167)!");
        }
        std::printf("  [OK] Discard/non-lit/depth-only/aux-RTV/MSAA-preserve guards verified (#159/#167)!\n");
    }

    // ---- Test 4E2: Exact Live CS2 `withdiff.asm` Pattern (Shadowed Pixel + t22 ScreenShadow +
    //                AdjustRoughnessByGeometricNormal 0.333/exp/max + cb3[18] Ambient Fill Zeroing!) ----
    {
        const char* kRealCs2PatternPsHlsl = R"HLSL(
cbuffer PerMaterial : register(b0) {
    float4 g_baseColorAndAo;
    float4 g_roughMetalEmis;
    float4 g_normalAndFog;
    float4 g_emissiveColor;
};
cbuffer LightingCB : register(b3) {
    float4 g_hdr[18];
    float4 g_ambientFill;      // cb3[18].xyz (MUST BE ZEROED so Emissive has 0 leak!)
    uint4  g_lightCounts;      // cb3[19].z
    float4 g_pad[1925];
    float4 g_sunDirAndMinR;    // cb3[1945].xyz = sunDir, .w = minRoughness
    float4 g_sunRadiance;      // cb3[1946].xyz
    float4 g_tail[43];
};
cbuffer ViewCB : register(b4) {
    float4 g_v0;
    float4 g_viewFlags;        // cb4[1].x = ssao, cb4[1].y = screenShadow
    float4 g_vPad[23];
    float4 g_fogParams;        // cb4[25]
    float4 g_vTail[14];
};
struct LightRec480 { float4 rows[30]; };
Texture2DArray<float4>        g_tLightmapDir : register(t1);
Texture2DArray<float4>        g_tLightmapIrr : register(t2);
Texture2D<float4>             g_tScreenShad  : register(t22);
StructuredBuffer<LightRec480> g_lights       : register(t21);
SamplerState           g_sLinear : register(s0);
SamplerComparisonState g_sShadow : register(s1);
struct PsIn { float4 pos : SV_Position; float3 wpos : TEXCOORD0; float3 wnorm : TEXCOORD1; float2 uv : TEXCOORD2; };
float4 main(PsIn i) : SV_Target0 {
    float3 baseColor = g_baseColorAndAo.rgb;
    float  matAo     = g_baseColorAndAo.a;
    float  rawRough  = g_roughMetalEmis.x;
    float  metallic  = g_roughMetalEmis.y;
    float3 N         = normalize(g_normalAndFog.xyz + i.wnorm * 1e-6);

    // Exact CS2 pre-lighting PBR split (withdiff.asm:385-388)
    float3 diffuseColor = (1.0 - metallic) * baseColor;
    float3 specF0       = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);

    // Exact CS2 AdjustRoughnessByGeometricNormal (withdiff.asm:389-398)
    float3 dndx = ddx_coarse(i.wnorm);
    float3 dndy = ddy_coarse(i.wnorm);
    float  geoR = exp(log(min(max(dot(dndx, dndx), dot(dndy, dndy)), 1.0) + 1e-8) * 0.333);
    float  roughness = max(geoR, rawRough);

    float3 irr = g_tLightmapIrr.Sample(g_sLinear, float3(i.uv, 0.0)).rgb;
    float  ndotl = dot(g_sunDirAndMinR.xyz, N);
    float  vis = 1.0;
    [branch]
    if (ndotl > 0.0) {
        vis = g_tLightmapDir.SampleCmpLevelZero(g_sShadow, float3(i.uv, 0.0), 0.5);
        [branch]
        if (g_viewFlags.y != 0.0) {
            // CS2 t22 screen-space shadow sample (MUST NOT be mistaken for g_tBRDFLookup roughness!)
            vis = min(vis, g_tScreenShad.SampleLevel(g_sLinear, i.uv, 0.0).r);
        }
    }
    float3 dirDiff = g_ambientFill.xyz;
    float3 dirSpec = float3(0, 0, 0);
    [branch]
    if (ndotl * vis > 0.0) {
        float sunR = max(roughness, g_sunDirAndMinR.w);
        float3 sunRad = vis * g_sunRadiance.xyz;
        dirDiff += max(ndotl, 0.0) * sunRad;
        dirSpec += (sunR * specF0) * sunRad;
    }
    [loop]
    for (uint li = 0u; li < g_lightCounts.z; ++li) {
        LightRec480 rec = g_lights[li];
        dirDiff += rec.rows[0].rgb * saturate(dot(N, normalize(rec.rows[1].xyz - i.wpos)));
    }
    // Exact CS2 post-loop multi-scatter F0 + epilogue (withdiff.asm:962-969)
    float r4 = roughness * roughness * roughness * roughness;
    dirSpec *= (specF0 * r4 + 1.0);
    float3 totalDiff = irr * matAo + dirDiff;
    float3 color = totalDiff * diffuseColor + dirSpec * matAo;
    color += g_emissiveColor.rgb * g_roughMetalEmis.z;
    return float4(color, 1.0);
}
)HLSL";
        ComPtr<ID3DBlob> cs2Blob;
        Check(CompileShaderStr(kRealCs2PatternPsHlsl, "ps_5_0", nullptr, cs2Blob), "Compile real-CS2 withdiff pattern PS");
        std::vector<uint8_t> cs2Patched;
        NativeGBufferInfo cs2Info{};
        Check(NativeGBufferProgram(cs2Blob->GetBufferPointer(), cs2Blob->GetBufferSize(), cs2Patched, &cs2Info),
              "NativeGBufferProgram v2 succeeds on real-CS2 withdiff pattern");
        Check(cs2Info.capturedNormal == 1u && cs2Info.capturedDiffuse == 1u &&
              cs2Info.capturedRoughness == 1u && cs2Info.capturedSpecF0 == 1u &&
              cs2Info.capturedMatAo == 1u && cs2Info.capturedMetallic == 1u,
              "v2 captures ALL 6 PBR anchors (N, Diff, Rough, F0, AO, Metallic) on real-CS2 pattern!");

        ComPtr<ID3D11PixelShader> origCs2Ps;
        Check(SUCCEEDED(dev->CreatePixelShader(cs2Blob->GetBufferPointer(), cs2Blob->GetBufferSize(), nullptr, &origCs2Ps)),
              "Create real-CS2 pattern PS");
        gbuf.NotePixelShader(origCs2Ps.Get(), cs2Blob->GetBufferPointer(), cs2Blob->GetBufferSize());
        gbuf.WaitForPendingDerivations();

        // Test a SHADOWED pixel (sunDir = (0, 0, +1), opposite to N = (0, 0, -1) -> NdotL = -1 < 0!)
        // AND huge cb3[18] ambient fill = (5, 5, 5), Roughness = 0.34, Metallic = 0.60, AO = 0.72!
        MatCb0 shadMat{
            {0.90f, 0.40f, 0.20f, 0.72f},
            {0.34f, 0.60f, 1.00f, 0.00f},
            {0.0f,  0.0f, -1.0f,  0.0f},
            {1.50f, 0.25f, 0.00f, 0.04f}
        };
        auto cbShad0 = makeInitCb(&shadMat, sizeof(shadMat));
        std::vector<float> shadLightCb(1990u * 4u, 0.0f);
        shadLightCb[18u * 4u + 0] = 5.0f; shadLightCb[18u * 4u + 1] = 5.0f; shadLightCb[18u * 4u + 2] = 5.0f;
        shadLightCb[1945u * 4u + 2] = 1.0f; // opposite to N = (0,0,-1) -> SHADOWED!
        shadLightCb[1945u * 4u + 3] = 0.05f;
        shadLightCb[1946u * 4u + 0] = 50.0f; shadLightCb[1946u * 4u + 1] = 50.0f; shadLightCb[1946u * 4u + 2] = 50.0f;
        auto cbShad3 = makeInitCb(shadLightCb.data(), UINT(shadLightCb.size() * 4u));
        std::vector<float> shadViewCb(40u * 4u, 0.0f);
        shadViewCb[1u * 4u + 1] = 1.0f; // enable cb4[1].y screenShadow!
        auto cbShad4 = makeInitCb(shadViewCb.data(), UINT(shadViewCb.size() * 4u));

        ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        ctx->RSSetViewports(1u, &vp);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origCs2Ps.Get(), nullptr, 0u);
        ID3D11Buffer* cbsShad[5] = {cbShad0.Get(), nullptr, nullptr, cbShad3.Get(), cbShad4.Get()};
        ctx->PSSetConstantBuffers(0u, 5u, cbsShad);
        RtGBuffer::DrawScopeState shadState{};
        Check(gbuf.BeginDraw(ctx.Get(), ddesc, shadState), "BeginDraw on real-CS2 shadowed pattern succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), shadState);

        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
              "Resolve on real-CS2 shadowed pattern succeeds");
        auto sNormR = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rNormR.Get()));
        auto sDiff  = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
        auto sSpec  = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()));
        auto sEmis  = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rEmis.Get()));

        const float shRough = fp16ToF32(sNormR[cIdx].w);
        const float shDR    = srgbToLin(uint8_t(sDiff[cIdx] & 0xFFu));
        const float shAo    = float((sDiff[cIdx] >> 24u) & 0xFFu) / 255.0f;
        const float shF0R   = float(sSpec[cIdx] & 0xFFu) / 255.0f;
        const float shM     = float((sSpec[cIdx] >> 24u) & 0xFFu) / 255.0f;
        const RtFloat3 shEm = half4ToRgb(sEmis[cIdx]);

        // Expected: Diff.r = 0.4 * 0.9 = 0.36, F0.r = lerp(0.04, 0.9, 0.6) = 0.556, M = 0.60, Rough = 0.34, AO = 0.72, Emis = (1.5, 0.25, 0.0)!
        Check(Near(shRough, 0.34f, 0.02f), "Shadowed CS2 pixel extracts exact Roughness=0.34 (not t22 screen UV.x!)");
        Check(Near(shDR, 0.36f, 0.02f),    "Shadowed CS2 pixel extracts exact DiffuseColor.r=0.36 (unconditional!)");
        Check(Near(shAo, 0.72f, 0.02f),    "Shadowed CS2 pixel extracts exact post-loop MaterialAO=0.72!");
        Check(Near(shF0R, 0.556f, 0.02f),  "Shadowed CS2 pixel extracts exact SpecularF0.r=0.556!");
        Check(Near(shM, 0.60f, 0.02f),     "Shadowed CS2 pixel extracts exact direct Metallic=0.60!");
        Check(Near(shEm.x, 1.50f, 0.08f) && Near(shEm.y, 0.25f, 0.04f) && Near(shEm.z, 0.0f, 0.02f),
              "cb3[18]=(5,5,5) ambient fill zeroed -> Emissive=(1.50,0.25,0.00) with zero leak!");
        std::printf("  [OK] Real-CS2 shadowed pattern verified: R=%.2f Diff.r=%.2f AO=%.2f F0.r=%.2f M=%.2f Emis=(%.2f,%.2f,%.2f)\n",
                    shRough, shDR, shAo, shF0R, shM, shEm.x, shEm.y, shEm.z);
    }

    // ---- Test 4E3: Live CS2 de_inferno cb11[1992] + Kulla-Conty t5 Texture2DArray (1/21 = 0.047619)
    //                Corner-Decal Shader (Regression for 3,297 pitch-black Kulla-Conty shaders!) ----
    {
        static constexpr char kCs2Cb11KullaPsHlsl[] = R"HLSL(
struct LightRec480 { float4 rows[30]; };
cbuffer Cb0  : register(b0)  { float4 g_albedoAo; float4 g_roughMetalEmis; float4 g_normalTint; float4 g_emisF0; };
cbuffer Cb3  : register(b3)  { float4 g_auxUnused[1992]; };
cbuffer Cb11 : register(b11) {
    float4 g_pad0[18];
    float4 g_ambientFill;      // cb11[18]
    uint4  g_lightCounts;      // cb11[19]
    float4 g_pad1[1925];
    float4 g_sunDirAndMinR;    // cb11[1945]
    float4 g_sunRadiance;      // cb11[1946]
    float4 g_pad2[45];
};
Texture2DArray<float4>        g_tLightmapIrr : register(t2);
Texture2DArray<float4>        g_tBrdfLut     : register(t5);
TextureCube<float4>           g_tEnvCube     : register(t12);
StructuredBuffer<LightRec480> g_lights       : register(t14);
SamplerState                  g_sLinear      : register(s0);

struct PsIn {
    float4 pos   : SV_Position;
    float3 wpos  : TEXCOORD0;
    float3 wnorm : TEXCOORD1;
    float2 uv    : TEXCOORD2;
};

float4 main(PsIn i) : SV_Target0 {
    float3 N = normalize(g_normalTint.xyz);
    // Pre-lighting lerp(1.0, tint, mask) -> mad _, _, _, l(1,1,1): MUST NOT match multi-scatter SpecularF0!
    float3 vertMod = lerp(float3(1.0, 1.0, 1.0), g_normalTint.rgb, 0.0);
    float3 baseColor = g_albedoAo.rgb * vertMod;
    float  matAo     = g_albedoAo.w;
    float  roughness = g_roughMetalEmis.x;
    float3 specF0    = float3(g_emisF0.w, g_emisF0.w, g_emisF0.w);
    // Corner-overlay shader with NO pre-lighting (1-M) split (dielectric plaster overlay!)
    float3 diffuseColor = baseColor;

    float3 irr = g_tLightmapIrr.Sample(g_sLinear, float3(i.uv, 0.0)).rgb;
    float  ndotl = dot(g_sunDirAndMinR.xyz, N);
    float3 dirDiff = g_ambientFill.xyz;
    float3 dirSpec = float3(0, 0, 0);
    [branch]
    if (ndotl > 0.0) {
        float sunR = max(roughness, g_sunDirAndMinR.w);
        float3 sunRad = g_sunRadiance.xyz;
        dirDiff += ndotl * sunRad;
        dirSpec += (sunR * specF0) * sunRad;
    }
    [loop]
    for (uint li = 0u; li < g_lightCounts.z; ++li) {
        LightRec480 rec = g_lights[li];
        dirDiff += rec.rows[0].rgb * saturate(dot(N, normalize(rec.rows[1].xyz - i.wpos)));
    }
    // Exact CS2 Kulla-Conty IBL block (0021495f / 054b543c):
    //   1 - dfg.y & (1 - dfg.y) * F_ms ~= 0.002 MUST NOT pollute DiffuseColor or Metallic!
    float3 envCube = g_tEnvCube.SampleLevel(g_sLinear, N, roughness * 6.0).rgb;
    float2 dfg = g_tBrdfLut.SampleLevel(g_sLinear, float3(roughness, 0.5, 1.0), 0.0).xy;
    float3 fss = lerp(dfg.xxx, dfg.yyy, specF0);
    float  invE = 1.0 - dfg.y;
    float3 fAvg = specF0 + (1.0 - specF0) * 0.047619048;
    float3 fms  = (fss * fAvg) / max(1.0 - fAvg * invE, 1e-4);
    float3 ems  = invE * fms; // ~0.002 near-black! (v2 wrongly captured this as DiffuseColor!)
    float3 envSpec = envCube * (fss + ems);
    float3 kd   = 1.0 - (fss + ems);
    float3 indDiff = kd * irr;
    float3 totDiff = indDiff * matAo + dirDiff;
    float3 color = totDiff * diffuseColor + dirSpec + envSpec * matAo;
    color += g_auxUnused[11].rgb * 0.0; // keep cb3 declared
    return float4(color, g_roughMetalEmis.w);
}
)HLSL";
        ComPtr<ID3DBlob> cb11Blob;
        Check(CompileShaderStr(kCs2Cb11KullaPsHlsl, "ps_5_0", nullptr, cb11Blob), "Compile cb11 Kulla-Conty corner-decal PS");
        std::vector<uint8_t> cb11Patched;
        NativeGBufferInfo cb11Info{};
        Check(NativeGBufferProgram(cb11Blob->GetBufferPointer(), cb11Blob->GetBufferSize(), cb11Patched, &cb11Info),
              "NativeGBufferProgram v3 succeeds on cb11[1992] Kulla-Conty corner-decal PS");
        Check(cb11Info.capturedNormal == 1u && cb11Info.capturedDiffuse == 1u &&
              cb11Info.capturedSpecF0 == 1u && cb11Info.capturedRoughness == 1u &&
              cb11Info.capturedMetallic == 0u && cb11Info.stubbedLampLoops == 1u,
              "v3 captures real Diffuse/Normal/SpecF0/Roughness on cb11 Kulla-Conty shader without false Metallic & stubs cb11[19] loop!");

        ComPtr<ID3D11PixelShader> origCb11Ps;
        Check(SUCCEEDED(dev->CreatePixelShader(cb11Blob->GetBufferPointer(), cb11Blob->GetBufferSize(), nullptr, &origCb11Ps)),
              "Create cb11 Kulla-Conty PS");
        gbuf.NotePixelShader(origCb11Ps.Get(), cb11Blob->GetBufferPointer(), cb11Blob->GetBufferSize());
        gbuf.WaitForPendingDerivations();

        // Create tiny Texture2DArray t5 BRDF LUT returning (0.05, 0.95) so 1-dfg.y=0.05, ems~=0.002!
        D3D11_TEXTURE2D_DESC lutDesc{};
        lutDesc.Width = 2; lutDesc.Height = 2; lutDesc.MipLevels = 1; lutDesc.ArraySize = 2;
        lutDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; lutDesc.SampleDesc.Count = 1;
        lutDesc.Usage = D3D11_USAGE_IMMUTABLE; lutDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        float lutPx[16] = {0.05f, 0.95f, 0, 1, 0.05f, 0.95f, 0, 1, 0.05f, 0.95f, 0, 1, 0.05f, 0.95f, 0, 1};
        D3D11_SUBRESOURCE_DATA lutInit[2] = {{lutPx, 32, 0}, {lutPx, 32, 0}};
        ComPtr<ID3D11Texture2D> lutTex; ComPtr<ID3D11ShaderResourceView> lutSrv;
        Check(SUCCEEDED(dev->CreateTexture2D(&lutDesc, lutInit, &lutTex)) &&
              SUCCEEDED(dev->CreateShaderResourceView(lutTex.Get(), nullptr, &lutSrv)), "Create t5 BRDF LUT");

        MatCb0 plasterMat{
            {0.80f, 0.72f, 0.56f, 0.85f}, // warm de_inferno plaster albedo + AO=0.85
            {0.42f, 0.00f, 0.00f, 1.00f}, // rough=0.42, alpha=1.0
            {0.0f,  0.0f, -1.0f,  0.0f},
            {0.0f,  0.0f,  0.0f,  0.04f}
        };
        auto cbPlaster0 = makeInitCb(&plasterMat, sizeof(plasterMat));
        std::vector<float> cb11Data(1992u * 4u, 0.0f);
        cb11Data[18u * 4u + 0] = 4.0f; cb11Data[18u * 4u + 1] = 4.0f; cb11Data[18u * 4u + 2] = 4.0f;
        cb11Data[1945u * 4u + 2] = -1.0f; cb11Data[1945u * 4u + 3] = 0.05f;
        cb11Data[1946u * 4u + 0] = 40.0f; cb11Data[1946u * 4u + 1] = 40.0f; cb11Data[1946u * 4u + 2] = 40.0f;
        auto cb11Buf = makeInitCb(cb11Data.data(), UINT(cb11Data.size() * 4u));

        ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        ctx->RSSetViewports(1u, &vp);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origCb11Ps.Get(), nullptr, 0u);
        ID3D11Buffer* cb0Raw = cbPlaster0.Get();
        ID3D11Buffer* cb11Raw = cb11Buf.Get();
        ctx->PSSetConstantBuffers(0u, 1u, &cb0Raw);
        ctx->PSSetConstantBuffers(3u, 1u, &cb11Raw);
        ctx->PSSetConstantBuffers(11u, 1u, &cb11Raw);
        ID3D11ShaderResourceView* lutSrvRaw = lutSrv.Get();
        ctx->PSSetShaderResources(5u, 1u, &lutSrvRaw);
        RtGBuffer::DrawScopeState cb11State{};
        Check(gbuf.BeginDraw(ctx.Get(), ddesc, cb11State), "BeginDraw on cb11 Kulla-Conty plaster PS succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), cb11State);
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ctx->PSSetShaderResources(5u, 1u, &nullSrv);

        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
              "Resolve on cb11 Kulla-Conty plaster PS succeeds");
        auto kDiff = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
        auto kSpec = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()));
        auto kEmis = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rEmis.Get()));
        const float kR = srgbToLin(uint8_t(kDiff[cIdx] & 0xFFu));
        const float kG = srgbToLin(uint8_t((kDiff[cIdx] >> 8u) & 0xFFu));
        const float kB = srgbToLin(uint8_t((kDiff[cIdx] >> 16u) & 0xFFu));
        const float kM = float((kSpec[cIdx] >> 24u) & 0xFFu) / 255.0f;
        const float kF0 = float(kSpec[cIdx] & 0xFFu) / 255.0f;
        const RtFloat3 kEm = half4ToRgb(kEmis[cIdx]);
        Check(Near(kR, 0.80f, 0.02f) && Near(kG, 0.72f, 0.02f) && Near(kB, 0.56f, 0.02f),
              "cb11 Kulla-Conty plaster extracts real Diffuse=(0.80,0.72,0.56), NOT pitch-black 0.002!");
        Check(Near(kM, 0.00f, 0.02f) && Near(kF0, 0.04f, 0.02f),
              "cb11 Kulla-Conty plaster preserves dielectric M=0.00 & F0=0.04 (not polluted 0.95!)");
        Check(kEm.x < 0.02f && kEm.y < 0.02f && kEm.z < 0.02f,
              "cb11[1946] sun & cb11[18] ambient fill zeroed cleanly (Emissive==0)!");
        std::printf("  [OK] cb11 Kulla-Conty corner-decal verified: Diff=(%.2f,%.2f,%.2f) F0=%.2f M=%.2f Emis=%.2f\n",
                    kR, kG, kB, kF0, kM, kEm.x);

        // ---- Test 4E4: csgo_character CT Bot pow(1-M, cb0[7].w) + LPV t16 + Kulla-Conty vec3 k_d ----
        static constexpr char kCs2CharacterPowPsHlsl[] = R"HLSL(
struct LightRec480 { float4 rows[30]; };
cbuffer Cb0 : register(b0) { float4 g_albedoAo; float4 g_roughMetalExp; float4 g_normalTint; float4 g_emisF0; };
cbuffer Cb2 : register(b2) { float4 g_probeAtlas[3600]; };
cbuffer Cb3 : register(b3) {
    float4 g_pad0[18];
    float4 g_ambientFill;      // cb3[18]
    uint4  g_lightCounts;      // cb3[19]
    float4 g_pad1[1925];
    float4 g_sunDirAndMinR;    // cb3[1945]
    float4 g_sunRadiance;      // cb3[1946]
    float4 g_pad2[43];
};
Texture2DArray<float4>        g_tBrdfLut : register(t5);
TextureCube<float4>           g_tEnvCube : register(t12);
Texture3D<float4>             g_tLpv     : register(t16);
Texture3D<float4>             g_tLpvOcc  : register(t17);
StructuredBuffer<LightRec480> g_lights   : register(t18);
Texture2D<float>              g_tShadow  : register(t6);
SamplerState                  g_sLinear  : register(s0);
SamplerComparisonState        g_sShadow  : register(s3);

struct PsIn {
    float4 pos   : SV_Position;
    float3 wpos  : TEXCOORD0;
    float3 wnorm : TEXCOORD1;
    float2 uv    : TEXCOORD2;
};

float4 main(PsIn i) : SV_Target0 {
    float3 N = normalize(g_normalTint.xyz);
    float3 baseColor = g_albedoAo.rgb;
    float  matAo     = g_albedoAo.w;
    float  roughness = g_roughMetalExp.x;
    float  metallic  = g_roughMetalExp.y;
    float  diffExp   = g_roughMetalExp.z; // csgo_character g_flDiffuseExponent!
    // Exact csgo_character (03a01f41) pow(1 - M, exp) + F0 = lerp(0.02, BaseColor, M):
    float3 diffuseColor = pow(max(1.0 - metallic, 1e-4), diffExp) * baseColor;
    float3 specF0       = lerp(float3(0.02, 0.02, 0.02), baseColor, metallic);

    uint probeIdx = g_lightCounts.y;
    float3 lpv = g_tLpv.SampleLevel(g_sLinear, i.wpos * 0.01, 0.0).rgb *
                 g_tLpvOcc.SampleLevel(g_sLinear, i.wpos * 0.01, 0.0).r * g_probeAtlas[probeIdx].rgb;
    float  ndotl = dot(g_sunDirAndMinR.xyz, N);
    float  vis = g_tShadow.SampleCmpLevelZero(g_sShadow, i.uv, 0.5);
    float3 dirDiff = g_ambientFill.xyz + g_pad2[g_lightCounts.w].rgb * 0.0;
    [branch]
    if (ndotl > 0.0) {
        dirDiff += (ndotl * vis) * g_sunRadiance.xyz;
    }
    [loop]
    for (uint li = 0u; li < g_lightCounts.z; ++li) {
        LightRec480 rec = g_lights[li];
        dirDiff += rec.rows[0].rgb * saturate(dot(N, normalize(rec.rows[1].xyz - i.wpos)));
    }
    float3 envCube = g_tEnvCube.SampleLevel(g_sLinear, N, roughness * 6.0).rgb;
    float2 dfg = g_tBrdfLut.SampleLevel(g_sLinear, float3(roughness, 0.5, 1.0), 0.0).xy;
    float3 fss = lerp(dfg.xxx, dfg.yyy, specF0);
    float  invE = 1.0 - dfg.y;
    float3 fAvg = specF0 + (1.0 - specF0) * 0.047619048;
    float3 fms  = (fss * fAvg) / max(1.0 - fAvg * invE, 1e-4);
    float3 ems  = invE * fms;
    float3 kd   = 1.0 - (fss + ems);
    float3 totDiff = (kd * lpv) * matAo + dirDiff;
    float3 color = totDiff * diffuseColor + envCube * (fss + ems) * matAo;
    return float4(color, 1.0);
}
)HLSL";
        ComPtr<ID3DBlob> charBlob;
        Check(CompileShaderStr(kCs2CharacterPowPsHlsl, "ps_5_0", nullptr, charBlob), "Compile csgo_character pow(1-M) PS");
        std::vector<uint8_t> charPatched;
        NativeGBufferInfo charInfo{};
        Check(NativeGBufferProgram(charBlob->GetBufferPointer(), charBlob->GetBufferSize(), charPatched, &charInfo),
              "NativeGBufferProgram v3 succeeds on csgo_character pow(1-M) PS");
        Check(charInfo.capturedDiffuse == 1u && charInfo.capturedSpecF0 == 1u &&
              charInfo.capturedMetallic == 1u && charInfo.capturedNormal == 1u,
              "v3 captures DiffuseColor, Metallic, SpecF0, Normal on csgo_character CT bot pow(1-M) shader!");

        ComPtr<ID3D11PixelShader> origCharPs;
        Check(SUCCEEDED(dev->CreatePixelShader(charBlob->GetBufferPointer(), charBlob->GetBufferSize(), nullptr, &origCharPs)),
              "Create csgo_character pow(1-M) PS");
        gbuf.NotePixelShader(origCharPs.Get(), charBlob->GetBufferPointer(), charBlob->GetBufferSize());
        gbuf.WaitForPendingDerivations();

        MatCb0 ctMat{
            {0.40f, 0.50f, 0.60f, 0.90f}, // CT navy uniform BaseColor + AO
            {0.55f, 0.25f, 1.50f, 1.00f}, // rough=0.55, metallic=0.25, diffExp=1.50
            {0.0f,  0.0f, -1.0f,  0.0f},
            {0.0f,  0.0f,  0.0f,  0.02f}
        };
        auto cbCt0 = makeInitCb(&ctMat, sizeof(ctMat));
        ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        ctx->RSSetViewports(1u, &vp);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origCharPs.Get(), nullptr, 0u);
        ID3D11Buffer* ctCbs[4] = {cbCt0.Get(), nullptr, nullptr, cb11Buf.Get()};
        ctx->PSSetConstantBuffers(0u, 4u, ctCbs);
        ctx->PSSetShaderResources(5u, 1u, &lutSrvRaw);
        RtGBufferDrawDesc ctDesc{}; ctDesc.vsDebugName = "csgo_character.vfx_vs";
        RtGBuffer::DrawScopeState ctState{};
        Check(gbuf.BeginDraw(ctx.Get(), ctDesc, ctState), "BeginDraw on csgo_character CT bot succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), ctState);
        ctx->PSSetShaderResources(5u, 1u, &nullSrv);

        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
              "Resolve on csgo_character CT bot succeeds");
        auto ctDiff = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
        auto ctSpec = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()));
        const float expectedPow = std::pow(0.75f, 1.50f); // ~0.6495
        const float ctR = srgbToLin(uint8_t(ctDiff[cIdx] & 0xFFu));
        const float ctB = srgbToLin(uint8_t((ctDiff[cIdx] >> 16u) & 0xFFu));
        const float ctM = float((ctSpec[cIdx] >> 24u) & 0xFFu) / 255.0f;
        Check(Near(ctR, 0.40f * expectedPow, 0.02f) && Near(ctB, 0.60f * expectedPow, 0.02f),
              "csgo_character CT bot extracts non-black DiffuseColor (0.40*0.75^1.5, ..., 0.60*0.75^1.5)!");
        Check(Near(ctM, 0.25f, 0.02f), "csgo_character CT bot extracts exact Metallic=0.25!");
        std::printf("  [OK] csgo_character CT bot pow(1-M) verified: Diff.r=%.2f Diff.b=%.2f M=%.2f\n", ctR, ctB, ctM);

        // ---- Test 4E5: Decal Blend Modes (Premultiplied ONE/INV_SRC_ALPHA, Multiplicative DEST_COLOR/ZERO & ZERO/SRC_COLOR, Additive ONE/ONE Skip!) ----
        auto makeBlend = [&](D3D11_BLEND srcB, D3D11_BLEND dstB) {
            D3D11_BLEND_DESC b{};
            b.RenderTarget[0].BlendEnable = TRUE;
            b.RenderTarget[0].SrcBlend = srcB;
            b.RenderTarget[0].DestBlend = dstB;
            b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
            b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
            b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
            b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            ComPtr<ID3D11BlendState> s;
            dev->CreateBlendState(&b, &s);
            return s;
        };
        auto bsPremul  = makeBlend(D3D11_BLEND_ONE,        D3D11_BLEND_INV_SRC_ALPHA);
        auto bsMulDst  = makeBlend(D3D11_BLEND_DEST_COLOR, D3D11_BLEND_ZERO);
        auto bsMulSrc  = makeBlend(D3D11_BLEND_ZERO,       D3D11_BLEND_SRC_COLOR);
        auto bsAddGlow = makeBlend(D3D11_BLEND_ONE,        D3D11_BLEND_ONE);

        // Helper: render base wall (0.80, 0.60, 0.40), AO=0.80, then overlay decal with given blend & color/alpha.
        D3D11_DEPTH_STENCIL_DESC decalDsd{};
        decalDsd.DepthEnable = TRUE;
        decalDsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        decalDsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ComPtr<ID3D11DepthStencilState> decalDss;
        dev->CreateDepthStencilState(&decalDsd, &decalDss);

        MatCb0 baseWallMat{{0.80f, 0.60f, 0.40f, 0.80f}, {0.50f, 0.00f, 0.00f, 1.00f}, {0,0,-1,0}, {0,0,0,0.04f}};
        auto cbWall0 = makeInitCb(&baseWallMat, sizeof(baseWallMat));
        auto runBlendCase = [&](ID3D11BlendState* overlayBs, const MatCb0& decalMat, bool expectAttach,
                                float& outR, float& outG, float& outB, float& outAo) {
            auto cbDec0 = makeInitCb(&decalMat, sizeof(decalMat));
            ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
            ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
            gbuf.BeginFrame(ctx.Get());
            ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
            ctx->RSSetViewports(1u, &vp);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
            ctx->OMSetDepthStencilState(nullptr, 0u);
            ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
            ctx->PSSetShader(origCb11Ps.Get(), nullptr, 0u);
            ID3D11Buffer* wRaw = cbWall0.Get();
            ctx->PSSetConstantBuffers(0u, 1u, &wRaw);
            ctx->PSSetConstantBuffers(3u, 1u, &cb11Raw);
            ctx->PSSetConstantBuffers(11u, 1u, &cb11Raw);
            ctx->PSSetShaderResources(5u, 1u, &lutSrvRaw);
            RtGBuffer::DrawScopeState wSt{};
            Check(gbuf.BeginDraw(ctx.Get(), ddesc, wSt), "Base wall BeginDraw succeeds");
            ctx->Draw(3u, 0u);
            gbuf.EndDraw(ctx.Get(), wSt);

            ctx->OMSetBlendState(overlayBs, nullptr, 0xFFFFFFFFu);
            ctx->OMSetDepthStencilState(decalDss.Get(), 0u);
            ID3D11Buffer* dRaw = cbDec0.Get();
            ctx->PSSetConstantBuffers(0u, 1u, &dRaw);
            RtGBufferDrawDesc ovDesc{}; ovDesc.isDecal = true; ovDesc.vsDebugName = "csgo_static_overlay.vfx_vs";
            RtGBuffer::DrawScopeState ovSt{};
            const bool attached = gbuf.BeginDraw(ctx.Get(), ovDesc, ovSt);
            Check(attached == expectAttach, "Overlay BeginDraw attach matches expected blend policy");
            if (attached) {
                ctx->Draw(3u, 0u);
                gbuf.EndDraw(ctx.Get(), ovSt);
            }
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
            ctx->OMSetDepthStencilState(nullptr, 0u);
            ctx->PSSetShaderResources(5u, 1u, &nullSrv);
            Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
                  "Resolve after decal overlay succeeds");
            auto px = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
            outR  = srgbToLin(uint8_t(px[cIdx] & 0xFFu));
            outG  = srgbToLin(uint8_t((px[cIdx] >> 8u) & 0xFFu));
            outB  = srgbToLin(uint8_t((px[cIdx] >> 16u) & 0xFFu));
            outAo = float((px[cIdx] >> 24u) & 0xFFu) / 255.0f;
        };

        float bR = 0, bG = 0, bB = 0, bAo = 0;
        // 1. Premultiplied alpha (ONE / INV_SRC_ALPHA) with alpha=0.5, decal=(0.20, 0.40, 0.80):
        //    Un-premultiplied o1.rgb blends with SRC_ALPHA/INV_SRC_ALPHA -> (0.50, 0.50, 0.60), AO=0.80!
        runBlendCase(bsPremul.Get(), {{0.20f, 0.40f, 0.80f, 0.20f}, {0.50f, 0, 0, 0.50f}, {0,0,-1,0}, {0,0,0,0.04f}},
                     true, bR, bG, bB, bAo);
        Check(Near(bR, 0.50f, 0.02f) && Near(bG, 0.50f, 0.02f) && Near(bB, 0.60f, 0.02f) && Near(bAo, 0.80f, 0.02f),
              "Premultiplied decal (ONE/INV_SRC_ALPHA) blends un-premultiplied albedo cleanly & preserves AO!");

        // 2. Multiplicative grime (DEST_COLOR / ZERO) with stain=(0.50, 0.50, 0.50):
        //    Mirrors DEST_COLOR/ZERO onto RT1 -> (0.40, 0.30, 0.20), AO=0.80!
        runBlendCase(bsMulDst.Get(), {{0.50f, 0.50f, 0.50f, 0.10f}, {0.50f, 0, 0, 1.00f}, {0,0,-1,0}, {0,0,0,0.04f}},
                     true, bR, bG, bB, bAo);
        Check(Near(bR, 0.40f, 0.02f) && Near(bG, 0.30f, 0.02f) && Near(bB, 0.20f, 0.02f) && Near(bAo, 0.80f, 0.02f),
              "Multiplicative grime (DEST_COLOR/ZERO) multiplies RT1 albedo=(0.40,0.30,0.20) & preserves AO!");

        // 3. Multiplicative grime (ZERO / SRC_COLOR) with stain=(0.50, 0.75, 0.50):
        //    Mirrors ZERO/SRC_COLOR onto RT1 -> (0.40, 0.45, 0.20), AO=0.80!
        runBlendCase(bsMulSrc.Get(), {{0.50f, 0.75f, 0.50f, 0.10f}, {0.50f, 0, 0, 1.00f}, {0,0,-1,0}, {0,0,0,0.04f}},
                     true, bR, bG, bB, bAo);
        Check(Near(bR, 0.40f, 0.02f) && Near(bG, 0.45f, 0.02f) && Near(bB, 0.20f, 0.02f) && Near(bAo, 0.80f, 0.02f),
              "Multiplicative grime (ZERO/SRC_COLOR) multiplies RT1 albedo=(0.40,0.45,0.20) & preserves AO!");

        // 4. Additive glow/flare (ONE / ONE): MUST skip MRT attachment & leave wall (0.80,0.60,0.40) untouched!
        runBlendCase(bsAddGlow.Get(), {{1.00f, 1.00f, 1.00f, 1.00f}, {0.50f, 0, 0, 1.00f}, {0,0,-1,0}, {0,0,0,0.04f}},
                     false, bR, bG, bB, bAo);
        Check(Near(bR, 0.80f, 0.02f) && Near(bG, 0.60f, 0.02f) && Near(bB, 0.40f, 0.02f) && Near(bAo, 0.80f, 0.02f),
              "Additive emissive glow (ONE/ONE) cleanly skips MRT attachment and leaves wall G-Buffer intact!");
        std::printf("  [OK] Premultiplied, multiplicative (DEST_COLOR/ZERO & ZERO/SRC_COLOR), & additive-skip decal blends verified!\n");
    }

    // ---- Test 4E6: SAS CT Bot Cloth Sheen F0 Projection + 2-Lane Anisotropic Roughness AA +
    //                Nested if_nz Decoy dp3 cb3[1945] Guard + RT_MAT_CLASS_CLOTH_FABRIC (#189/#192) ----
    {
        static constexpr char kCs2ClothSheenAnisoPsHlsl[] = R"HLSL(
struct LightRec480 { float4 rows[30]; };
cbuffer Cb0 : register(b0) { float4 g_albedoAo; float4 g_roughXYMetalFlag; float4 g_normalAndCloth; float4 g_sheenScale; };
cbuffer Cb2 : register(b2) { float4 g_probeAtlas[3600]; };
cbuffer Cb3 : register(b3) {
    float4 g_pad0[18];
    float4 g_ambientFill;      // cb3[18]
    uint4  g_lightCounts;      // cb3[19]
    float4 g_pad1[1925];
    float4 g_sunDirAndMinR;    // cb3[1945]
    float4 g_sunRadiance;      // cb3[1946]
    float4 g_pad2[43];
};
Texture2DArray<float4>        g_tBrdfLut : register(t5);
Texture2D<float>              g_tShadow  : register(t6);
TextureCube<float4>           g_tEnvCube : register(t12);
Texture3D<float4>             g_tLpv     : register(t16);
Texture3D<float4>             g_tLpvOcc  : register(t17);
StructuredBuffer<LightRec480> g_lights   : register(t18);
SamplerState                  g_sLinear  : register(s0);
SamplerComparisonState        g_sShadow  : register(s3);

struct PsIn {
    float4 pos   : SV_Position;
    float3 wpos  : TEXCOORD0;
    float3 wnorm : TEXCOORD1;
    float2 uv    : TEXCOORD2;
};

float4 main(PsIn i) : SV_Target0 {
    float3 baseColor = g_albedoAo.rgb;
    float  matAo     = g_albedoAo.w;
    float  metallic  = g_roughXYMetalFlag.z;
    float3 diffuseColor = (1.0 - metallic) * baseColor;
    // Exact CS2 cloth sheen F0 (0205f538 L249-259): bright F0_cloth = sqrt(baseColor) * sheen (~0.40) with M=0!
    // The sheen covers only the pixels of the cloth mask, which is a texture in the game.
    float  clothMask = g_normalAndCloth.w * saturate(i.pos.x + 1.0);
    float3 f0Base = g_sheenScale.www;
    [branch]
    if (g_albedoAo.w > 0.0) f0Base = lerp(g_sheenScale.www, saturate(sqrt(baseColor) * g_sheenScale.rgb * g_albedoAo.www), clothMask);
    float3 specF0  = lerp(f0Base, baseColor, metallic);

    // The iris is painted over the diffuse colour inside a branch, after the cloth step.
    [branch]
    if (g_roughXYMetalFlag.w > 0.1) diffuseColor = lerp(diffuseColor, float3(0.1, 0.8, 0.2), saturate(g_roughXYMetalFlag.w * 3.0));

    // Nested untaken branch with decoy dp3(decoyN, cb3[1945]) (0181556f L715 bug!): MUST NOT hijack capNormal!
    float decoy = 0.0;
    [branch]
    if (g_roughXYMetalFlag.w > 0.5) {
        float3 decoyN = float3(1.0, 0.0, 0.0);
        decoy = max(dot(decoyN, g_sunDirAndMinR.xyz), 0.0);
    }

    // 2-lane anisotropic AdjustRoughnessByGeometricNormal (`max r.xy, geoR, rawR.xy`, 4,054 live CS2 shaders!)
    float3 dndx = ddx_coarse(i.wnorm);
    float3 dndy = ddy_coarse(i.wnorm);
    float  geoR = exp(log(min(max(dot(dndx, dndx), dot(dndy, dndy)), 1.0) + 1e-8) * 0.333);
    float2 roughXY = max(float2(geoR, geoR), g_roughXYMetalFlag.xy);

    // Real unconditional top-level normal-mapped shading normal!
    float3 N = normalize(g_normalAndCloth.xyz);
    float  ndotl = dot(g_sunDirAndMinR.xyz, N) + decoy * 0.0;
    float  vis = g_tShadow.SampleCmpLevelZero(g_sShadow, i.uv, 0.5);
    float3 lpv = g_tLpv.SampleLevel(g_sLinear, i.wpos * 0.01, 0.0).rgb *
                 g_tLpvOcc.SampleLevel(g_sLinear, i.wpos * 0.01, 0.0).r * g_probeAtlas[g_lightCounts.y].rgb;
    float3 dirDiff = g_ambientFill.xyz + g_pad2[g_lightCounts.w].rgb * 0.0;
    float3 dirSpec = float3(0, 0, 0);
    [branch]
    if (ndotl > 0.0) {
        float2 sunR = max(roughXY, g_sunDirAndMinR.ww);
        float3 sunRad = (ndotl * vis) * g_sunRadiance.xyz;
        dirDiff += sunRad;
        dirSpec += (sunR.x * specF0) * sunRad;
    }
    [loop]
    for (uint li = 0u; li < g_lightCounts.z; ++li) {
        LightRec480 rec = g_lights[li];
        dirDiff += rec.rows[0].rgb * saturate(dot(N, normalize(rec.rows[1].xyz - i.wpos)));
    }
    float3 envCube = g_tEnvCube.SampleLevel(g_sLinear, N, roughXY.x * 6.0).rgb;
    float2 dfg = g_tBrdfLut.SampleLevel(g_sLinear, float3(roughXY.x, 0.5, 1.0), 0.0).xy;
    float3 fss = lerp(dfg.xxx, dfg.yyy, specF0);
    float  invE = 1.0 - dfg.y;
    float3 fAvg = specF0 + (1.0 - specF0) * 0.047619048;
    float3 fms  = (fss * fAvg) / max(1.0 - fAvg * invE, 1e-4);
    float3 ems  = invE * fms;
    float3 kd   = 1.0 - (fss + ems);
    float3 totDiff = (kd * lpv) * matAo + dirDiff;
    float3 color = totDiff * diffuseColor + dirSpec * (specF0 * roughXY.x + 1.0) + envCube * (fss + ems) * matAo;
    return float4(color, 1.0);
}
)HLSL";
        ComPtr<ID3DBlob> clothBlob;
        Check(CompileShaderStr(kCs2ClothSheenAnisoPsHlsl, "ps_5_0", nullptr, clothBlob), "Compile CS2 cloth sheen + 2-lane aniso PS");
        std::vector<uint8_t> clothPatched;
        NativeGBufferInfo clothInfo{};
        Check(NativeGBufferProgram(clothBlob->GetBufferPointer(), clothBlob->GetBufferSize(), clothPatched, &clothInfo),
              "NativeGBufferProgram v4 succeeds on CS2 cloth sheen + 2-lane aniso PS");
        Check(clothInfo.capturedNormal == 1u && clothInfo.capturedDiffuse == 1u &&
              clothInfo.capturedRoughness == 1u && clothInfo.capturedSpecF0 == 1u &&
              clothInfo.capturedMetallic == 1u && clothInfo.capturedCloth == 1u,
              "v4 captures N, Diff, 2-lane Rough, F0, Metallic, cloth mask on CS2 cloth sheen PS!");

        ComPtr<ID3D11PixelShader> origClothPs;
        Check(SUCCEEDED(dev->CreatePixelShader(clothBlob->GetBufferPointer(), clothBlob->GetBufferSize(), nullptr, &origClothPs)),
              "Create CS2 cloth sheen PS");
        gbuf.NotePixelShader(origClothPs.Get(), clothBlob->GetBufferPointer(), clothBlob->GetBufferSize());
        gbuf.WaitForPendingDerivations();

        // Dark navy SAS uniform: BaseColor=(0.04, 0.06, 0.12), M=0.0, cloth sheen F0_cloth ~= (0.36, 0.44, 0.62)!!
        // Untaken decoy branch (flag=0.0) has decoyN=(1,0,0), real N=(0, 0.6, -0.8), anisotropic roughXY=(0.74, 0.82)!
        MatCb0 sasClothMat{
            {0.04f, 0.06f, 0.12f, 0.90f},
            {0.74f, 0.82f, 0.00f, 0.00f}, // roughX=0.74, roughY=0.82, M=0.0, decoyFlag=0.0 (untaken!)
            {0.00f, 0.60f, -0.80f, 1.0f}, // real post-normal-map shading normal N=(0, 0.6, -0.8)!
            {1.80f, 1.80f, 1.80f, 0.04f}  // bright cloth sheen multiplier!
        };
        auto cbSas0 = makeInitCb(&sasClothMat, sizeof(sasClothMat));
        std::vector<float> sasCb3Data(1992u * 4u, 0.0f);
        sasCb3Data[1945u * 4u + 2] = 1.0f; // sun opposite N -> SHADOWED pixel (must still get exact N & rough=0.74!)
        sasCb3Data[1945u * 4u + 3] = 0.05f;
        auto cbSas3 = makeInitCb(sasCb3Data.data(), UINT(sasCb3Data.size() * 4u));

        ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        ctx->RSSetViewports(1u, &vp);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origClothPs.Get(), nullptr, 0u);
        ID3D11Buffer* sasCbs[4] = {cbSas0.Get(), nullptr, nullptr, cbSas3.Get()};
        ctx->PSSetConstantBuffers(0u, 4u, sasCbs);
        RtGBufferDrawDesc sasDesc{}; sasDesc.vsDebugName = "csgo_character.vfx_vs";
        RtGBuffer::DrawScopeState sasState{};
        Check(gbuf.BeginDraw(ctx.Get(), sasDesc, sasState), "BeginDraw on SAS CT bot cloth sheen PS succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), sasState);

        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false),
              "Resolve on SAS CT bot cloth sheen PS succeeds");
        auto sN    = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rNormR.Get()));
        auto sD    = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
        auto sF    = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()));
        auto sMeta = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMeta.Get()));

        const float clNy = fp16ToF32(sN[cIdx].y), clNz = fp16ToF32(sN[cIdx].z), clRr = fp16ToF32(sN[cIdx].w);
        const float clDR = srgbToLin(uint8_t(sD[cIdx] & 0xFFu));
        const float clDG = srgbToLin(uint8_t((sD[cIdx] >> 8u) & 0xFFu));
        const float clDB = srgbToLin(uint8_t((sD[cIdx] >> 16u) & 0xFFu));
        const float clFR = float(sF[cIdx] & 0xFFu) / 255.0f;
        const float clFB = float((sF[cIdx] >> 16u) & 0xFFu) / 255.0f;
        const float clMV = float((sF[cIdx] >> 24u) & 0xFFu) / 255.0f;
        // Downstream RecoverBaseColor(diff, specF0, M) = diff + specF0 - 0.04*(1-M):
        const float recR = clDR + clFR - 0.04f * (1.0f - clMV);
        const float recB = clDB + clFB - 0.04f * (1.0f - clMV);

        Check(Near(clNy, 0.60f, 0.03f) && Near(clNz, -0.80f, 0.03f),
              "Top-level shading normal N=(0,0.6,-0.8) captured (untaken if_nz decoy dp3 ignored!)");
        Check(Near(clRr, kClothRoughness, 0.01f), "Cloth is matte whatever sheen width the material gives");
        Check(Near(clMV, 0.00f, 0.01f) && Near(clFR, 0.04f, 0.01f) && Near(clFB, 0.04f, 0.01f),
              "Cloth sheen F0 (~0.62) projected to energy-conserving dielectric F0=0.04 with M=0!");
        Check(Near(recR, 0.04f, 0.02f) && Near(recB, 0.12f, 0.02f) && clDG < 0.08f,
              "Downstream RecoverBaseColor stays deep navy (0.04,0.06,0.12) — ZERO chalky silver-grey washout (#189/#192)!");
        Check(RtGBufferMatClass(sMeta[cIdx]) == RT_MAT_CLASS_CLOTH_FABRIC,
              "csgo_character cloth classified as RT_MAT_CLASS_CLOTH_FABRIC (not RT_MAT_CLASS_SKIN!)");
        std::printf("  [OK] SAS CT bot cloth sheen + 2-lane aniso rough + top-level N verified: N=(0,%.2f,%.2f) R=%.2f F0=%.2f RecBase=(%.2f,%.2f,%.2f) class=%u\n",
                    clNy, clNz, clRr, clFR, recR, clDG, recB, RtGBufferMatClass(sMeta[cIdx]));

        // The same material where the mask says "not cloth" (skin, buckles): its own roughness stays.
        // It is also an eye here: the iris covers 75% of the base colour.
        sasClothMat.normalAndFlags[3] = 0.0f;
        sasClothMat.roughMetalEmisAlpha[3] = 0.25f;
        auto cbSkin0 = makeInitCb(&sasClothMat, sizeof(sasClothMat));
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());
        ctx->OMSetRenderTargets(1u, &rtv0, sceneDsv.Get());
        sasCbs[0] = cbSkin0.Get();
        ctx->PSSetConstantBuffers(0u, 4u, sasCbs);
        RtGBuffer::DrawScopeState skinState{};
        Check(gbuf.BeginDraw(ctx.Get(), sasDesc, skinState), "BeginDraw outside the cloth mask succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), skinState);
        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false), "Resolve outside the cloth mask");
        sN = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rNormR.Get()));
        Check(Near(fp16ToF32(sN[cIdx].w), 0.74f, 0.02f),
              "2-lane anisotropic AdjustRoughnessByGeometricNormal captures exact roughX=0.74 even in shadow!");
        sD = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
        Check(Near(srgbToLin(uint8_t(sD[cIdx] & 0xFFu)), 0.085f, 0.02f) &&
              Near(srgbToLin(uint8_t((sD[cIdx] >> 8u) & 0xFFu)), 0.615f, 0.03f) &&
              Near(srgbToLin(uint8_t((sD[cIdx] >> 16u) & 0xFFu)), 0.18f, 0.02f),
              "An iris painted over the diffuse colour after it was worked out is captured");
    }

    // A character permutation with sheen but no explicit metal channel. This
    // reproduces the bright metal inferred from dark uniforms on a night map.
    {
        const float diffuse[] = {0.018f, 0.025f, 0.035f, 1.f};
        const float normal[] = {0.f, 0.f, -1.f, 0.34f};
        const float meta[] = {float(RT_MAT_CLASS_CLOTH_FABRIC | RT_GBUF_FLAG_SKINNED | RT_GBUF_FLAG_DYNAMIC_ACTOR),0,0,0};
        ctx->ClearRenderTargetView(gbuf.GetRasterRtv(1), diffuse);
        ctx->ClearRenderTargetView(gbuf.GetRasterRtv(2), normal);
        ctx->ClearRenderTargetView(gbuf.GetRasterRtv(4), meta);
        auto readFabric = [&](float metal) {
            const float spec[] = {0.075f,0.080f,0.09f,metal};
            ctx->ClearRenderTargetView(gbuf.GetRasterRtv(3), spec);
            Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false), "Resolve dark fabric");
            return ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()))[cIdx];
        };
        const auto cloth = readFabric(0.f);
        auto clothNormal = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rNormR.Get()));
        Check((cloth >> 24) == 0u && (cloth & 255u) <= 10u && fp16ToF32(clothNormal[cIdx].w) >= 0.63f,
              "Dark fabric sheen stays rough and dielectric");
        Check((readFabric(1.f) >> 24) == 255u, "Explicitly metallic gear stays metallic on a character");
    }

    // ---- Test 4E2: Viewmodel [0..0.1] + Non-RGB RTV0 (R16G16_TYPELESS fmt33) Rejection +
    //                Camera-Relative Viewmodel Reprojection + Pure Brass M=1 Preservation ----
    {
        // Create 1x MSAA 16x16 auxiliary R16G16_TYPELESS target mimicking CS2's viewmodel SSAO pass
        // (`ps=csgo_weapon.vfx_ps rt0=WxH/fmt33/ms1 dsv=WxH/fmt44/ms1` right before color pass!).
        D3D11_TEXTURE2D_DESC auxTd{};
        auxTd.Width = 16; auxTd.Height = 16; auxTd.MipLevels = 1; auxTd.ArraySize = 1;
        auxTd.Format = DXGI_FORMAT_R16G16_TYPELESS; auxTd.SampleDesc.Count = 1;
        auxTd.Usage = D3D11_USAGE_DEFAULT; auxTd.BindFlags = D3D11_BIND_RENDER_TARGET;
        D3D11_RENDER_TARGET_VIEW_DESC auxRtvDesc{};
        auxRtvDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
        auxRtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11Texture2D> auxTex; ComPtr<ID3D11RenderTargetView> auxRtv;
        Check(SUCCEEDED(dev->CreateTexture2D(&auxTd, nullptr, &auxTex)) &&
              SUCCEEDED(dev->CreateRenderTargetView(auxTex.Get(), &auxRtvDesc, &auxRtv)),
              "Create 16x16 R16G16_TYPELESS auxiliary SSAO RTV");

        // Pure golden brass metal (M=1.0, BaseColor=(0.82, 0.62, 0.26), Roughness=0.45, AO=0.90)
        // on a first-person weapon viewmodel drawn in CS2's [0.0..0.1] hardware depth band!
        MatCb0 brassVmMat{
            {0.82f, 0.62f, 0.26f, 0.90f},
            {0.45f, 1.00f, 1.00f, 0.00f},
            {0.0f, 0.0f, -1.0f, 1.0f},
            {0.0f, 0.0f, 0.0f, 0.02f}
        };
        auto cbBrassVm = makeInitCb(&brassVmMat, sizeof(brassVmMat));

        ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());

        // 1) Simulate CS2's auxiliary R16G16_TYPELESS viewmodel SSAO draw FIRST (same 16x16, 1x MSAA):
        //    RtGBuffer::BeginDraw MUST reject it so it never attaches MRTs or corrupts raster*!
        ID3D11RenderTargetView* auxRtvRaw = auxRtv.Get();
        ctx->OMSetRenderTargets(1u, &auxRtvRaw, sceneDsv.Get());
        D3D11_VIEWPORT vpVm{0, 0, 16, 16, 0.0f, 0.1f};
        ctx->RSSetViewports(1u, &vpVm);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(nullptr, 0u);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origPs.Get(), nullptr, 0u);
        ID3D11Buffer* vmCbs[5] = {cbBrassVm.Get(), nullptr, nullptr, cb3.Get(), cb4.Get()};
        ctx->PSSetConstantBuffers(0u, 5u, vmCbs);

        RtGBufferDrawDesc vmDesc{};
        vmDesc.vsDebugName  = "csgo_weapon.vfx_vs";
        vmDesc.matClassHint = RT_MAT_CLASS_WEAPON_METAL;
        vmDesc.extraFlags   = RT_GBUF_FLAG_WEAPON_F0_02;
        vmDesc.isViewmodel  = true;

        RtGBuffer::DrawScopeState auxState{};
        Check(!gbuf.BeginDraw(ctx.Get(), vmDesc, auxState) && !auxState.active,
              "BeginDraw rejects non-RGB R16G16_TYPELESS (fmt33) auxiliary viewmodel SSAO target on 1x MSAA");
        Check(gbuf.GetStats().skippedDraws >= 1u && gbuf.GetStats().nativePatchedDraws == 0u,
              "Rejected R16G16_TYPELESS draw counted as skipped (0 MRT writes)");

        // 2) Now draw the REAL first-person viewmodel color pass into RGBA16F sceneRtv at depth [0.0..0.1]
        //    (quadVs outputs z=0.5 -> viewport [0,0.1] writes hardware rawDepth = 0.05!).
        ID3D11RenderTargetView* vmColorRtv = sceneRtv.Get();
        ctx->OMSetRenderTargets(1u, &vmColorRtv, sceneDsv.Get());
        RtGBuffer::DrawScopeState vmState{};
        Check(gbuf.BeginDraw(ctx.Get(), vmDesc, vmState) && vmState.active,
              "BeginDraw accepts RGBA16F first-person viewmodel color draw");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), vmState);

        // Build a camera-relative perspective vmViewProj (eye at (0,0,0), looking +Z, near=4, far=100)
        // while the world camera is far away at (1000, 2000, 100)!
        // For z_ndc = rawDepth/0.1 = 0.5 -> z_view = near*far / (far - 0.5*(far-near)) = 400 / 52 = 7.692 HU!
        RtFloat4x4 vmPersp{};
        vmPersp.m[0][0] = 1.0f;
        vmPersp.m[1][1] = 1.0f;
        vmPersp.m[2][2] = 100.0f / (100.0f - 4.0f);
        vmPersp.m[2][3] = -(100.0f * 4.0f) / (100.0f - 4.0f);
        vmPersp.m[3][2] = 1.0f;
        vmPersp.m[3][3] = 0.0f; // RtFloat4x4{} defaults to identity (m[3][3]=1); clear for true perspective!
        RtFloat4x4 vmInvPersp{};
        Check(InvertMatrix4x4(vmPersp, vmInvPersp), "Invert camera-relative perspective vmProj");

        RtLightingFrameParams vmFrame = frame;
        vmFrame.vmInvViewProj       = vmInvPersp;
        vmFrame.prevVmViewProj      = vmPersp; // Stationary weapon in camera-relative space -> MV MUST be (0, 0)!
        vmFrame.cameraPosAndTime    = {1000.0f, 2000.0f, 100.0f, 1.0f};
        vmFrame.cameraForwardAndFov = {0.0f, 0.0f, 1.0f, 1.0f};
        vmFrame.depthParams         = {0.0f, 0.95f, 0.0f, 0.1f}; // Forward-Z world [0, 0.95], VM [0, 0.1]
        vmFrame.renderDims          = {16u, 16u, 5u, 0u};

        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), vmFrame, false),
              "ResolveAndExport succeeds for [0..0.1] Forward-Z camera-relative viewmodel");

        auto vmViewZ = ReadbackTex2D<float>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rViewZ.Get()));
        auto vmSpecM = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()));
        auto vmMeta  = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMeta.Get()));
        auto vmMv    = ReadbackTex2D<Half2>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMv.Get()));

        const float bF0R = float(vmSpecM[cIdx] & 0xFFu) / 255.0f;
        const float bF0G = float((vmSpecM[cIdx] >> 8u) & 0xFFu) / 255.0f;
        const float bF0B = float((vmSpecM[cIdx] >> 16u) & 0xFFu) / 255.0f;
        const float bMet = float((vmSpecM[cIdx] >> 24u) & 0xFFu) / 255.0f;
        const float vMvX = fp16ToF32(vmMv[cIdx].x);
        const float vMvY = fp16ToF32(vmMv[cIdx].y);

        Check(Near(vmViewZ[cIdx], 400.0f / 52.0f, 0.15f),
              "Forward-Z camera-relative viewmodel ViewZ == 7.69 HU (NOT 1e6 sky or shifted by cameraPos!)");
        Check((RtGBufferFlags(vmMeta[cIdx]) & (RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_WEAPON_F0_02)) ==
              (RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_WEAPON_F0_02),
              "Viewmodel o4 preserves RT_GBUF_FLAG_VIEWMODEL | RT_GBUF_FLAG_WEAPON_F0_02");
        Check(Near(bF0R, 0.82f, 0.02f) && Near(bF0G, 0.62f, 0.02f) && Near(bF0B, 0.26f, 0.02f) && Near(bMet, 1.0f, 0.01f),
              "Pure M=1.0 golden brass preserves exact SpecF0=(0.82, 0.62, 0.26) & Metallic=1.0");
        Check(Near(vMvX, 0.0f, 0.005f) && Near(vMvY, 0.0f, 0.005f),
              "Camera-relative viewmodel StaticVelocityPS produces exact (0,0) MV (no +cameraPos explosion!)");

        // 3) Also verify Reversed-Z world depthParams (minDepth=0.05, span=0.95, reversed=1) does NOT
        //    misclassify rawDepth=0.05 viewmodel pixels as sky (normD == 0.0 would be sky for world!).
        vmFrame.depthParams = {0.05f, 0.95f, 1.0f, 0.1f};
        Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), vmFrame, false),
              "ResolveAndExport succeeds for [0..0.1] viewmodel under Reversed-Z world depthParams");
        auto vmRevViewZ = ReadbackTex2D<float>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rViewZ.Get()));
        Check(Near(vmRevViewZ[cIdx], 400.0f / 52.0f, 0.15f),
              "Reversed-Z world depthParams does NOT misclassify rawDepth=0.05 viewmodel pixel as sky!");

        std::printf("  [OK] Viewmodel [0..0.1] + fmt33 rejection + camera-rel MV + Brass M=1 verified: ViewZ=%.2f F0=(%.2f,%.2f,%.2f) M=%.2f MV=(%.4f,%.4f)\n",
                    vmViewZ[cIdx], bF0R, bF0G, bF0B, bMet, vMvX, vMvY);
    }

    // ---- Test 4E8: G-Buffer v5 5-Bit Wavefront-Uniform Runtime Keep-Mask (Eevee / Hybrid / Full RT) ----
    // Verifies 1 single compiled v5 PS toggles DirectSun(0x01: sun + t1 + probeOcc + t3), LocalLights(0x02),
    // GI(0x04: t2 + t3 + probe + cb3[18]), Spec(0x08: cube), and Fog(0x10) at 0-ms runtime via cb{meta}[0].z
    // with ZERO shader recompiles and 100% invariant unlit PBR G-Buffer (o1..o4)!
    {
        static constexpr char kCs2V5KeepMaskPsHlsl[] = R"HLSL(
struct LightRec480 { float4 rows[30]; };
cbuffer PerMaterial : register(b0) {
    float4 g_baseColorAndAo;       // rgb = BaseColor, a = MaterialAO
    float4 g_roughMetalEmisAlpha;  // x = Roughness, y = Metallic, z = EmissiveScale, w = 0
    float4 g_normalAndFlags;       // xyz = ShadingNormal, w = FogEnable
    float4 g_emissiveColor;        // rgb = IllumColor, a = F0Diel (0.04)
};
cbuffer ProbeTable : register(b2) { float4 g_probes[3600]; };
cbuffer LightingCB : register(b3) {
    float4 g_hdr[18];
    float4 g_ambientFill;          // cb3[18].xyz -> RT_GBUF_KEEP_NATIVE_GI (0x04)
    uint4  g_lightCounts;          // cb3[19].x   -> RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS (0x02)
    float4 g_pad[1925];
    float4 g_sunDir;               // cb3[1945].xyz
    float4 g_sunRadiance;          // cb3[1946].xyz -> RT_GBUF_KEEP_NATIVE_DIRECT_SUN (0x01)
    float4 g_tail[43];
};
cbuffer ViewCB : register(b4) {
    float4 g_view0[25];
    float4 g_fogParams;            // cb4[25]
    float4 g_viewTail[14];
};
Texture2DArray<float4>        g_tLmDir    : register(t1);  // 0x01 DIRECT_SUN
Texture2DArray<float4>        g_tLmIrr    : register(t2);  // 0x04 GI
Texture2DArray<float4>        g_tLmBent   : register(t3);  // 0x01 | 0x04 (protects t1 directional!)
Texture2D<float4>             g_tBrdfLut  : register(t5);
Texture2D<float>              g_tSunShad  : register(t6);
TextureCube<float4>           g_tEnvCube  : register(t8);  // 0x08 SPEC
Texture3D<float4>             g_tProbeIrr : register(t9);  // 0x04 GI (probeSlot = lightSlot - 2)
Texture3D<float4>             g_tProbeOcc : register(t10); // 0x01 DIRECT_SUN (probeOcclusionSlot = lightSlot - 1)
StructuredBuffer<LightRec480> g_lights    : register(t11); // 0x02 LOCAL_LIGHTS (lightSlot = 11)
SamplerState           g_sLin    : register(s0);
SamplerComparisonState g_sShadow : register(s1);

struct PsIn { float4 pos : SV_Position; float3 wpos : TEXCOORD0; float3 wnorm : TEXCOORD1; float2 uv : TEXCOORD2; };

float4 main(PsIn i) : SV_Target0 {
    float3 base = g_baseColorAndAo.rgb;
    float  ao   = g_baseColorAndAo.a;
    float  r    = g_roughMetalEmisAlpha.x;
    float  m    = g_roughMetalEmisAlpha.y;
    float3 N    = normalize(g_normalAndFlags.xyz + i.wnorm * 1e-6);
    float3 diff = base * (1.0 - m);
    float3 f0   = lerp(float3(0.04, 0.04, 0.04), base, m);

    // Sun + cb3[18] ambient fused in one MAD (exercises 4-way sun/GI split!)
    float ndotl = saturate(dot(N, g_sunDir.xyz));
    float csm   = g_tSunShad.SampleCmpLevelZero(g_sShadow, i.uv, 0.5);
    float3 sunAndAmb = (ndotl * csm) * g_sunRadiance.xyz + g_ambientFill.xyz;

    // t1 baked direct * t3 bent-normal scalar + probeOcc sun scalar
    float3 lmDir = g_tLmDir.Sample(g_sLin, float3(i.uv, 0.0)).rgb;
    float  bent  = g_tLmBent.Sample(g_sLin, float3(i.uv, 0.0)).r;
    float  pOcc  = g_tProbeOcc.Sample(g_sLin, float3(i.uv, 0.5)).r;

    // t2 baked GI + probeIrr GI
    float3 lmIrr = g_tLmIrr.Sample(g_sLin, float3(i.uv, 0.0)).rgb * ao;
    float3 pIrr  = g_tProbeIrr.Sample(g_sLin, float3(i.uv, 0.5)).rgb;

    // Clustered local lamp loop
    float3 localSum = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint li = 0u; li < g_lightCounts.x; ++li) {
        LightRec480 rec = g_lights[li];
        localSum += rec.rows[0].rgb;
    }

    float3 totalDiff = sunAndAmb + lmDir * bent + float3(pOcc, 0.0, 0.0) + lmIrr + pIrr + localSum
                     + g_probes[g_lightCounts.y].rgb * 1e-6 + g_tail[g_lightCounts.z].xxx * 1e-9;
    float2 brdf = g_tBrdfLut.SampleLevel(g_sLin, float2(r, 0.5), 0.0).xy;
    float3 cube = g_tEnvCube.SampleLevel(g_sLin, N, r * 6.0).rgb;
    float3 col  = diff * totalDiff + cube * (f0 * brdf.x + brdf.y) + g_emissiveColor.rgb * g_roughMetalEmisAlpha.z;

    [branch]
    if (g_normalAndFlags.w != 0.0) {
        float fogAmt = saturate(dot(i.wpos, i.wpos) * g_fogParams.w);
        col = lerp(col, float3(4.0, 6.0, 8.0), fogAmt);
    }
    return float4(col, 1.0);
}
)HLSL";

        ComPtr<ID3DBlob> v5Blob;
        Check(CompileShaderStr(kCs2V5KeepMaskPsHlsl, "ps_5_0", nullptr, v5Blob), "Compile v5 5-bit keep-mask PS");
        std::vector<uint8_t> v5Patched;
        NativeGBufferInfo v5Info{};
        Check(NativeGBufferProgram(v5Blob->GetBufferPointer(), v5Blob->GetBufferSize(), v5Patched, &v5Info),
              "NativeGBufferProgram succeeds on v5 5-bit keep-mask PS");
        if (!(v5Info.capturedNormal && v5Info.capturedDiffuse && v5Info.capturedSpecF0 && v5Info.capturedMetallic &&
              v5Info.stubbedLampLoops >= 1u && v5Info.stubbedSamples >= 5u && v5Info.strippedFogGuard)) {
            std::fprintf(stderr, "  v5Info: N=%u D=%u R=%u F0=%u M=%u AO=%u loops=%u samps=%u fog=%u lSlot=%u pSlot=%u lmMask=0x%x\n",
                v5Info.capturedNormal, v5Info.capturedDiffuse, v5Info.capturedRoughness, v5Info.capturedSpecF0,
                v5Info.capturedMetallic, v5Info.capturedMatAo, v5Info.stubbedLampLoops, v5Info.stubbedSamples,
                v5Info.strippedFogGuard, v5Info.lightSlot, v5Info.probeSlot, v5Info.lightmapArrayMask);
        }
        Check(v5Info.capturedNormal && v5Info.capturedDiffuse && v5Info.capturedSpecF0 && v5Info.capturedMetallic &&
              v5Info.stubbedLampLoops >= 1u && v5Info.stubbedSamples >= 5u && v5Info.strippedFogGuard,
              "v5 PS captures all PBR anchors + lamps + all 5 lighting resource samples + fog guard");

        ComPtr<ID3D11PixelShader> v5OrigPs;
        Check(SUCCEEDED(dev->CreatePixelShader(v5Blob->GetBufferPointer(), v5Blob->GetBufferSize(), nullptr, &v5OrigPs)),
              "Create original v5 test PS");
        gbuf.NotePixelShader(v5OrigPs.Get(), v5Blob->GetBufferPointer(), v5Blob->GetBufferSize());
        gbuf.WaitForPendingDerivations();
        ComPtr<ID3D11PixelShader> v5DerivedPs;
        Check(gbuf.LookupDerivedPixelShader(v5OrigPs.Get(), v5DerivedPs),
              "WARP CreatePixelShader accepts v5 runtime keep-mask DXBC!");

        // Create constant 1x1 lighting resources with distinctive linear RGB signatures:
        //   t1 (lmDir)    = (2.0, 0.0, 0.0), t3 (lmBent) = (1.0, 1.0, 1.0), t10 (probeOcc) = (1.0, 0.0, 0.0)
        //   t2 (lmIrr)    = (0.0, 4.0, 0.0), t9 (probeIrr) = (0.0, 2.0, 0.0)
        //   t8 (envCube)  = (0.0, 0.0, 10.0), t5 (brdfLut) = (0.0, 1.0, 0.0, 1.0) -> spec = (0, 0, 10)
        //   t11 (1 lamp)  = (0.0, 0.0, 6.0)
        //   cb3[1946] sun = (4.0, 0.0, 0.0), cb3[18] amb = (0.0, 2.0, 0.0)
        //   BaseColor = (0.5, 0.5, 0.5), M = 0.0 -> diff = (0.5, 0.5, 0.5), AO = 1.0, Emissive = (0.5, 0.5, 0.5)
        auto makeConst2DArray = [&](float r, float g, float b, float a) -> ComPtr<ID3D11ShaderResourceView> {
            float px[4] = {r, g, b, a};
            D3D11_TEXTURE2D_DESC td{}; td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{px, 16u, 0u};
            ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&td, &sd, &t);
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; vd.Format = td.Format;
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            vd.Texture2DArray.MipLevels = 1; vd.Texture2DArray.ArraySize = 1;
            ComPtr<ID3D11ShaderResourceView> srv; dev->CreateShaderResourceView(t.Get(), &vd, &srv);
            return srv;
        };
        auto makeConst2D = [&](float r, float g, float b, float a) -> ComPtr<ID3D11ShaderResourceView> {
            float px[4] = {r, g, b, a};
            D3D11_TEXTURE2D_DESC td{}; td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{px, 16u, 0u};
            ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&td, &sd, &t);
            ComPtr<ID3D11ShaderResourceView> srv; dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return srv;
        };
        auto makeConst3D = [&](float r, float g, float b, float a) -> ComPtr<ID3D11ShaderResourceView> {
            float px[4] = {r, g, b, a};
            D3D11_TEXTURE3D_DESC td{}; td.Width = 1; td.Height = 1; td.Depth = 1; td.MipLevels = 1;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{px, 16u, 16u};
            ComPtr<ID3D11Texture3D> t; dev->CreateTexture3D(&td, &sd, &t);
            ComPtr<ID3D11ShaderResourceView> srv; dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return srv;
        };
        auto makeConstCube = [&](float r, float g, float b, float a) -> ComPtr<ID3D11ShaderResourceView> {
            float px[4] = {r, g, b, a};
            D3D11_TEXTURE2D_DESC td{}; td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 6;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            D3D11_SUBRESOURCE_DATA sd[6];
            for (int f = 0; f < 6; ++f) sd[f] = {px, 16u, 0u};
            ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&td, sd, &t);
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; vd.Format = td.Format;
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE; vd.TextureCube.MipLevels = 1;
            ComPtr<ID3D11ShaderResourceView> srv; dev->CreateShaderResourceView(t.Get(), &vd, &srv);
            return srv;
        };

        auto srvLmDir = makeConst2DArray(2.0f, 0.0f, 0.0f, 1.0f);
        auto srvLmIrr = makeConst2DArray(0.0f, 4.0f, 0.0f, 1.0f);
        auto srvLmBent = makeConst2DArray(1.0f, 1.0f, 1.0f, 1.0f);
        auto srvBrdf = makeConst2D(0.0f, 1.0f, 0.0f, 1.0f);
        auto srvSunShad = makeConst2D(0.75f, 0.75f, 0.75f, 1.0f); // ref(0.5) <= tex(0.75) -> SampleCmp LESS_EQUAL returns 1.0!
        auto srvCube = makeConstCube(0.0f, 0.0f, 10.0f, 1.0f);
        auto srvProbeIrr = makeConst3D(0.0f, 2.0f, 0.0f, 1.0f);
        auto srvProbeOcc = makeConst3D(1.0f, 0.0f, 0.0f, 1.0f);

        std::vector<float> lampRec(120u, 0.0f);
        lampRec[0] = 0.0f; lampRec[1] = 0.0f; lampRec[2] = 6.0f; // rows[0].rgb = (0, 0, 6)
        D3D11_BUFFER_DESC lbd{}; lbd.ByteWidth = 480u; lbd.Usage = D3D11_USAGE_IMMUTABLE;
        lbd.BindFlags = D3D11_BIND_SHADER_RESOURCE; lbd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        lbd.StructureByteStride = 480u;
        D3D11_SUBRESOURCE_DATA lsd{lampRec.data(), 0u, 0u};
        ComPtr<ID3D11Buffer> lampBuf; ComPtr<ID3D11ShaderResourceView> srvLamps;
        dev->CreateBuffer(&lbd, &lsd, &lampBuf);
        dev->CreateShaderResourceView(lampBuf.Get(), nullptr, &srvLamps);

        D3D11_SAMPLER_DESC smpDesc{};
        smpDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        smpDesc.AddressU = smpDesc.AddressV = smpDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        ComPtr<ID3D11SamplerState> smpLin;
        dev->CreateSamplerState(&smpDesc, &smpLin);
        D3D11_SAMPLER_DESC cmpDesc = smpDesc;
        cmpDesc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        cmpDesc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        ComPtr<ID3D11SamplerState> smpCmp;
        dev->CreateSamplerState(&cmpDesc, &smpCmp);

        MatCb0 v5Mat{
            {0.50f, 0.50f, 0.50f, 1.00f},
            {0.40f, 0.00f, 1.00f, 0.00f},
            {0.00f, 0.00f, -1.00f, 1.00f}, // FogEnable = 1
            {0.50f, 0.50f, 0.50f, 0.04f}
        };
        auto cbV5Mat = makeInitCb(&v5Mat, sizeof(v5Mat));
        std::vector<float> v5Light(1990u * 4u, 0.0f);
        v5Light[18u * 4u + 1] = 2.0f; // cb3[18] ambientFill = (0, 2, 0)
        const uint32_t oneLamp = 1u;
        std::memcpy(&v5Light[19u * 4u], &oneLamp, 4u);
        v5Light[1945u * 4u + 2] = -1.0f; // sunDir = (0,0,-1) -> ndotl = 1
        v5Light[1946u * 4u + 0] = 4.0f;  // sunRadiance = (4, 0, 0)
        auto cbV5Light = makeInitCb(v5Light.data(), UINT(v5Light.size() * 4u));

        auto runKeepMaskCase = [&](uint32_t mask, float expR, float expG, float expB, const char* label) {
            ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
            ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
            gbuf.BeginFrame(ctx.Get(), mask);
            ID3D11RenderTargetView* r0 = sceneRtv.Get();
            ctx->OMSetRenderTargets(1u, &r0, sceneDsv.Get());
            ctx->RSSetViewports(1u, &vp);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
            ctx->OMSetDepthStencilState(nullptr, 0u);
            ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
            ctx->PSSetShader(v5OrigPs.Get(), nullptr, 0u);
            ID3D11Buffer* cbs5[5] = {cbV5Mat.Get(), nullptr, nullptr, cbV5Light.Get(), cb4.Get()};
            ctx->PSSetConstantBuffers(0u, 5u, cbs5);
            ID3D11ShaderResourceView* srvs12[12] = {
                nullptr, srvLmDir.Get(), srvLmIrr.Get(), srvLmBent.Get(), nullptr, srvBrdf.Get(),
                srvSunShad.Get(), nullptr, srvCube.Get(), srvProbeIrr.Get(), srvProbeOcc.Get(), srvLamps.Get()
            };
            ctx->PSSetShaderResources(0u, 12u, srvs12);
            ID3D11SamplerState* smps[2] = {smpLin.Get(), smpCmp.Get()};
            ctx->PSSetSamplers(0u, 2u, smps);

            RtGBuffer::DrawScopeState st{};
            Check(gbuf.BeginDraw(ctx.Get(), ddesc, st), label);
            ctx->Draw(3u, 0u);
            gbuf.EndDraw(ctx.Get(), st);

            ID3D11ShaderResourceView* clearSrvs[12]{};
            ctx->PSSetShaderResources(0u, 12u, clearSrvs);

            Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false), label);
            auto emOut = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rEmis.Get()));
            auto dfOut = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
            const RtFloat3 rgb = half4ToRgb(emOut[cIdx]);
            const float dfR = srgbToLin(uint8_t(dfOut[cIdx] & 0xFFu));
            const bool rgbOk = Near(rgb.x, expR, 0.08f) && Near(rgb.y, expG, 0.08f) && Near(rgb.z, expB, 0.08f);
            if (!rgbOk) {
                std::fprintf(stderr, "  [mask=0x%02x] got=(%.3f, %.3f, %.3f) exp=(%.3f, %.3f, %.3f) dfR=%.3f\n",
                    mask, rgb.x, rgb.y, rgb.z, expR, expG, expB, dfR);
            }
            Check(rgbOk, label);
            Check(Near(dfR, 0.50f, 0.02f), "Unlit DiffuseColor stays exact 0.50 regardless of nativeKeepMask!");
        };

        // 1) Full RT (0x00): ONLY Emissive (0.5, 0.5, 0.5)
        runKeepMaskCase(RT_GBUF_KEEP_NONE, 0.5f, 0.5f, 0.5f,
                        "v5 keepMask=0x00 (Full RT): Emissive-only (0.5, 0.5, 0.5)");
        // 2) Direct Sun (0x01): Emis(0.5) + diff(0.5) * [sun(4,0,0) + lmDir(2,0,0)*bent(1) + probeOcc(1,0,0)] = (4.0, 0.5, 0.5)!
        //    Also proves t3 bent-normal stays active under 0x01 (if t3 were zeroed, lmDir*bent would vanish -> 3.0 instead of 4.0!)
        runKeepMaskCase(RT_GBUF_KEEP_NATIVE_DIRECT_SUN, 4.0f, 0.5f, 0.5f,
                        "v5 keepMask=0x01 (DirectSun+t1+t3+probeOcc): exact (4.0, 0.5, 0.5), 0 GI/lamp/spec/fog");
        // 3) Local Lights (0x02): Emis(0.5) + diff(0.5) * lamp(0,0,6) = (0.5, 0.5, 3.5)
        runKeepMaskCase(RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS, 0.5f, 0.5f, 3.5f,
                        "v5 keepMask=0x02 (LocalLights loop): exact (0.5, 0.5, 3.5), 0 sun/GI/spec/fog");
        // 4) GI (0x04): Emis(0.5) + diff(0.5) * [amb(0,2,0) + lmIrr(0,4,0) + probeIrr(0,2,0)] = (0.5, 4.5, 0.5)
        runKeepMaskCase(RT_GBUF_KEEP_NATIVE_GI, 0.5f, 4.5f, 0.5f,
                        "v5 keepMask=0x04 (GI: t2+probe+cb3[18]): exact (0.5, 4.5, 0.5), 0 sun/lamp/spec/fog");
        // 5) Spec Cubemap (0x08): Emis(0.5) + cube(0,0,10)*brdf.y(1.0) = (0.5, 0.5, 10.5)
        runKeepMaskCase(RT_GBUF_KEEP_NATIVE_SPEC, 0.5f, 0.5f, 10.5f,
                        "v5 keepMask=0x08 (Spec cubemap): exact (0.5, 0.5, 10.5), 0 sun/lamp/GI/fog");
        // 6) Fog (0x10): fogAmt = saturate(2500 * 1.0) = 1.0 -> lerp(..., (4,6,8), 1) = (4.0, 6.0, 8.0)
        runKeepMaskCase(RT_GBUF_KEEP_NATIVE_FOG, 4.0f, 6.0f, 8.0f,
                        "v5 keepMask=0x10 (Native Fog): exact (4.0, 6.0, 8.0)");
        // 7) Eevee without Fog (0x0B = DIRECT_SUN | LOCAL_LIGHTS | SPEC, ZERO GI!):
        //    R = 0.5 + 3.5 = 4.0, G = 0.5 (ZERO baked GI!), B = 0.5 + 3.0 (lamp) + 10.0 (cube) = 13.5!
        runKeepMaskCase(RT_GBUF_KEEP_NATIVE_DIRECT_SUN | RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS | RT_GBUF_KEEP_NATIVE_SPEC,
                        4.0f, 0.5f, 13.5f,
                        "v5 keepMask=0x0B (Eevee Direct+Local+Spec, ZERO baked GI): exact (4.0, 0.5, 13.5)!");

        std::printf("  [OK] v5 5-bit runtime uniform keep-mask (Full RT / DirectSun+t1+t3+pOcc / Local / GI / Spec / Fog / Eevee) verified!\n");
    }

    // ---- Test 4E9: #386/#392/#402 3D Skybox Preservation (Forward-Z & Reversed-Z) ----
    // Verifies 3D skybox pixels ([farEdge, 1.0) std-Z or (0.0, minDepth] rev-Z) keep viewZ == 1e6
    // (0 RT rays wasted) while preserving DiffuseAO, Normal/Roughness, SpecF0/Metal, Emissive & MatMeta
    // for SkyBackdropCS relighting, whereas true 2D sky (1.0 std-Z / 0.0 rev-Z) stays cleanly wiped!
    {
        auto runSky3dCase = [&](bool reversed, const char* label) {
            ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
            ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, reversed ? 0.0f : 1.0f, 0);
            gbuf.BeginFrame(ctx.Get(), RT_GBUF_KEEP_NONE);

            D3D11_DEPTH_STENCIL_DESC dsDesc{};
            dsDesc.DepthEnable    = TRUE;
            dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
            dsDesc.DepthFunc      = reversed ? D3D11_COMPARISON_GREATER_EQUAL : D3D11_COMPARISON_LESS_EQUAL;
            ComPtr<ID3D11DepthStencilState> dss;
            dev->CreateDepthStencilState(&dsDesc, &dss);

            ID3D11RenderTargetView* r0 = sceneRtv.Get();
            ctx->OMSetRenderTargets(1u, &r0, sceneDsv.Get());
            ctx->OMSetDepthStencilState(dss.Get(), 0u);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
            ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
            ctx->PSSetShader(origPs.Get(), nullptr, 0u);
            ctx->PSSetConstantBuffers(0u, 5u, cbs);

            // Top-left 8x8 = MainWorld band ([0.0, 0.95] std-Z or [0.05, 1.0] rev-Z; quadVs z=0.5 -> 0.475 / 0.525)
            D3D11_VIEWPORT vpWorld{0.0f, 0.0f, 8.0f, 8.0f, reversed ? 0.05f : 0.0f, reversed ? 1.0f : 0.95f};
            ctx->RSSetViewports(1u, &vpWorld);
            RtGBuffer::DrawScopeState stW{};
            Check(gbuf.BeginDraw(ctx.Get(), ddesc, stW), label);
            ctx->Draw(3u, 0u);
            gbuf.EndDraw(ctx.Get(), stW);

            // Bottom-left 8x8 = 3D Skybox band ([0.95, 1.0] std-Z -> rawDepth=0.975; [0.0, 0.05] rev-Z -> rawDepth=0.025)
            D3D11_VIEWPORT vpSky3d{0.0f, 8.0f, 8.0f, 8.0f, reversed ? 0.0f : 0.95f, reversed ? 0.05f : 1.0f};
            ctx->RSSetViewports(1u, &vpSky3d);
            RtGBufferDrawDesc sky3dDesc = ddesc;
            sky3dDesc.isSkybox3D = true;
            RtGBuffer::DrawScopeState st3d{};
            Check(gbuf.BeginDraw(ctx.Get(), sky3dDesc, st3d), label);
            ctx->Draw(3u, 0u);
            gbuf.EndDraw(ctx.Get(), st3d);

            // Right half (x >= 8) remains untouched at clear depth (1.0 std-Z / 0.0 rev-Z) = True 2D Sky!
            ctx->OMSetDepthStencilState(nullptr, 0u);

            RtLightingFrameParams sFrame = frame;
            sFrame.depthParams = {reversed ? 0.05f : 0.0f, 0.95f, reversed ? 1.0f : 0.0f, 0.1f};
            Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), sFrame, false), label);

            auto vz   = ReadbackTex2D<float>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rViewZ.Get()));
            auto nr   = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rNormR.Get()));
            auto da   = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rDiffAo.Get()));
            auto sm   = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rSpecM.Get()));
            auto em   = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rEmis.Get()));
            auto mm   = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rMeta.Get()));

            const size_t idxWorld = 4u * 16u + 4u;
            const size_t idxSky3d = 12u * 16u + 4u;
            const size_t idxSky2d = 12u * 16u + 12u;

            // 1) World pixel: finite ViewZ + full PBR
            Check(vz[idxWorld] > 0.1f && vz[idxWorld] < 1e5f, "3D-sky test: world pixel has finite ViewZ");

            // 2) 3D Skybox pixel: viewZ == 1e6 (0 RT rays!) AND full PBR preserved!
            //    mat0: N=(0.20, 0.40, -0.8944), R=0.28, Diff.r=0.20, AO=0.65, M=0.75, Emis=(2.00, 0.50, 0.10)
            const float s3DiffR = srgbToLin(uint8_t(da[idxSky3d] & 0xFFu));
            const float s3Ao    = float((da[idxSky3d] >> 24u) & 0xFFu) / 255.0f;
            const float s3NormX = fp16ToF32(nr[idxSky3d].x);
            const float s3NormY = fp16ToF32(nr[idxSky3d].y);
            const float s3NormZ = fp16ToF32(nr[idxSky3d].z);
            const float s3Rough = fp16ToF32(nr[idxSky3d].w);
            const float s3Metal = float((sm[idxSky3d] >> 24u) & 0xFFu) / 255.0f;
            const RtFloat3 s3Em = half4ToRgb(em[idxSky3d]);
            Check(vz[idxSky3d] > 1e5f, "3D Skybox keeps viewZ == 1e6 so 0 RT rays are traced");
            Check(Near(s3DiffR, 0.20f, 0.02f) && Near(s3Ao, 0.65f, 0.02f),
                  "3D Skybox preserves linear DiffuseColor & MaterialAO (not wiped to 0!)");
            Check(Near(s3NormX, 0.20f, 0.03f) && Near(s3NormY, 0.40f, 0.03f) &&
                  Near(s3NormZ, -0.8944f, 0.03f) && Near(s3Rough, 0.28f, 0.03f),
                  "3D Skybox preserves normalized world shading normal & roughness");
            Check(Near(s3Metal, 0.75f, 0.03f), "3D Skybox preserves solved Metallic");
            Check(Near(s3Em.x, 2.00f, 0.05f) && Near(s3Em.y, 0.50f, 0.03f) && Near(s3Em.z, 0.10f, 0.02f),
                  "3D Skybox preserves linear HDR emissive");
            Check((mm[idxSky3d] & RT_GBUF_FLAG_HAS_EMISSIVE) != 0u,
                  "3D Skybox sets RT_GBUF_FLAG_HAS_EMISSIVE on bright skybox windows/beacons");

            // 3) True 2D Sky pixel: viewZ == 1e6 AND cleanly wiped to (0,0,0,1) / (0,0,+1,1) / 0!
            const float s2DiffR = srgbToLin(uint8_t(da[idxSky2d] & 0xFFu));
            const float s2NormZ = fp16ToF32(nr[idxSky2d].z);
            const float s2Rough = fp16ToF32(nr[idxSky2d].w);
            const float s2Metal = float((sm[idxSky2d] >> 24u) & 0xFFu) / 255.0f;
            Check(vz[idxSky2d] > 1e5f && Near(s2DiffR, 0.0f, 0.01f) &&
                  Near(s2NormZ, 1.0f, 0.01f) && Near(s2Rough, 1.0f, 0.01f) && Near(s2Metal, 0.0f, 0.01f),
                  "True 2D sky stays cleanly wiped to default sky sentinel");
        };

        runSky3dCase(false, "3D Skybox preservation (Forward-Z [0,0.95] world + 0.975 sky3d + 1.0 sky2d)");
        runSky3dCase(true,  "3D Skybox preservation (Reversed-Z [0.05,1.0] world + 0.025 sky3d + 0.0 sky2d)");
        std::printf("  [OK] #386 3D Skybox G-Buffer preservation (Forward-Z + Reversed-Z) verified!\n");
    }

    // ---- Test 4E10: v6 Cubemap Specular Normalization (Eevee GI-off) + t12 Cubemap Fog (Hybrid) ----
    // Verifies real CS2 `mad cb3[6] -> max 1.0 -> div irradLuma/probeLuma -> min` does NOT crush
    // native cubemap specular to 0 when GI is suppressed (keepMask=0x08/0x0B), keeps exact native
    // ratio when GI is active (keepMask=0x0C), AND gates t12 cubemap fog on RT_GBUF_KEEP_NATIVE_FOG
    // (0x10) instead of SPEC (0x08) so Hybrid (refl=1, fog=0) preserves native cubemap fog (#426)!
    {
        static constexpr char kCs2V6SpecNormAndFogCubePsHlsl[] = R"HLSL(
struct LightRec480 { float4 rows[30]; };
cbuffer PerMaterial : register(b0) {
    float4 g_baseColorAndAo;
    float4 g_roughMetalEmisAlpha;
    float4 g_normalAndFlags;       // xyz = N, w = FogEnable
    float4 g_emissiveColor;
};
cbuffer LightingCB : register(b3) {
    float4 g_hdr0[6];
    float4 g_specNormRange;        // cb3[6].xy: maxScale = max(rough * cb3[6].x + cb3[6].y, 1.0)
    float4 g_hdr1[11];
    float4 g_ambientFill;          // cb3[18]
    uint4  g_lightCounts;          // cb3[19]
    float4 g_hdr2[13];
    float4 g_probeLumaSh;          // cb3[33]
    float4 g_pad[1911];
    float4 g_sunDir;               // cb3[1945]
    float4 g_sunRadiance;          // cb3[1946]
    float4 g_tail[43];
};
cbuffer ViewCB : register(b4) {
    float4 g_view0[25];
    float4 g_gradFogParams;        // cb4[25]
    float4 g_view1[7];
    float4 g_cubeFogParams;        // cb4[33]
    float4 g_viewTail[6];
};
Texture2DArray<float4>        g_tLmIrr   : register(t2);  // 0x04 GI
Texture2D<float4>             g_tBrdfLut : register(t5);
TextureCube<float4>           g_tEnvCube : register(t10); // 0x08 SPEC reflection cubemap
TextureCube<float4>           g_tFogCube : register(t12); // 0x10 FOG cubemap (inside fogGuard / cb4[33]!)
StructuredBuffer<LightRec480> g_lights   : register(t11);
SamplerState                  g_sLin     : register(s0);
SamplerComparisonState        g_sShadow  : register(s1);

struct PsIn { float4 pos : SV_Position; float3 wpos : TEXCOORD0; float3 wnorm : TEXCOORD1; float2 uv : TEXCOORD2; };

float4 main(PsIn i) : SV_Target0 {
    float3 base = g_baseColorAndAo.rgb;
    float  ao   = g_baseColorAndAo.a;
    float  r    = g_roughMetalEmisAlpha.x;
    float  m    = g_roughMetalEmisAlpha.y;
    float3 N    = normalize(g_normalAndFlags.xyz + i.wnorm * 1e-6);
    float3 diff = base * (1.0 - m);
    float3 f0   = lerp(float3(0.04, 0.04, 0.04), base, m);

    float ndotl = saturate(dot(N, g_sunDir.xyz));
    float3 sunAndAmb = ndotl * g_sunRadiance.xyz + g_ambientFill.xyz;
    float3 lmIrr = g_tLmIrr.Sample(g_sLin, float3(i.uv, 0.0)).rgb;
    float irradLuma = dot(lmIrr, float3(0.2125, 0.7154, 0.0721));

    float3 localSum = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint li = 0u; li < g_lightCounts.x; ++li) {
        localSum += g_lights[li].rows[0].rgb;
    }

    // Real CS2 cubemap specular normalization sequence:
    //   dp4 probeLuma, N1, cb3[33] -> mad maxS, r, cb3[6].x, cb3[6].y -> max maxS, maxS, 1.0
    //   -> div scale, irradLuma, probeLuma -> min scale, maxS, scale -> mul cube, scale, cube
    float3 cube = g_tEnvCube.SampleLevel(g_sLin, N, r * 6.0).rgb;
    float probeLuma = dot(float4(N, 1.0), g_probeLumaSh);
    float maxScale  = max(r * g_specNormRange.x + g_specNormRange.y, 1.0);
    float specScale = min(maxScale, irradLuma / probeLuma);
    cube *= specScale;

    float2 brdf = g_tBrdfLut.SampleLevel(g_sLin, float2(r, 0.5), 0.0).xy;
    float3 col  = diff * (sunAndAmb + lmIrr * ao + localSum + g_tail[g_lightCounts.z].xxx * 1e-9)
                + cube * (f0 * brdf.x + brdf.y)
                + g_emissiveColor.rgb * g_roughMetalEmisAlpha.z;

    [branch]
    if (g_normalAndFlags.w != 0.0) {
        float3 fogCube = g_tFogCube.SampleLevel(g_sLin, N, 0.0).rgb;
        float fogAmt = saturate(dot(i.wpos, i.wpos) * g_cubeFogParams.w);
        col = lerp(col, fogCube, fogAmt);
    }
    return float4(col, 1.0);
}
)HLSL";

        ComPtr<ID3DBlob> v6Blob;
        Check(CompileShaderStr(kCs2V6SpecNormAndFogCubePsHlsl, "ps_5_0", nullptr, v6Blob),
              "Compile v6 spec-norm + t12 cubemap-fog PS");
        std::vector<uint8_t> v6Patched;
        NativeGBufferInfo v6Info{};
        Check(NativeGBufferProgram(v6Blob->GetBufferPointer(), v6Blob->GetBufferSize(), v6Patched, &v6Info),
              "NativeGBufferProgram v6 succeeds on spec-norm + t12 cubemap-fog PS");
        Check(v6Info.capturedNormal && v6Info.capturedDiffuse && v6Info.capturedSpecF0 && v6Info.strippedFogGuard,
              "v6 captures N, DiffuseColor, SpecF0 & fog guard");

        ComPtr<ID3D11PixelShader> v6OrigPs;
        Check(SUCCEEDED(dev->CreatePixelShader(v6Blob->GetBufferPointer(), v6Blob->GetBufferSize(), nullptr, &v6OrigPs)),
              "Create original v6 spec-norm + fog-cube PS");
        gbuf.NotePixelShader(v6OrigPs.Get(), v6Blob->GetBufferPointer(), v6Blob->GetBufferSize());
        gbuf.WaitForPendingDerivations();
        ComPtr<ID3D11PixelShader> v6DerivedPs;
        Check(gbuf.LookupDerivedPixelShader(v6OrigPs.Get(), v6DerivedPs),
              "WARP CreatePixelShader accepts v6 spec-norm + fog-cube DXBC!");

        auto makeConst2DA = [&](float r, float g, float b, float a) -> ComPtr<ID3D11ShaderResourceView> {
            float px[4] = {r, g, b, a};
            D3D11_TEXTURE2D_DESC td{}; td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{px, 16u, 0u};
            ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&td, &sd, &t);
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; vd.Format = td.Format;
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            vd.Texture2DArray.MipLevels = 1; vd.Texture2DArray.ArraySize = 1;
            ComPtr<ID3D11ShaderResourceView> srv; dev->CreateShaderResourceView(t.Get(), &vd, &srv);
            return srv;
        };
        auto makeConst2DLocal = [&](float r, float g, float b, float a) -> ComPtr<ID3D11ShaderResourceView> {
            float px[4] = {r, g, b, a};
            D3D11_TEXTURE2D_DESC td{}; td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{px, 16u, 0u};
            ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&td, &sd, &t);
            ComPtr<ID3D11ShaderResourceView> srv; dev->CreateShaderResourceView(t.Get(), nullptr, &srv);
            return srv;
        };
        auto makeConstCubeLocal = [&](float r, float g, float b, float a) -> ComPtr<ID3D11ShaderResourceView> {
            float px[4] = {r, g, b, a};
            D3D11_TEXTURE2D_DESC td{}; td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 6;
            td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            D3D11_SUBRESOURCE_DATA sd[6];
            for (int f = 0; f < 6; ++f) sd[f] = {px, 16u, 0u};
            ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&td, sd, &t);
            D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; vd.Format = td.Format;
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE; vd.TextureCube.MipLevels = 1;
            ComPtr<ID3D11ShaderResourceView> srv; dev->CreateShaderResourceView(t.Get(), &vd, &srv);
            return srv;
        };

        auto srvLmIrr6  = makeConst2DA(0.0f, 4.0f, 0.0f, 1.0f);       // irradLuma = 4 * 0.7154 = 2.8616
        auto srvBrdf6   = makeConst2DLocal(0.0f, 1.0f, 0.0f, 1.0f);   // brdf.y = 1.0
        auto srvEnv6    = makeConstCubeLocal(0.0f, 0.0f, 10.0f, 1.0f);// t10 reflection cube = (0, 0, 10)
        auto srvFog6    = makeConstCubeLocal(3.0f, 5.0f, 7.0f, 1.0f); // t12 cubemap fog = (3, 5, 7)

        D3D11_SAMPLER_DESC smpDesc6{};
        smpDesc6.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        smpDesc6.AddressU = smpDesc6.AddressV = smpDesc6.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        ComPtr<ID3D11SamplerState> smp6;
        dev->CreateSamplerState(&smpDesc6, &smp6);

        MatCb0 v6Mat{
            {0.50f, 0.50f, 0.50f, 1.00f},
            {0.40f, 0.00f, 1.00f, 0.00f}, // rough = 0.40
            {0.00f, 0.00f, -1.00f, 1.00f}, // FogEnable = 1
            {0.50f, 0.50f, 0.50f, 0.04f}
        };
        auto cbV6Mat = makeInitCb(&v6Mat, sizeof(v6Mat));
        std::vector<float> v6Light(1990u * 4u, 0.0f);
        v6Light[6u * 4u + 0] = 2.0f;  v6Light[6u * 4u + 1] = 1.0f; // maxScale = max(0.4*2 + 1.0, 1.0) = 1.8
        v6Light[33u * 4u + 3] = 1.0f; // probeLuma = dot((N, 1), (0,0,0,1)) = 1.0
        v6Light[1945u * 4u + 2] = -1.0f;
        v6Light[1946u * 4u + 0] = 4.0f;
        auto cbV6Light = makeInitCb(v6Light.data(), UINT(v6Light.size() * 4u));
        std::vector<float> v6View(40u * 4u, 0.0f);
        v6View[33u * 4u + 3] = 1.0f; // cb4[33].w strong cubemap fog!
        auto cbV6View = makeInitCb(v6View.data(), UINT(v6View.size() * 4u));

        auto runV6Case = [&](uint32_t mask, float expR, float expG, float expB, const char* label) {
            ctx->ClearRenderTargetView(sceneRtv.Get(), clearBlack);
            ctx->ClearDepthStencilView(sceneDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
            gbuf.BeginFrame(ctx.Get(), mask);
            ID3D11RenderTargetView* r0 = sceneRtv.Get();
            ctx->OMSetRenderTargets(1u, &r0, sceneDsv.Get());
            ctx->RSSetViewports(1u, &vp);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
            ctx->OMSetDepthStencilState(nullptr, 0u);
            ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
            ctx->PSSetShader(v6OrigPs.Get(), nullptr, 0u);
            ID3D11Buffer* cbs6[5] = {cbV6Mat.Get(), nullptr, nullptr, cbV6Light.Get(), cbV6View.Get()};
            ctx->PSSetConstantBuffers(0u, 5u, cbs6);
            ID3D11ShaderResourceView* srvs13[13]{};
            srvs13[2] = srvLmIrr6.Get();
            srvs13[5] = srvBrdf6.Get();
            srvs13[10] = srvEnv6.Get();
            srvs13[12] = srvFog6.Get();
            ctx->PSSetShaderResources(0u, 13u, srvs13);
            ID3D11SamplerState* smpRaw = smp6.Get();
            ctx->PSSetSamplers(0u, 1u, &smpRaw);

            RtGBuffer::DrawScopeState st{};
            Check(gbuf.BeginDraw(ctx.Get(), ddesc, st), label);
            ctx->Draw(3u, 0u);
            gbuf.EndDraw(ctx.Get(), st);

            ID3D11ShaderResourceView* clr13[13]{};
            ctx->PSSetShaderResources(0u, 13u, clr13);

            Check(gbuf.ResolveAndExport(ctx.Get(), sceneColor.Get(), sceneDepth.Get(), frame, false), label);
            auto emOut = ReadbackTex2D<Half4>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(rEmis.Get()));
            const RtFloat3 rgb = half4ToRgb(emOut[cIdx]);
            const bool ok = Near(rgb.x, expR, 0.10f) && Near(rgb.y, expG, 0.10f) && Near(rgb.z, expB, 0.10f);
            if (!ok) {
                std::fprintf(stderr, "  [v6 mask=0x%02x] got=(%.3f, %.3f, %.3f) exp=(%.3f, %.3f, %.3f)\n",
                             mask, rgb.x, rgb.y, rgb.z, expR, expG, expB);
            }
            Check(ok, label);
        };

        // 1) Full RT (0x00): Emissive-only (0.5, 0.5, 0.5)
        runV6Case(RT_GBUF_KEEP_NONE, 0.5f, 0.5f, 0.5f,
                  "v6 keepMask=0x00 (Full RT): Emissive-only (0.5, 0.5, 0.5), 0 spec & 0 fog cube");
        // 2) Eevee Spec ON + GI OFF (0x08): irradLuma==0 MUST NOT crush t10 cube to 0! Neutral 1.0x -> (0.5, 0.5, 10.5)!
        runV6Case(RT_GBUF_KEEP_NATIVE_SPEC, 0.5f, 0.5f, 10.5f,
                  "v6 keepMask=0x08 (Eevee SPEC=1, GI=0): neutral 1.0x spec norm keeps t10 cube alive (0.5, 0.5, 10.5)!");
        // 3) Native GI + Spec ON (0x0C): original min(1.8, 2.8616/1.0)=1.8x -> G=0.5+0.5*4=2.5, B=0.5+10*1.8=18.5!
        runV6Case(RT_GBUF_KEEP_NATIVE_GI | RT_GBUF_KEEP_NATIVE_SPEC, 0.5f, 2.5f, 18.5f,
                  "v6 keepMask=0x0C (GI=1, SPEC=1): exact original CS2 irradLuma/probeLuma 1.8x ratio preserved!");
        // 4) Hybrid Fog ON + Spec OFF (0x10): t10 cube stripped, t12 cubemap fog (3, 5, 7) PRESERVED!
        runV6Case(RT_GBUF_KEEP_NATIVE_FOG, 3.0f, 5.0f, 7.0f,
                  "v6 keepMask=0x10 (Hybrid FOG=1, SPEC=0): t12 cubemap fog (3.0, 5.0, 7.0) preserved (not zeroed!)");
        std::printf("  [OK] v6 Eevee cubemap specular preservation + Hybrid t12 cubemap fog gating verified!\n");
    }

    // ---- Test 4F: Verify 4x MSAA Nearest-Depth Resolve (NO averaging of normals / uint IDs!) ----
    {
        Check(gbuf.EnsureTargets(8u, 8u, 4u, 0u), "EnsureTargets(8x8, 4x MSAA) succeeds");
        D3D11_TEXTURE2D_DESC c4{};
        c4.Width = 8; c4.Height = 8; c4.MipLevels = 1; c4.ArraySize = 1;
        c4.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; c4.SampleDesc.Count = 4;
        c4.Usage = D3D11_USAGE_DEFAULT; c4.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> msaaColor; ComPtr<ID3D11RenderTargetView> msaaRtv;
        Check(SUCCEEDED(dev->CreateTexture2D(&c4, nullptr, &msaaColor)) &&
              SUCCEEDED(dev->CreateRenderTargetView(msaaColor.Get(), nullptr, &msaaRtv)), "Create 4x MSAA color");

        D3D11_TEXTURE2D_DESC d4{};
        d4.Width = 8; d4.Height = 8; d4.MipLevels = 1; d4.ArraySize = 1;
        d4.Format = DXGI_FORMAT_R32_TYPELESS; d4.SampleDesc.Count = 4;
        d4.Usage = D3D11_USAGE_DEFAULT; d4.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> msaaDepth; ComPtr<ID3D11DepthStencilView> msaaDsv;
        D3D11_DEPTH_STENCIL_VIEW_DESC d4v{}; d4v.Format = DXGI_FORMAT_D32_FLOAT; d4v.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        Check(SUCCEEDED(dev->CreateTexture2D(&d4, nullptr, &msaaDepth)) &&
              SUCCEEDED(dev->CreateDepthStencilView(msaaDepth.Get(), &d4v, &msaaDsv)), "Create 4x MSAA depth");

        ctx->ClearRenderTargetView(msaaRtv.Get(), clearBlack);
        ctx->ClearDepthStencilView(msaaDsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        gbuf.BeginFrame(ctx.Get());
        ID3D11RenderTargetView* mRtv = msaaRtv.Get();
        ctx->OMSetRenderTargets(1u, &mRtv, msaaDsv.Get());
        D3D11_VIEWPORT vp8{0, 0, 8, 8, 0.0f, 1.0f};
        ctx->RSSetViewports(1u, &vp8);
        ctx->VSSetShader(quadVs.Get(), nullptr, 0u);
        ctx->PSSetShader(origPs.Get(), nullptr, 0u);
        ctx->PSSetConstantBuffers(0u, 5u, cbs);

        RtGBuffer::DrawScopeState msaaState{};
        Check(gbuf.BeginDraw(ctx.Get(), ddesc, msaaState), "BeginDraw on 4x MSAA target succeeds");
        ctx->Draw(3u, 0u);
        gbuf.EndDraw(ctx.Get(), msaaState);

        frame.renderDims = {8u, 8u, 2u, 0u};
        Check(gbuf.ResolveAndExport(ctx.Get(), msaaColor.Get(), msaaDepth.Get(), frame, false),
              "4x MSAA nearest-depth ResolveAndExport succeeds");
        auto h4 = gbuf.GetSharedHandles();
        ComPtr<ID3D11Resource> r4Meta; h4.matMetaNgSrv->GetResource(&r4Meta);
        auto m4 = ReadbackTex2D<uint32_t>(dev.Get(), ctx.Get(), static_cast<ID3D11Texture2D*>(r4Meta.Get()));
        Check(RtGBufferMatClass(m4[4u * 8u + 4u]) == RT_MAT_CLASS_METAL,
              "4x MSAA resolve preserves exact nearest-sample R32_UINT MaterialClass");
        std::printf("  [OK] 4x MSAA nearest-depth resolve verified!\n");
    }

    // ---- Test 4F: Idle eviction releases targets after 120 frames ----
    for (int f = 0; f < 120; ++f) gbuf.PollIdleEvict(false);
    Check(gbuf.GetSharedHandles().width == 0u && gbuf.GetSharedHandles().viewZSrv == nullptr,
          "PollIdleEvict releases G-Buffer targets after 120 idle frames");

    gbuf.Shutdown();
    std::filesystem::remove_all(tmpCacheDir, ec);
}

} // namespace

int main() {
    std::printf("=== RtGBuffer Math, DXBC Rewriter & WARP GPU Tests ===\n");
    TestReflectionStability();
    TestStillFramesAndPathTracing();
    TestMetalSolver();
    TestOctNormalAndMetaPacking();
    TestHdrDepthAndDynamicMatcher();
    TestLateViewmodelMatrixFollowsTheCamera();
    TestDxbcRewriterAndWarpGpuPipeline();

    if (g_failures == 0) {
        std::printf("=== ALL TESTS PASSED (0 failures) ===\n");
        return 0;
    }
    std::fprintf(stderr, "=== FAILED: %d failure(s) ===\n", g_failures);
    return 1;
}
