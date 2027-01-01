#ifdef _WIN32
// Intentionally omit NOMINMAX to prove RtSuppressionMath.h is 100% <windows.h> safe.
#include <windows.h>
#endif

#include "../../AfxHookSource2/Filmmaker/RtLighting/RtSuppressionMath.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

using namespace Filmmaker::RtLighting;

namespace {

int g_checksRun = 0;

void Check(bool cond, const char* msg) {
    ++g_checksRun;
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        std::exit(1);
    }
}

bool Near(float a, float b, float eps = 1e-5f) {
    return std::fabs(a - b) <= eps;
}

// Helper: wraps raw SM5.0 SHEX program words into a structurally valid DXBC container.
std::vector<uint8_t> BuildSyntheticDxbc(const std::vector<uint32_t>& bodyWords,
                                        uint32_t version = 0x00000050u) {
    std::vector<uint32_t> shex;
    shex.push_back(version);
    shex.push_back(static_cast<uint32_t>(bodyWords.size() + 2u));
    shex.insert(shex.end(), bodyWords.begin(), bodyWords.end());

    const uint32_t chunkCount = 1u;
    const uint32_t chunkOff = 32u + chunkCount * 4u;
    const uint32_t chunkSize = static_cast<uint32_t>(shex.size() * 4u);
    const uint32_t totalBytes = chunkOff + 8u + chunkSize;

    std::vector<uint8_t> out(totalBytes, 0u);
    std::memcpy(out.data() + 0, "DXBC", 4);
    auto put32 = [&](size_t off, uint32_t val) { std::memcpy(out.data() + off, &val, 4); };
    put32(20, 1u); // version
    put32(24, totalBytes);
    put32(28, chunkCount);
    put32(32, chunkOff);
    std::memcpy(out.data() + chunkOff, "SHEX", 4);
    put32(chunkOff + 4, chunkSize);
    std::memcpy(out.data() + chunkOff + 8, shex.data(), chunkSize);
    return out;
}

void EmitDclCb(std::vector<uint32_t>& w, uint32_t slot, uint32_t rows) {
    w.push_back(0x04000859u);
    w.push_back(0x00208E46u);
    w.push_back(slot);
    w.push_back(rows);
}

void EmitDclResource(std::vector<uint32_t>& w, uint32_t dim, uint32_t slot) {
    const uint32_t tok = (4u << 24u) | ((dim & 0x1Fu) << 11u) | 88u;
    w.push_back(tok);
    w.push_back(0x00107000u);
    w.push_back(slot);
    w.push_back(0x00005555u); // float4 return type
}

void EmitDclStructured(std::vector<uint32_t>& w, uint32_t slot, uint32_t stride) {
    w.push_back(0x040000A2u);
    w.push_back(0x00107000u);
    w.push_back(slot);
    w.push_back(stride);
}

void EmitDclComparisonSampler(std::vector<uint32_t>& w, uint32_t slot) {
    const uint32_t tok = (3u << 24u) | (1u << 11u) | 90u;
    w.push_back(tok);
    w.push_back(0x00106000u);
    w.push_back(slot);
}

void EmitSunDirAndRad(std::vector<uint32_t>& w) {
    // dp3 r0.x, cb3[1945].xyz, r1.xyz
    w.push_back(0x08000010u);
    w.push_back(0x00100012u); // r0.x
    w.push_back(0u);
    w.push_back(0x00208246u); // cb3[1945].xyz
    w.push_back(3u);
    w.push_back(1945u);
    w.push_back(0x00100246u); // r1.xyz
    w.push_back(1u);

    // mul r2.xyz, r0.xxxx, cb3[1946].xyz
    w.push_back(0x08000038u);
    w.push_back(0x00100072u); // r2.xyz (mask=0x7)
    w.push_back(2u);
    w.push_back(0x00100006u); // r0.xxxx
    w.push_back(0u);
    w.push_back(0x00208246u); // cb3[1946].xyzx
    w.push_back(3u);
    w.push_back(1946u);
}

void EmitClusterLoop(std::vector<uint32_t>& w) {
    // loop; uge r3.x, r4.x, cb3[19].z; breakc_nz r3.x
    w.push_back(0x01000030u); // loop
    w.push_back(0x08000050u); // uge
    w.push_back(0x00100012u); // r3.x
    w.push_back(3u);
    w.push_back(0x0010000Au); // r4.x
    w.push_back(4u);
    w.push_back(0x0020802Au); // cb3[19].z
    w.push_back(3u);
    w.push_back(19u);
    w.push_back(0x03040003u); // breakc_nz
    w.push_back(0x0010000Au); // r3.x
    w.push_back(3u);
}

void EmitFogReadCb4W(std::vector<uint32_t>& w, uint32_t row) {
    // mul r5.x, r5.x, cb4[row].w  (op=56, count=8)
    w.push_back((8u << 24u) | 56u);
    w.push_back(0x00100012u); // r5.x
    w.push_back(5u);
    w.push_back(0x0010000Au); // r5.x
    w.push_back(5u);
    // 4-comp (2), select_1 (2<<2), lane w (3<<4), type CB (8<<12), 2D (2<<20), imm32/imm32 (0)
    const uint32_t cbOp = 2u | (2u << 2u) | (3u << 4u) | (8u << 12u) | (2u << 20u);
    w.push_back(cbOp);
    w.push_back(4u);
    w.push_back(row);
}

void TestResourceMask128() {
    ResourceMask128 m{};
    Check(!m.Any() && m.Count() == 0u, "Empty ResourceMask128 has zero count");

    const uint32_t testSlots[] = {0u, 14u, 31u, 32u, 51u, 63u, 64u, 99u, 127u};
    for (uint32_t s : testSlots) m.Set(s);
    m.Set(128u); // out of range ignored safely
    m.Set(500u);

    Check(m.Any() && m.Count() == 9u, "ResourceMask128 tracks slots across both 64-bit halves");
    for (uint32_t s : testSlots) {
        Check(m.Test(s), "ResourceMask128::Test finds set slot (including >31 and >63)");
    }
    Check(!m.Test(33u) && !m.Test(128u), "Unset and out-of-range slots return false");

    std::vector<uint32_t> visited;
    m.ForEachSet([&](uint32_t s) { visited.push_back(s); });
    Check(visited.size() == 9u && visited[0] == 0u && visited[4] == 51u && visited[8] == 127u,
          "ForEachSet iterates slots in ascending order across t0..t127");

    m.Clear(51u);
    m.Clear(127u);
    Check(!m.Test(51u) && !m.Test(127u) && m.Count() == 7u, "ResourceMask128::Clear clears single bits");
}

void TestDxbcAbiScanner() {
    // 1. Full world lit shader with >31 cubemap slots (t51, t120), multi-branch fog, discard, oMask
    {
        std::vector<uint32_t> body;
        EmitDclCb(body, 2u, 3600u);
        EmitDclCb(body, 3u, 1990u);
        EmitDclCb(body, 4u, 48u);
        EmitDclResource(body, 8u, 1u);   // t1 lightmap direct
        EmitDclResource(body, 8u, 2u);   // t2 lightmap irradiance
        EmitDclResource(body, 8u, 3u);   // t3 bent normal
        EmitDclResource(body, 5u, 20u);  // t20 probe irradiance
        EmitDclResource(body, 5u, 21u);  // t21 probe occlusion
        EmitDclResource(body, 5u, 25u);  // t25 cookie volume
        EmitDclStructured(body, 22u, 480u); // t22 light records
        EmitDclComparisonSampler(body, 4u);
        EmitDclResource(body, 6u, 14u);  // TextureCube at t14
        EmitDclResource(body, 10u, 51u); // TextureCubeArray at t51 (>31!)
        EmitDclResource(body, 10u, 120u); // TextureCubeArray at t120 (>63!)
        body.push_back((2u << 24u) | 101u); // dcl_output oMask (type 15)
        body.push_back(15u << 12u);
        body.push_back((1u << 24u) | 13u);  // discard
        EmitSunDirAndRad(body);
        EmitClusterLoop(body);
        EmitFogReadCb4W(body, 25u);
        EmitFogReadCb4W(body, 33u);

        const auto dxbc = BuildSyntheticDxbc(body);
        SuppressionAbiInfo info{};
        Check(AnalyzePixelShaderAbi(dxbc.data(), dxbc.size(), &info),
              "Valid world lit DXBC parses synchronously");
        Check((info.flags & kAbiValidProgram) != 0u, "kAbiValidProgram set");
        Check((info.flags & kAbiCb3Lighting) != 0u, "kAbiCb3Lighting set");
        Check((info.flags & kAbiSunDirection) != 0u && (info.flags & kAbiSunRadiance) != 0u,
              "Sun direction & radiance operands detected");
        Check((info.flags & kAbiClusteredLights) != 0u && info.hasLightSlot && info.lightSlot == 22u,
              "Clustered light loop & 480B lightSlot detected");
        Check(info.clusterMaskSlot == 13u, "Cluster mask slot t13 detected");
        Check(info.lightmapArrayMask == 7u, "Lightmap Texture2DArray t1..t3 mask == 7");
        Check(info.hasProbeSlot && info.probeSlot == 20u &&
              info.hasProbeOcclusionSlot && info.probeOcclusionSlot == 21u,
              "Canonical probeSlot=20 & probeOcclusionSlot=21 detected");
        Check(info.hasCookie && info.cookieSlot == 25u, "Single extra Texture3D detected as cookie");
        Check(info.cubeSlots.Test(14u) && info.cubeSlots.Count() == 1u, "TextureCube t14 detected");
        Check(info.cubeArraySlots.Test(51u) && info.cubeArraySlots.Test(120u) &&
              info.cubeArraySlots.Count() == 2u,
              "128-slot cubeArraySlots catches t51 and t120 (fixing 32-slot truncation)");
        Check((info.flags & kAbiFogRead) != 0u && info.fogGuardCount == 2u,
              "Multi-branch cb4[25|33].w fog reads counted without rejecting >1 guard");
        Check((info.flags & kAbiDiscard) != 0u && (info.flags & kAbiOutputCoverage) != 0u,
              "Alpha cutout discard & oMask coverage detected");
        Check(NeedsLightingSuppression(info), "World lit shader requires lighting suppression");
    }

    // 2. Un-gated probeSlot shader: cb2[3600] + Texture3D at t8,t9 WITHOUT lightSlot/comparisonSampler!
    {
        std::vector<uint32_t> body;
        EmitDclCb(body, 2u, 3600u);
        EmitDclResource(body, 5u, 8u);
        EmitDclResource(body, 5u, 9u);
        EmitDclResource(body, 10u, 51u); // Glass reflection cubemap array at t51

        const auto dxbc = BuildSyntheticDxbc(body);
        SuppressionAbiInfo info{};
        Check(AnalyzePixelShaderAbi(dxbc.data(), dxbc.size(), &info),
              "Probe-only glass/translucent DXBC parses");
        Check(!info.hasLightSlot, "Shader has no 480B lightSlot");
        Check(info.hasProbeSlot && info.probeSlot == 8u &&
              info.hasProbeOcclusionSlot && info.probeOcclusionSlot == 9u,
              "Un-gated probeSlot/probeOcclusionSlot detected even without lightSlot");
        Check(info.cubeArraySlots.Test(51u), "Glass TextureCubeArray at t51 detected");
        Check(NeedsLightingSuppression(info), "Probe-only glass shader triggers Layer 2 suppression");
    }

    // 3. Viewmodel weapon/glove single-probe shader (probe at lightSlot-1, no occlusion slot)
    {
        std::vector<uint32_t> body;
        EmitDclCb(body, 2u, 3600u);
        EmitDclCb(body, 3u, 1990u);
        EmitDclResource(body, 5u, 11u);
        EmitDclStructured(body, 12u, 480u);
        EmitDclComparisonSampler(body, 2u);

        const auto dxbc = BuildSyntheticDxbc(body);
        SuppressionAbiInfo info{};
        Check(AnalyzePixelShaderAbi(dxbc.data(), dxbc.size(), &info), "Weapon PS parses");
        Check(info.hasProbeSlot && info.probeSlot == 11u && !info.hasProbeOcclusionSlot,
              "Single-probe weapon layout (lightSlot-1) detected cleanly");
    }

    // 4. Volumetric smoke shader (!lightSlot && cb3Count == 1990)
    {
        std::vector<uint32_t> body;
        EmitDclCb(body, 3u, 1990u);
        const auto dxbc = BuildSyntheticDxbc(body);
        SuppressionAbiInfo info{};
        Check(AnalyzePixelShaderAbi(dxbc.data(), dxbc.size(), &info), "Smoke PS parses");
        Check((info.flags & kAbiSmokeShader) != 0u && !info.hasLightSlot,
              "Volumetric smoke ABI flagged cleanly");
    }

    // 5. Malformed / non-PS DXBC fails closed
    {
        SuppressionAbiInfo info{};
        const uint8_t garbage[40] = {'N', 'O', 'P', 'E'};
        Check(!AnalyzePixelShaderAbi(garbage, sizeof(garbage), &info), "Bad magic rejected");
        Check(!AnalyzePixelShaderAbi(nullptr, 0u, &info), "Null bytecode rejected");

        const auto vsDxbc = BuildSyntheticDxbc({}, 0x00010050u); // Vertex shader (type 1)
        Check(!AnalyzePixelShaderAbi(vsDxbc.data(), vsDxbc.size(), &info),
              "Vertex shader bytecode rejected by pixel-shader scanner");
    }
}

void TestCbMutationAndSubRangePatching() {
    CbBufferMutationTracker tracker;
    const uintptr_t bufA = 0x100000u;
    const uintptr_t bufB = 0x200000u;

    const uint64_t e0 = tracker.EpochOf(bufA);
    const uint64_t e1 = tracker.NoteMutation(bufA); // World pass Map(WRITE_DISCARD)
    const uint64_t e2 = tracker.NoteMutation(bufA); // Viewmodel pass Map(WRITE_DISCARD)
    const uint64_t e3 = tracker.NoteMutation(bufA); // 3D Skybox pass UpdateSubresource

    Check(e0 == 0u && e1 > e0 && e2 > e1 && e3 > e2,
          "Buffer mutation epochs strictly increase on Map/UpdateSubresource");
    Check(tracker.EpochOf(bufB) == 0u, "Untouched buffer keeps epoch 0");

    // Verify cache keys distinguish both mutationEpoch AND (firstConst, numConsts) sub-windows!
    const CbCloneCacheKey worldKey{bufA, e1, 0u, 1990u};
    const CbCloneCacheKey vmKey{bufA, e2, 0u, 1990u};
    const CbCloneCacheKey windowKey{bufA, e1, 256u, 1990u};
    const CbCloneCacheKey shortKey{bufA, e1, 0u, 512u};
    Check(worldKey != vmKey, "Same ID3D11Buffer* after Map/UpdateSubresource produces new cache key");
    Check(worldKey != windowKey, "Different firstConstant produces distinct cache key");
    Check(worldKey != shortKey, "Different numConstants produces distinct cache key");

    tracker.Clear();
    const uint64_t eAfterClear = tracker.NoteMutation(bufA);
    Check(eAfterClear > e3, "Global epoch stays monotonic across Clear() to prevent stale collisions");

    // Pointer-ABA safety: bumping epoch on destroy prevents address reuse from matching an older cache entry
    const CbCloneCacheKey beforeDestroy{bufA, eAfterClear, 0u, 1990u};
    const uint64_t eDestroyed = tracker.NoteMutation(bufA);
    const CbCloneCacheKey reusedAddr{bufA, eDestroyed, 0u, 1990u};
    Check(beforeDestroy != reusedAddr, "Destroyed buffer epoch bump prevents intra-frame pointer-ABA collision");

    // Sub-range window box computation
    const CbCopyBox full = ComputeCbWindowBox(1990u * 16u, 0u, 1990u);
    Check(full.valid && full.leftByte == 0u && full.windowBytes == 1990u * 16u &&
          full.rightByte == 1990u * 16u, "Full cb3 window box exact");

    const CbCopyBox sub = ComputeCbWindowBox(65536u, 128u, 1990u);
    Check(sub.valid && sub.leftByte == 128u * 16u && sub.windowBytes == 1990u * 16u &&
          sub.rightByte == (128u + 1990u) * 16u, "Sub-range window box exact for PSSetConstantBuffers1");

    const CbCopyBox clamped = ComputeCbWindowBox(2048u * 16u, 1000u, 1990u);
    Check(clamped.valid && clamped.leftByte == 1000u * 16u && clamped.windowBytes == 1048u * 16u,
          "Oversized numConstants clamps cleanly to buffer end");

    const CbCopyBox oob = ComputeCbWindowBox(1990u * 16u, 1990u, 16u);
    Check(!oob.valid, "Out-of-bounds firstConstant fails closed");

    // Apply zero-lit cb3 patches to a sentinel-filled buffer and verify invariants!
    const uint32_t winBytes = 1990u * 16u;
    std::vector<float> buf(winBytes / 4u, 777.0f); // Non-owned rows hold sentinel 777.0f
    const auto patches = BuildZeroLitCb3Patches(winBytes, true);
    for (const auto& p : patches) {
        Check(p.offsetBytes + p.sizeBytes <= winBytes, "Every cb3 patch fits within windowBytes");
        std::memcpy(reinterpret_cast<uint8_t*>(buf.data()) + p.offsetBytes, p.values, p.sizeBytes);
    }

    // Lighting / counts / sun radiance zeroed
    Check(Near(buf[18 * 4 + 0], 0.0f) && Near(buf[19 * 4 + 2], 0.0f) &&
          Near(buf[20 * 4 + 2], 0.0f) && Near(buf[21 * 4 + 0], 0.0f),
          "Flat ambient floor & cluster/reflection/probe loop bounds zeroed");
    Check(Near(buf[1946 * 4 + 0], 0.0f) && Near(buf[1946 * 4 + 1], 0.0f) &&
          Near(buf[1946 * 4 + 2], 0.0f), "Sun radiance cb3[1946].xyz zeroed");
    Check(Near(buf[1946 * 4 + 3], 777.0f), "Non-owned cb3[1946].w preserved untouched");
    Check(Near(buf[1953 * 4 + 0], 0.0f) && Near(buf[1953 * 4 + 3], 777.0f),
          "Sun cascade count zeroed while cb3[1953].w preserved");

    // NaN guards verified!
    Check(Near(buf[33 * 4 + 3], 1.0f) && Near(buf[33 * 4 + 0], 0.0f),
          "cb3[33] reflection norm set to (0,0,0,1) preventing divide-by-zero NaN");
    Check(Near(buf[1945 * 4 + 2], 1.0f) && Near(buf[1945 * 4 + 0], 0.0f),
          "cb3[1945] sun dir set to unit (0,0,1,0) preventing normalize(0) NaN");

    // Non-owned camera / projection / view rows untouched!
    Check(Near(buf[10 * 4 + 0], 777.0f) && Near(buf[17 * 4 + 3], 777.0f) &&
          Near(buf[500 * 4 + 2], 777.0f) && Near(buf[1900 * 4 + 1], 777.0f),
          "Non-owned cb3 camera/view/time rows remain 100% untouched");

    // Short sub-range window safely omits out-of-window patches (e.g., cb3[1946])
    const auto shortPatches = BuildZeroLitCb3Patches(64u * 16u, true);
    for (const auto& p : shortPatches) {
        Check(p.offsetBytes + p.sizeBytes <= 64u * 16u, "Short cb3 window clips patches cleanly");
    }

    // cb4 fog & SSAO patches (Full RT: cb4[1].x SSAO + cb4[0].z, cb4[25].w, cb4[33].w fog)
    const auto cb4Patches = BuildZeroFogCb4Patches(48u * 16u);
    Check(cb4Patches.size() == 4u &&
          cb4Patches[0].offsetBytes == 1u * 16u + 0u &&
          cb4Patches[1].offsetBytes == 0u * 16u + 8u &&
          cb4Patches[2].offsetBytes == 25u * 16u + 12u &&
          cb4Patches[3].offsetBytes == 33u * 16u + 12u,
          "cb4 full patches target cb4[1].x (SSAO) + cb4[0].z, cb4[25].w, cb4[33].w (fog)");

    // D3D11.1 256-byte / 16-constant alignment helpers (#426 Catch #2)
    Check(AlignCbWindowBytes256(0u) == 0u, "AlignCbWindowBytes256(0) == 0");
    Check(AlignCbWindowBytes256(1990u * 16u) == 32000u && (AlignCbWindowBytes256(1990u * 16u) % 256u) == 0u,
          "AlignCbWindowBytes256 pads 1990-const cb3 (31840B) to 32000B (2000 consts, multiple of 16)");
    Check(AlignCbWindowBytes256(1992u * 16u) == 32000u,
          "AlignCbWindowBytes256 pads 1992-const cb3 (31872B) to 32000B");
    Check(AlignCbWindowBytes256(2014u * 16u) == 32256u && (32256u / 16u) == 2016u,
          "AlignCbWindowBytes256 pads live CS2 2014-const cb3 (32224B) to 32256B (2016 consts)");
    Check(AlignCbWindowBytes256(36u * 16u) == 768u && AlignCbWindowBytes256(41u * 16u) == 768u,
          "AlignCbWindowBytes256 pads 36/41-const cb4 to 768B (48 consts)");
    Check(AlignCbWindowBytes256(65536u) == 65536u && AlignCbWindowBytes256(70000u) == 65536u,
          "AlignCbWindowBytes256 clamps at D3D11 65536B max");
    Check(AlignCb1NumConstants(0u) == 0u && AlignCb1NumConstants(1u) == 16u &&
          AlignCb1NumConstants(1992u) == 2000u && AlignCb1NumConstants(2014u) == 2016u &&
          AlignCb1NumConstants(4096u) == 4096u && AlignCb1NumConstants(9999u) == 4096u,
          "AlignCb1NumConstants rounds up to multiple of 16 and clamps <= 4096");
}

void TestGlassDepthPolarityAndExclusions() {
    Check(kGlassRtvSlotTintOpacity == 0u && kGlassRtvSlotNormalRough == 1u &&
          kGlassRtvSlotMotion == 2u,
          "GlassGBuffer RTV slots place TintOpacity at o0 (safe for single-output csgo_glass), NormalRough at o1, Motion at o2");

    const GlassDepthPolicy rev = ComputeGlassDepthPolicy(true);
    Check(rev.depthEnable && rev.depthWriteAll && rev.useGreaterEqual &&
          Near(rev.clearDepth, 0.0f) && rev.suppressColorWriteToMboit,
          "Reversed-Z glass policy uses GREATER_EQUAL, DepthWrite=ALL, clear=0.0");
    Check(IsGlassCloser(0.82f, 0.35f, true) && !IsGlassCloser(0.20f, 0.35f, true),
          "Reversed-Z frontmost comparison prefers larger depth");

    const GlassDepthPolicy stdPol = ComputeGlassDepthPolicy(false);
    Check(stdPol.depthEnable && stdPol.depthWriteAll && !stdPol.useGreaterEqual &&
          Near(stdPol.clearDepth, 1.0f) && stdPol.suppressColorWriteToMboit,
          "Standard-Z glass policy uses LESS_EQUAL, DepthWrite=ALL, clear=1.0");
    Check(IsGlassCloser(0.20f, 0.82f, false) && !IsGlassCloser(0.90f, 0.82f, false),
          "Standard-Z frontmost comparison prefers smaller depth");

    FrameBoundaryState state{};
    state.BeginPresent(true, true);
    state.OnOpaqueColorDraw();
    Check(state.OnBeforeMaybeDrawSmoke(), "Stage B -> Stage C transition succeeds");
    state.MarkSyncAComplete();
    Check(state.stage == RenderStage::StageD_Translucents, "Stage C -> Stage D transition succeeds");

    // Eligible architectural glass
    DrawClassificationInput glassIn{};
    glassIn.shaderFamily = kFamilyGlass;
    glassIn.viewport = ViewportKind::MainWorld;
    glassIn.hasColorTarget = true;
    glassIn.isBlendEnabled = true;
    Check(IsEligibleForGlassCapture(glassIn, state), "Architectural glass eligible in Stage D");

    // Strict exclusions: smoke, decals, particles, water, MBOIT combine, water-reflection smoke!
    auto checkExcluded = [&](DrawClassificationInput bad, const char* label) {
        Check(!IsEligibleForGlassCapture(bad, state), label);
    };

    {
        auto x = glassIn; x.abi.flags |= kAbiSmokeShader;
        checkExcluded(x, "Smoke shader strictly excluded from GlassGBuffer");
    }
    {
        auto x = glassIn; x.shaderFamily |= kFamilyDecal;
        checkExcluded(x, "Decal strictly excluded from GlassGBuffer");
    }
    {
        auto x = glassIn; x.shaderFamily |= kFamilySpritecard;
        checkExcluded(x, "Spritecard particle strictly excluded from GlassGBuffer");
    }
    {
        auto x = glassIn; x.shaderFamily |= kFamilyEffects;
        checkExcluded(x, "Effects particle strictly excluded from GlassGBuffer");
    }
    {
        auto x = glassIn; x.shaderFamily |= kFamilyWater;
        checkExcluded(x, "Water surface strictly excluded from GlassGBuffer");
    }
    {
        auto x = glassIn; x.boundaryKind = BoundaryShaderKind::MboitCombine;
        checkExcluded(x, "mboit_mixed_combine strictly excluded from GlassGBuffer");
    }
    {
        auto x = glassIn; x.boundaryKind = BoundaryShaderKind::WaterReflectionSmoke;
        checkExcluded(x, "write_smoke_depth_water_reflection strictly excluded from GlassGBuffer");
    }
    {
        auto x = glassIn; x.hasColorTarget = false;
        checkExcluded(x, "Depth-only draw strictly excluded from GlassGBuffer");
    }
}

void TestStageStateMachineAndRouting() {
    FrameBoundaryState st{};
    st.BeginPresent(true, true);
    Check(st.stage == RenderStage::StageA_DepthPrepass && st.IsSuppressionAllowed(),
          "BeginPresent arms Stage A");

    // Helper valid lit ABI
    SuppressionAbiInfo litAbi{};
    litAbi.flags = kAbiValidProgram | kAbiCb3Lighting | kAbiSunDirection | kAbiSunRadiance | kAbiFogRead;
    litAbi.cb3Count = 1990u;
    litAbi.hasLightSlot = true;
    litAbi.lightSlot = 22u;

    // 1. Stage A depth prepass -> 100% native passthrough
    {
        DrawClassificationInput in{};
        in.abi = litAbi;
        in.viewport = ViewportKind::MainWorld;
        in.hasColorTarget = false;
        const auto res = ClassifyDraw(in, st);
        Check(res.route == DrawRoute::Passthrough && !res.suppressLightingInputs,
              "Depth prepass passes through 100% untouched");
    }

    // 2. Stage B opaque world, cutout foliage, viewmodel, 3D skybox
    st.OnOpaqueColorDraw();
    Check(st.stage == RenderStage::StageB_OpaqueGBuffer, "Opaque color draw advances to Stage B");
    {
        DrawClassificationInput in{};
        in.abi = litAbi;
        in.viewport = ViewportKind::MainWorld;
        in.hasColorTarget = true;
        const auto res = ClassifyDraw(in, st);
        Check(res.route == DrawRoute::OpaqueSuppressAndGBuffer && res.suppressLightingInputs &&
              !res.isViewmodel && !res.isSkybox3D, "World opaque routed to suppression + GBuffer");
    }
    {
        DrawClassificationInput in{};
        in.abi = litAbi;
        in.viewport = ViewportKind::Viewmodel;
        in.hasColorTarget = true;
        const auto res = ClassifyDraw(in, st);
        Check(res.route == DrawRoute::OpaqueSuppressAndGBuffer && res.isViewmodel,
              "Viewmodel [0,0.1] routed to suppression + GBuffer with isViewmodel");
    }
    {
        DrawClassificationInput in{};
        in.abi = litAbi;
        in.viewport = ViewportKind::Skybox3D;
        in.hasColorTarget = true;
        const auto res = ClassifyDraw(in, st);
        Check(res.route == DrawRoute::OpaqueSuppressAndGBuffer && res.isSkybox3D,
              "3D skybox [0.95,1.0] routed to suppression + GBuffer with isSkybox3D");
    }
    {
        DrawClassificationInput in{};
        in.boundaryKind = BoundaryShaderKind::SkyBackdrop;
        in.viewport = ViewportKind::SkyBackdrop;
        in.hasColorTarget = true;
        const auto res = ClassifyDraw(in, st);
        Check(res.route == DrawRoute::SkipNativeSky && res.skipNativeDraw,
              "2D sky.vfx_ps skipped for HDRI backdrop replacement");
    }
    {
        DrawClassificationInput in{};
        in.abi = litAbi;
        in.shaderFamily = kFamilyDecal;
        in.viewport = ViewportKind::MainWorld;
        in.hasColorTarget = true;
        in.isBlendEnabled = true;
        const auto res = ClassifyDraw(in, st);
        Check(res.route == DrawRoute::DecalSuppressAlbedo && res.preserveDecalMetaMask &&
              !res.skipNativeDraw, "Albedo decal suppressed while preserving RT4 WriteMask=0");

        in.isAdditiveBlend = true;
        const auto addRes = ClassifyDraw(in, st);
        Check(addRes.route == DrawRoute::SkipBakedAdditiveDecal && addRes.skipNativeDraw,
              "Additive baked light-spill decal skipped");
    }

    // 3. Stage C -> Stage D transition at BeforeMaybeDrawSmoke
    Check(st.OnBeforeMaybeDrawSmoke(), "First BeforeMaybeDrawSmoke dispatches Sync A");
    Check(!st.OnBeforeMaybeDrawSmoke(), "Duplicate BeforeMaybeDrawSmoke is idempotent");
    Check(st.stage == RenderStage::StageC_SyncA_OpaqueLit, "Entered Stage C");
    st.MarkSyncAComplete();
    Check(st.stage == RenderStage::StageD_Translucents, "Entered Stage D");

    // 4. Stage D edge-case routing: glass, optic, water, smoke (incl. reduced 64px), particles, haze
    {
        DrawClassificationInput glass{};
        glass.abi.flags = kAbiValidProgram | kAbiProbeBuffer | kAbiFogRead;
        glass.abi.cubeArraySlots.Set(51u);
        glass.shaderFamily = kFamilyGlass;
        glass.viewport = ViewportKind::MainWorld;
        glass.hasColorTarget = true;
        glass.isBlendEnabled = true;
        const auto res = ClassifyDraw(glass, st);
        Check(res.route == DrawRoute::GlassCaptureFrontmost && res.redirectToGlassGBuffer &&
              res.suppressLightingInputs, "World glass routes to frontmost GlassGBuffer");

        glass.viewport = ViewportKind::Viewmodel;
        const auto opticRes = ClassifyDraw(glass, st);
        Check(opticRes.route == DrawRoute::ViewmodelOpticGlass && !opticRes.redirectToGlassGBuffer &&
              opticRes.suppressLightingInputs, "Viewmodel optic suppresses cube without redirecting to world GlassGBuffer");
    }
    {
        // Painted windows (de_cache bus station) draw their picture from reflection inputs.
        DrawClassificationInput window{};
        window.abi.flags = kAbiValidProgram | kAbiCb3Lighting;
        window.abi.cubeArraySlots.Set(10u);
        window.shaderFamily = ClassifyShaderFamily("csgo_simple_3layer_parallax.vfx_vs",
                                                   "csgo_simple_3layer_parallax.vfx_ps");
        window.viewport = ViewportKind::MainWorld;
        window.hasColorTarget = true;
        const auto painted = ClassifyDraw(window, st);
        Check(painted.route == DrawRoute::OpaqueSuppressAndGBuffer && painted.keepNativeReflections,
              "Painted window is RT lit but keeps its own reflection inputs");

        window.shaderFamily = ClassifyShaderFamily("csgo_complex.vfx_vs", "csgo_complex.vfx_ps");
        Check(!ClassifyDraw(window, st).keepNativeReflections, "Ordinary lit surfaces hand reflections to RT");

        window.isBlendEnabled = true;
        window.isMboitTarget = true;
        Check(ClassifyDraw(window, st).route == DrawRoute::Passthrough,
              "Order-independent translucent panes stay native instead of becoming opaque");
    }
    {
        DrawClassificationInput water{};
        water.shaderFamily = kFamilyWater;
        water.viewport = ViewportKind::MainWorld;
        water.hasColorTarget = true;
        const auto res = ClassifyDraw(water, st);
        Check(res.route == DrawRoute::WaterCaptureMask && res.skipNativeDraw,
              "Water skips native baked water color write");
    }
    {
        DrawClassificationInput smoke{};
        smoke.abi.flags = kAbiValidProgram | kAbiCb3Lighting | kAbiSmokeShader;
        smoke.abi.cb3Count = 1990u;
        smoke.viewport = ClassifyViewport(160.0f, 90.0f, 0.0f, 0.95f); // Reduced-res smoke!
        smoke.hasColorTarget = true;
        smoke.isBlendEnabled = true;
        Check(smoke.viewport == ViewportKind::ReducedSmoke, "160x90 smoke viewport classified as ReducedSmoke");
        const auto res = ClassifyDraw(smoke, st);
        Check(res.route == DrawRoute::SmokeRelight && res.suppressLightingInputs,
              "Reduced-res >=64px volumetric smoke relit cleanly");

        smoke.boundaryKind = BoundaryShaderKind::WaterReflectionSmoke;
        const auto waterSmoke = ClassifyDraw(smoke, st);
        Check(waterSmoke.route == DrawRoute::Passthrough,
              "write_smoke_depth_water_reflection.vfx_ps strictly excluded");
    }
    {
        DrawClassificationInput muzzle{};
        muzzle.shaderFamily = kFamilySpritecard;
        muzzle.viewport = ViewportKind::MainWorld;
        muzzle.hasColorTarget = true;
        muzzle.isBlendEnabled = true;
        muzzle.isAdditiveBlend = true;
        const auto res = ClassifyDraw(muzzle, st);
        Check(res.route == DrawRoute::ParticleAdditiveLinearHdr && !res.skipNativeDraw &&
              !res.suppressLightingInputs && res.suppressFogInputs,
              "Additive muzzle flash/fire stays linear HDR with fog off and NO dimming");

        muzzle.isAdditiveBlend = false;
        muzzle.abi = litAbi;
        const auto dust = ClassifyDraw(muzzle, st);
        Check(dust.route == DrawRoute::ParticleAlphaRelight && dust.suppressLightingInputs,
              "Alpha-blended lit dust/gunsmoke suppresses native sun/ambient");
    }
    {
        DrawClassificationInput haze{};
        haze.shaderFamily = kFamilyUnlitGeneric;
        haze.viewport = ViewportKind::MainWorld;
        haze.hasColorTarget = true;
        haze.isBlendEnabled = true;
        const auto res = ClassifyDraw(haze, st);
        Check(res.route == DrawRoute::SkipMapHazeCard && res.skipNativeDraw,
              "Static unlit map haze card skipped for froxels");
    }

    // 5. Stage E (post_process.vfx_ps) -> Stage F hard UI/Scope/Crosshair/Flashbang/Panorama exclusions!
    Check(st.OnBoundaryPixelShaderBound(ClassifyBoundaryShader("post_process.vfx_ps")),
          "First post_process.vfx_ps triggers Sync B + bypass");
    Check(st.worldTonemappedThisPresent && st.stage == RenderStage::StageE_SyncB_Tonemap &&
          !st.IsSuppressionAllowed(),
          "g_WorldTonemappedThisPresent immediately locks out further suppression");
    {
        DrawClassificationInput pp{};
        pp.boundaryKind = BoundaryShaderKind::Tonemap;
        pp.viewport = ViewportKind::MainWorld;
        pp.hasColorTarget = true;
        const auto res = ClassifyDraw(pp, st);
        Check(res.route == DrawRoute::TonemapReplaceBoundary && res.skipNativeDraw,
              "post_process.vfx_ps draw bypassed once for Sync B blit");
    }
    st.MarkSyncBComplete();
    Check(st.stage == RenderStage::StageF_OverlaysAndUi, "Entered Stage F after Sync B blit");

    // Hard exclusions even BEFORE BeforeUi (direct-to-backbuffer frames!)
    const char* uiShaders[] = {
        "legacy_sniper_scope.vfx_ps",
        "csgo_crosshair.vfx_ps",
        "csgo_flashbang_overlay.vfx_ps",
        "ui.vfx_ps",
        "panorama_tex_quad.vfx_ps",
    };
    for (const char* shaderName : uiShaders) {
        const BoundaryShaderKind k = ClassifyBoundaryShader(shaderName);
        Check(IsHardUiOrOverlayBoundary(k), "Overlay/UI boundary shader classified");
        Check(!st.OnBoundaryPixelShaderBound(k), "Overlay/UI never triggers Sync B");
        DrawClassificationInput ui{};
        ui.abi = litAbi;
        ui.boundaryKind = k;
        ui.viewport = ViewportKind::MainWorld;
        ui.hasColorTarget = true;
        const auto res = ClassifyDraw(ui, st);
        Check(res.route == DrawRoute::Passthrough && !res.suppressLightingInputs && !res.skipNativeDraw,
              "Hard exclusion guarantees UI/Scope/Crosshair/Flashbang/Panorama untouched");
    }

    st.OnBeforeUi();
    Check(st.beforeUiFiredThisPresent && !st.IsSuppressionAllowed(),
          "g_BeforeUiFiredThisPresent locks out suppression");

    // Next frame cleanly resets all latches
    st.BeginPresent(true, false);
    Check(!st.worldTonemappedThisPresent && !st.beforeUiFiredThisPresent &&
          st.stage == RenderStage::StageA_DepthPrepass && !st.reversedDepth,
          "BeginPresent resets all latches and updates depth polarity cleanly");
}

void TestFakeVsPhysicalEmissives() {
    Check(IsFakeBakedEmissiveMaterial("materials/de_inferno/church_glass_stained_01.vmat"),
          "Stained glass classified as fake baked emissive");
    Check(IsFakeBakedEmissiveMaterial("materials/props/building_WINDOW_GLOW_day.vmat"),
          "Case-insensitive window glow classified as fake baked emissive");
    Check(!IsFakeBakedEmissiveMaterial("materials/models/weapons/optics/eotech_reticle.vmat"),
          "Weapon optic reticle preserved as physical emissive");
    Check(!IsFakeBakedEmissiveMaterial("materials/props/neon_sign_bar.vmat"),
          "Neon sign preserved as physical emissive");
    Check(!IsFakeBakedEmissiveMaterial("materials/weapons/c4_bomb_led.vmat"),
          "Bomb LED preserved as physical emissive");
}

void TestPostProcessCompressedHdrDxbc() {
    // Construct the exact 5-instruction post_process.vfx_ps D_COLORBUFFER_TONEMAPSPACE decode:
    //   max r1.w, r0.x, r0.y
    //   max r1.w, r0.z, r1.w
    //   add r1.w, -r1.w, l(1.0)
    //   rcp r1.w, r1.w
    //   mul r0.xyz, r0.xyzx, r1.wwww
    constexpr uint32_t kDstW = 0x00100082u;      // r?.w mask (comp=3, mask=8)
    constexpr uint32_t kSelX = 0x0010000Au;      // r?.x
    constexpr uint32_t kSelY = 0x0010001Au;      // r?.y
    constexpr uint32_t kSelZ = 0x0010002Au;      // r?.z
    constexpr uint32_t kSelW = 0x0010003Au;      // r?.w
    constexpr uint32_t kSwzW = 0x00100FF6u;      // r?.wwww
    constexpr uint32_t kRegRgb = 0u;
    constexpr uint32_t kRegTmp = 1u;

    std::vector<uint32_t> body = {
        // max r1.w, r0.x, r0.y (7 words)
        0x07000034u, kDstW, kRegTmp, kSelX, kRegRgb, kSelY, kRegRgb,
        // max r1.w, r0.z, r1.w (7 words)
        0x07000034u, kDstW, kRegTmp, kSelZ, kRegRgb, kSelW, kRegTmp,
        // add r1.w, -r1.w, l(1.0) (8 words)
        0x08000000u, kDstW, kRegTmp, (kSelW | 0x80000000u), 0x41u, kRegTmp, 0x00004001u, 0x3F800000u,
        // rcp r1.w, r1.w (5 words)
        0x05000081u, kDstW, kRegTmp, kSelW, kRegTmp,
        // mul r0.xyz, r0.xyzx, r1.wwww (7 words)
        0x07000038u, 0x00100072u, kRegRgb, 0x00100246u, kRegRgb, kSwzW, kRegTmp,
    };

    const auto dxbc = BuildSyntheticDxbc(body);
    SuppressionAbiInfo info{};
    Check(AnalyzePixelShaderAbi(dxbc.data(), dxbc.size(), &info),
          "post_process.vfx_ps DXBC parses cleanly");
    Check((info.flags & kAbiCompressedHdr) != 0u,
          "Exact post_process D_COLORBUFFER_TONEMAPSPACE decode sets kAbiCompressedHdr");

    // Plain linear post_process without decode sequence leaves kAbiCompressedHdr clear
    const auto plainDxbc = BuildSyntheticDxbc({0x0100003Eu}); // ret
    SuppressionAbiInfo plainInfo{};
    Check(AnalyzePixelShaderAbi(plainDxbc.data(), plainDxbc.size(), &plainInfo),
          "Plain post_process DXBC parses cleanly");
    Check((plainInfo.flags & kAbiCompressedHdr) == 0u,
          "Plain post_process leaves kAbiCompressedHdr unset");
}

void TestSelectiveSuppressionConfigsAndPatches() {
    // 1. Off config
    const RtSuppressionConfig offCfg = RtSuppressionConfigFromFeatures(RT_FEAT_NONE, false, false);
    Check(!offCfg.enabled && !offCfg.AnyLightingSuppression() &&
          offCfg.Cb3ProfileMask() == 0u && offCfg.Cb4ProfileMask() == 0u,
          "RT_FEAT_NONE produces disabled suppression config");

    // 2. Eevee ("Raster + GI") config — ONLY suppressGi == true, replaceTonemap == false!
    const RtSuppressionConfig eevee =
        RtSuppressionConfigFromFeatures(RT_FEAT_EEVEE_DEFAULT, /*volActive=*/false, /*replaceTonemap=*/false);
    Check(eevee.enabled && eevee.suppressGi && !eevee.suppressSun && !eevee.suppressLocalLights &&
          !eevee.suppressSpec && !eevee.captureGlass && !eevee.suppressFog && !eevee.suppressSky &&
          !eevee.replaceTonemap,
          "Eevee config suppresses GI/SSAO ONLY and preserves native direct, spec, glass, fog, sky, tonemap");
    Check(eevee.Cb3ProfileMask() == 4u && eevee.Cb4ProfileMask() == 1u,
          "Eevee profile masks isolate GI cb3 bit (4) and SSAO cb4 bit (1)");

    // 3. Doorway-shadow invariant on cb3 in Eevee: ONLY cb3[7..9] & cb3[18] are patched!
    const uint32_t winBytes = 1990u * 16u;
    std::vector<float> buf(winBytes / 4u, 777.0f);
    const auto eeveeCb3 = BuildSelectiveCb3Patches(winBytes, eevee, /*writeNeutralProbeTransform=*/true);
    for (const auto& p : eeveeCb3) {
        std::memcpy(reinterpret_cast<uint8_t*>(buf.data()) + p.offsetBytes, p.values, p.sizeBytes);
    }
    Check(Near(buf[7 * 4 + 0], 0.0f) && Near(buf[8 * 4 + 1], 0.0f) &&
          Near(buf[9 * 4 + 2], 0.0f) && Near(buf[18 * 4 + 0], 0.0f),
          "Eevee cb3 zeroes ambient fill cb3[7..9] and flat ambient floor cb3[18]");
    // Doorway-shadow & native direct rows MUST stay 100% untouched!
    Check(Near(buf[0 * 4 + 0], 777.0f) && Near(buf[6 * 4 + 0], 777.0f) &&
          Near(buf[19 * 4 + 2], 777.0f) && Near(buf[20 * 4 + 0], 777.0f) &&
          Near(buf[21 * 4 + 0], 777.0f) && Near(buf[24 * 4 + 1], 777.0f) &&
          Near(buf[33 * 4 + 3], 777.0f) && Near(buf[1177 * 4 + 0], 777.0f) &&
          Near(buf[1945 * 4 + 2], 777.0f) && Near(buf[1946 * 4 + 0], 777.0f) &&
          Near(buf[1953 * 4 + 0], 777.0f),
          "Eevee cb3 preserves native sun, clustered lights, cubemaps, AND doorway probe count/bounds (cb3[21], cb3[1177..1182])");

    // 4. cb4 SSAO-vs-Fog split (#427 #2: cb4[0].z is cubemap fog toggle, cb4[1].x is SSAO!)
    const auto ssaoOnly = BuildSelectiveCb4Patches(48u * 16u, true, false);
    Check(ssaoOnly.size() == 1u && ssaoOnly[0].offsetBytes == 1u * 16u + 0u,
          "Eevee cb4 patches zero SSAO (cb4[1].x) ONLY while leaving cubemap fog toggle cb4[0].z untouched");

    const auto fogOnly = BuildSelectiveCb4Patches(48u * 16u, false, true);
    Check(fogOnly.size() == 3u &&
          fogOnly[0].offsetBytes == 0u * 16u + 8u &&
          fogOnly[1].offsetBytes == 25u * 16u + 12u &&
          fogOnly[2].offsetBytes == 33u * 16u + 12u,
          "Fog-only cb4 patches zero cubemap fog toggle cb4[0].z + cb4[25].w & cb4[33].w ONLY");

    // 5. Layer 0 sun-preservation policy (LightFx_SetSceneLightsEnabled(false) zeroes sun too!)
    {
        const Layer0TakeoverPolicy offPol = ComputeLayer0TakeoverPolicy(offCfg);
        Check(!offPol.suppressEnvSun && !offPol.disableAllSceneLights && !offPol.disableBakedShadows &&
              !offPol.disableDynamicShadows && !offPol.hideSunDisc && !offPol.suppressFogEntities,
              "Disabled config leaves all Layer 0 switches off");

        const Layer0TakeoverPolicy eeveePol = ComputeLayer0TakeoverPolicy(eevee);
        Check(!eeveePol.suppressEnvSun && !eeveePol.disableAllSceneLights && !eeveePol.disableBakedShadows &&
              !eeveePol.disableDynamicShadows && !eeveePol.hideSunDisc && !eeveePol.hideClouds &&
              !eeveePol.suppressFogEntities && !eeveePol.suppressFakeEmissives && eeveePol.suppressFrost,
              "Eevee Layer 0 keeps CS2 sun, shadows, scene lights, sky, clouds, and fog enabled");

        // Ablation / Hybrid case: RT Local Lights ON, RT Direct Sun OFF (0xFE) -> MUST NOT kill CS2 sun!
        const RtSuppressionConfig noSunOnly =
            RtSuppressionConfigFromFeatures(RT_FEAT_FULL_MASK & ~RT_FEAT_DIRECT_SUN, false, true);
        const Layer0TakeoverPolicy noSunPol = ComputeLayer0TakeoverPolicy(noSunOnly);
        Check(!noSunPol.suppressEnvSun && !noSunPol.disableDynamicShadows &&
              !noSunPol.disableBakedShadows && !noSunPol.disableAllSceneLights &&
              noSunPol.suppressFakeEmissives && noSunPol.hideSunDisc,
              "(!suppressSun && suppressLocalLights) preserves LightFx scene lights & baked sun shadows so CS2 sun stays lit");

        const Layer0TakeoverPolicy fullPol = ComputeLayer0TakeoverPolicy(MakeFullSuppressionConfig(true));
        Check(fullPol.suppressEnvSun && fullPol.disableDynamicShadows && fullPol.disableBakedShadows &&
              fullPol.disableAllSceneLights && fullPol.hideSunDisc && fullPol.hideClouds &&
              fullPol.suppressFogEntities && fullPol.suppressFakeEmissives && fullPol.suppressFrost,
              "Full RT Layer 0 suppresses sun, shadows, all scene lights, sky, clouds, fog, and fake emissives");
    }

    // 6. t12 cubemap fog vs reflection cubemap split
    {
        SuppressionAbiInfo fogCubeAbi{};
        fogCubeAbi.flags = kAbiValidProgram | kAbiCb3Lighting | kAbiFogRead;
        fogCubeAbi.cubeSlots.Set(12u); // CS2 cubemap fog on t12
        fogCubeAbi.cubeSlots.Set(14u); // non-fog reflection cube on t14

        const RtSuppressionConfig hybridNoFog =
            RtSuppressionConfigFromFeatures(RT_FEAT_HYBRID_DEFAULT & ~RT_FEAT_DIRECT_SHADOWS, /*volActive=*/false, true);
        Check(IsCubemapFogSlot(12u, fogCubeAbi) && !IsCubemapFogSlot(14u, fogCubeAbi),
              "IsCubemapFogSlot identifies t12 when kAbiFogRead is set");
        Check(!ShouldNeutralizeCubeSlot(12u, fogCubeAbi, hybridNoFog) &&
              ShouldNeutralizeCubeSlot(14u, fogCubeAbi, hybridNoFog),
              "Hybrid with CS2's own sun (suppressSpec=1, suppressFog=0) preserves t12 cubemap fog while neutralizing reflection cubes");

        // Full RT owns the sun, so CS2's fog (coloured by its own sky) goes even with RT fog off.
        const RtSuppressionConfig fullNoRtFog =
            RtSuppressionConfigFromFeatures(RT_FEAT_FULL_MASK, /*volActive=*/false, true);
        Check(fullNoRtFog.suppressFog && ShouldNeutralizeCubeSlot(12u, fogCubeAbi, fullNoRtFog),
              "Full RT with fog off still removes CS2 fog, which would add on top of RT lighting");

        const RtSuppressionConfig volOnly =
            RtSuppressionConfigFromFeatures(RT_FEAT_VOLUMETRICS, /*volActive=*/true, true);
        Check(ShouldNeutralizeCubeSlot(12u, fogCubeAbi, volOnly) &&
              !ShouldNeutralizeCubeSlot(14u, fogCubeAbi, volOnly),
              "Volumetrics-only (suppressSpec=0, suppressFog=1) neutralizes t12 cubemap fog while keeping reflection cubes");

        const RtSuppressionConfig fullFog = MakeFullSuppressionConfig(true);
        Check(ShouldNeutralizeCubeSlot(12u, fogCubeAbi, fullFog) &&
              ShouldNeutralizeCubeSlot(14u, fogCubeAbi, fullFog),
              "Full RT (suppressSpec=1, suppressFog=1) neutralizes both t12 fog and reflection cubes");
    }

    // 7. CbCloneCacheKey profile discrimination (live Eevee <-> Full toggle safety)
    const CbCloneCacheKey eeveeKey{0x100000u, 5u, 0u, 1990u, eevee.Cb3ProfileMask()};
    const RtSuppressionConfig fullCfg = MakeFullSuppressionConfig(true);
    const CbCloneCacheKey fullKey{0x100000u, 5u, 0u, 1990u, fullCfg.Cb3ProfileMask()};
    Check(eeveeKey != fullKey && CbCloneCacheKeyHash{}(eeveeKey) != CbCloneCacheKeyHash{}(fullKey),
          "CbCloneCacheKey separates Eevee vs Full RT profiles on identical buffer/epoch/window");
}

void TestSelectiveEeveeAndHybridRouting() {
    SuppressionAbiInfo litAbi{};
    litAbi.flags = kAbiValidProgram | kAbiCb3Lighting | kAbiSunDirection | kAbiSunRadiance | kAbiFogRead;
    litAbi.cb3Count = 1990u;
    litAbi.cb4Count = 48u;
    litAbi.hasLightSlot = true;
    litAbi.lightSlot = 22u;

    // --- 1. Eevee ("Raster + GI") Path A routing ---
    const RtSuppressionConfig eevee =
        RtSuppressionConfigFromFeatures(RT_FEAT_EEVEE_DEFAULT, /*volActive=*/false, /*replaceTonemap=*/false);
    FrameBoundaryState st{};
    st.BeginPresent(eevee, true);
    st.OnOpaqueColorDraw();

    {
        DrawClassificationInput opaque{};
        opaque.abi = litAbi;
        opaque.viewport = ViewportKind::MainWorld;
        opaque.hasColorTarget = true;
        const auto res = ClassifyDraw(opaque, st);
        Check(res.route == DrawRoute::OpaqueSuppressAndGBuffer &&
              res.suppressLightingInputs && res.suppressSsaoInputs && !res.suppressFogInputs,
              "Eevee opaque world suppresses GI/SSAO only, keeps native fog");
    }
    {
        DrawClassificationInput sky{};
        sky.boundaryKind = BoundaryShaderKind::SkyBackdrop;
        sky.viewport = ViewportKind::SkyBackdrop;
        sky.hasColorTarget = true;
        const auto res = ClassifyDraw(sky, st);
        Check(res.route == DrawRoute::Passthrough && !res.skipNativeDraw,
              "Eevee preserves native 2D CS2 skybox");
    }
    {
        // #386 / #400 #2: Distant 3D skybox geometry passes through untouched when !suppressSky
        DrawClassificationInput sky3d{};
        sky3d.abi = litAbi;
        sky3d.viewport = ViewportKind::Skybox3D;
        sky3d.hasColorTarget = true;
        const auto res = ClassifyDraw(sky3d, st);
        Check(res.route == DrawRoute::Passthrough && res.isSkybox3D &&
              !res.suppressLightingInputs && !res.suppressSsaoInputs && !res.suppressFogInputs &&
              !res.skipNativeDraw,
              "Eevee (!suppressSky) routes ViewportKind::Skybox3D to Passthrough preserving native 3D skybox lighting & haze");
    }
    {
        DrawClassificationInput addDecal{};
        addDecal.abi = litAbi;
        addDecal.shaderFamily = kFamilyDecal;
        addDecal.viewport = ViewportKind::MainWorld;
        addDecal.hasColorTarget = true;
        addDecal.isBlendEnabled = true;
        addDecal.isAdditiveBlend = true;
        const auto res = ClassifyDraw(addDecal, st);
        Check(res.route == DrawRoute::Passthrough && !res.skipNativeDraw,
              "Eevee preserves native additive decals");
    }

    Check(st.OnBeforeMaybeDrawSmoke(), "Eevee dispatches Sync A cleanly");
    st.MarkSyncAComplete();

    {
        DrawClassificationInput glass{};
        glass.abi = litAbi;
        glass.shaderFamily = kFamilyGlass;
        glass.viewport = ViewportKind::MainWorld;
        glass.hasColorTarget = true;
        glass.isBlendEnabled = true;
        Check(!IsEligibleForGlassCapture(glass, st), "Eevee disables GlassGBuffer capture");
        const auto res = ClassifyDraw(glass, st);
        Check(res.route == DrawRoute::Passthrough && !res.redirectToGlassGBuffer &&
              !res.suppressLightingInputs,
              "Eevee routes architectural glass to Passthrough (never OpaqueSuppressAndGBuffer!)");

        glass.viewport = ViewportKind::Viewmodel;
        const auto optic = ClassifyDraw(glass, st);
        Check(optic.route == DrawRoute::Passthrough, "Eevee preserves native viewmodel optic glass");
    }
    {
        DrawClassificationInput water{};
        water.shaderFamily = kFamilyWater;
        water.viewport = ViewportKind::MainWorld;
        water.hasColorTarget = true;
        const auto res = ClassifyDraw(water, st);
        Check(res.route == DrawRoute::Passthrough && !res.skipNativeDraw,
              "Eevee preserves native CS2 water");
    }
    {
        DrawClassificationInput smoke{};
        smoke.abi.flags = kAbiValidProgram | kAbiCb3Lighting | kAbiSmokeShader;
        smoke.abi.cb3Count = 1990u;
        smoke.viewport = ViewportKind::MainWorld;
        smoke.hasColorTarget = true;
        smoke.isBlendEnabled = true;
        const auto res = ClassifyDraw(smoke, st);
        Check(res.route == DrawRoute::Passthrough && !res.suppressLightingInputs,
              "Eevee preserves native CS2 smoke lighting");
    }
    {
        DrawClassificationInput haze{};
        haze.shaderFamily = kFamilyUnlitGeneric;
        haze.viewport = ViewportKind::MainWorld;
        haze.hasColorTarget = true;
        haze.isBlendEnabled = true;
        const auto res = ClassifyDraw(haze, st);
        Check(res.route == DrawRoute::Passthrough && !res.skipNativeDraw,
              "Eevee preserves native map haze cards when fog is not suppressed");
    }

    // Critical Eevee Path A tonemap check: OnBoundaryPixelShaderBound STILL triggers once
    // (to run InjectEeveeGi -> bind t0), while ClassifyDraw keeps skipNativeDraw == false!
    Check(st.OnBoundaryPixelShaderBound(BoundaryShaderKind::Tonemap),
          "Eevee first post_process.vfx_ps still triggers OnTonemapIntercept for InjectEeveeGi");
    {
        DrawClassificationInput pp{};
        pp.boundaryKind = BoundaryShaderKind::Tonemap;
        pp.viewport = ViewportKind::MainWorld;
        pp.hasColorTarget = true;
        const auto res = ClassifyDraw(pp, st);
        Check(res.route == DrawRoute::TonemapReplaceBoundary && !res.skipNativeDraw,
              "Eevee Path A (replaceTonemap=false) lets CS2 execute real native post_process.vfx_ps");
    }

    // --- 2. Hybrid RT (Sun + Lamps + GI + Reflections + Sky + Post, NO Glass / NO Vol) ---
    const RtSuppressionConfig hybrid =
        RtSuppressionConfigFromFeatures(RT_FEAT_HYBRID_DEFAULT, /*volActive=*/false, /*replaceTonemap=*/true);
    Check(hybrid.suppressSun && hybrid.suppressLocalLights,
          "Hybrid traces the sun and lamps itself, because its sky and bounced light replace the map's");
    st.BeginPresent(hybrid, true);
    st.OnOpaqueColorDraw();
    st.OnBeforeMaybeDrawSmoke();
    st.MarkSyncAComplete();
    {
        DrawClassificationInput sky{};
        sky.boundaryKind = BoundaryShaderKind::SkyBackdrop;
        sky.viewport = ViewportKind::SkyBackdrop;
        sky.hasColorTarget = true;
        Check(ClassifyDraw(sky, st).route == DrawRoute::SkipNativeSky,
              "Hybrid with RT_FEAT_SKY_REPLACEMENT skips native sky");

        DrawClassificationInput sky3d{};
        sky3d.abi = litAbi;
        sky3d.viewport = ViewportKind::Skybox3D;
        sky3d.hasColorTarget = true;
        const auto sky3dRes = ClassifyDraw(sky3d, st);
        Check(sky3dRes.route == DrawRoute::OpaqueSuppressAndGBuffer && sky3dRes.isSkybox3D &&
              sky3dRes.suppressLightingInputs,
              "Hybrid with RT_FEAT_SKY_REPLACEMENT routes ViewportKind::Skybox3D to OpaqueSuppressAndGBuffer for live-HDRI 3D skybox relighting");

        // Hybrid WITHOUT RT_FEAT_SKY_REPLACEMENT preserves 3D skybox natively
        FrameBoundaryState stNativeSky{};
        stNativeSky.BeginPresent(
            RtSuppressionConfigFromFeatures(RT_FEAT_HYBRID_DEFAULT & ~RT_FEAT_SKY_REPLACEMENT, false, true), true);
        stNativeSky.OnOpaqueColorDraw();
        const auto sky3dNative = ClassifyDraw(sky3d, stNativeSky);
        Check(sky3dNative.route == DrawRoute::Passthrough && sky3dNative.isSkybox3D &&
              !sky3dNative.suppressLightingInputs,
              "Hybrid without RT_FEAT_SKY_REPLACEMENT routes ViewportKind::Skybox3D to Passthrough");

        DrawClassificationInput water{};
        water.shaderFamily = kFamilyWater;
        water.viewport = ViewportKind::MainWorld;
        water.hasColorTarget = true;
        Check(ClassifyDraw(water, st).route == DrawRoute::WaterCaptureMask,
              "Hybrid with RT_FEAT_REFLECTIONS suppresses native water");

        DrawClassificationInput glass{};
        glass.abi = litAbi;
        glass.shaderFamily = kFamilyGlass;
        glass.viewport = ViewportKind::MainWorld;
        glass.hasColorTarget = true;
        glass.isBlendEnabled = true;
        Check(ClassifyDraw(glass, st).route == DrawRoute::Passthrough,
              "Hybrid without RT_FEAT_GLASS preserves native CS2 glass");

        DrawClassificationInput fence{};
        fence.abi = litAbi;
        fence.viewport = ViewportKind::MainWorld;
        fence.hasColorTarget = true;
        fence.isBlendEnabled = true;
        const auto lateFence = ClassifyDraw(fence, st);
        Check(lateFence.route == DrawRoute::Passthrough && !lateFence.suppressLightingInputs,
              "a blended lit surface drawn after the rays have run keeps CS2's own light");
    }
    Check(st.OnBoundaryPixelShaderBound(BoundaryShaderKind::Tonemap),
          "Hybrid with RT_FEAT_RT_POSTPROCESS triggers Sync B");
    {
        DrawClassificationInput pp{};
        pp.boundaryKind = BoundaryShaderKind::Tonemap;
        pp.viewport = ViewportKind::MainWorld;
        pp.hasColorTarget = true;
        Check(ClassifyDraw(pp, st).skipNativeDraw,
              "Hybrid with replaceTonemap=true skips native post_process.vfx_ps");
    }
}

} // namespace

int main() {
    TestResourceMask128();
    TestDxbcAbiScanner();
    TestCbMutationAndSubRangePatching();
    TestGlassDepthPolarityAndExclusions();
    TestStageStateMachineAndRouting();
    TestFakeVsPhysicalEmissives();
    TestPostProcessCompressedHdrDxbc();
    TestSelectiveSuppressionConfigsAndPatches();
    TestSelectiveEeveeAndHybridRouting();

    std::cout << "[PASS] rt-suppression-math-tests (" << g_checksRun << " checks passed)\n";
    return 0;
}
