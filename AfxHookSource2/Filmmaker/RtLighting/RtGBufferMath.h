#pragma once
#ifndef AFX_RT_GBUFFER_MATH_H
#define AFX_RT_GBUFFER_MATH_H

// ============================================================================
// Pure C++17 Math & Single-Variant SM5.0 DXBC MRT Rewriter for SourceMVM's
// Replacement Lighting G-Buffer (Filmmaker::RtLighting).
//
// Implements #32 / #44 against locked RtLightingAbi.h:
//   - 16-bit snorm8x2 octahedral geometric normal N_g packing in o4[31:16]
//   - Exact (DiffuseColor, SpecularF0) -> (BaseColor, Metallic) quadratic solver
//     (zero div-by-zero on metals, handles dark dielectrics B < F0_diel,
//      and respects csgo_weapon F0_diel = 0.02 vs standard 0.04)
//   - Reversible CS2 HDR uncompression (D_COLORBUFFER_TONEMAPSPACE inverse)
//   - Forward-Z / Reverse-Z depth linearization & polarity-aware comparisons
//   - Stable cross-frame dynamic draw matching (no fragile DrawOrdinal)
//   - 1-variant NativeGBufferProgram SM5.0 DXBC rewriter:
//       * Snapshots shading normal N, Roughness r, DiffuseColor, Material AO,
//         and SpecularF0 (+ optional Metallic) at verified ABI anchor sites
//       * In-place lighting stubbing (immediate break in clustered lamp loop,
//         zeroed lightmap/probe/cubemap samples & sun radiance, stripped fog)
//         -- NO early ret, preserving 100% of discard, SV_Coverage (oMask),
//            and tail IllumColor addition into o0.rgb
//       * Computes per-primitive N_g via deriv_rtx_fine/deriv_rty_fine on
//         TEXCOORD0 worldPos (strictly .xyz-only swizzles for NVIDIA safety)
//         and packs it into o4[31:16] via bfi alongside cb{metaCbSlot}[0].x
//       * Rewrites BOTH OSGN (SV_Target0..4, o4 = UINT32) and SHEX, then
//         re-signs with retail MD5 (DxbcHash::ComputeHashRetail)
// ============================================================================

#include "RtLightingAbi.h"
#include "../Environment/EnvironmentDxbcHash.h"
#include "../Environment/EnvironmentNativeMaterialMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace Filmmaker::RtLighting {

// A zero weapon handle can occur during normal observer playback. Pair those
// frames only with each other, and only with two valid poses and a matching mesh.
inline bool RtSameViewmodelPoseStream(uint64_t previousWeapon, uint64_t weapon,
                                      bool hasFrame, bool hasPreviousPose, bool hasPose) noexcept {
    return hasFrame && hasPreviousPose && hasPose && previousWeapon == weapon;
}

inline bool RtStationaryProjection(const RtLightingFrameParams& f) noexcept {
    return f.jitterAndShutter.x == f.jitterAndShutter.z && f.jitterAndShutter.y == f.jitterAndShutter.w &&
        std::memcmp(&f.viewProj, &f.prevViewProj, sizeof(f.viewProj)) == 0;
}

// Raw ray intensities follow static geometry through camera motion. Only the
// final, same-pixel color blend needs an exactly stationary projection.
struct RtDlssHistoryPolicy {
    bool reprojectRays;
    bool blendStillColor;
};

inline RtDlssHistoryPolicy RtDlssHistoryForFrame(const RtLightingFrameParams& frame,
                                                 bool valid, uint32_t lastFrame,
                                                 uint32_t newFrame, bool reset) noexcept {
    const bool continuous = valid && lastFrame + 1u == newFrame && !reset && frame.modeAndFlags.z == 0u;
    return {continuous, continuous && RtStationaryProjection(frame)};
}

// CS2 uses column vectors. NGX takes row vectors. Recover the full projection
// from the captured VP, including zoom, off-center frusta and reversed depth.
inline bool RtCapturedViewToClip(const RtLightingFrameParams& frame, const RtFloat4x4& worldToView,
                                  RtFloat4x4& viewToClip) noexcept {
    RtFloat4x4 p{};
    const auto& eye = frame.cameraPosAndTime;
    for (int row = 0; row < 4; ++row) {
        const double x = row == 3 ? eye.x : worldToView.m[0][row];
        const double y = row == 3 ? eye.y : worldToView.m[1][row];
        const double z = row == 3 ? eye.z : worldToView.m[2][row];
        for (int col = 0; col < 4; ++col) {
            const auto& vp = frame.viewProj.m[col];
            p.m[row][col] = float(x * vp[0] + y * vp[1] + z * vp[2] + (row == 3 ? vp[3] : 0.0));
            if (!std::isfinite(p.m[row][col])) return false;
        }
    }
    if (p.m[0][0] <= 0.0f || p.m[1][1] <= 0.0f ||
        std::fabs(p.m[2][3] - 1.0f) > 0.001f || std::fabs(p.m[3][3]) > 0.01f ||
        std::fabs(p.m[0][3]) > 0.001f || std::fabs(p.m[1][3]) > 0.001f ||
        std::fabs(p.m[3][2]) < 1e-6f) return false;
    // Avoid reintroducing residual translation from a distant world origin.
    p.m[0][3] = p.m[1][3] = p.m[3][3] = 0.0f;
    p.m[2][3] = 1.0f;
    p.m[3][0] = p.m[3][1] = 0.0f;
    viewToClip = p;
    return true;
}

inline constexpr uint32_t kGBufferPatcherVersion = 8u;
inline constexpr float    kClothRoughness        = 0.85f; // GGX roughness that looks like woven cloth
inline constexpr uint32_t kGBufferCacheMagic     = 0x474D564Du; // "MVMG"

// ----------------------------------------------------------------------------
// 16-Bit snorm8x2 Octahedral Geometric Normal Packing (o4[31:16])
// Distinct names (*Bits) avoid any overload clash with RtMaterialOverride.h.
// ----------------------------------------------------------------------------

inline uint16_t RtPackOctNormal8x2Bits(float nx, float ny, float nz) {
    const float lenSq = nx * nx + ny * ny + nz * nz;
    if (!std::isfinite(lenSq) || lenSq < 1e-12f) {
        nx = 0.0f; ny = 0.0f; nz = 1.0f;
    } else {
        const float invLen = 1.0f / std::sqrt(lenSq);
        nx *= invLen; ny *= invLen; nz *= invLen;
    }
    const float l1 = std::fabs(nx) + std::fabs(ny) + std::fabs(nz);
    const float invL1 = l1 > 1e-12f ? (1.0f / l1) : 1.0f;
    float ox = nx * invL1;
    float oy = ny * invL1;
    if (nz < 0.0f) {
        const float tx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        const float ty = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
        ox = tx;
        oy = ty;
    }
    const int32_t qx = std::clamp(int32_t(std::lround(ox * 127.0f)), -127, 127);
    const int32_t qy = std::clamp(int32_t(std::lround(oy * 127.0f)), -127, 127);
    const uint32_t ux = static_cast<uint8_t>(static_cast<int8_t>(qx));
    const uint32_t uy = static_cast<uint8_t>(static_cast<int8_t>(qy));
    return static_cast<uint16_t>(ux | (uy << 8u));
}

inline RtFloat3 RtUnpackOctNormal8x2Bits(uint16_t packed) {
    const int8_t ix = static_cast<int8_t>(packed & 0xFFu);
    const int8_t iy = static_cast<int8_t>((packed >> 8u) & 0xFFu);
    float ox = (std::max)(-1.0f, float(ix) * (1.0f / 127.0f));
    float oy = (std::max)(-1.0f, float(iy) * (1.0f / 127.0f));
    float oz = 1.0f - std::fabs(ox) - std::fabs(oy);
    if (oz < 0.0f) {
        const float tx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
        const float ty = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
        ox = tx;
        oy = ty;
    }
    const float lenSq = ox * ox + oy * oy + oz * oz;
    if (!std::isfinite(lenSq) || lenSq < 1e-12f) return {0.0f, 0.0f, 1.0f};
    const float invLen = 1.0f / std::sqrt(lenSq);
    return {ox * invLen, oy * invLen, oz * invLen};
}

inline uint32_t RtPackGBufferMetaLow16(uint32_t matClass, uint32_t gbufFlags) {
    return (matClass & RT_GBUF_CLASS_MASK) | (gbufFlags & 0xFFF0u);
}

inline uint32_t RtPackGBufferMeta(uint32_t matClass, uint32_t gbufFlags, float ngx, float ngy, float ngz) {
    const uint32_t lo = RtPackGBufferMetaLow16(matClass, gbufFlags);
    const uint32_t hi = RtPackOctNormal8x2Bits(ngx, ngy, ngz);
    return lo | (hi << 16u);
}

inline uint32_t RtGBufferMatClass(uint32_t o4) { return o4 & RT_GBUF_CLASS_MASK; }
inline uint32_t RtGBufferFlags(uint32_t o4) { return o4 & 0xFFF0u; }
inline RtFloat3 RtGBufferGeoNormal(uint32_t o4) {
    return RtUnpackOctNormal8x2Bits(static_cast<uint16_t>((o4 >> 16u) & 0xFFFFu));
}

// ----------------------------------------------------------------------------
// Exact (DiffuseColor, SpecularF0) -> (BaseColor, Metallic) Solver (#44 Sec. 2)
// ----------------------------------------------------------------------------
// Given:
//   D = BaseColor * (1 - M)
//   F = F0_diel * (1 - M) + BaseColor * M
// Setting u = 1 - M in [0, 1] and eliminating BaseColor yields:
//   F0_diel * u^2 - (F + D) * u + D = 0
// Whenever max3(F) > F0_diel, max3(BaseColor) > F0_diel is guaranteed, so the
// smaller (Citardauq) root u = 2*d / ((f + d) + sqrt((f + d)^2 - 4*f0*d)) is
// uniquely and unconditionally equal to 1 - M with zero division by zero.
struct RecoveredBaseColorMetallic {
    RtFloat3 baseColor{0.0f, 0.0f, 0.0f};
    float    metallic = 0.0f;
};

inline RecoveredBaseColorMetallic RecoverBaseColorAndMetallic(
    RtFloat3 diffuseColor,
    RtFloat3 specularF0,
    bool weaponF0_02,
    float directMetallic = -1.0f)
{
    auto clean = [](float v) -> float {
        return std::isfinite(v) ? (std::max)(0.0f, v) : 0.0f;
    };
    const RtFloat3 D{clean(diffuseColor.x), clean(diffuseColor.y), clean(diffuseColor.z)};
    const RtFloat3 F{clean(specularF0.x),   clean(specularF0.y),   clean(specularF0.z)};
    const float f0 = weaponF0_02 ? 0.02f : 0.04f;

    float M = 0.0f;
    float u = 1.0f;
    if (std::isfinite(directMetallic) && directMetallic >= 0.0f) {
        M = std::clamp(directMetallic, 0.0f, 1.0f);
        u = 1.0f - M;
    } else {
        const float d = (std::max)({D.x, D.y, D.z});
        const float f = (std::max)({F.x, F.y, F.z});
        if (d < 1e-4f) {
            // Pure metal (D == 0, F == BaseColor) or pitch black (D == 0, F == 0).
            M = (f > 1e-5f) ? 1.0f : 0.0f;
            u = 1.0f - M;
        } else if (f <= f0 + 0.002f) {
            // Dielectric (including dark charcoal/asphalt where BaseColor < F0_diel).
            M = 0.0f;
            u = 1.0f;
        } else {
            const float sum = f + d;
            const float disc = (std::max)(0.0f, sum * sum - 4.0f * f0 * d);
            const float denom = sum + std::sqrt(disc);
            u = denom > 1e-8f ? std::clamp((2.0f * d) / denom, 0.0f, 1.0f) : 0.0f;
            M = 1.0f - u;
        }
    }

    RecoveredBaseColorMetallic out;
    out.metallic = M;
    if (M <= 1e-4f) {
        out.baseColor = {
            std::clamp(D.x, 0.0f, 1.0f),
            std::clamp(D.y, 0.0f, 1.0f),
            std::clamp(D.z, 0.0f, 1.0f)
        };
    } else if (M >= 1.0f - 1e-4f) {
        out.baseColor = {
            std::clamp(F.x, 0.0f, 1.0f),
            std::clamp(F.y, 0.0f, 1.0f),
            std::clamp(F.z, 0.0f, 1.0f)
        };
    } else {
        const float offset = f0 * u;
        out.baseColor = {
            std::clamp(D.x + F.x - offset, 0.0f, 1.0f),
            std::clamp(D.y + F.y - offset, 0.0f, 1.0f),
            std::clamp(D.z + F.z - offset, 0.0f, 1.0f)
        };
    }
    return out;
}

// ----------------------------------------------------------------------------
// Reversible CS2 HDR Compression / Uncompression (EnvironmentNativePostMath.h)
// ----------------------------------------------------------------------------

inline RtFloat3 CompressNativeHdr(RtFloat3 linearRgb) {
    const float r = std::isfinite(linearRgb.x) ? (std::max)(0.0f, linearRgb.x) : 0.0f;
    const float g = std::isfinite(linearRgb.y) ? (std::max)(0.0f, linearRgb.y) : 0.0f;
    const float b = std::isfinite(linearRgb.z) ? (std::max)(0.0f, linearRgb.z) : 0.0f;
    const float peak = (std::max)({r, g, b});
    if (peak <= 0.0f) return {0.0f, 0.0f, 0.0f};
    const float scale = (std::min)(1.0f / (1.0f + peak), 0.99951171875f / peak);
    return {r * scale, g * scale, b * scale};
}

inline RtFloat3 UncompressNativeHdr(RtFloat3 encodedRgb, bool compressedHdr) {
    const float r = std::isfinite(encodedRgb.x) ? (std::max)(0.0f, encodedRgb.x) : 0.0f;
    const float g = std::isfinite(encodedRgb.y) ? (std::max)(0.0f, encodedRgb.y) : 0.0f;
    const float b = std::isfinite(encodedRgb.z) ? (std::max)(0.0f, encodedRgb.z) : 0.0f;
    if (!compressedHdr) return {r, g, b};
    const float peak = (std::min)((std::max)({r, g, b}), 0.99951171875f);
    const float inv = 1.0f / (std::max)(1.0f - peak, 1e-4f);
    return {r * inv, g * inv, b * inv};
}

// ----------------------------------------------------------------------------
// Depth Polarity, Viewport Classification & Cross-Frame Dynamic Draw Matching
// ----------------------------------------------------------------------------

// CS2 hardware viewmodel viewport is always [0, 0.1] (EnvironmentViewmodel.cpp:52).
// World depth sits in [minDepth, minDepth + span] (e.g. [0, 0.95] fwd or [0.05, 1.0] rev).
inline bool IsSkyDepth(float rawDepth, bool reversedDepth, float minDepth = 0.0f, float span = 1.0f) {
    const float effSpan = (std::max)(span, 1e-12f);
    const float normD = (rawDepth - minDepth) / effSpan;
    return reversedDepth ? (rawDepth < 1e-7f || normD < 1e-7f) : (rawDepth > 0.999999f || normD > 0.999999f);
}

inline bool IsViewmodelViewport(float minDepth, float maxDepth, bool /*reversedDepth*/ = false) {
    return std::fabs(minDepth) < 1e-4f && std::fabs(maxDepth - 0.1f) < 1e-3f;
}

// The viewmodel's clip-to-world matrix comes back from the GPU one to three frames after the frame that
// drew it. Kept in the camera's own axes and turned back into world axes with the camera of the frame
// being lit, it stays right while the camera turns. Both directions measure from the eye; the shaders
// add the camera position themselves.
struct RtCameraBasis {
    RtFloat3 right, up, forward;
};

// clipToWorld of the frame `at` -> clipToView (x right, y up, z forward).
inline bool RtViewmodelViewFromClip(const RtFloat4x4& clipToWorld, const RtCameraBasis& at, RtFloat4x4& viewFromClip) {
    const float eyeW = clipToWorld.m[3][2];
    if (std::fabs(eyeW) <= 1e-8f) return false;
    const float eye[3] = {clipToWorld.m[0][2] / eyeW, clipToWorld.m[1][2] / eyeW, clipToWorld.m[2][2] / eyeW};
    const RtFloat3 axes[3] = {at.right, at.up, at.forward};
    for (int c = 0; c < 4; ++c) {
        const float w = clipToWorld.m[3][c];
        const float x = clipToWorld.m[0][c] - eye[0] * w;
        const float y = clipToWorld.m[1][c] - eye[1] * w;
        const float z = clipToWorld.m[2][c] - eye[2] * w;
        for (int row = 0; row < 3; ++row)
            viewFromClip.m[row][c] = axes[row].x * x + axes[row].y * y + axes[row].z * z;
        viewFromClip.m[3][c] = w;
    }
    return true;
}

// clipToView -> eye-relative clipToWorld for the camera `now`.
inline RtFloat4x4 RtViewmodelClipToWorld(const RtFloat4x4& viewFromClip, const RtCameraBasis& now) {
    RtFloat4x4 out = viewFromClip;
    for (int c = 0; c < 4; ++c) {
        const float x = viewFromClip.m[0][c], y = viewFromClip.m[1][c], z = viewFromClip.m[2][c];
        out.m[0][c] = now.right.x * x + now.up.x * y + now.forward.x * z;
        out.m[1][c] = now.right.y * x + now.up.y * y + now.forward.y * z;
        out.m[2][c] = now.right.z * x + now.up.z * y + now.forward.z * z;
    }
    return out;
}

// Where the held weapon is in the camera's own axes (x right, y up, z forward) from the eye.
struct RtWeaponPose {
    float axes[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}; // [view axis][bone axis]
    float pos[3] = {};
};

// A world-space bone (position from the eye, unit quaternion x y z w) seen from the camera `at`.
inline RtWeaponPose RtWeaponPoseInView(const RtFloat3& fromEye, const float quat[4], const RtCameraBasis& at) {
    const float x = quat[0], y = quat[1], z = quat[2], w = quat[3];
    const float world[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
        {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
        {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)},
    };
    const RtFloat3 view[3] = {at.right, at.up, at.forward};
    RtWeaponPose out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            out.axes[r][c] = view[r].x * world[0][c] + view[r].y * world[1][c] + view[r].z * world[2][c];
        out.pos[r] = view[r].x * fromEye.x + view[r].y * fromEye.y + view[r].z * fromEye.z;
    }
    return out;
}

// Carries last frame's clipToView along with the weapon, from its pose then to its pose now. Its inverse
// then takes a point on the weapon as it is now to where that point was on screen last frame, which gives
// recoil, bob and sway their motion. Returns false and changes nothing when the pose jumped, as it does
// when another weapon comes up.
inline bool RtCarryWithWeapon(RtFloat4x4& prevViewFromClip, const RtWeaponPose& prev, const RtWeaponPose& now) {
    float turn[3][3], shift[3], trace = 0.0f, dist2 = 0.0f;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            turn[r][c] = now.axes[r][0] * prev.axes[c][0] + now.axes[r][1] * prev.axes[c][1] +
                         now.axes[r][2] * prev.axes[c][2];
        trace += turn[r][r];
        const float moved = now.pos[r] - prev.pos[r];
        dist2 += moved * moved;
    }
    // 1 + 2 cos(30 degrees), and 8 units.
    if (!(trace >= 2.732f) || !(dist2 <= 64.0f)) return false;
    for (int r = 0; r < 3; ++r)
        shift[r] = now.pos[r] - (turn[r][0] * prev.pos[0] + turn[r][1] * prev.pos[1] + turn[r][2] * prev.pos[2]);
    for (int c = 0; c < 4; ++c) {
        const float p[4] = {prevViewFromClip.m[0][c], prevViewFromClip.m[1][c], prevViewFromClip.m[2][c],
                            prevViewFromClip.m[3][c]};
        for (int r = 0; r < 3; ++r)
            prevViewFromClip.m[r][c] = turn[r][0] * p[0] + turn[r][1] * p[1] + turn[r][2] * p[2] + shift[r] * p[3];
    }
    return true;
}

inline bool IsSkybox3DViewport(float minDepth, float maxDepth, bool reversedDepth) {
    if (!reversedDepth) return minDepth >= 0.94f && std::fabs(maxDepth - 1.0f) < 1e-4f;
    return std::fabs(minDepth) < 1e-4f && maxDepth <= 0.06f;
}

// Polarity-aware depth comparison (1=NEVER .. 8=ALWAYS, matching D3D11_COMPARISON_FUNC).
inline uint32_t GlassDepthComparisonFunc(bool reversedDepth) {
    // D3D11_COMPARISON_GREATER_EQUAL = 7, D3D11_COMPARISON_LESS_EQUAL = 4
    return reversedDepth ? 7u : 4u;
}

inline int32_t DynamicVelocityDepthBias(bool reversedDepth) {
    // Tiny toward-camera bias so reprojected SO world positions do not self-reject against CS2 DSV.
    return reversedDepth ? 2 : -2;
}

inline float DynamicVelocitySlopeBias(bool reversedDepth) {
    return reversedDepth ? 1.0f : -1.0f;
}

// Compute positive linear ViewZ from raw NDC/window depth using CS2 depth-band normalization
// ([minDepth, minDepth + span] for world, or [0, vmMaxDepth] + camera eye rebase for viewmodel).
inline float LinearizeDepthToViewZ(
    float ndcX, float ndcY, float rawDepth,
    const RtFloat4x4& invViewProj,
    RtFloat3 cameraPos, RtFloat3 cameraForward,
    float minDepth = 0.0f, float span = 1.0f,
    bool isViewmodel = false, float vmMaxDepth = 0.1f)
{
    const float normD = isViewmodel
        ? std::clamp(rawDepth / (std::max)(vmMaxDepth, 1e-4f), 0.0f, 1.0f)
        : std::clamp((rawDepth - minDepth) / (std::max)(span, 1e-12f), 0.0f, 1.0f);
    const float cx = invViewProj.m[0][0] * ndcX + invViewProj.m[0][1] * ndcY + invViewProj.m[0][2] * normD + invViewProj.m[0][3];
    const float cy = invViewProj.m[1][0] * ndcX + invViewProj.m[1][1] * ndcY + invViewProj.m[1][2] * normD + invViewProj.m[1][3];
    const float cz = invViewProj.m[2][0] * ndcX + invViewProj.m[2][1] * ndcY + invViewProj.m[2][2] * normD + invViewProj.m[2][3];
    const float cw = invViewProj.m[3][0] * ndcX + invViewProj.m[3][1] * ndcY + invViewProj.m[3][2] * normD + invViewProj.m[3][3];
    if (!std::isfinite(cw) || std::fabs(cw) < 1e-8f) return 1e6f;
    const float invW = 1.0f / cw;
    float wx = cx * invW - cameraPos.x;
    float wy = cy * invW - cameraPos.y;
    float wz = cz * invW - cameraPos.z;
    if (isViewmodel) {
        // Camera-relative perspective eye rebase (EnvironmentShaders.h:505, RtMaterialOverride.hlsl:211)
        const float ex = invViewProj.m[0][2];
        const float ey = invViewProj.m[1][2];
        const float ez = invViewProj.m[2][2];
        const float ew = invViewProj.m[3][2];
        if (std::isfinite(ew) && std::fabs(ew) > 1e-8f) {
            wx = cx * invW - ex / ew;
            wy = cy * invW - ey / ew;
            wz = cz * invW - ez / ew;
        }
    }
    const float z = wx * cameraForward.x + wy * cameraForward.y + wz * cameraForward.z;
    return std::isfinite(z) ? (std::max)(0.01f, z) : 1e6f;
}

// Gauss-Jordan 4x4 matrix inverse (row-major, returns false if singular).
inline bool InvertMatrix4x4(const RtFloat4x4& in, RtFloat4x4& out) {
    double a[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) a[r][c] = double(in.m[r][c]);
        a[r][4 + r] = 1.0;
    }
    for (int col = 0; col < 4; ++col) {
        int piv = col;
        double best = std::fabs(a[col][col]);
        for (int r = col + 1; r < 4; ++r) {
            const double v = std::fabs(a[r][col]);
            if (v > best) { best = v; piv = r; }
        }
        if (!std::isfinite(best) || best < 1e-12) return false;
        if (piv != col) {
            for (int c = 0; c < 8; ++c) std::swap(a[col][c], a[piv][c]);
        }
        const double invP = 1.0 / a[col][col];
        for (int c = 0; c < 8; ++c) a[col][c] *= invP;
        for (int r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double f = a[r][col];
            if (f == 0.0) continue;
            for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out.m[r][c] = static_cast<float>(a[r][4 + c]);
    return true;
}

// Stable cross-frame dynamic draw signature & matcher (replaces fragile DrawOrdinal).
struct DynamicDrawSignature {
    uint64_t entityHandle = 0; // Non-zero when tracked via CAnimatableSceneObjectDesc / Tier 1
    uint32_t submeshIndex = 0;
    uint64_t vsKey        = 0;
    uint64_t vbKey        = 0;
    uint64_t ibKey        = 0;
    uint32_t indexCount   = 0;
    uint32_t startIndex   = 0;
    uint32_t vertexCount  = 0;
    RtFloat3 centroid{0.0f, 0.0f, 0.0f};
};

struct DynamicDrawMatch {
    int32_t prevIndex   = -1; // -1 if unmatched (disoccluded / newly spawned / teleported)
    bool    disoccluded = true;
};

// Matches curr[i] -> prev[j] stably across frustum-culling index shifts.
// 1. Exact entityHandle + submeshIndex match (Tier 1 actors/weapons/ragdolls) with topology check.
// 2. Nearest-centroid greedy bipartite match on (vsKey, vbKey, ibKey, indexCount, startIndex, vertexCount)
//    gated by maxDist = max(64.0f, 512.0f * dt) HU.
inline std::vector<DynamicDrawMatch> MatchDynamicDraws(
    const std::vector<DynamicDrawSignature>& prevDraws,
    const std::vector<DynamicDrawSignature>& currDraws,
    float dtSeconds)
{
    std::vector<DynamicDrawMatch> out(currDraws.size());
    std::vector<uint8_t> prevUsed(prevDraws.size(), 0u);
    const float maxDisp = (std::max)(64.0f, 512.0f * (std::max)(0.0f, dtSeconds));
    const float maxDispSq = maxDisp * maxDisp;

    auto distSq = [](RtFloat3 a, RtFloat3 b) -> float {
        const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
        return dx * dx + dy * dy + dz * dz;
    };

    // Pass 1: Authoritative entityHandle + submeshIndex + vertexCount match
    for (size_t ci = 0; ci < currDraws.size(); ++ci) {
        const auto& c = currDraws[ci];
        if (!c.entityHandle) continue;
        for (size_t pi = 0; pi < prevDraws.size(); ++pi) {
            if (prevUsed[pi]) continue;
            const auto& p = prevDraws[pi];
            if (p.entityHandle == c.entityHandle &&
                p.submeshIndex == c.submeshIndex &&
                p.vertexCount == c.vertexCount &&
                distSq(p.centroid, c.centroid) <= maxDispSq) {
                out[ci] = {static_cast<int32_t>(pi), false};
                prevUsed[pi] = 1u;
                break;
            }
        }
    }

    // Pass 2: Fallback VB/IB/topology + nearest-centroid bipartite matching
    struct Candidate { float d2; size_t ci; size_t pi; };
    std::vector<Candidate> candidates;
    for (size_t ci = 0; ci < currDraws.size(); ++ci) {
        if (!out[ci].disoccluded) continue;
        const auto& c = currDraws[ci];
        for (size_t pi = 0; pi < prevDraws.size(); ++pi) {
            if (prevUsed[pi]) continue;
            const auto& p = prevDraws[pi];
            if (p.vsKey == c.vsKey && p.vbKey == c.vbKey && p.ibKey == c.ibKey &&
                p.indexCount == c.indexCount && p.startIndex == c.startIndex &&
                p.vertexCount == c.vertexCount) {
                const float d2 = distSq(p.centroid, c.centroid);
                if (d2 <= maxDispSq) candidates.push_back({d2, ci, pi});
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.d2 < b.d2; });
    for (const auto& cand : candidates) {
        if (!out[cand.ci].disoccluded || prevUsed[cand.pi]) continue;
        out[cand.ci] = {static_cast<int32_t>(cand.pi), false};
        prevUsed[cand.pi] = 1u;
    }
    return out;
}

// ----------------------------------------------------------------------------
// Persistent Disk Cache Naming & Binary Envelope
// ----------------------------------------------------------------------------

inline std::string GBufferCacheFilename(uint64_t programHash, uint32_t version = kGBufferPatcherVersion) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0') << std::setw(16) << programHash
        << "-v" << std::dec << version << ".gbdxbc";
    return oss.str();
}

inline uint64_t GBufferFnv1a64(const void* data, size_t size) {
    uint64_t h = 14695981039346656037ull;
    const auto* b = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

// ----------------------------------------------------------------------------
// 1-Variant SM5.0 DXBC MRT G-Buffer Rewriter (`NativeGBufferProgram`)
// ----------------------------------------------------------------------------

struct NativeGBufferInfo {
    uint64_t programHash       = 0;
    uint32_t metaCbSlot        = 10u;
    uint32_t posInputReg       = ~0u;
    uint32_t normalInputReg    = ~0u;
    uint32_t lightSlot         = 0u;
    uint32_t probeSlot         = 0u;
    uint32_t lightmapArrayMask = 0u;
    uint32_t cubeSlotMask      = 0u;
    uint32_t cubeArraySlotMask = 0u;
    uint32_t stubbedLampLoops  = 0u;
    uint32_t stubbedSamples    = 0u;
    uint8_t  capturedNormal    = 0u;
    uint8_t  capturedDiffuse   = 0u;
    uint8_t  capturedRoughness = 0u;
    uint8_t  capturedSpecF0    = 0u;
    uint8_t  capturedMatAo     = 0u;
    uint8_t  capturedMetallic  = 0u;
    uint8_t  strippedFogGuard  = 0u;
    uint8_t  emitsGeoNormal    = 0u;
    uint8_t  hasDiscard        = 0u;
    uint8_t  hasOMask          = 0u;
    uint8_t  capturedCloth     = 0u;
    uint8_t  pad[1]{};
};

namespace GBufferDxbc {

using Words = std::vector<uint32_t>;

// SM5.0 opcodes verified against Windows SDK 10.0.26100 fxc.exe / ps_5_0
constexpr uint32_t kOpAdd             = 0u;
constexpr uint32_t kOpAnd             = 1u;
constexpr uint32_t kOpBreak           = 2u;
constexpr uint32_t kOpBreakC          = 3u;
constexpr uint32_t kOpCall            = 4u;
constexpr uint32_t kOpCallC           = 5u;
constexpr uint32_t kOpDiscard         = 13u;
constexpr uint32_t kOpDiv             = 14u;
constexpr uint32_t kOpDp3             = 16u;
constexpr uint32_t kOpElse            = 18u;
constexpr uint32_t kOpEndIf           = 21u;
constexpr uint32_t kOpEndLoop         = 22u;
constexpr uint32_t kOpExp             = 25u;
constexpr uint32_t kOpFtoi            = 27u;
constexpr uint32_t kOpGe              = 29u;
constexpr uint32_t kOpIf              = 31u;
constexpr uint32_t kOpIMax            = 36u;
constexpr uint32_t kOpIMin            = 37u;
constexpr uint32_t kOpLog             = 47u;
constexpr uint32_t kOpLoop            = 48u;
constexpr uint32_t kOpLt              = 49u;
constexpr uint32_t kOpMad             = 50u;
constexpr uint32_t kOpMin             = 51u;
constexpr uint32_t kOpMax             = 52u;
constexpr uint32_t kOpCustomData      = 53u;
constexpr uint32_t kOpMov             = 54u;
constexpr uint32_t kOpMovC            = 55u;
constexpr uint32_t kOpMul             = 56u;
constexpr uint32_t kOpRet             = 62u;
constexpr uint32_t kOpRetC            = 63u;
constexpr uint32_t kOpRoundNe         = 64u;
constexpr uint32_t kOpRsq             = 68u;
constexpr uint32_t kOpSample          = 69u;
constexpr uint32_t kOpSampleC         = 70u;
constexpr uint32_t kOpSampleCLz       = 71u;
constexpr uint32_t kOpSampleL         = 72u;
constexpr uint32_t kOpSampleD         = 73u;
constexpr uint32_t kOpSampleB         = 74u;
constexpr uint32_t kOpSqrt            = 75u;
constexpr uint32_t kOpDclResource     = 88u;
constexpr uint32_t kOpDclCb           = 89u;
constexpr uint32_t kOpDclSampler      = 90u;
constexpr uint32_t kOpDclInputPs      = 98u;
constexpr uint32_t kOpDclInputPsSgv   = 99u;
constexpr uint32_t kOpDclInputPsSiv   = 100u;
constexpr uint32_t kOpDclOutput       = 101u;
constexpr uint32_t kOpDclOutputSgv    = 102u;
constexpr uint32_t kOpDclOutputSiv    = 103u;
constexpr uint32_t kOpDclTemps        = 104u;
constexpr uint32_t kOpFCall           = 120u;
constexpr uint32_t kOpDerivRtxFine    = 123u; // 0x7B
constexpr uint32_t kOpDerivRtyFine    = 125u; // 0x7D
constexpr uint32_t kOpRcp             = 129u; // 0x81
constexpr uint32_t kOpBfi             = 140u; // 0x8C
constexpr uint32_t kOpLdStructured    = 167u;

inline uint32_t FloatBits(float x) { uint32_t u; std::memcpy(&u, &x, 4); return u; }
inline uint32_t IntBits(int32_t x) { uint32_t u; std::memcpy(&u, &x, 4); return u; }

inline Words DestTemp(uint32_t r, uint32_t mask = 0xFu) {
    return {0x00100002u | ((mask & 0xFu) << 4u), r};
}
inline Words DestOutput(uint32_t o, uint32_t mask = 0xFu) {
    return {0x00102002u | ((mask & 0xFu) << 4u), o};
}
inline Words SrcTemp(uint32_t r, uint32_t swizzle = 0xE4u) {
    return {0x00100006u | ((swizzle & 0xFFu) << 4u), r};
}
inline Words SrcTempScalar(uint32_t r, uint32_t comp) {
    return {0x0010000Au | ((comp & 3u) << 4u), r};
}
inline Words SrcTempNeg(uint32_t r, uint32_t swizzle = 0xE4u) {
    return {0x80100006u | ((swizzle & 0xFFu) << 4u), 0x00000041u, r};
}
inline Words SrcTempAbsScalar(uint32_t r, uint32_t comp) {
    return {0x8010000Au | ((comp & 3u) << 4u), 0x00000081u, r};
}
inline Words SrcTempNegAbs(uint32_t r, uint32_t swizzle) {
    return {0x80100006u | ((swizzle & 0xFFu) << 4u), 0x000000C1u, r};
}
// NVIDIA 616.56 safe input read: NEVER names .w on a .xyz input declaration!
inline Words SrcInput(uint32_t v, uint32_t swizzle = 0x24u /* .xyzx */) {
    return {0x00101006u | ((swizzle & 0xFFu) << 4u), v};
}
inline Words SrcCb(uint32_t slot, uint32_t row, uint32_t swizzle = 0xE4u) {
    return {0x00208006u | ((swizzle & 0xFFu) << 4u), slot, row};
}
inline Words SrcCbScalar(uint32_t slot, uint32_t row, uint32_t comp) {
    return {0x0020800Au | ((comp & 3u) << 4u), slot, row};
}
inline Words ImmFloat1(float x) {
    return {0x00004001u, FloatBits(x)};
}
inline Words ImmUint1(uint32_t x) {
    return {0x00004001u, x};
}
inline Words ImmFloat4(float x, float y, float z, float w) {
    return {0x00004002u, FloatBits(x), FloatBits(y), FloatBits(z), FloatBits(w)};
}
inline Words ImmInt4(int32_t x, int32_t y, int32_t z, int32_t w) {
    return {0x00004002u, IntBits(x), IntBits(y), IntBits(z), IntBits(w)};
}

inline void Emit(Words& out, uint32_t op, std::initializer_list<Words> operands) {
    const size_t start = out.size();
    out.push_back(op);
    for (const auto& v : operands) out.insert(out.end(), v.begin(), v.end());
    out[start] |= static_cast<uint32_t>(out.size() - start) << 24u;
}

struct Operand {
    size_t   start = 0;
    size_t   end   = 0;
    uint32_t type  = 0;
    uint32_t index = ~0u;
    uint32_t row   = ~0u; // second immediate dimension (e.g. cb[slot][row])
};

inline bool ReadOperand(const Words& code, size_t& cursor, size_t end, Operand& o, unsigned depth = 0) {
    if (cursor >= end || depth > 4) return false;
    o.start = cursor;
    const uint32_t token = code[cursor++];
    o.type = (token >> 12u) & 0xFFu;
    o.index = ~0u;
    o.row = ~0u;
    uint32_t ext = token;
    while (ext & 0x80000000u) {
        if (cursor >= end) return false;
        ext = code[cursor++];
    }
    if (o.type == 4u || o.type == 5u) { // Immediate32 / Immediate64
        const uint32_t comps = (token & 3u) == 1u ? 1u : (token & 3u) == 2u ? 4u : 0u;
        if (!comps) return false;
        cursor += comps * (o.type == 5u ? 2u : 1u);
    } else {
        const uint32_t dims = (token >> 20u) & 3u;
        for (uint32_t i = 0; i < dims; ++i) {
            const uint32_t rep = (token >> (22u + 3u * i)) & 7u;
            if (rep == 0u || rep == 1u || rep == 3u || rep == 4u) {
                if (cursor >= end) return false;
                if (i == 0u && rep == 0u) o.index = code[cursor];
                if (i == 1u && rep == 0u) o.row   = code[cursor];
                cursor += (rep == 1u || rep == 4u) ? 2u : 1u;
            }
            if (rep == 2u || rep == 3u || rep == 4u) {
                Operand nested;
                if (!ReadOperand(code, cursor, end, nested, depth + 1)) return false;
            } else if (rep > 4u) {
                return false;
            }
        }
    }
    o.end = cursor;
    return cursor <= end;
}

inline bool ParseOperands(const Words& code, size_t insStart, size_t insLen, std::vector<Operand>& out) {
    out.clear();
    size_t cursor = insStart + 1;
    uint32_t ext = code[insStart];
    while (ext & 0x80000000u) {
        if (cursor >= insStart + insLen) return false;
        ext = code[cursor++];
    }
    while (cursor < insStart + insLen) {
        Operand o;
        if (!ReadOperand(code, cursor, insStart + insLen, o)) return false;
        out.push_back(o);
    }
    return true;
}

inline uint32_t ExtractLaneSwizzle(uint32_t srcToken, unsigned destLane) {
    const uint32_t selMode = (srcToken >> 2u) & 3u;
    if (selMode == 1u) return (srcToken >> (4u + destLane * 2u)) & 3u; // swizzle
    if (selMode == 2u) return (srcToken >> 4u) & 3u;                   // select_1
    return destLane & 3u;
}

// Convert any 3-lane temp source operand (arbitrary swizzle + mask, e.g. .xyz, .yzw, .xzw)
// into a canonical .xyz swizzle reading the exact 3 active lanes into x, y, z.
inline uint32_t PackThreeLaneSwizzle(uint32_t srcToken, uint32_t dstMask) {
    uint32_t lanes[3]{0u, 1u, 2u};
    unsigned k = 0;
    for (unsigned lane = 0; lane < 4 && k < 3; ++lane) {
        if (dstMask & (1u << lane)) lanes[k++] = ExtractLaneSwizzle(srcToken, lane);
    }
    if (k < 3) {
        lanes[0] = ExtractLaneSwizzle(srcToken, 0);
        lanes[1] = ExtractLaneSwizzle(srcToken, 1);
        lanes[2] = ExtractLaneSwizzle(srcToken, 2);
    }
    return lanes[0] | (lanes[1] << 2u) | (lanes[2] << 4u) | (lanes[0] << 6u);
}

inline uint32_t FirstMaskLane(uint32_t mask) {
    for (uint32_t i = 0; i < 4; ++i) if (mask & (1u << i)) return i;
    return 0u;
}

inline void ActiveLanes3(uint32_t mask, uint32_t& l0, uint32_t& l1, uint32_t& l2) {
    uint32_t out[3]{0u, 1u, 2u};
    unsigned k = 0;
    for (uint32_t i = 0; i < 4u && k < 3u; ++i) {
        if (mask & (1u << i)) out[k++] = i;
    }
    l0 = out[0]; l1 = out[1]; l2 = out[2];
}

inline uint32_t PopCount4(uint32_t mask) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < 4; ++i) if (mask & (1u << i)) ++n;
    return n;
}

// Emits SM5.0 per-primitive geometric normal N_g via deriv_rtx_fine / deriv_rty_fine
// on v{posInputReg}.xyz (strictly .xyz-only swizzles), NaN-guarded, packed as
// 16-bit snorm8x2 octahedral normal into o4[31:16] merged with cb{metaCbSlot}[0].x in o4[15:0].
inline void EmitGeoNormalAndMetaO4(
    Words& out, uint32_t posInputReg, uint32_t metaCbSlot, uint32_t t0, uint32_t t1, uint32_t t2)
{
    // dx = ddx_fine(wpos.zxy), dy = ddy_fine(wpos.yzx) -> cross(ddx, ddy) via mul + mad
    // Exact swizzle tokens verified against fxc.exe ps_5_0 (only x, y, z referenced!).
    Emit(out, kOpDerivRtxFine, {DestTemp(t0, 0x7u), SrcInput(posInputReg, 0x92u /* .zxyz */)});
    Emit(out, kOpDerivRtyFine, {DestTemp(t1, 0x7u), SrcInput(posInputReg, 0x49u /* .yzxy */)});
    Emit(out, kOpMul, {DestTemp(t2, 0x7u), SrcTemp(t0, 0x24u), SrcTemp(t1, 0x24u)});
    Emit(out, kOpMad, {DestTemp(t0, 0x7u), SrcTemp(t0, 0x92u), SrcTemp(t1, 0x49u), SrcTempNeg(t2, 0x24u)});

    // Normalize with degenerate-triangle guard: dp3 = max(dot(ng, ng), 1e-12)
    Emit(out, kOpDp3, {DestTemp(t0, 0x8u), SrcTemp(t0, 0x24u), SrcTemp(t0, 0x24u)});
    Emit(out, kOpMax, {DestTemp(t0, 0x8u), SrcTempScalar(t0, 3u), ImmFloat1(1e-12f)});
    Emit(out, kOpRsq, {DestTemp(t0, 0x8u), SrcTempScalar(t0, 3u)});
    Emit(out, kOpMul, {DestTemp(t0, 0x7u), SrcTemp(t0, 0xFFu), SrcTemp(t0, 0x24u)});

    // L1 norm with guard: invL1 = rcp(max(|x| + |y| + |z|, 1e-12))
    Emit(out, kOpAdd, {DestTemp(t0, 0x8u), SrcTempAbsScalar(t0, 1u), SrcTempAbsScalar(t0, 0u)});
    Emit(out, kOpAdd, {DestTemp(t0, 0x8u), SrcTempAbsScalar(t0, 2u), SrcTempScalar(t0, 3u)});
    Emit(out, kOpMax, {DestTemp(t0, 0x8u), SrcTempScalar(t0, 3u), ImmFloat1(1e-12f)});
    Emit(out, kOpRcp, {DestTemp(t0, 0x8u), SrcTempScalar(t0, 3u)});
    Emit(out, kOpMul, {DestTemp(t0, 0x3u), SrcTemp(t0, 0xFFu), SrcTemp(t0, 0x04u)});

    // Octahedral lower-hemisphere fold when ng.z < 0
    Emit(out, kOpLt,   {DestTemp(t0, 0x4u), SrcTempScalar(t0, 2u), ImmFloat1(0.0f)});
    Emit(out, kOpGe,   {DestTemp(t1, 0x3u), SrcTemp(t0, 0x04u), ImmFloat4(0.0f, 0.0f, 0.0f, 0.0f)});
    Emit(out, kOpMovC, {DestTemp(t1, 0x3u), SrcTemp(t1, 0x04u),
                        ImmFloat4(1.0f, 1.0f, 0.0f, 0.0f), ImmFloat4(-1.0f, -1.0f, 0.0f, 0.0f)});
    Emit(out, kOpAdd,  {DestTemp(t1, 0xCu), SrcTempNegAbs(t0, 0x15u /* .yyyx -> z,w read y,x */),
                        ImmFloat4(0.0f, 0.0f, 1.0f, 1.0f)});
    Emit(out, kOpMul,  {DestTemp(t1, 0x3u), SrcTemp(t1, 0x04u), SrcTemp(t1, 0xAEu /* .zwzz */)});
    Emit(out, kOpMovC, {DestTemp(t0, 0x3u), SrcTemp(t0, 0xAAu /* .zzzz */), SrcTemp(t1, 0x04u), SrcTemp(t0, 0x04u)});

    // Quantize to snorm8x2 [-127, 127] and pack via SM5 bfi into o4.x
    Emit(out, kOpMul,     {DestTemp(t0, 0x3u), SrcTemp(t0, 0x04u), ImmFloat4(127.0f, 127.0f, 0.0f, 0.0f)});
    Emit(out, kOpRoundNe, {DestTemp(t0, 0x3u), SrcTemp(t0, 0x04u)});
    Emit(out, kOpFtoi,    {DestTemp(t0, 0x3u), SrcTemp(t0, 0x04u)});
    Emit(out, kOpIMax,    {DestTemp(t0, 0x3u), SrcTemp(t0, 0x04u), ImmInt4(-127, -127, 0, 0)});
    Emit(out, kOpIMin,    {DestTemp(t0, 0x3u), SrcTemp(t0, 0x04u), ImmInt4(127, 127, 0, 0)});
    Emit(out, kOpBfi,     {DestTemp(t0, 0x2u), ImmUint1(8u),  ImmUint1(24u), SrcTempScalar(t0, 1u), ImmUint1(0u)});
    Emit(out, kOpBfi,     {DestTemp(t0, 0x1u), ImmUint1(8u),  ImmUint1(16u), SrcTempScalar(t0, 0u), SrcTempScalar(t0, 1u)});
    Emit(out, kOpBfi,     {DestOutput(4u, 0x1u), ImmUint1(16u), ImmUint1(0u), SrcCbScalar(metaCbSlot, 0u, 0u), SrcTempScalar(t0, 0u)});
}

// Rebuilds OSGN chunk preserving all existing entries (o0, optional SV_Depth/SV_Coverage)
// and appending SV_Target1..3 (FLOAT32 .xyzw) + SV_Target4 (UINT32 .x).
inline bool BuildExpandedOsgnChunk(const uint8_t* payload, size_t payloadBytes, std::vector<uint8_t>& outPayload) {
    outPayload.clear();
    if (!payload || payloadBytes < 8) return false;
    auto rd32 = [&](size_t off) -> uint32_t {
        uint32_t v; std::memcpy(&v, payload + off, 4); return v;
    };
    const uint32_t paramCount = rd32(0);
    const uint32_t headerSize = rd32(4);
    if (headerSize != 8u || paramCount == 0u || paramCount > (payloadBytes - 8u) / 24u) return false;

    struct SigEntry {
        std::string name;
        uint32_t semanticIndex = 0;
        uint32_t sysValueType  = 0;
        uint32_t componentType = 0;
        uint32_t reg           = 0;
        uint8_t  mask          = 0;
        uint8_t  rwMask        = 0;
    };

    std::vector<SigEntry> entries;
    entries.reserve(paramCount + 4u);
    bool hasTarget0 = false;
    for (uint32_t i = 0; i < paramCount; ++i) {
        const size_t rec = 8u + size_t(i) * 24u;
        const uint32_t nameOff = rd32(rec + 0u);
        if (nameOff >= payloadBytes) return false;
        const void* nul = std::memchr(payload + nameOff, 0, payloadBytes - nameOff);
        if (!nul) return false;
        SigEntry e;
        e.name.assign(reinterpret_cast<const char*>(payload + nameOff));
        e.semanticIndex = rd32(rec + 4u);
        e.sysValueType  = rd32(rec + 8u);
        e.componentType = rd32(rec + 12u);
        e.reg           = rd32(rec + 16u);
        e.mask          = payload[rec + 20u];
        e.rwMask        = payload[rec + 21u];
        if (e.name == "SV_Target" || e.name == "SV_TARGET") {
            if (e.semanticIndex == 0u && e.reg == 0u) hasTarget0 = true;
            else return false; // Shader already writes MRTs o1..o7; fail closed.
        }
        entries.push_back(std::move(e));
    }
    if (!hasTarget0) return false;

    // Insert SV_Target1..3 (FLOAT32, mask=0x0F, neverWrites=0x00) and SV_Target4 (UINT32, mask=0x01, neverWrites=0x0E)
    // right after SV_Target0 so SV_Target0..4 stay contiguous ahead of SV_Coverage / SV_Depth.
    std::vector<SigEntry> ordered;
    ordered.reserve(entries.size() + 4u);
    for (auto& e : entries) {
        const bool isTarget0 = ((e.name == "SV_Target" || e.name == "SV_TARGET") && e.semanticIndex == 0u && e.reg == 0u);
        ordered.push_back(std::move(e));
        if (isTarget0) {
            for (uint32_t rt = 1u; rt <= 3u; ++rt) {
                ordered.push_back({"SV_Target", rt, 0u, 3u, rt, 0x0Fu, 0x00u});
            }
            ordered.push_back({"SV_Target", 4u, 0u, 1u, 4u, 0x01u, 0x0Eu});
        }
    }
    entries = std::move(ordered);

    const uint32_t newCount = static_cast<uint32_t>(entries.size());
    const uint32_t stringTableBase = 8u + newCount * 24u;
    std::vector<uint8_t> strings;
    std::vector<uint32_t> nameOffsets(newCount, 0u);
    auto intern = [&](const std::string& s) -> uint32_t {
        // Deduplicate identical strings (matching fxc.exe sharing "SV_Target")
        const size_t needleLen = s.size() + 1u;
        for (size_t pos = 0; pos + needleLen <= strings.size(); ++pos) {
            if (std::memcmp(strings.data() + pos, s.c_str(), needleLen) == 0) {
                return stringTableBase + static_cast<uint32_t>(pos);
            }
        }
        const uint32_t off = stringTableBase + static_cast<uint32_t>(strings.size());
        strings.insert(strings.end(), s.begin(), s.end());
        strings.push_back(0u);
        return off;
    };
    for (uint32_t i = 0; i < newCount; ++i) nameOffsets[i] = intern(entries[i].name);
    while (strings.size() % 4u != 0u) strings.push_back(0xABu);

    outPayload.resize(stringTableBase + strings.size(), 0u);
    auto wr32 = [&](size_t off, uint32_t v) { std::memcpy(outPayload.data() + off, &v, 4); };
    wr32(0u, newCount);
    wr32(4u, 8u);
    for (uint32_t i = 0; i < newCount; ++i) {
        const size_t rec = 8u + size_t(i) * 24u;
        wr32(rec + 0u,  nameOffsets[i]);
        wr32(rec + 4u,  entries[i].semanticIndex);
        wr32(rec + 8u,  entries[i].sysValueType);
        wr32(rec + 12u, entries[i].componentType);
        wr32(rec + 16u, entries[i].reg);
        outPayload[rec + 20u] = entries[i].mask;
        outPayload[rec + 21u] = entries[i].rwMask;
        outPayload[rec + 22u] = 0u;
        outPayload[rec + 23u] = 0u;
    }
    std::memcpy(outPayload.data() + stringTableBase, strings.data(), strings.size());
    return true;
}

} // namespace GBufferDxbc

// Fast (<0.02 ms) synchronous DXBC eligibility scan called in NotePixelShader so BeginDraw
// NEVER substitutes fallbackMinimalPs onto non-lit utility shaders, discard shaders (e.g.
// CS2's first-person body-clip shader that discards the local player's head near the lens!),
// or alpha-to-coverage / custom-depth shaders.
struct PixelShaderGBufferEligibility {
    uint64_t programHash   = 0;
    uint8_t  isLitMaterial = 0u;
    uint8_t  hasDiscard    = 0u;
    uint8_t  hasOMask      = 0u;
    uint8_t  hasODepth     = 0u;
    uint8_t  valid         = 0u;
    uint8_t  pad[3]{};
};

inline bool ScanPixelShaderGBufferEligibility(
    const void* data,
    size_t size,
    PixelShaderGBufferEligibility& out)
{
    out = {};
    if (!data || size < 32u || size > 16u * 1024u * 1024u) return false;
    const auto* p = static_cast<const uint8_t*>(data);
    auto word = [&](size_t byteOff) -> uint32_t {
        uint32_t v; std::memcpy(&v, p + byteOff, 4); return v;
    };
    if (std::memcmp(p, "DXBC", 4) != 0 || word(24) != size) return false;
    const uint32_t chunks = word(28);
    if (chunks > (size - 32u) / 4u) return false;

    Environment::NativeSunAbiInfo sunAbi{};
    const bool hasSunAbi = Environment::HasNativeSunMaterialAbi(data, size, &sunAbi);
    out.programHash   = sunAbi.programHash;
    out.isLitMaterial = (hasSunAbi || sunAbi.lightSlot || sunAbi.lightmapArrayMask || sunAbi.probeSlot) ? 1u : 0u;
    if (sunAbi.flags & 16u) out.hasDiscard = 1u;

    for (uint32_t c = 0; c < chunks; ++c) {
        const size_t start = word(32u + size_t(c) * 4u);
        if (start < 32u + size_t(chunks) * 4u || start > size - 8u) return false;
        const size_t bytes = word(start + 4u);
        if (bytes > size - start - 8u) return false;
        if (std::memcmp(p + start, "SHEX", 4) != 0 && std::memcmp(p + start, "SHDR", 4) != 0) continue;
        if (bytes < 8u || (bytes % 4u) != 0u) return false;
        const size_t progBase = start + 8u;
        const size_t count = bytes / 4u;
        if (word(progBase) != 0x50u || word(progBase + 4u) != count) return false;
        if (!out.programHash) out.programHash = GBufferFnv1a64(p + progBase, bytes);
        for (size_t i = 2u; i < count;) {
            const uint32_t tok = word(progBase + i * 4u);
            const uint32_t op = tok & 0x7FFu;
            size_t len = (tok >> 24u) & 0x7Fu;
            if (op == GBufferDxbc::kOpCustomData) {
                if (i + 1u >= count) return false;
                len = word(progBase + (i + 1u) * 4u);
                if (len < 2u) return false;
            }
            if (!len || len > count - i) return false;
            if (op == GBufferDxbc::kOpDiscard) out.hasDiscard = 1u;
            if ((op == GBufferDxbc::kOpDclOutput || op == GBufferDxbc::kOpDclOutputSgv || op == GBufferDxbc::kOpDclOutputSiv) &&
                len >= 2u) {
                const uint32_t opType = (word(progBase + (i + 1u) * 4u) >> 12u) & 0xFFu;
                if (opType == 15u) out.hasOMask = 1u;
                if (opType == 12u || opType == 26u || opType == 27u) out.hasODepth = 1u;
            }
            i += len;
        }
        out.valid = 1u;
        return true;
    }
    return false;
}

// ----------------------------------------------------------------------------
// NativeGBufferProgram: Single-Variant SM5.0 DXBC MRT G-Buffer Rewriter
// ----------------------------------------------------------------------------
// Rewrites a single-target CS2 SM5.0 forward PS into a 5-RTV PBR G-Buffer PS:
//   o0.xyzw = Exact Native Emissive (IllumColor, lighting stubbed to 0, native alpha/coverage)
//   o1.xyzw = DiffuseColor.rgb + Pre-SSAO Material AO
//   o2.xyzw = World Shading Normal.xyz (post-normal-map) + Linear Roughness
//   o3.xyzw = SpecularF0.rgb + Direct Metallic (-1 sentinel if recovered algebraically)
//   o4.x    = (cb{metaCbSlot}[0].x & 0xFFFF) | (snorm8x2_oct(N_g) << 16)
//
// Fails closed (returns false, output empty) on unknown container layouts,
// existing MRT shaders, subroutines/conditional returns, or unprovable ABI.
inline bool NativeGBufferProgram(
    const void* data,
    size_t size,
    std::vector<uint8_t>& output,
    NativeGBufferInfo* infoOut = nullptr)
{
    using namespace GBufferDxbc;
    output.clear();
    if (infoOut) *infoOut = {};
    if (!data || size < 32u || size > 16u * 1024u * 1024u) return false;

    const auto* p = static_cast<const uint8_t*>(data);
    auto word = [&](size_t byteOff) -> uint32_t {
        uint32_t v; std::memcpy(&v, p + byteOff, 4); return v;
    };
    if (std::memcmp(p, "DXBC", 4) != 0 || word(24) != size) return false;
    const uint32_t chunks = word(28);
    if (chunks > (size - 32u) / 4u) return false;

    // Step 1: Locate ISGN, OSGN, SHEX/SHDR and collect CS2 sun/lighting ABI metadata.
    Environment::NativeSunAbiInfo sunAbi{};
    const bool hasSunAbi = Environment::HasNativeSunMaterialAbi(data, size, &sunAbi);
    if (!hasSunAbi && !sunAbi.lightSlot && !sunAbi.lightmapArrayMask && !sunAbi.probeSlot) {
        return false; // Not a CS2 lit forward material shader; caller uses fallback/passthrough.
    }

    size_t shexChunk = 0, shexBytes = 0;
    size_t osgnChunk = 0, osgnBytes = 0;
    uint32_t posInputReg = ~0u, normalInputReg = ~0u;
    uint8_t posInputMask = 0u, normalInputMask = 0u;

    for (uint32_t c = 0; c < chunks; ++c) {
        const size_t start = word(32u + size_t(c) * 4u);
        if (start < 32u + size_t(chunks) * 4u || start > size - 8u) return false;
        const size_t bytes = word(start + 4u);
        if (bytes > size - start - 8u) return false;

        if (!std::memcmp(p + start, "SHEX", 4) || !std::memcmp(p + start, "SHDR", 4)) {
            if (shexChunk) return false;
            shexChunk = start; shexBytes = bytes;
        } else if (!std::memcmp(p + start, "OSGN", 4)) {
            if (osgnChunk) return false;
            osgnChunk = start; osgnBytes = bytes;
        } else if (!std::memcmp(p + start, "ISGN", 4)) {
            if (bytes < 8u) return false;
            const uint32_t params = word(start + 8u);
            if (params > (bytes - 8u) / 24u) return false;
            for (uint32_t j = 0; j < params; ++j) {
                const size_t rec = start + 16u + size_t(j) * 24u;
                const uint32_t nameOff = word(rec);
                const uint32_t semIdx  = word(rec + 4u);
                const uint32_t sysVal  = word(rec + 8u);
                const uint32_t compTy  = word(rec + 12u);
                const uint32_t reg     = word(rec + 16u);
                const uint8_t  mask    = p[rec + 20u];
                if (nameOff >= bytes || !std::memchr(p + start + 8u + nameOff, 0, bytes - nameOff)) return false;
                if (sysVal != 0u || compTy != 3u || (mask & 7u) != 7u) continue;
                const char* semName = reinterpret_cast<const char*>(p + start + 8u + nameOff);
                if (!std::strcmp(semName, "TEXCOORD")) {
                    if (semIdx == 0u) { posInputReg = reg; posInputMask = mask; }
                    if (semIdx == 1u) { normalInputReg = reg; normalInputMask = mask; }
                } else if (!std::strcmp(semName, "NORMAL") && semIdx == 0u && normalInputReg == ~0u) {
                    normalInputReg = reg; normalInputMask = mask;
                }
            }
        }
    }
    if (!shexChunk || !osgnChunk || shexBytes < 8u || (shexBytes % 4u) != 0u) return false;
    if (word(shexChunk + 8u) != 0x50u || word(shexChunk + 12u) != shexBytes / 4u) return false;

    // Expand OSGN now (also validates single SV_Target0 invariant).
    std::vector<uint8_t> newOsgnPayload;
    if (!BuildExpandedOsgnChunk(p + osgnChunk + 8u, osgnBytes, newOsgnPayload)) return false;

    // Step 2: Disassemble SHEX instruction stream & inspect declarations.
    Words code(shexBytes / 4u);
    std::memcpy(code.data(), p + shexChunk + 8u, shexBytes);

    struct Inst { size_t start; size_t len; uint32_t op; };
    std::vector<Inst> insts;
    insts.reserve(code.size() / 4u);

    uint32_t temps = 0u;
    size_t dclTempsInstIdx = ~size_t(0);
    size_t lastDclCbInstIdx = ~size_t(0);
    size_t lastDclOutInstIdx = ~size_t(0);
    size_t dclEndInstIdx = 0u;
    uint32_t usedCbMask = 0u;
    uint32_t lightCbMask = 0u;
    bool hasColorOut0 = false;
    bool hasRet = false;
    bool hasDiscard = false;
    bool hasOMask = false;
    bool posDeclared = false;
    bool normalDeclared = false;
    // Full 128-slot resource bitmasks (t0..t127) so CS2's t32..t127 cubemaps (e.g. t51),
    // t5 texture2darray BRDF LUT, and 2D BRDF LUTs are always tracked and stubbed!
    uint64_t tex2dMask[2]{};
    uint64_t tex2dArrayMask[2]{};
    uint64_t cubeMask[2]{};
    uint64_t cubeArrayMask[2]{};
    auto setBit128 = [](uint64_t m[2], uint32_t slot) {
        if (slot < 128u) m[slot >> 6u] |= (1ull << (slot & 63u));
    };
    auto testBit128 = [](const uint64_t m[2], uint32_t slot) -> bool {
        return slot < 128u && ((m[slot >> 6u] & (1ull << (slot & 63u))) != 0ull);
    };

    for (size_t i = 2u; i < code.size();) {
        const uint32_t tok = code[i];
        const uint32_t op = tok & 0x7FFu;
        size_t len = (tok >> 24u) & 0x7Fu;
        if (op == kOpCustomData) {
            if (i + 1u >= code.size()) return false;
            len = code[i + 1u];
            if (len < 2u) return false;
        }
        if (!len || len > code.size() - i) return false;
        // Fail closed on subroutines, interfaces, or conditional returns.
        if (op == kOpCall || op == kOpCallC || op == kOpRetC || op == kOpFCall) return false;

        const size_t idx = insts.size();
        insts.push_back({i, len, op});

        if (op == kOpDiscard) hasDiscard = true;
        if (op == kOpRet) {
            if (len != 1u) return false;
            hasRet = true;
        }
        if (op == kOpDclTemps) {
            if (len != 2u || temps != 0u) return false;
            temps = code[i + 1u];
            dclTempsInstIdx = idx;
        }
        if (op == kOpDclCb && len >= 4u) {
            const uint32_t slot = code[i + 2u];
            const uint32_t rows = code[i + 3u];
            if (slot < 16u) {
                usedCbMask |= (1u << slot);
                // CS2 PerViewLightingConstantBuffer (1990/1992 rows) lives on cb3 OR cb11!
                if (rows >= 1946u) lightCbMask |= (1u << slot);
            }
            lastDclCbInstIdx = idx;
        }
        if (op == kOpDclResource && len >= 4u) {
            const uint32_t dim = (tok >> 11u) & 0x1Fu;
            const uint32_t slot = code[i + 2u];
            // Verified against Windows SDK fxc.exe SM5.0 D3D10_SB_RESOURCE_DIMENSION:
            //   3 = TEXTURE2D, 6 = TEXTURECUBE, 8 = TEXTURE2DARRAY, 10 = TEXTURECUBEARRAY
            if (dim == 3u)       setBit128(tex2dMask, slot);
            else if (dim == 6u)  setBit128(cubeMask, slot);
            else if (dim == 8u)  setBit128(tex2dArrayMask, slot);
            else if (dim == 10u) setBit128(cubeArrayMask, slot);
        }
        if ((op == kOpDclInputPs || op == kOpDclInputPsSgv || op == kOpDclInputPsSiv) && len >= 3u) {
            if (code[i + 2u] == posInputReg) posDeclared = true;
            if (code[i + 2u] == normalInputReg) normalDeclared = true;
        }
        if (op == kOpDclOutput) {
            if (len == 3u && (code[i + 1u] & ~0xF0u) == 0x00102002u && ((code[i + 1u] >> 4u) & 0xFu) != 0u && code[i + 2u] == 0u) {
                hasColorOut0 = true;
                lastDclOutInstIdx = idx;
            } else if (len == 2u) {
                // Allow SM5 system output declarations using kOpDclOutput:
                //   15 = oMask (SV_Coverage), 12/26/27 = oDepth / oDepthGE / oDepthLE (SV_Depth*)
                const uint32_t opType = (code[i + 1u] >> 12u) & 0xFFu;
                if (opType == 15u) {
                    hasOMask = true;
                } else if (opType == 12u || opType == 26u || opType == 27u) {
                    // Preserve SV_Depth* untouched!
                } else {
                    return false;
                }
            } else {
                return false; // Unexpected output register (existing MRT).
            }
        }
        if (op == kOpDclOutputSgv || op == kOpDclOutputSiv) {
            if (len >= 2u && ((code[i + 1u] >> 12u) & 0xFFu) == 15u) hasOMask = true; // oMask
        }
        if (op == kOpCustomData || (op >= 88u && op <= 106u) || (op >= 143u && op <= 162u)) {
            dclEndInstIdx = idx + 1u;
        }
        i += len;
    }

    if (!hasColorOut0 || !hasRet || !temps || temps > 4087u || dclTempsInstIdx == ~size_t(0)) return false;

    // Choose a guaranteed-free CB slot for our 16-byte G-Buffer metadata (default cb10).
    uint32_t metaCbSlot = ~0u;
    for (uint32_t cand : {10u, 11u, 12u, 13u, 9u, 8u}) {
        if ((usedCbMask & (1u << cand)) == 0u) { metaCbSlot = cand; break; }
    }
    if (metaCbSlot == ~0u) return false;

    // Allocate 8 fresh scratch temps:
    //   rGb0: World Shading Normal (.xyz) + Linear Roughness (.w)
    //   rGb1: DiffuseColor (.xyz) + Pre-SSAO Material AO (.w)
    //   rGb2: SpecularF0 (.xyz) + Direct Metallic (.w, 0 = recover algebraically)
    //   rTmp0..rTmp2: Scratch for deriv_rtx_fine / deriv_rty_fine octahedral N_g & o0.a capture
    //   rAlpha: Captured final o0.a (.w) routed into o1.a/o2.a/o3.a when cb{metaCbSlot}[0].y != 0 (decal blend!)
    const uint32_t rGb0   = temps + 0u;
    const uint32_t rGb1   = temps + 1u;
    const uint32_t rGb2   = temps + 2u;
    const uint32_t rTmp0  = temps + 3u;
    const uint32_t rTmp1  = temps + 4u;
    const uint32_t rTmp2  = temps + 5u;
    const uint32_t rAlpha = temps + 6u;
    const uint32_t rCloth = temps + 7u; // .x: the material's cloth mask (0 in shaders without cloth)
    const uint32_t newTemps = temps + 8u;

    // Step 3: Unconditional (ifDepth==0 && loopDepth==0) Dataflow Anchor Discovery & Lighting Stubs.
    // Verified against live CS2 de_inferno SM5.0 shaders:
    //   - Pre-lighting PBR split: add rInvM, -rM, 1.0; mul rDiff, rInvM, rBase; add rD, rBase, -F0; mad rF0, rM, rD, F0
    //   - Geometric roughness AA: mul r, r, 0.333; exp r, r; max rRough, r, rRaw  (+ cb3[1945].w clamp)
    //   - Sun DP3 shading normal: dp3 _, cb3[1945].xyz, rN
    //   - Post-loop epilogue:     mad rTotDiff, rInd, rMatAo, rDirDiff; mul/mad rOut, rTotDiff, rDiff [, rSpec]
    //   - Multi-scatter F0:       mad _, rF0, rScale, l(1,1,1)
    //   - All captured PBR snapshots execute unconditionally at ifDepth==0 && loopDepth==0 so
    //     shadowed / back-lit pixels NEVER miss DiffuseColor, Roughness, or SpecularF0!
    struct ValueCapture {
        bool     found     = false;
        bool     afterInst = false; // false = snapshot BEFORE instIdx, true = snapshot AFTER instIdx
        size_t   instIdx   = 0;
        uint32_t opType    = 0u;    // 0 = temp register, 8 = constant buffer
        uint32_t reg       = 0u;    // temp index or CB slot
        uint32_t cbRow     = 0u;    // CB row when opType == 8
        uint32_t swizzle   = 0xE4u; // Canonical swizzle for vec3
        uint32_t scalar    = 0u;    // Component index (0..3) for scalar
    };

    ValueCapture capNormal;
    ValueCapture capDiffuse;
    ValueCapture capRoughness;
    ValueCapture capSpecF0;
    ValueCapture capMatAo;
    ValueCapture capMetallic;
    ValueCapture capCloth;
    // csgo_character paints over the diffuse colour after working it out (water, then the iris of an eye). Each of these
    // is a lerp into the captured register, so the colour is copied again after it. Without them eyes are plain white.
    std::vector<size_t> diffuseBlendInsts;
    uint32_t            diffuseRegMask = 0u; // lanes still holding the captured colour (0 = no longer followed)

    struct StubSampleSite {
        size_t   instIdx  = 0;
        uint32_t keepMask = 0u; // RT_GBUF_KEEP_NATIVE_* bitmask gating native execution in cb{metaCbSlot}[0].z
    };
    std::vector<size_t>         lampLoopHeads;       // Clustered lamp loop headers -> breakc_z on RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS
    std::vector<StubSampleSite> stubSampleInsts;     // Lightmap/probe/cubemap samples -> gated on per-slot RT_GBUF_KEEP_NATIVE_*
    std::vector<size_t>         sunRadianceInsts;    // Sun radiance MUL/MADs -> gated on RT_GBUF_KEEP_NATIVE_DIRECT_SUN
    std::vector<size_t>         ambientFillInsts;    // cb3[18].xyz ambient fill mov/mad -> gated on RT_GBUF_KEEP_NATIVE_GI
    std::vector<size_t>         specNormDivInsts;    // Cubemap specular occlusion div (irradLuma/probeLuma) -> 1.0 when GI suppressed
    size_t fogGuardInstIdx = ~size_t(0);
    size_t fogGuardEndIdx  = ~size_t(0);

    // Per-channel 4-bit live taint masks (writing r0.x NEVER wipes out r0.yzw!).
    std::vector<uint8_t> diffMask(temps, 0u);
    std::vector<uint8_t> indMask(temps, 0u);
    std::vector<uint8_t> cubeMaskReg(temps, 0u);
    std::vector<uint8_t> brdfMaskReg(temps, 0u);
    std::vector<uint8_t> kullaKdMask(temps, 0u);
    std::vector<size_t>  lastDefInst(temps, ~size_t(0));
    std::vector<std::array<size_t, 4>> lastTopDefLane(temps, {~size_t(0), ~size_t(0), ~size_t(0), ~size_t(0)});
    // Track `add rDst.c, -rSrc.k, l(1.0)` (and csgo_character `pow(1-M, cb0[7].w)`) strictly BEFORE lighting!
    struct OneMinusInfo { bool valid = false; size_t defIdx = 0; uint32_t srcType = 0; uint32_t srcReg = 0; uint32_t srcRow = 0; uint32_t srcLane = 0; };
    std::vector<std::array<OneMinusInfo, 4>> oneMinusInfo(temps);

    // Match cb3 OR any declared >=1946-row lighting CB (CS2 uses cb3 or cb11!).
    auto isLightCb = [&](uint32_t slot) -> bool {
        return slot < 16u && (((lightCbMask | (1u << 3u)) & (1u << slot)) != 0u);
    };

    size_t ssaoGuardStart   = ~size_t(0), ssaoGuardEnd   = ~size_t(0);
    size_t screenShadStart  = ~size_t(0), screenShadEnd  = ~size_t(0);
    size_t lightingStartIdx = ~size_t(0);
    size_t kullaStartIdx    = ~size_t(0);

    // Helper: detect `if_nz cb[slot][row].c` directly OR `ne rTmp, cb[slot][row].c, l(0); if_nz rTmp`.
    auto matchCbBranch = [&](size_t idx, uint32_t reqSlot, uint32_t reqRow /* ~0u = any */, uint32_t reqComp /* ~0u = any */) -> bool {
        const auto& ins = insts[idx];
        if (ins.op != kOpIf || ((code[ins.start] >> 18u) & 1u) == 0u) return false; // require if_nz
        std::vector<Operand> bops;
        if (!ParseOperands(code, ins.start, ins.len, bops) || bops.size() != 1u) return false;
        if (bops[0].type == 8u && bops[0].index == reqSlot && (reqRow == ~0u || bops[0].row == reqRow)) {
            if (reqComp == ~0u || ExtractLaneSwizzle(code[bops[0].start], 0u) == reqComp) return true;
        }
        if (bops[0].type == 0u && idx > dclEndInstIdx) {
            const auto& prev = insts[idx - 1u];
            if (prev.op == 57u /* ne */) {
                std::vector<Operand> pops;
                if (ParseOperands(code, prev.start, prev.len, pops) && pops.size() == 3u &&
                    pops[0].type == 0u && pops[0].index == bops[0].index) {
                    for (unsigned s = 1u; s <= 2u; ++s) {
                        if (pops[s].type == 8u && pops[s].index == reqSlot &&
                            (reqRow == ~0u || pops[s].row == reqRow) &&
                            (reqComp == ~0u || ExtractLaneSwizzle(code[pops[s].start], 0u) == reqComp)) {
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    };

    // Pre-scan fog guard (cb0[k].c enclosing cb4[25|33] opacity MUL without ld_structured),
    // SSAO guard (cb4[1].x containing t7), and Screen-Space Shadow guard (cb4[1].y containing sample_l).
    for (size_t idx = dclEndInstIdx; idx < insts.size(); ++idx) {
        if (fogGuardInstIdx == ~size_t(0) && matchCbBranch(idx, 0u, ~0u, ~0u)) {
            unsigned depth = 1u; bool opacity = false, closed = false, lighting = false;
            size_t closeIdx = ~size_t(0);
            for (size_t k = idx + 1u; k < insts.size(); ++k) {
                const auto& nk = insts[k];
                if (nk.op == kOpIf) ++depth;
                if (nk.op == kOpEndIf && !--depth) { closed = true; closeIdx = k; break; }
                if (nk.op == kOpLdStructured) lighting = true;
                if (nk.op == kOpMul) {
                    std::vector<Operand> mops;
                    if (ParseOperands(code, nk.start, nk.len, mops)) {
                        for (size_t oi = 1u; oi < mops.size(); ++oi) {
                            if (mops[oi].type == 8u && mops[oi].index == 4u &&
                                (mops[oi].row == 25u || mops[oi].row == 33u)) {
                                opacity = true;
                            }
                        }
                    }
                }
            }
            if (closed && opacity && !lighting) {
                fogGuardInstIdx = idx;
                fogGuardEndIdx  = closeIdx;
            }
        }
        if (ssaoGuardStart == ~size_t(0) && matchCbBranch(idx, 4u, 1u, 0u)) {
            unsigned depth = 1u; bool hasT7 = false;
            for (size_t k = idx + 1u; k < insts.size(); ++k) {
                const auto& nk = insts[k];
                if (nk.op == kOpIf) ++depth;
                if (nk.op == kOpEndIf && !--depth) {
                    if (hasT7) { ssaoGuardStart = idx; ssaoGuardEnd = k; }
                    break;
                }
                if (nk.op >= kOpSample && nk.op <= kOpSampleB) {
                    std::vector<Operand> sops;
                    if (ParseOperands(code, nk.start, nk.len, sops) && sops.size() >= 3u &&
                        sops[2].type == 7u && sops[2].index == 7u) {
                        hasT7 = true;
                    }
                }
            }
        }
        if (screenShadStart == ~size_t(0) && matchCbBranch(idx, 4u, 1u, 1u)) {
            unsigned depth = 1u; bool hasSampleL = false;
            for (size_t k = idx + 1u; k < insts.size(); ++k) {
                const auto& nk = insts[k];
                if (nk.op == kOpIf) ++depth;
                if (nk.op == kOpEndIf && !--depth) {
                    if (hasSampleL) { screenShadStart = idx; screenShadEnd = k; }
                    break;
                }
                if (nk.op == kOpSampleL) hasSampleL = true;
            }
        }
    }

    auto isCubeResourceSlot = [&](uint32_t slot) -> bool {
        return testBit128(cubeMask, slot) || testBit128(cubeArrayMask, slot);
    };
    // Exact 5-bit orthogonal keep-mask per lighting resource (#327/#331):
    //   t1 (baked direct lightmap) & probeOcclusionSlot -> RT_GBUF_KEEP_NATIVE_DIRECT_SUN (0x01)
    //   t2 (baked indirect irradiance) & probeSlot      -> RT_GBUF_KEEP_NATIVE_GI (0x04)
    //   t3 (directional / bent-normal lightmap)         -> DIRECT_SUN | GI (0x05) so t1 never reads (0,0,0) bent normal
    //   cube / cubeArray reflections                    -> RT_GBUF_KEEP_NATIVE_SPEC (0x08)
    auto lightingResourceKeepMask = [&](uint32_t slot) -> uint32_t {
        uint32_t mask = 0u;
        if (slot == 1u && (sunAbi.lightmapArrayMask & 1u)) mask |= RT_GBUF_KEEP_NATIVE_DIRECT_SUN;
        if (slot == 2u && (sunAbi.lightmapArrayMask & 2u)) mask |= RT_GBUF_KEEP_NATIVE_GI;
        if (slot == 3u && (sunAbi.lightmapArrayMask & 4u)) mask |= (RT_GBUF_KEEP_NATIVE_DIRECT_SUN | RT_GBUF_KEEP_NATIVE_GI);
        if (sunAbi.probeSlot && slot == sunAbi.probeSlot) mask |= RT_GBUF_KEEP_NATIVE_GI;
        if (sunAbi.probeOcclusionSlot && slot == sunAbi.probeOcclusionSlot) mask |= RT_GBUF_KEEP_NATIVE_DIRECT_SUN;
        if (isCubeResourceSlot(slot)) mask |= RT_GBUF_KEEP_NATIVE_SPEC;
        return mask;
    };
    auto isLightingResourceSlot = [&](uint32_t slot) -> bool {
        return lightingResourceKeepMask(slot) != 0u;
    };

    auto captureVec3FromOperand = [&](ValueCapture& cap, size_t atIdx, const Operand& opd, uint32_t dstMask, bool after = false, bool allowBroadcast = false) -> bool {
        if (opd.type != 0u && opd.type != 8u) return false;
        if (opd.type == 0u && opd.index >= temps) return false;
        if (opd.type == 8u && opd.row == ~0u) return false;
        const uint32_t swiz = PackThreeLaneSwizzle(code[opd.start], dstMask);
        const bool isBroadcastScalar =
            ((swiz & 3u) == ((swiz >> 2u) & 3u)) &&
            (((swiz >> 2u) & 3u) == ((swiz >> 4u) & 3u));
        if (isBroadcastScalar && !allowBroadcast) return false;
        cap.found     = true;
        cap.afterInst = after;
        cap.instIdx   = atIdx;
        cap.opType    = opd.type;
        cap.reg       = opd.index;
        cap.cbRow     = opd.row;
        cap.swizzle   = swiz;
        return true;
    };

    auto captureScalarFromOperand = [&](ValueCapture& cap, size_t atIdx, const Operand& opd, uint32_t laneHint, bool after = false) -> bool {
        if (opd.type != 0u && opd.type != 8u) return false;
        if (opd.type == 0u && opd.index >= temps) return false;
        if (opd.type == 8u && opd.row == ~0u) return false;
        cap.found     = true;
        cap.afterInst = after;
        cap.instIdx   = atIdx;
        cap.opType    = opd.type;
        cap.reg       = opd.index;
        cap.cbRow     = opd.row;
        cap.scalar    = ExtractLaneSwizzle(code[opd.start], laneHint);
        return true;
    };

    auto isOperandNegated = [&](const Operand& opd) -> bool {
        return (code[opd.start] & 0x80000000u) != 0u && (opd.start + 1u < opd.end) &&
               ((code[opd.start + 1u] & 0x40u) != 0u);
    };

    auto readImmFloat = [&](const Operand& opd, uint32_t lane, float& valOut) -> bool {
        if (opd.type != 4u) return false;
        const uint32_t comps = (code[opd.start] & 3u) == 1u ? 1u : (code[opd.start] & 3u) == 2u ? 4u : 0u;
        if (!comps) return false;
        const size_t valIdx = opd.start + 1u + (comps == 1u ? 0u : (lane & 3u));
        if (valIdx >= opd.end) return false;
        std::memcpy(&valOut, &code[valIdx], 4u);
        return std::isfinite(valOut);
    };

    auto srcHasTaint = [&](const std::vector<uint8_t>& maskArr, const Operand& opd, uint32_t dstMask) -> bool {
        if (opd.type != 0u || opd.index >= temps) return false;
        const uint8_t m = maskArr[opd.index];
        if (!m) return false;
        for (uint32_t lane = 0; lane < 4u; ++lane) {
            if (dstMask & (1u << lane)) {
                const uint32_t srcLane = ExtractLaneSwizzle(code[opd.start], lane);
                if (m & (1u << srcLane)) return true;
            }
        }
        return false;
    };

    // Pre-scan exact lightingStartIdx & kullaStartIdx so pre-lighting PBR split (`1 - M`, `mad F0`)
    // NEVER fires inside Kulla-Conty IBL (`1 - dfg.y` -> 0.002 black DiffuseColor bug!) and
    // post-lighting multi-scatter F0 (`mad _, rF0, scale, l(1,1,1)`) NEVER fires pre-lighting!
    {
        std::vector<Operand> pops;
        unsigned preIf = 0u, preLoop = 0u;
        for (size_t idx = dclEndInstIdx; idx < insts.size(); ++idx) {
            const auto& ins = insts[idx];
            if (ins.op == kOpEndIf && preIf > 0u)     --preIf;
            if (ins.op == kOpEndLoop && preLoop > 0u) --preLoop;
            const bool preTop = (preIf == 0u && preLoop == 0u);
            if (ParseOperands(code, ins.start, ins.len, pops)) {
                auto noteLighting = [&]() {
                    if (lightingStartIdx == ~size_t(0)) lightingStartIdx = idx;
                };
                if (preTop && ins.op == kOpDp3 && pops.size() == 3u) {
                    for (unsigned s = 1u; s <= 2u; ++s) {
                        if (pops[s].type == 8u && isLightCb(pops[s].index) && pops[s].row == 1945u) noteLighting();
                    }
                } else if ((ins.op == kOpMul || ins.op == kOpMad) && pops.size() >= 3u) {
                    for (unsigned s = 1u; s <= 2u; ++s) {
                        if (pops[s].type == 8u && isLightCb(pops[s].index) && pops[s].row == 1946u) noteLighting();
                    }
                    // Kulla-Conty multi-scatter average Fresnel: `mad dst, oneMinusF0, l(1/21 = 0.047619), F0`
                    if (ins.op == kOpMad && pops.size() == 4u && !pops.empty() && pops[0].type == 0u) {
                        const uint32_t dm = (code[pops[0].start] >> 4u) & 0xFu;
                        const uint32_t fl = FirstMaskLane(dm);
                        float c1 = 0.0f, c2 = 0.0f;
                        if ((readImmFloat(pops[1], fl, c1) && c1 >= 0.0470f && c1 <= 0.0485f) ||
                            (readImmFloat(pops[2], fl, c2) && c2 >= 0.0470f && c2 <= 0.0485f)) {
                            if (kullaStartIdx == ~size_t(0)) kullaStartIdx = idx;
                            noteLighting();
                        }
                    }
                } else if (ins.op == kOpLoop && idx + 2u < insts.size()) {
                    const auto& next = insts[idx + 1u];
                    const auto& brk  = insts[idx + 2u];
                    if (next.op == 80u /* uge */ && brk.op == kOpBreakC && brk.len == 3u) {
                        std::vector<Operand> lops;
                        if (ParseOperands(code, next.start, next.len, lops) && lops.size() == 3u &&
                            ((lops[2].type == 8u && isLightCb(lops[2].index) && lops[2].row == 19u) ||
                             (lops[1].type == 8u && isLightCb(lops[1].index) && lops[1].row == 19u))) {
                            noteLighting();
                        }
                    }
                } else if ((ins.op == kOpSample || ins.op == kOpSampleL || ins.op == kOpSampleD || ins.op == kOpSampleB) &&
                           pops.size() >= 4u && pops[2].type == 7u && isLightingResourceSlot(pops[2].index)) {
                    noteLighting();
                }
            }
            if (ins.op == kOpIf)   ++preIf;
            if (ins.op == kOpLoop) ++preLoop;
        }
    }

    // Main forward scan with control-flow depth & per-channel taint tracking!
    std::vector<Operand> ops;
    unsigned ifDepth = 0u, loopDepth = 0u;
    size_t roughAaExpInst = ~size_t(0);
    uint32_t roughAaReg = 0u, roughAaLane = 0u;
    bool kullaSeen = false;

    for (size_t idx = dclEndInstIdx; idx < insts.size(); ++idx) {
        const auto& ins = insts[idx];
        const uint32_t op = ins.op;

        if (op == kOpEndIf && ifDepth > 0u)     --ifDepth;
        if (op == kOpEndLoop && loopDepth > 0u) --loopDepth;
        const bool topLevel = (ifDepth == 0u && loopDepth == 0u);
        const bool preLighting = (idx < lightingStartIdx) && (idx < kullaStartIdx) && !capNormal.found;

        // Clustered lamp loop detection (matches cb3[19] OR cb11[19] in uge + breakc_nz):
        if (op == kOpLoop && idx + 2u < insts.size()) {
            const auto& next = insts[idx + 1u];
            const auto& brk  = insts[idx + 2u];
            if (next.op == 80u /* uge */ && brk.op == kOpBreakC && brk.len == 3u) {
                std::vector<Operand> lops;
                if (ParseOperands(code, next.start, next.len, lops) && lops.size() == 3u &&
                    ((lops[2].type == 8u && isLightCb(lops[2].index) && lops[2].row == 19u) ||
                     (lops[1].type == 8u && isLightCb(lops[1].index) && lops[1].row == 19u))) {
                    lampLoopHeads.push_back(idx);
                }
            }
        }

        if (!ParseOperands(code, ins.start, ins.len, ops)) return false;

        const bool hasTempDst  = (!ops.empty() && ops[0].type == 0u && ops[0].index < temps);
        const uint32_t dstReg  = hasTempDst ? ops[0].index : 0u;
        const uint32_t dstMask = hasTempDst ? ((code[ops[0].start] >> 4u) & 0xFu) : 0u;
        uint8_t nextDiffBits    = 0u;
        uint8_t nextIndBits     = 0u;
        uint8_t nextCubeBits    = 0u;
        uint8_t nextBrdfBits    = 0u;
        uint8_t nextKullaKdBits = 0u;
        bool preservedOneMinus  = false;

        // The cloth mask of csgo_character (F_CLOTH_SHADING). Its sheen step is the same in every permutation:
        //   sqrt s.<3>, base;  mul s, s, cbTint;  mul_sat s, s, cbScale;  add d, s, -f0;  mad f0, mask.ssss, d, f0
        if (!capCloth.found && op == kOpSqrt && hasTempDst && PopCount4(dstMask) == 3u && idx + 4u < insts.size() &&
            insts[idx + 1u].op == kOpMul && insts[idx + 2u].op == kOpMul &&
            insts[idx + 3u].op == kOpAdd && insts[idx + 4u].op == kOpMad) {
            std::vector<Operand> tint, scale, mix;
            if (ParseOperands(code, insts[idx + 1u].start, insts[idx + 1u].len, tint) && tint.size() == 3u &&
                ParseOperands(code, insts[idx + 2u].start, insts[idx + 2u].len, scale) && scale.size() == 3u &&
                ParseOperands(code, insts[idx + 4u].start, insts[idx + 4u].len, mix) && mix.size() == 4u &&
                (tint[1].type == 8u || tint[2].type == 8u) && (scale[1].type == 8u || scale[2].type == 8u) &&
                mix[0].type == 0u && mix[1].type == 0u && mix[1].index < temps) {
                const uint32_t mixMask = (code[mix[0].start] >> 4u) & 0xFu;
                if (PopCount4(mixMask) == 3u) {
                    uint32_t al0, al1, al2;
                    ActiveLanes3(mixMask, al0, al1, al2);
                    const uint32_t l0 = ExtractLaneSwizzle(code[mix[1].start], al0);
                    if (l0 == ExtractLaneSwizzle(code[mix[1].start], al1) &&
                        l0 == ExtractLaneSwizzle(code[mix[1].start], al2)) {
                        capCloth.found   = true;
                        capCloth.instIdx = idx + 4u;
                        capCloth.reg     = mix[1].index;
                        capCloth.scalar  = l0;
                    }
                }
            }
        }

        // Follow `add d, x, -diff;  mad diff, w.ssss, d, diff` until anything else writes the diffuse register.
        if (diffuseRegMask && hasTempDst && dstReg == capDiffuse.reg) {
            if (dstMask & diffuseRegMask) {
                bool blend = op == kOpMad && ops.size() == 4u && dstMask == diffuseRegMask && ops[3].type == 0u &&
                             ops[3].index == dstReg && !isOperandNegated(ops[3]) &&
                             PackThreeLaneSwizzle(code[ops[3].start], dstMask) == capDiffuse.swizzle;
                if (blend) {
                    blend = false;
                    for (unsigned s = 1u; s <= 2u && !blend; ++s) {
                        if (ops[s].type != 0u || ops[s].index >= temps || lastDefInst[ops[s].index] == ~size_t(0)) continue;
                        const auto& def = insts[lastDefInst[ops[s].index]];
                        std::vector<Operand> diff;
                        if ((def.op != kOpAdd && def.op != kOpMad) || !ParseOperands(code, def.start, def.len, diff)) continue;
                        for (size_t o = 1u; o < diff.size(); ++o)
                            blend = blend || (diff[o].type == 0u && diff[o].index == dstReg && isOperandNegated(diff[o]));
                    }
                }
                if (blend) diffuseBlendInsts.push_back(idx);
                else       diffuseRegMask = 0u;
            }
        }

        // ---- Pre-lighting CS2 PBR Split Detection (STRICTLY preLighting & topLevel!) ----
        if (topLevel && hasTempDst && preLighting) {
            // 1. Track `add rDst.c, -rM.k, l(1.0)` (1.0 - Metallic)
            if (op == kOpAdd && ops.size() == 3u && PopCount4(dstMask) == 1u) {
                const uint32_t lane = FirstMaskLane(dstMask);
                oneMinusInfo[dstReg][lane] = {};
                for (unsigned s = 1u; s <= 2u; ++s) {
                    float immVal = 0.0f;
                    const auto& negOp = ops[3u - s];
                    if (readImmFloat(ops[s], lane, immVal) && std::fabs(immVal - 1.0f) < 1e-4f &&
                        isOperandNegated(negOp) && (negOp.type == 0u || negOp.type == 8u)) {
                        oneMinusInfo[dstReg][lane] = {
                            true, idx, negOp.type, negOp.index, negOp.row,
                            ExtractLaneSwizzle(code[negOp.start], lane)
                        };
                        preservedOneMinus = true;
                        break;
                    }
                }
            }
            // 1b. Propagate oneMinusInfo through csgo_character `pow(max(1 - M, eps), cb0[7].w)`:
            //     `mov`/`max`/`min`/`log`/`mul`/`exp` on 1-lane scalar strictly BEFORE lighting!
            if ((op == kOpLog || op == kOpExp || op == kOpMov) && ops.size() == 2u && PopCount4(dstMask) == 1u &&
                ops[1].type == 0u && ops[1].index < temps) {
                const uint32_t dLane = FirstMaskLane(dstMask);
                const uint32_t sLane = ExtractLaneSwizzle(code[ops[1].start], dLane);
                if (oneMinusInfo[ops[1].index][sLane].valid) {
                    oneMinusInfo[dstReg][dLane] = oneMinusInfo[ops[1].index][sLane];
                    preservedOneMinus = true;
                }
            } else if ((op == kOpMul || op == kOpMax || op == kOpMin) && ops.size() == 3u && PopCount4(dstMask) == 1u) {
                const uint32_t dLane = FirstMaskLane(dstMask);
                for (unsigned s = 1u; s <= 2u; ++s) {
                    if (ops[s].type == 0u && ops[s].index < temps) {
                        const uint32_t sLane = ExtractLaneSwizzle(code[ops[s].start], dLane);
                        if (oneMinusInfo[ops[s].index][sLane].valid) {
                            oneMinusInfo[dstReg][dLane] = oneMinusInfo[ops[s].index][sLane];
                            preservedOneMinus = true;
                            break;
                        }
                    }
                }
            }
            // 2. Match `mul rDiff.<3>, rInvM.cccc, rBase.<3>` -> DiffuseColor + Direct Metallic!
            if (op == kOpMul && ops.size() == 3u && PopCount4(dstMask) == 3u) {
                uint32_t al0, al1, al2;
                ActiveLanes3(dstMask, al0, al1, al2);
                for (unsigned s = 1u; s <= 2u; ++s) {
                    const auto& invOp  = ops[s];
                    const auto& baseOp = ops[3u - s];
                    if (invOp.type == 0u && invOp.index < temps && (baseOp.type == 0u || baseOp.type == 8u)) {
                        const uint32_t l0 = ExtractLaneSwizzle(code[invOp.start], al0);
                        const uint32_t l1 = ExtractLaneSwizzle(code[invOp.start], al1);
                        const uint32_t l2 = ExtractLaneSwizzle(code[invOp.start], al2);
                        if (l0 == l1 && l1 == l2 && oneMinusInfo[invOp.index][l0].valid) {
                            // Verify baseOp is a 3-channel RGB value (not broadcast scalar)
                            const uint32_t baseSwiz = PackThreeLaneSwizzle(code[baseOp.start], dstMask);
                            const bool baseIsVec3 = !(((baseSwiz & 3u) == ((baseSwiz >> 2u) & 3u)) &&
                                                      (((baseSwiz >> 2u) & 3u) == ((baseSwiz >> 4u) & 3u)));
                            if (baseIsVec3) {
                                // Capture DiffuseColor RIGHT AFTER this mul!
                                capDiffuse.found     = true;
                                capDiffuse.afterInst = true;
                                capDiffuse.instIdx   = idx;
                                capDiffuse.opType    = 0u;
                                capDiffuse.reg       = dstReg;
                                capDiffuse.swizzle   = PackThreeLaneSwizzle(0x00100E46u, dstMask);
                                diffuseBlendInsts.clear();
                                diffuseRegMask = dstMask;
                                // Capture Metallic RIGHT BEFORE the `add 1 - M` instruction!
                                const auto& om = oneMinusInfo[invOp.index][l0];
                                capMetallic.found     = true;
                                capMetallic.afterInst = false;
                                capMetallic.instIdx   = om.defIdx;
                                capMetallic.opType    = om.srcType;
                                capMetallic.reg       = om.srcReg;
                                capMetallic.cbRow     = om.srcRow;
                                capMetallic.scalar    = om.srcLane;
                                break;
                            }
                        }
                    }
                }
            }
            // 3. Match `mad rF0.<3>, rM.cccc, rDelta.<3>, l(0.04|0.02)` -> exact SpecularF0!
            if (op == kOpMad && ops.size() == 4u && PopCount4(dstMask) == 3u && !capSpecF0.found) {
                float f0a = 0.0f, f0b = 0.0f, f0c = 0.0f;
                uint32_t al0, al1, al2;
                ActiveLanes3(dstMask, al0, al1, al2);
                if (readImmFloat(ops[3], al0, f0a) &&
                    readImmFloat(ops[3], al1, f0b) &&
                    readImmFloat(ops[3], al2, f0c) &&
                    f0a >= 0.015f && f0a <= 0.085f &&
                    std::fabs(f0a - f0b) < 1e-4f && std::fabs(f0b - f0c) < 1e-4f) {
                    capSpecF0.found     = true;
                    capSpecF0.afterInst = true;
                    capSpecF0.instIdx   = idx;
                    capSpecF0.opType    = 0u;
                    capSpecF0.reg       = dstReg;
                    capSpecF0.swizzle   = PackThreeLaneSwizzle(0x00100E46u, dstMask);
                }
            }
        }
        // 4. Match CS2 AdjustRoughnessByGeometricNormal: mul r, r, l(0.333) -> exp r, r -> max rFinal(.x or .xy), r, rRaw
        //    Handles BOTH 1-lane isotropic (`max r0.w`) AND 2-lane anisotropic (`max r1.xy` / `max r10.xy` / `max r0.zw`)!
        if (topLevel && hasTempDst && idx < kullaStartIdx) {
            if (op == kOpExp && ops.size() == 2u && PopCount4(dstMask) == 1u && idx > dclEndInstIdx) {
                const auto& prev = insts[idx - 1u];
                if (prev.op == kOpMul) {
                    std::vector<Operand> pops;
                    if (ParseOperands(code, prev.start, prev.len, pops) && pops.size() == 3u) {
                        const uint32_t lane = FirstMaskLane(dstMask);
                        float c1 = 0.0f, c2 = 0.0f;
                        if ((readImmFloat(pops[1], lane, c1) && c1 > 0.32f && c1 < 0.35f) ||
                            (readImmFloat(pops[2], lane, c2) && c2 > 0.32f && c2 < 0.35f)) {
                            roughAaExpInst = idx;
                            roughAaReg     = dstReg;
                            roughAaLane    = lane;
                        }
                    }
                }
            }
            const uint32_t maxLanes = PopCount4(dstMask);
            if (op == kOpMax && ops.size() == 3u && maxLanes >= 1u && maxLanes <= 2u &&
                roughAaExpInst != ~size_t(0) && idx > roughAaExpInst && idx <= roughAaExpInst + 6u) {
                const uint32_t lane = FirstMaskLane(dstMask);
                bool usesAa = false;
                for (unsigned s = 1u; s <= 2u; ++s) {
                    if (ops[s].type == 0u && ops[s].index == roughAaReg &&
                        ExtractLaneSwizzle(code[ops[s].start], lane) == roughAaLane) {
                        usesAa = true; break;
                    }
                }
                if (usesAa) {
                    capRoughness.found     = true;
                    capRoughness.afterInst = true;
                    capRoughness.instIdx   = idx;
                    capRoughness.opType    = 0u;
                    capRoughness.reg       = dstReg;
                    capRoughness.scalar    = lane;
                    roughAaExpInst = ~size_t(0);
                }
            }
        }

        // Anchor 1: World Shading Normal `N` from top-level sun direction DP3 rN.c, cb{3|11}[1945].xyz, rM.<3>
        // Strictly topLevel so nested untaken `if` branches (e.g. snow/decal helper) NEVER hijack N to (0,0,1)!
        if (topLevel && op == kOpDp3 && ops.size() == 3u && !capNormal.found) {
            for (unsigned s = 1u; s <= 2u; ++s) {
                const auto& cb = ops[s];
                const auto& other = ops[3u - s];
                if (cb.type == 8u && isLightCb(cb.index) && cb.row == 1945u) {
                    if (captureVec3FromOperand(capNormal, idx, other, 0x7u, false)) break;
                }
            }
        }

        // Secondary Roughness Anchor: `max rDst.c, rRough.c, cb{3|11}[1945].w` (CS2 sun min-roughness clamp!)
        // Hoist snapshot to rRough's exact per-lane unconditional top-level definition (NEVER emit inside if_nz!).
        if (op == kOpMax && ops.size() == 3u && !capRoughness.found) {
            const uint32_t mLane = hasTempDst ? FirstMaskLane(dstMask) : 0u;
            for (unsigned s = 1u; s <= 2u; ++s) {
                const auto& cb = ops[s];
                const auto& other = ops[3u - s];
                if (cb.type == 8u && isLightCb(cb.index) && cb.row == 1945u &&
                    ExtractLaneSwizzle(code[cb.start], mLane) == 3u /* .w */ &&
                    other.type == 0u && other.index < temps) {
                    const uint32_t srcLane = ExtractLaneSwizzle(code[other.start], mLane);
                    const size_t topDef = lastTopDefLane[other.index][srcLane];
                    if (topDef != ~size_t(0)) {
                        capRoughness.found     = true;
                        capRoughness.afterInst = true;
                        capRoughness.instIdx   = topDef;
                        capRoughness.opType    = 0u;
                        capRoughness.reg       = other.index;
                        capRoughness.scalar    = srcLane;
                    } else if (topLevel) {
                        captureScalarFromOperand(capRoughness, idx, other, mLane, false);
                    }
                    break;
                }
            }
        }

        // Sun radiance MUL/MAD rN.<3>, rM.scalar, cb{3|11}[1946].xyz [, rAdd]
        if ((op == kOpMul || op == kOpMad) && ops.size() >= 3u && hasTempDst) {
            bool isSunRad = false;
            for (unsigned s = 1u; s <= 2u; ++s) {
                if (ops[s].type == 8u && isLightCb(ops[s].index) && ops[s].row == 1946u) {
                    isSunRad = true; break;
                }
            }
            if (isSunRad) {
                sunRadianceInsts.push_back(idx);
                nextDiffBits = static_cast<uint8_t>(dstMask);
            }
        }

        // Ambient fill cb{3|11}[18].xyz in mov / mad (stub to 0 so ambient fill never leaks into Emissive!)
        if ((op == kOpMov || op == kOpMad) && hasTempDst && PopCount4(dstMask) >= 3u) {
            const size_t cbOpIdx = (op == kOpMov) ? 1u : 3u;
            if (ops.size() > cbOpIdx && ops[cbOpIdx].type == 8u &&
                isLightCb(ops[cbOpIdx].index) && ops[cbOpIdx].row == 18u) {
                ambientFillInsts.push_back(idx);
                nextDiffBits = static_cast<uint8_t>(dstMask);
            }
        }

        // CS2 cubemap specular occlusion normalization (100% of CS2 probe shaders):
        //   mad rMax, rRough, cb{3|11}[6].x, cb{3|11}[6].y
        //   max rMax, rMax, l(1.0)
        //   div rScale, rIrradLuma, rProbeLuma
        //   min rScale, rMax, rScale
        // When native GI is suppressed (Eevee: SPEC=1, GI=0), rIrradLuma == 0 crushes t10
        // cubemap specular to 0.0 on metals/puddles; gate this div on RT_GBUF_KEEP_NATIVE_GI
        // with neutral 1.0 fallback so native cubemap reflections remain intact!
        if (op == kOpDiv && ops.size() == 3u && hasTempDst && PopCount4(dstMask) == 1u &&
            idx >= dclEndInstIdx + 2u && idx + 1u < insts.size() &&
            insts[idx - 2u].op == kOpMad && insts[idx - 1u].op == kOpMax && insts[idx + 1u].op == kOpMin) {
            std::vector<Operand> mOps, xOps, nOps;
            if (ParseOperands(code, insts[idx - 2u].start, insts[idx - 2u].len, mOps) && mOps.size() == 4u &&
                ParseOperands(code, insts[idx - 1u].start, insts[idx - 1u].len, xOps) && xOps.size() == 3u &&
                ParseOperands(code, insts[idx + 1u].start, insts[idx + 1u].len, nOps) && nOps.size() == 3u) {
                bool readsCb6 = false;
                for (unsigned s = 1u; s <= 3u; ++s) {
                    if (mOps[s].type == 8u && isLightCb(mOps[s].index) && mOps[s].row == 6u) {
                        readsCb6 = true; break;
                    }
                }
                const uint32_t maxLane = (xOps[0].type == 0u) ? FirstMaskLane((code[xOps[0].start] >> 4u) & 0xFu) : 0u;
                float c1 = 0.0f, c2 = 0.0f;
                const bool maxOne = (readImmFloat(xOps[1], maxLane, c1) && std::fabs(c1 - 1.0f) < 1e-4f) ||
                                    (readImmFloat(xOps[2], maxLane, c2) && std::fabs(c2 - 1.0f) < 1e-4f);
                if (readsCb6 && maxOne) {
                    specNormDivInsts.push_back(idx);
                }
            }
        }

        // Texture samples: lightmaps (t1..t3), probes, cubemaps, and BRDF LUT (t5 texture2darray or texture2d!)
        if ((op == kOpSample || op == kOpSampleL || op == kOpSampleD || op == kOpSampleB) &&
            ops.size() >= 4u && hasTempDst) {
            const auto& coords = ops[1];
            const auto& res    = ops[2];
            const bool inScreenShad = (screenShadStart != ~size_t(0) && idx >= screenShadStart && idx <= screenShadEnd);
            if (res.type == 7u) {
                uint32_t resKeepMask = lightingResourceKeepMask(res.index);
                // Cubemap fog (e.g. t12 inside fogGuard or right before cb4[33].w blend) is native fog,
                // NOT specular reflection: gate it on RT_GBUF_KEEP_NATIVE_FOG so Hybrid (refl=1, fog=0)
                // preserves native cubemap fog instead of blacking it out (#426)!
                bool isFogCube = false;
                if (resKeepMask != 0u && isCubeResourceSlot(res.index)) {
                    if (fogGuardInstIdx != ~size_t(0) && idx > fogGuardInstIdx && idx < fogGuardEndIdx) {
                        isFogCube = true;
                    } else {
                        const size_t fogScanEnd = (std::min)(insts.size(), idx + 12u);
                        std::vector<Operand> fops;
                        for (size_t k = idx + 1u; k < fogScanEnd && !isFogCube; ++k) {
                            if (insts[k].op == kOpMul || insts[k].op == kOpMad) {
                                if (ParseOperands(code, insts[k].start, insts[k].len, fops)) {
                                    for (size_t oi = 1u; oi < fops.size(); ++oi) {
                                        if (fops[oi].type == 8u && fops[oi].index == 4u && fops[oi].row == 33u) {
                                            isFogCube = true; break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (isFogCube) {
                        resKeepMask = RT_GBUF_KEEP_NATIVE_FOG;
                    }
                }
                if (resKeepMask != 0u) {
                    stubSampleInsts.push_back({idx, resKeepMask});
                    if (isCubeResourceSlot(res.index) && !isFogCube) {
                        nextCubeBits = static_cast<uint8_t>(dstMask);
                        // Tertiary Roughness Anchor: cubemap sample_l LOD (topLevel only!)
                        if (topLevel && op == kOpSampleL && ops.size() >= 5u && !capRoughness.found) {
                            const auto& lod = ops[4];
                            if (lod.type == 0u && lod.index < temps) {
                                const size_t defIdx = lastDefInst[lod.index];
                                bool traced = false;
                                if (defIdx != ~size_t(0)) {
                                    std::vector<Operand> defOps;
                                    if (ParseOperands(code, insts[defIdx].start, insts[defIdx].len, defOps) &&
                                        (insts[defIdx].op == kOpMul || insts[defIdx].op == kOpSqrt) &&
                                        defOps.size() >= 2u) {
                                        const uint32_t defLane = FirstMaskLane((code[defOps[0].start] >> 4u) & 0xFu);
                                        if (captureScalarFromOperand(capRoughness, defIdx, defOps[1], defLane, false)) {
                                            traced = true;
                                        }
                                    }
                                }
                                if (!traced) captureScalarFromOperand(capRoughness, idx, lod, 0u, false);
                            } else if (lod.type == 8u) {
                                captureScalarFromOperand(capRoughness, idx, lod, 0u, false);
                            }
                        }
                    } else if ((res.index >= 1u && res.index <= 2u && (sunAbi.lightmapArrayMask & (1u << (res.index - 1u)))) ||
                               (sunAbi.probeSlot && (res.index == sunAbi.probeSlot || res.index == sunAbi.probeSlot + 1u))) {
                        nextDiffBits = static_cast<uint8_t>(dstMask);
                        nextIndBits  = static_cast<uint8_t>(dstMask);
                    }
                } else if (!inScreenShad &&
                           (testBit128(tex2dMask, res.index) || testBit128(tex2dArrayMask, res.index)) &&
                           op == kOpSampleL && ops.size() >= 5u && ops[4].type == 4u &&
                           PopCount4(dstMask) == 2u) {
                    // Real CS2 g_tBRDFLookup (texture2darray t5 OR texture2d) writes 2 channels outside if_nz cb4[1].y!
                    nextBrdfBits = static_cast<uint8_t>(dstMask);
                    if (topLevel && !capRoughness.found) {
                        captureScalarFromOperand(capRoughness, idx, coords, 0u, false);
                    }
                }
            }
        }

        // Propagate per-channel taint through `mov`, `movc`, `max`, `min`, `div`!
        if (op == kOpMov && ops.size() == 2u && hasTempDst && ops[1].type == 0u && ops[1].index < temps) {
            if (srcHasTaint(diffMask, ops[1], dstMask))    nextDiffBits    = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(indMask, ops[1], dstMask))     nextIndBits     = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(cubeMaskReg, ops[1], dstMask)) nextCubeBits    = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(brdfMaskReg, ops[1], dstMask)) nextBrdfBits    = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(kullaKdMask, ops[1], dstMask)) nextKullaKdBits = static_cast<uint8_t>(dstMask);
        } else if (op == kOpMovC && ops.size() == 4u && hasTempDst) {
            if (srcHasTaint(diffMask, ops[2], dstMask) || srcHasTaint(diffMask, ops[3], dstMask))       nextDiffBits = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(indMask, ops[2], dstMask) || srcHasTaint(indMask, ops[3], dstMask))         nextIndBits  = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(cubeMaskReg, ops[2], dstMask) || srcHasTaint(cubeMaskReg, ops[3], dstMask)) nextCubeBits = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(brdfMaskReg, ops[2], dstMask) || srcHasTaint(brdfMaskReg, ops[3], dstMask)) nextBrdfBits = static_cast<uint8_t>(dstMask);
        } else if ((op == kOpMax || op == kOpMin || op == kOpDiv) && ops.size() == 3u && hasTempDst) {
            if (srcHasTaint(diffMask, ops[1], dstMask) || srcHasTaint(diffMask, ops[2], dstMask))       nextDiffBits = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(indMask, ops[1], dstMask) || srcHasTaint(indMask, ops[2], dstMask))         nextIndBits  = static_cast<uint8_t>(dstMask);
            if (srcHasTaint(brdfMaskReg, ops[1], dstMask) || srcHasTaint(brdfMaskReg, ops[2], dstMask)) nextBrdfBits = static_cast<uint8_t>(dstMask);
        }

        // Kulla-Conty Universal IBL Anchor (`mad dst, oneMinusF0, l(1/21 = 0.047619), F0`):
        // Captures exact final SpecularF0 (vec3 or scalar) & seeds brdfMaskReg!
        if (op == kOpMad && ops.size() == 4u && hasTempDst) {
            const uint32_t fl = FirstMaskLane(dstMask);
            float c1 = 0.0f, c2 = 0.0f;
            if ((readImmFloat(ops[1], fl, c1) && c1 >= 0.0470f && c1 <= 0.0485f) ||
                (readImmFloat(ops[2], fl, c2) && c2 >= 0.0470f && c2 <= 0.0485f)) {
                kullaSeen = true;
                nextBrdfBits = static_cast<uint8_t>(dstMask);
                if (topLevel && !capSpecF0.found) {
                    if (PopCount4(dstMask) >= 3u) {
                        captureVec3FromOperand(capSpecF0, idx, ops[3], dstMask, false, true);
                    } else if (ops[3].type == 0u || ops[3].type == 8u) {
                        // Dielectric scalar F0 broadcast to .xyz!
                        const uint32_t lane = ExtractLaneSwizzle(code[ops[3].start], fl);
                        capSpecF0.found     = true;
                        capSpecF0.afterInst = false;
                        capSpecF0.instIdx   = idx;
                        capSpecF0.opType    = ops[3].type;
                        capSpecF0.reg       = ops[3].index;
                        capSpecF0.cbRow     = ops[3].row;
                        capSpecF0.swizzle   = lane | (lane << 2u) | (lane << 4u) | (lane << 6u);
                    }
                }
            }
        }

        // Propagate diffuse/indirect/BRDF taint & capture top-level Material AO, DiffuseColor, SpecularF0!
        if ((op == kOpAdd || op == kOpMul || op == kOpMad) && ops.size() >= 3u && hasTempDst) {
            const uint32_t dstLanes = PopCount4(dstMask);

            // Propagate brdfMaskReg through Kulla-Conty math and detect `k_d = 1.0 - E_total`!
            if (srcHasTaint(brdfMaskReg, ops[1], dstMask) || srcHasTaint(brdfMaskReg, ops[2], dstMask) ||
                (op == kOpMad && ops.size() == 4u && srcHasTaint(brdfMaskReg, ops[3], dstMask))) {
                nextBrdfBits = static_cast<uint8_t>(dstMask);
                if (op == kOpAdd && kullaSeen) {
                    const uint32_t fl = FirstMaskLane(dstMask);
                    float immVal = 0.0f;
                    for (unsigned s = 1u; s <= 2u; ++s) {
                        const auto& negOp = ops[3u - s];
                        if (readImmFloat(ops[s], fl, immVal) && std::fabs(immVal - 1.0f) < 1e-4f &&
                            isOperandNegated(negOp) && srcHasTaint(brdfMaskReg, negOp, dstMask)) {
                            nextKullaKdBits = static_cast<uint8_t>(dstMask);
                            break;
                        }
                    }
                }
            }

            if (op == kOpAdd && dstLanes >= 3u) {
                if (srcHasTaint(diffMask, ops[1], dstMask) || srcHasTaint(diffMask, ops[2], dstMask)) {
                    nextDiffBits = static_cast<uint8_t>(dstMask);
                }
            }

            if ((op == kOpMul || op == kOpMad) && dstLanes >= 3u) {
                const bool s1Diff = srcHasTaint(diffMask, ops[1], dstMask);
                const bool s2Diff = srcHasTaint(diffMask, ops[2], dstMask);
                const bool s3Diff = (op == kOpMad && ops.size() == 4u && srcHasTaint(diffMask, ops[3], dstMask));
                const bool s1Ind  = srcHasTaint(indMask, ops[1], dstMask);
                const bool s2Ind  = srcHasTaint(indMask, ops[2], dstMask);
                const bool s1Kd   = srcHasTaint(kullaKdMask, ops[1], dstMask);
                const bool s2Kd   = srcHasTaint(kullaKdMask, ops[2], dstMask);
                const bool inSsao = (ssaoGuardStart != ~size_t(0) && idx >= ssaoGuardStart && idx <= ssaoGuardEnd);

                if (s3Diff && !s1Diff && !s2Diff) {
                    nextDiffBits = static_cast<uint8_t>(dstMask);
                }

                // Universal Kulla-Conty `k_d * IndirectDiffuseIrradiance` (`mul/mad rInd, (1 - E_total), rIndirect [, rDir]`):
                // ALWAYS seeds indMask + diffMask (even when rIndirect came from vertex SH v7.xyz!)
                // and NEVER gets confused with DiffuseColor!
                if ((op == kOpMul || op == kOpMad) && (s1Kd || s2Kd)) {
                    nextIndBits  = static_cast<uint8_t>(dstMask);
                    nextDiffBits = static_cast<uint8_t>(dstMask);
                }

                // Pre-SSAO Material AO: scalar multiplier on indirect irradiance (including CS2's
                // post-loop `mad r2.xyz, r4.xyzx, r0.xxxx, r19.xyzx`!)
                if ((s1Ind != s2Ind) && !nextIndBits) {
                    const auto& other = s1Ind ? ops[2] : ops[1];
                    uint32_t al0, al1, al2;
                    ActiveLanes3(dstMask, al0, al1, al2);
                    const uint32_t l0 = ExtractLaneSwizzle(code[other.start], al0);
                    const uint32_t l1 = ExtractLaneSwizzle(code[other.start], al1);
                    const uint32_t l2 = ExtractLaneSwizzle(code[other.start], al2);
                    const bool isBroadcastScalar = (other.type == 0u || other.type == 8u) && (l0 == l1 && l1 == l2);
                    if (isBroadcastScalar) {
                        if (!inSsao && topLevel && !capMatAo.found) {
                            captureScalarFromOperand(capMatAo, idx, other, al0, false);
                        }
                        nextIndBits  = static_cast<uint8_t>(dstMask);
                        nextDiffBits = static_cast<uint8_t>(dstMask);
                    }
                } else if ((s1Diff != s2Diff) && !nextDiffBits) {
                    // Preserve diffMask when direct/total diffuse irradiance is scaled by a broadcast scalar (e.g. AO)!
                    const auto& other = s1Diff ? ops[2] : ops[1];
                    uint32_t al0, al1, al2;
                    ActiveLanes3(dstMask, al0, al1, al2);
                    const uint32_t l0 = ExtractLaneSwizzle(code[other.start], al0);
                    const uint32_t l1 = ExtractLaneSwizzle(code[other.start], al1);
                    const uint32_t l2 = ExtractLaneSwizzle(code[other.start], al2);
                    if ((other.type == 0u || other.type == 8u) && (l0 == l1 && l1 == l2)) {
                        nextDiffBits = static_cast<uint8_t>(dstMask);
                    }
                }

                // Top-Level Epilogue DiffuseColor capture (for shaders without pre-lighting 1-M split,
                // e.g. decals, overlays, csgo_character wetness/blood, Lambertian shaders):
                // Strictly requires topLevel, not k_d * rInd, and non-BRDF operand!
                if (topLevel && (s1Diff != s2Diff) && !capDiffuse.found && !nextIndBits && !nextDiffBits) {
                    const auto& other = s1Diff ? ops[2] : ops[1];
                    if (!srcHasTaint(brdfMaskReg, other, dstMask) && !srcHasTaint(kullaKdMask, other, dstMask)) {
                        captureVec3FromOperand(capDiffuse, idx, other, dstMask, false);
                    }
                }

                // Multi-scatter SpecularF0 epilogue (`withdiff.asm:965`: mad r0.yzw, r0.yyzw, r1.wwww, l(0,1,1,1))
                // STRICTLY post-lighting (`idx >= lightingStartIdx`) so pre-lighting `lerp(1, v8, m)` never matches!
                if (topLevel && idx >= lightingStartIdx && op == kOpMad && ops.size() == 4u && !capSpecF0.found) {
                    uint32_t al0, al1, al2;
                    ActiveLanes3(dstMask, al0, al1, al2);
                    float v0 = 0.0f, v1 = 0.0f, v2 = 0.0f;
                    if (readImmFloat(ops[3], al0, v0) && readImmFloat(ops[3], al1, v1) && readImmFloat(ops[3], al2, v2) &&
                        std::fabs(v0 - 1.0f) < 1e-4f && std::fabs(v1 - 1.0f) < 1e-4f && std::fabs(v2 - 1.0f) < 1e-4f) {
                        const bool s1Vec3 = captureVec3FromOperand(capSpecF0, idx, ops[1], dstMask, false);
                        if (!s1Vec3) captureVec3FromOperand(capSpecF0, idx, ops[2], dstMask, false);
                    }
                }

                // IBL BRDF LUT SpecularF0 (`mad rEnvBrdf, rF0, rBrdf.xxxx, rBrdf.yyyy`)
                if (topLevel && op == kOpMad && ops.size() == 4u && !capSpecF0.found) {
                    const bool s1Brdf = srcHasTaint(brdfMaskReg, ops[1], dstMask);
                    const bool s2Brdf = srcHasTaint(brdfMaskReg, ops[2], dstMask);
                    const bool s3Brdf = srcHasTaint(brdfMaskReg, ops[3], dstMask);
                    if ((s1Brdf != s2Brdf) && s3Brdf) {
                        const auto& f0Op = s1Brdf ? ops[2] : ops[1];
                        captureVec3FromOperand(capSpecF0, idx, f0Op, dstMask, false);
                    }
                }

                // Direct cubemap multiply SpecularF0 (`mul rSpec, rCube, rF0`)
                if (topLevel && op == kOpMul && !capSpecF0.found) {
                    const bool s1Cube = srcHasTaint(cubeMaskReg, ops[1], dstMask);
                    const bool s2Cube = srcHasTaint(cubeMaskReg, ops[2], dstMask);
                    if (s1Cube != s2Cube) {
                        const auto& f0Op = s1Cube ? ops[2] : ops[1];
                        if (!srcHasTaint(brdfMaskReg, f0Op, dstMask)) {
                            captureVec3FromOperand(capSpecF0, idx, f0Op, dstMask, false);
                        }
                    }
                }
            }
        }

        // Also capture top-level DiffuseColor when fxc folds the final epilogue directly into o0.xyz!
        if (topLevel && !hasTempDst && (op == kOpMul || op == kOpMad) && ops.size() >= 3u && !capDiffuse.found &&
            !ops.empty() && ops[0].type == 2u && ops[0].index == 0u) {
            const uint32_t outMask = (code[ops[0].start] >> 4u) & 0xFu;
            if (PopCount4(outMask) >= 3u) {
                const bool s1Diff = srcHasTaint(diffMask, ops[1], outMask);
                const bool s2Diff = srcHasTaint(diffMask, ops[2], outMask);
                if (s1Diff != s2Diff) {
                    const auto& other = s1Diff ? ops[2] : ops[1];
                    if (!srcHasTaint(brdfMaskReg, other, outMask) && !srcHasTaint(kullaKdMask, other, outMask)) {
                        captureVec3FromOperand(capDiffuse, idx, other, outMask, false);
                    }
                }
            }
        }

        // Update per-channel taint masks ONLY for written lanes (preserving untouched sibling lanes!).
        if (hasTempDst) {
            const uint8_t keep = static_cast<uint8_t>(~dstMask & 0xFu);
            diffMask[dstReg]    = static_cast<uint8_t>((diffMask[dstReg] & keep) | (nextDiffBits & dstMask));
            indMask[dstReg]     = static_cast<uint8_t>((indMask[dstReg] & keep) | (nextIndBits & dstMask));
            cubeMaskReg[dstReg] = static_cast<uint8_t>((cubeMaskReg[dstReg] & keep) | (nextCubeBits & dstMask));
            brdfMaskReg[dstReg] = static_cast<uint8_t>((brdfMaskReg[dstReg] & keep) | (nextBrdfBits & dstMask));
            kullaKdMask[dstReg] = static_cast<uint8_t>((kullaKdMask[dstReg] & keep) | (nextKullaKdBits & dstMask));
            lastDefInst[dstReg] = idx;
            if (topLevel) {
                for (uint32_t l = 0; l < 4u; ++l) {
                    if (dstMask & (1u << l)) lastTopDefLane[dstReg][l] = idx;
                }
            }
            // Clear stale oneMinusInfo for overwritten lanes unless explicitly propagated
            if (!preservedOneMinus) {
                for (uint32_t l = 0; l < 4u; ++l) if (dstMask & (1u << l)) oneMinusInfo[dstReg][l] = {};
            }
        }

        if (op == kOpIf)   ++ifDepth;
        if (op == kOpLoop) ++loopDepth;
    }

    // Fallback for shading normal if sun DP3 wasn't matched: use interpolated TEXCOORD1 normal.
    const bool useInputNormalFallback = (!capNormal.found && normalDeclared && normalInputReg != ~0u);
    if (!capNormal.found && !useInputNormalFallback) return false;

    // Step 4: Emit patched SHEX instruction stream cleanly in original declaration order.
    Words patched;
    patched.reserve(code.size() + 256u);
    patched.push_back(code[0]); // ps_5_0 (0x50)
    patched.push_back(0u);      // length patched at end

    auto emitCaptureVec3 = [&](uint32_t dstReg, uint32_t dstMask, const ValueCapture& cap) {
        if (cap.opType == 8u) {
            Emit(patched, kOpMov, {DestTemp(dstReg, dstMask), SrcCb(cap.reg, cap.cbRow, cap.swizzle)});
        } else {
            Emit(patched, kOpMov, {DestTemp(dstReg, dstMask), SrcTemp(cap.reg, cap.swizzle)});
        }
    };
    auto emitCaptureScalar = [&](uint32_t dstReg, uint32_t dstMask, const ValueCapture& cap) {
        if (cap.opType == 8u) {
            Emit(patched, kOpMov, {DestTemp(dstReg, dstMask), SrcCbScalar(cap.reg, cap.cbRow, cap.scalar)});
        } else {
            Emit(patched, kOpMov, {DestTemp(dstReg, dstMask), SrcTempScalar(cap.reg, cap.scalar)});
        }
    };

    auto containsIdx = [](const std::vector<size_t>& list, size_t v) -> bool {
        return std::find(list.begin(), list.end(), v) != list.end();
    };

    const bool emitsGeoNormal = (posDeclared && posInputReg != ~0u && (posInputMask & 7u) == 7u);

    for (size_t idx = 0; idx < insts.size(); ++idx) {
        const auto& ins = insts[idx];

        // Right at the start of executable code, initialize rGb0..rGb2 to safe defaults:
        //   rGb0 = (0, 0, 1, defaultRough)  [WorldNormal, Roughness: 0.85 for diffuse-only Lambertian shaders, 0.55 otherwise]
        //   rGb1 = (0, 0, 0, 1.0)           [DiffuseColor, MaterialAO]
        //   rGb2 = (0.04, 0.04, 0.04, 0.0)  [SpecularF0, DirectMetallic UNORM sentinel]
        if (idx == dclEndInstIdx) {
            const float defaultRough = (!capRoughness.found && !capSpecF0.found) ? 0.85f : 0.55f;
            if (useInputNormalFallback) {
                Emit(patched, kOpMov, {DestTemp(rGb0, 0x7u), SrcInput(normalInputReg, 0x24u)});
                Emit(patched, kOpMov, {DestTemp(rGb0, 0x8u), ImmFloat1(defaultRough)});
            } else {
                Emit(patched, kOpMov, {DestTemp(rGb0, 0xFu), ImmFloat4(0.0f, 0.0f, 1.0f, defaultRough)});
            }
            Emit(patched, kOpMov, {DestTemp(rGb1, 0xFu), ImmFloat4(0.0f, 0.0f, 0.0f, 1.0f)});
            Emit(patched, kOpMov, {DestTemp(rGb2, 0xFu), ImmFloat4(0.04f, 0.04f, 0.04f, 0.0f)});
            Emit(patched, kOpMov, {DestTemp(rAlpha, 0x8u), ImmFloat1(1.0f)});
            if (capCloth.found) Emit(patched, kOpMov, {DestTemp(rCloth, 0x1u), ImmFloat1(0.0f)});
        }

        auto emitPreCaptures = [&]() {
            if (capCloth.found && idx == capCloth.instIdx) emitCaptureScalar(rCloth, 0x1u, capCloth);
            if (capNormal.found    && !capNormal.afterInst    && idx == capNormal.instIdx)    emitCaptureVec3(rGb0, 0x7u, capNormal);
            if (capRoughness.found && !capRoughness.afterInst && idx == capRoughness.instIdx) emitCaptureScalar(rGb0, 0x8u, capRoughness);
            if (capDiffuse.found   && !capDiffuse.afterInst   && idx == capDiffuse.instIdx)   emitCaptureVec3(rGb1, 0x7u, capDiffuse);
            if (capMatAo.found     && !capMatAo.afterInst     && idx == capMatAo.instIdx)     emitCaptureScalar(rGb1, 0x8u, capMatAo);
            if (capSpecF0.found    && !capSpecF0.afterInst    && idx == capSpecF0.instIdx)    emitCaptureVec3(rGb2, 0x7u, capSpecF0);
            if (capMetallic.found  && !capMetallic.afterInst  && idx == capMetallic.instIdx) {
                emitCaptureScalar(rGb2, 0x8u, capMetallic);
                Emit(patched, kOpMad, {DestTemp(rGb2, 0x8u), SrcTempScalar(rGb2, 3u),
                                       ImmFloat1(254.0f / 255.0f), ImmFloat1(1.0f / 255.0f)});
            }
        };
        auto emitPostCaptures = [&]() {
            if (capNormal.found    && capNormal.afterInst    && idx == capNormal.instIdx)    emitCaptureVec3(rGb0, 0x7u, capNormal);
            if (capRoughness.found && capRoughness.afterInst && idx == capRoughness.instIdx) emitCaptureScalar(rGb0, 0x8u, capRoughness);
            if (capDiffuse.found   && capDiffuse.afterInst   && idx == capDiffuse.instIdx)   emitCaptureVec3(rGb1, 0x7u, capDiffuse);
            if (containsIdx(diffuseBlendInsts, idx)) emitCaptureVec3(rGb1, 0x7u, capDiffuse);
            if (capMatAo.found     && capMatAo.afterInst     && idx == capMatAo.instIdx)     emitCaptureScalar(rGb1, 0x8u, capMatAo);
            if (capSpecF0.found    && capSpecF0.afterInst    && idx == capSpecF0.instIdx)    emitCaptureVec3(rGb2, 0x7u, capSpecF0);
            if (capMetallic.found  && capMetallic.afterInst  && idx == capMetallic.instIdx) {
                emitCaptureScalar(rGb2, 0x8u, capMetallic);
                Emit(patched, kOpMad, {DestTemp(rGb2, 0x8u), SrcTempScalar(rGb2, 3u),
                                       ImmFloat1(254.0f / 255.0f), ImmFloat1(1.0f / 255.0f)});
            }
        };

        // Snapshot pre-instruction anchors immediately BEFORE their anchor instructions execute!
        emitPreCaptures();

        // Bump dcl_temps to include rGb0..rGb2 + rTmp0..rTmp2 + rAlpha + rCloth.
        if (idx == dclTempsInstIdx) {
            patched.push_back(0x02000068u);
            patched.push_back(newTemps);
            continue;
        }

        // Runtime-gated native fog guard via cb{metaCbSlot}[0].z & RT_GBUF_KEEP_NATIVE_FOG (0x10):
        //   bit4 == 0 (Full RT / RT Volumetrics ON) -> if_nz l(0) (100% stripped!)
        //   bit4 != 0 (Eevee / native fog kept)     -> if_nz <origCond> (100% native fog!)
        if (idx == fogGuardInstIdx) {
            if (ParseOperands(code, ins.start, ins.len, ops) && ops.size() == 1u) {
                const Words origCond(code.begin() + ops[0].start, code.begin() + ops[0].end);
                Emit(patched, kOpAnd, {DestTemp(rTmp0, 0x1u), SrcCbScalar(metaCbSlot, 0u, 2u), ImmUint1(RT_GBUF_KEEP_NATIVE_FOG)});
                Emit(patched, kOpMovC, {DestTemp(rTmp0, 0x1u), SrcTempScalar(rTmp0, 0u), origCond, ImmUint1(0u)});
                Emit(patched, kOpIf | 0x00040000u, {SrcTempScalar(rTmp0, 0u)});
            } else {
                patched.insert(patched.end(), {0x0304001Fu, 0x00004001u, 0u});
            }
            continue;
        }

        // Runtime-gated lightmap/probe/cubemap samples, sun radiance MUL/MADs, and cb{3|11}[18] ambient fill!
        // Wavefront-uniform cb{metaCbSlot}[0].z bits (RT_GBUF_KEEP_NATIVE_*) allow 0-ms switching between
        // Full RT (0x00), Raster+GI Eevee (0x1B), and any Hybrid RT combination with 1 single PS variant!
        uint32_t sampleKeepMask = 0u;
        for (const auto& s : stubSampleInsts) {
            if (s.instIdx == idx) { sampleKeepMask = s.keepMask; break; }
        }
        const bool isStubSample  = (sampleKeepMask != 0u);
        const bool isSunRadInst  = containsIdx(sunRadianceInsts, idx);
        const bool isAmbFillInst = containsIdx(ambientFillInsts, idx);
        const bool isSpecNormDiv = containsIdx(specNormDivInsts, idx);
        if (isStubSample || isSunRadInst || isAmbFillInst || isSpecNormDiv) {
            if (!ParseOperands(code, ins.start, ins.len, ops) || ops.empty()) return false;
            const Words dst(code.begin() + ops[0].start, code.begin() + ops[0].end);
            const uint32_t dstMask = (code[ops[0].start] >> 4u) & 0xFu;
            const Words zeroImm = (PopCount4(dstMask) == 1u) ? ImmFloat1(0.0f) : ImmFloat4(0.0f, 0.0f, 0.0f, 0.0f);
            auto emitOrig = [&]() {
                patched.insert(patched.end(), code.begin() + ins.start, code.begin() + ins.start + ins.len);
            };
            auto emitMaskTestIfNz = [&](uint32_t mask) {
                Emit(patched, kOpAnd, {DestTemp(rTmp0, 0x1u), SrcCbScalar(metaCbSlot, 0u, 2u), ImmUint1(mask)});
                Emit(patched, kOpIf | 0x00040000u, {SrcTempScalar(rTmp0, 0u)});
            };
            if (isSpecNormDiv) {
                // Keep exact irradLuma / probeLuma when native GI is enabled (0x04);
                // substitute neutral 1.0 when native GI is suppressed so Eevee preserves native t10 specular!
                emitMaskTestIfNz(RT_GBUF_KEEP_NATIVE_GI);
                emitOrig();
                patched.push_back(0x01000012u); // else
                Emit(patched, kOpMov, {dst, ImmFloat1(1.0f)});
                patched.push_back(0x01000015u); // endif
            } else if (isSunRadInst && isAmbFillInst && ins.op == kOpMad && ops.size() == 4u) {
                // mad dst, a, cb{3|11}[1946], cb{3|11}[18]: independently gate sun (0x01) & ambient fill (0x04)!
                const Words srcA(code.begin() + ops[1].start, code.begin() + ops[1].end);
                const Words srcB(code.begin() + ops[2].start, code.begin() + ops[2].end);
                const Words srcC(code.begin() + ops[3].start, code.begin() + ops[3].end);
                emitMaskTestIfNz(RT_GBUF_KEEP_NATIVE_DIRECT_SUN);
                emitMaskTestIfNz(RT_GBUF_KEEP_NATIVE_GI);
                emitOrig();
                patched.push_back(0x01000012u); // else: keep sun only, strip cb[18] ambient!
                Emit(patched, kOpMul, {dst, srcA, srcB});
                patched.push_back(0x01000015u); // endif
                patched.push_back(0x01000012u); // else: strip sun
                emitMaskTestIfNz(RT_GBUF_KEEP_NATIVE_GI);
                Emit(patched, kOpMov, {dst, srcC});
                patched.push_back(0x01000012u); // else: strip both (Full RT)
                Emit(patched, kOpMov, {dst, zeroImm});
                patched.push_back(0x01000015u); // endif
                patched.push_back(0x01000015u); // endif
            } else if (isAmbFillInst) {
                emitMaskTestIfNz(RT_GBUF_KEEP_NATIVE_GI);
                emitOrig();
                patched.push_back(0x01000012u); // else
                if (ins.op == kOpMad && ops.size() == 4u) {
                    const Words srcA(code.begin() + ops[1].start, code.begin() + ops[1].end);
                    const Words srcB(code.begin() + ops[2].start, code.begin() + ops[2].end);
                    Emit(patched, kOpMul, {dst, srcA, srcB});
                } else {
                    Emit(patched, kOpMov, {dst, zeroImm});
                }
                patched.push_back(0x01000015u); // endif
            } else if (isSunRadInst) {
                emitMaskTestIfNz(RT_GBUF_KEEP_NATIVE_DIRECT_SUN);
                emitOrig();
                patched.push_back(0x01000012u); // else
                if (ins.op == kOpMad && ops.size() == 4u) {
                    const Words srcC(code.begin() + ops[3].start, code.begin() + ops[3].end);
                    Emit(patched, kOpMov, {dst, srcC});
                } else {
                    Emit(patched, kOpMov, {dst, zeroImm});
                }
                patched.push_back(0x01000015u); // endif
            } else {
                // isStubSample: lightmap t1/t2/t3, probe/probeOcc, or cubemap sample gated by sampleKeepMask!
                emitMaskTestIfNz(sampleKeepMask);
                emitOrig();
                patched.push_back(0x01000012u); // else
                Emit(patched, kOpMov, {dst, zeroImm});
                patched.push_back(0x01000015u); // endif
            }
            emitPostCaptures();
            continue;
        }

        // Before every natural `ret`: route captured o0.a into o1.a/o2.a/o3.a when decal-blend flag
        // (cb{metaCbSlot}[0].y != 0) is active so D3D11 SRC_ALPHA on RT1..3 blends by true decal alpha!
        if (ins.op == kOpRet) {
            // The game shades cloth with a fabric sheen, where its roughness (about 0.4 on a knitted mask) only sets how
            // wide the sheen is. Our lobes are GGX, where the same number is a polished helmet.
            if (capCloth.found) {
                Emit(patched, kOpMul, {DestTemp(rCloth, 0x1u), SrcTempScalar(rCloth, 0u), ImmFloat1(kClothRoughness)});
                Emit(patched, kOpMax, {DestTemp(rGb0, 0x8u), SrcTempScalar(rGb0, 3u), SrcTempScalar(rCloth, 0u)});
            }
            Emit(patched, kOpMovC, {DestTemp(rGb1, 0x8u), SrcCbScalar(metaCbSlot, 0u, 1u),
                                    SrcTempScalar(rAlpha, 3u), SrcTempScalar(rGb1, 3u)});
            Emit(patched, kOpMovC, {DestTemp(rGb0, 0x8u), SrcCbScalar(metaCbSlot, 0u, 1u),
                                    SrcTempScalar(rAlpha, 3u), SrcTempScalar(rGb0, 3u)});
            Emit(patched, kOpMovC, {DestTemp(rGb2, 0x8u), SrcCbScalar(metaCbSlot, 0u, 1u),
                                    SrcTempScalar(rAlpha, 3u), SrcTempScalar(rGb2, 3u)});
            Emit(patched, kOpMov, {DestOutput(1u, 0xFu), SrcTemp(rGb1, 0xE4u)});
            Emit(patched, kOpMov, {DestOutput(2u, 0xFu), SrcTemp(rGb0, 0xE4u)});
            Emit(patched, kOpMov, {DestOutput(3u, 0xFu), SrcTemp(rGb2, 0xE4u)});
            if (emitsGeoNormal) {
                EmitGeoNormalAndMetaO4(patched, posInputReg, metaCbSlot, rTmp0, rTmp1, rTmp2);
            } else {
                // No TEXCOORD0 worldPos (e.g. projected decal): copy low 16 bits, upper 16 = 0
                Emit(patched, kOpBfi, {DestOutput(4u, 0x1u), ImmUint1(16u), ImmUint1(0u),
                                       SrcCbScalar(metaCbSlot, 0u, 0u), ImmUint1(0u)});
            }
            patched.push_back(code[ins.start]); // ret
            continue;
        }

        // Intercept any write to o0 that includes .w (alpha) so rAlpha.w captures the shader's
        // exact final o0.a for IndependentBlendEnable decal blending on RT1..RT3!
        if (idx >= dclEndInstIdx && ParseOperands(code, ins.start, ins.len, ops) &&
            !ops.empty() && ops[0].type == 2u && ops[0].index == 0u &&
            ops[0].end - ops[0].start == 2u && ((code[ops[0].start] >> 4u) & 0x8u) != 0u) {
            const uint32_t outMask = (code[ops[0].start] >> 4u) & 0xFu;
            Words redirected(code.begin() + ins.start, code.begin() + ins.start + ins.len);
            const size_t dstOff = ops[0].start - ins.start;
            redirected[dstOff]      = (redirected[dstOff] & ~0x000FF000u); // Output (type 2) -> Temp (type 0)
            redirected[dstOff + 1u] = rTmp2;
            patched.insert(patched.end(), redirected.begin(), redirected.end());
            if (PopCount4(outMask) == 1u) {
                Emit(patched, kOpMov, {DestOutput(0u, outMask), SrcTempScalar(rTmp2, 3u)});
            } else {
                Emit(patched, kOpMov, {DestOutput(0u, outMask), SrcTemp(rTmp2, 0xE4u)});
            }
            Emit(patched, kOpMov, {DestTemp(rAlpha, 0x8u), SrcTempScalar(rTmp2, 3u)});
            continue;
        }

        // Copy original instruction verbatim.
        patched.insert(patched.end(), code.begin() + ins.start, code.begin() + ins.start + ins.len);
        emitPostCaptures();

        // Immediately after a clustered lamp `loop` header, conditionally break on
        // cb{metaCbSlot}[0].z & RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS (0x02):
        //   bit1 == 0 (Full RT / RT Local Lights ON) -> breaks at iteration 0 (0 lamp cost!)
        //   bit1 != 0 (Eevee / native lamps kept)    -> runs CS2's clustered lamp loop natively!
        if (containsIdx(lampLoopHeads, idx)) {
            Emit(patched, kOpAnd, {DestTemp(rTmp0, 0x1u), SrcCbScalar(metaCbSlot, 0u, 2u), ImmUint1(RT_GBUF_KEEP_NATIVE_LOCAL_LIGHTS)});
            Emit(patched, kOpBreakC, {SrcTempScalar(rTmp0, 0u)}); // breakc_z
        }

        // Emit our new declarations in exact SM5 compiler order.
        if (idx == lastDclCbInstIdx) {
            // dcl_constantbuffer CB{metaCbSlot}[1], immediateIndexed
            patched.insert(patched.end(), {0x04000059u, 0x00208E46u, metaCbSlot, 1u});
        }
        if (idx == lastDclOutInstIdx) {
            // dcl_output o1.xyzw, o2.xyzw, o3.xyzw, o4.x
            patched.insert(patched.end(), {
                0x03000065u, 0x001020F2u, 1u,
                0x03000065u, 0x001020F2u, 2u,
                0x03000065u, 0x001020F2u, 3u,
                0x03000065u, 0x00102012u, 4u
            });
        }
    }

    // If shader had no CB declarations at all, fail closed (unexpected for CS2 lit shaders).
    if (lastDclCbInstIdx == ~size_t(0)) return false;

    patched[1] = static_cast<uint32_t>(patched.size());

    // Step 5: Repack DXBC container (updating OSGN + SHEX, stripping stale RDEF/STAT? Keep
    // all other chunks verbatim except OSGN and SHEX so D3DReflect stays consistent; note
    // D3DReflect reads OSGN for OutputParameters and RDEF for CBs — we update OSGN + SHEX!).
    output.assign(p, p + 32u + size_t(chunks) * 4u);
    auto put32 = [&](size_t off, uint32_t v) { std::memcpy(output.data() + off, &v, 4); };

    for (uint32_t c = 0; c < chunks; ++c) {
        const size_t srcStart = word(32u + size_t(c) * 4u);
        const size_t srcBytes = word(srcStart + 4u);
        const size_t dstStart = output.size();
        put32(32u + size_t(c) * 4u, static_cast<uint32_t>(dstStart));

        if (srcStart == shexChunk) {
            const uint32_t newBytes = static_cast<uint32_t>(patched.size() * 4u);
            output.insert(output.end(), p + srcStart, p + srcStart + 8u);
            output.resize(output.size() + newBytes);
            std::memcpy(output.data() + dstStart + 8u, patched.data(), newBytes);
            put32(dstStart + 4u, newBytes);
        } else if (srcStart == osgnChunk) {
            const uint32_t newBytes = static_cast<uint32_t>(newOsgnPayload.size());
            output.insert(output.end(), p + srcStart, p + srcStart + 8u);
            output.insert(output.end(), newOsgnPayload.begin(), newOsgnPayload.end());
            put32(dstStart + 4u, newBytes);
        } else {
            output.insert(output.end(), p + srcStart, p + srcStart + 8u + srcBytes);
        }
    }

    put32(24u, static_cast<uint32_t>(output.size()));
    Environment::DxbcHash::ComputeHashRetail(
        output.data() + 20u,
        static_cast<uint32_t>(output.size() - 20u),
        output.data() + 4u);

    if (infoOut) {
        infoOut->programHash       = sunAbi.programHash;
        infoOut->metaCbSlot        = metaCbSlot;
        infoOut->posInputReg       = posInputReg;
        infoOut->normalInputReg    = normalInputReg;
        infoOut->lightSlot         = sunAbi.lightSlot;
        infoOut->probeSlot         = sunAbi.probeSlot;
        infoOut->lightmapArrayMask = sunAbi.lightmapArrayMask;
        infoOut->cubeSlotMask      = sunAbi.cubeSlotMask;
        infoOut->cubeArraySlotMask = sunAbi.cubeArraySlotMask;
        infoOut->stubbedLampLoops  = static_cast<uint32_t>(lampLoopHeads.size());
        infoOut->stubbedSamples    = static_cast<uint32_t>(stubSampleInsts.size());
        infoOut->capturedNormal    = (capNormal.found || useInputNormalFallback) ? 1u : 0u;
        infoOut->capturedDiffuse   = capDiffuse.found ? 1u : 0u;
        infoOut->capturedRoughness = capRoughness.found ? 1u : 0u;
        infoOut->capturedSpecF0    = capSpecF0.found ? 1u : 0u;
        infoOut->capturedMatAo     = capMatAo.found ? 1u : 0u;
        infoOut->capturedMetallic  = capMetallic.found ? 1u : 0u;
        infoOut->strippedFogGuard  = (fogGuardInstIdx != ~size_t(0)) ? 1u : 0u;
        infoOut->emitsGeoNormal    = emitsGeoNormal ? 1u : 0u;
        infoOut->hasDiscard        = hasDiscard ? 1u : 0u;
        infoOut->hasOMask          = hasOMask ? 1u : 0u;
        infoOut->capturedCloth     = capCloth.found ? 1u : 0u;
    }
    return true;
}

// ----------------------------------------------------------------------------
// Disk Cache Serialization / Deserialization (Pure C++, Verified by Unit Tests)
// ----------------------------------------------------------------------------
struct GBufferCacheHeader {
    uint32_t magic          = kGBufferCacheMagic;
    uint32_t patcherVersion = kGBufferPatcherVersion;
    uint64_t programHash    = 0;
    uint32_t dxbcBytes      = 0;
    uint32_t reserved       = 0;
    uint64_t payloadHash    = 0;
    NativeGBufferInfo info{};
};

inline bool SerializeGBufferCacheBlob(
    const NativeGBufferInfo& info,
    const std::vector<uint8_t>& dxbc,
    std::vector<uint8_t>& outBlob)
{
    if (dxbc.size() < 32u || dxbc.size() > 16u * 1024u * 1024u) return false;
    GBufferCacheHeader hdr{};
    hdr.magic          = kGBufferCacheMagic;
    hdr.patcherVersion = kGBufferPatcherVersion;
    hdr.programHash    = info.programHash;
    hdr.dxbcBytes      = static_cast<uint32_t>(dxbc.size());
    hdr.info           = info;
    hdr.payloadHash    = GBufferFnv1a64(dxbc.data(), dxbc.size());
    outBlob.resize(sizeof(hdr) + dxbc.size());
    std::memcpy(outBlob.data(), &hdr, sizeof(hdr));
    std::memcpy(outBlob.data() + sizeof(hdr), dxbc.data(), dxbc.size());
    return true;
}

inline bool DeserializeGBufferCacheBlob(
    const void* blob,
    size_t blobBytes,
    uint64_t expectedProgramHash,
    NativeGBufferInfo& outInfo,
    std::vector<uint8_t>& outDxbc)
{
    outDxbc.clear();
    if (!blob || blobBytes < sizeof(GBufferCacheHeader) + 32u) return false;
    GBufferCacheHeader hdr{};
    std::memcpy(&hdr, blob, sizeof(hdr));
    if (hdr.magic != kGBufferCacheMagic ||
        hdr.patcherVersion != kGBufferPatcherVersion ||
        hdr.programHash != expectedProgramHash ||
        hdr.dxbcBytes < 32u ||
        sizeof(hdr) + size_t(hdr.dxbcBytes) != blobBytes) {
        return false;
    }
    const auto* dxbcPtr = static_cast<const uint8_t*>(blob) + sizeof(hdr);
    if (std::memcmp(dxbcPtr, "DXBC", 4) != 0) return false;
    if (GBufferFnv1a64(dxbcPtr, hdr.dxbcBytes) != hdr.payloadHash) return false;
    outInfo = hdr.info;
    outDxbc.assign(dxbcPtr, dxbcPtr + hdr.dxbcBytes);
    return true;
}

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_GBUFFER_MATH_H
