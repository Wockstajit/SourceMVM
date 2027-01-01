#pragma once
#ifndef AFX_RT_SUPPRESSION_MATH_H
#define AFX_RT_SUPPRESSION_MATH_H

// ============================================================================
// Pure C++17 math, SM5 DXBC ABI inspection, sub-range CB cache keying,
// frontmost glass depth policy, edge-case draw classification, and Stage A-F
// frame boundary state machine for Complete Native Lighting Suppression.
//
// Zero Windows / D3D11 header dependencies so unit tests compile standalone.
// ============================================================================

#include "RtLightingAbi.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace Filmmaker::RtLighting {

// ----------------------------------------------------------------------------
// 128-Slot D3D11 SRV Bitmask (t0..t127)
// Fixes the 32-slot uint32_t truncation that missed t32..t127 cubemaps (e.g. t51).
// ----------------------------------------------------------------------------
struct ResourceMask128 {
    uint64_t lo = 0u; // slots 0..63
    uint64_t hi = 0u; // slots 64..127

    void ClearAll() {
        lo = 0u;
        hi = 0u;
    }

    void Set(uint32_t slot) {
        if (slot < 64u) {
            lo |= (uint64_t(1u) << slot);
        } else if (slot < 128u) {
            hi |= (uint64_t(1u) << (slot - 64u));
        }
    }

    void Clear(uint32_t slot) {
        if (slot < 64u) {
            lo &= ~(uint64_t(1u) << slot);
        } else if (slot < 128u) {
            hi &= ~(uint64_t(1u) << (slot - 64u));
        }
    }

    bool Test(uint32_t slot) const {
        if (slot < 64u) {
            return (lo & (uint64_t(1u) << slot)) != 0u;
        }
        if (slot < 128u) {
            return (hi & (uint64_t(1u) << (slot - 64u))) != 0u;
        }
        return false;
    }

    bool Any() const { return (lo | hi) != 0u; }

    uint32_t Count() const {
        auto pop64 = [](uint64_t v) -> uint32_t {
            uint32_t n = 0u;
            while (v != 0u) {
                v &= (v - 1u);
                ++n;
            }
            return n;
        };
        return pop64(lo) + pop64(hi);
    }

    template <class Fn>
    void ForEachSet(Fn&& fn) const {
        for (uint64_t bits = lo; bits != 0u; bits &= (bits - 1u)) {
            uint32_t idx = 0u;
            uint64_t lsb = bits & (~bits + 1u);
            while ((lsb >>= 1u) != 0u) ++idx;
            fn(idx);
        }
        for (uint64_t bits = hi; bits != 0u; bits &= (bits - 1u)) {
            uint32_t idx = 64u;
            uint64_t lsb = bits & (~bits + 1u);
            while ((lsb >>= 1u) != 0u) ++idx;
            fn(idx);
        }
    }

    bool operator==(const ResourceMask128& rhs) const { return lo == rhs.lo && hi == rhs.hi; }
    bool operator!=(const ResourceMask128& rhs) const { return !(*this == rhs); }
};

// ----------------------------------------------------------------------------
// Synchronous SM5 DXBC Pixel-Shader ABI Scanner (Zero D3DReflect Cost)
// ----------------------------------------------------------------------------
inline constexpr uint32_t kSuppressionNativeCb3Rows = 1990u;
inline constexpr uint32_t kSuppressionOwnedCb3Rows  = 1992u;
inline constexpr uint32_t kSuppressionNativeCb3Bytes = kSuppressionNativeCb3Rows * 16u;
inline constexpr uint32_t kSuppressionProbeCb2Rows  = 3600u;
inline constexpr uint32_t kSuppressionLightRecordBytes = 480u;
inline constexpr uint32_t kSuppressionDefaultClusterSlot = 13u;
inline constexpr uint32_t kSuppressionCubemapFogSlot = 12u;

// D3D11.1 PSSetConstantBuffers1 requires both pFirstConstant and pNumConstants to be
// multiples of 16 float4 constants (256 bytes), with pNumConstants <= 4096 (65536 bytes).
inline constexpr uint32_t kD3d11Cb1AlignmentConsts = 16u;
inline constexpr uint32_t kD3d11Cb1MaxConsts       = 4096u;
inline constexpr uint32_t kD3d11Cb1AlignmentBytes  = 256u;
inline constexpr uint32_t kD3d11Cb1MaxBytes        = 65536u;

inline uint32_t AlignCbWindowBytes256(uint32_t windowBytes) noexcept {
    if (windowBytes == 0u) return 0u;
    const uint32_t aligned =
        (windowBytes + (kD3d11Cb1AlignmentBytes - 1u)) & ~(kD3d11Cb1AlignmentBytes - 1u);
    return (std::min)(aligned, kD3d11Cb1MaxBytes);
}

inline uint32_t AlignCb1NumConstants(uint32_t numConsts) noexcept {
    if (numConsts == 0u) return 0u;
    const uint32_t aligned =
        (numConsts + (kD3d11Cb1AlignmentConsts - 1u)) & ~(kD3d11Cb1AlignmentConsts - 1u);
    return (std::min)(aligned, kD3d11Cb1MaxConsts);
}

inline constexpr float kSuppressionViewSmallest = 256.0f;
inline constexpr float kSuppressionSmokeViewSmallest = 64.0f;

enum SuppressionAbiFlags : uint32_t {
    kAbiValidProgram    = 1u << 0,
    kAbiCb3Lighting     = 1u << 1, // cb3[1990] or cb3[1992] declared
    kAbiSunDirection    = 1u << 2, // dp3 ..., cb3[1945].xyz, ...
    kAbiSunRadiance     = 1u << 3, // mul ..., cb3[1946].xyz
    kAbiDiscard         = 1u << 4, // alpha-test discard (opcode 13)
    kAbiClusteredLights = 1u << 5, // 480B StructuredBuffer + cb3[19].z loop
    kAbiProbeBuffer     = 1u << 6, // cb2[3600] declared
    kAbiCompressedHdr   = 1u << 7, // D_COLORBUFFER_TONEMAPSPACE reversible compression
    kAbiFogRead         = 1u << 8, // reads cb4[25].w or cb4[33].w (any branch count)
    kAbiOutputDepth     = 1u << 9, // dcl_output oDepth / oDepthGE / oDepthLE
    kAbiOutputCoverage  = 1u << 10, // dcl_output oMask (SV_Coverage)
    kAbiSmokeShader     = 1u << 11, // !lightSlot && cb3Count == 1990
    kAbiProbeAmbiguous  = 1u << 12, // cb2[3600] present with >2 non-canonical Texture3Ds
};

struct SuppressionAbiInfo {
    uint32_t flags = 0u;
    uint32_t cb3Count = 0u;
    uint32_t cb4Count = 0u;
    uint32_t lightSlot = 0u;
    uint32_t comparisonSampler = 0u;
    uint32_t lightmapArrayMask = 0u; // bit 0=t1 direct, bit 1=t2 irradiance, bit 2=t3 bent normal
    uint32_t probeSlot = 0u;
    uint32_t probeOcclusionSlot = 0u;
    uint32_t clusterMaskSlot = 0u;
    uint32_t cookieSlot = 0u;
    uint32_t fogGuardCount = 0u;
    bool     hasCookie = false;
    bool     hasLightSlot = false;
    bool     hasProbeSlot = false;
    bool     hasProbeOcclusionSlot = false;
    uint64_t programHash = 0u;
    ResourceMask128 cubeSlots{};           // TextureCube (t0..t127)
    ResourceMask128 cubeArraySlots{};      // TextureCubeArray (t0..t127)
    ResourceMask128 texture3dSlots{};      // All Texture3D declarations (t0..t127)
    ResourceMask128 probeCandidateSlots{}; // Neutralized if cb2[3600] probe slot is ambiguous
};

namespace detail {

inline uint32_t ReadU32LE(const uint8_t* p, size_t offset) {
    uint32_t v = 0u;
    std::memcpy(&v, p + offset, sizeof(v));
    return v;
}

inline bool MatchesThreeLaneSunMul(uint32_t dstOperand, uint32_t cbOperand) {
    const uint32_t mask = (dstOperand >> 4u) & 0xFu;
    if ((dstOperand & ~0xF0u) != 0x00100002u || (cbOperand & ~0xFF0u) != 0x00208006u) {
        return false;
    }
    uint32_t next = 0u;
    for (uint32_t lane = 0u; lane < 4u; ++lane) {
        if ((mask & (1u << lane)) != 0u) {
            if (((cbOperand >> (4u + lane * 2u)) & 3u) != next) {
                return false;
            }
            ++next;
        }
    }
    return next == 3u;
}

// Scans instruction words for any 2D constant-buffer operand reading cbSlot[row].w.
inline bool InstructionReadsCbRowW(const uint8_t* p, size_t instrStartBytes, size_t countWords,
                                   uint32_t cbSlot, uint32_t row) {
    for (size_t k = 1u; k + 2u < countWords; ++k) {
        const uint32_t tok = ReadU32LE(p, instrStartBytes + k * 4u);
        // 4-component (2), operand type constant buffer (8), 2D immediate indexing (index dim 2, rep 0)
        const uint32_t operandType = (tok >> 12u) & 0xFFu;
        const uint32_t indexDim = (tok >> 20u) & 3u;
        const uint32_t rep0 = (tok >> 22u) & 7u;
        const uint32_t rep1 = (tok >> 25u) & 7u;
        if (operandType != 8u || indexDim != 2u || rep0 != 0u || rep1 != 0u) {
            continue;
        }
        size_t idx = k + 1u;
        uint32_t ext = tok;
        while ((ext >> 31u) != 0u) {
            if (idx >= countWords) return false;
            ext = ReadU32LE(p, instrStartBytes + idx * 4u);
            ++idx;
        }
        if (idx + 1u >= countWords) continue;
        if (ReadU32LE(p, instrStartBytes + idx * 4u) != cbSlot) continue;
        if (ReadU32LE(p, instrStartBytes + (idx + 1u) * 4u) != row) continue;
        const uint32_t selMode = (tok >> 2u) & 3u;
        if (selMode == 2u) { // select_1
            if (((tok >> 4u) & 3u) == 3u) return true; // .w
        } else if (selMode == 1u) { // swizzle
            for (uint32_t c = 0u; c < 4u; ++c) {
                if (((tok >> (4u + c * 2u)) & 3u) == 3u) return true;
            }
        }
    }
    return false;
}

inline char ToLowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
}

inline bool ContainsCaseInsensitive(const char* haystack, const char* needle) {
    if (!haystack || !needle || !needle[0]) return false;
    const size_t nlen = std::strlen(needle);
    for (size_t i = 0u; haystack[i] != '\0'; ++i) {
        size_t j = 0u;
        while (j < nlen && haystack[i + j] != '\0' &&
               ToLowerAscii(haystack[i + j]) == ToLowerAscii(needle[j])) {
            ++j;
        }
        if (j == nlen) return true;
    }
    return false;
}

inline bool EqualsCaseInsensitive(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (ToLowerAscii(*a) != ToLowerAscii(*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

inline bool StartsWithCaseInsensitive(const char* s, const char* prefix) {
    if (!s || !prefix) return false;
    while (*prefix) {
        if (*s == '\0' || ToLowerAscii(*s) != ToLowerAscii(*prefix)) return false;
        ++s;
        ++prefix;
    }
    return true;
}

} // namespace detail

// Synchronous pure-SHEX/SHDR SM5 DXBC analyzer.
// Returns true if bytecode is a valid SM5 pixel shader container (even if unlit),
// false if malformed/non-PS/unsupported. Always populates *outInfo if non-null.
inline bool AnalyzePixelShaderAbi(const void* code, size_t bytes, SuppressionAbiInfo* outInfo) {
    if (outInfo) *outInfo = SuppressionAbiInfo{};
    if (!code || bytes < 32u || bytes > 16u * 1024u * 1024u) {
        return false;
    }

    const auto* p = static_cast<const uint8_t*>(code);
    if (std::memcmp(p, "DXBC", 4) != 0) return false;
    if (detail::ReadU32LE(p, 24u) != bytes) return false;

    const uint32_t chunks = detail::ReadU32LE(p, 28u);
    if (chunks == 0u || chunks > (bytes - 32u) / 4u) return false;

    bool foundProgram = false;
    bool cb3Decl = false;
    bool sunDir = false;
    bool sunRad = false;
    bool fixtureBuf = false;
    bool fixtureLoop = false;
    bool probeBuf = false;
    bool compressedHdr = false;
    uint32_t lightBuffers = 0u;
    uint32_t comparisonSamplers = 0u;
    uint32_t lightSlot = 0u;
    uint32_t comparisonSampler = 0u;
    uint32_t lightmapArrayMask = 0u;
    uint32_t cb3Count = 0u;
    uint32_t cb4Count = 0u;
    uint32_t fogGuardCount = 0u;
    uint32_t flags = 0u;
    uint64_t hash = 0u;
    ResourceMask128 cubeSlots{};
    ResourceMask128 cubeArraySlots{};
    ResourceMask128 texture3dSlots{};
    bool rawBufferAt13 = false;

    for (uint32_t j = 0u; j < chunks; ++j) {
        const size_t chunkOff = detail::ReadU32LE(p, 32u + size_t(j) * 4u);
        if (chunkOff < 32u + size_t(chunks) * 4u || chunkOff > bytes - 8u) return false;
        const size_t chunkSize = detail::ReadU32LE(p, chunkOff + 4u);
        if (chunkSize > bytes - chunkOff - 8u) return false;
        if (std::memcmp(p + chunkOff, "SHEX", 4) != 0 && std::memcmp(p + chunkOff, "SHDR", 4) != 0) {
            continue;
        }
        if (foundProgram || chunkSize < 8u || (chunkSize % 4u) != 0u) return false;
        foundProgram = true;

        const size_t start = chunkOff + 8u;
        const uint32_t version = detail::ReadU32LE(p, start);
        const uint32_t totalWords = detail::ReadU32LE(p, start + 4u);
        // Pixel shader type (high 16 bits == 0) and SM5.0 (0x50)
        if (version != 0x00000050u || totalWords != chunkSize / 4u) return false;

        flags |= kAbiValidProgram;
        hash = 14695981039346656037ull;
        for (size_t b = 0u; b < chunkSize; ++b) {
            hash ^= p[start + b];
            hash *= 1099511628211ull;
        }

        for (size_t i = 2u; i < totalWords;) {
            const size_t instrByte = start + i * 4u;
            const uint32_t token = detail::ReadU32LE(p, instrByte);
            const uint32_t op = token & 0x7FFu;
            size_t count = (token >> 24u) & 0x7Fu;
            if (op == 53u) { // D3D10_SB_OPCODE_CUSTOMDATA
                if (i + 1u >= totalWords) return false;
                count = detail::ReadU32LE(p, instrByte + 4u);
                if (count < 2u) return false;
            }
            if (count == 0u || count > totalWords - i) return false;

            auto w = [&](size_t n) -> uint32_t {
                return detail::ReadU32LE(p, instrByte + n * 4u);
            };

            // discard (op 13)
            if (op == 13u) {
                flags |= kAbiDiscard;
            }

            // dcl_output (op 101): check oDepth (12), oDepthGE (26), oDepthLE (27), oMask (15)
            if (op == 101u && count >= 2u) {
                const uint32_t outType = (w(1u) >> 12u) & 0xFFu;
                if (outType == 12u || outType == 26u || outType == 27u) {
                    flags |= kAbiOutputDepth;
                } else if (outType == 15u) {
                    flags |= kAbiOutputCoverage;
                }
            }

            // dcl_constantbuffer (op 89)
            if (op == 89u && count == 4u && w(1u) == 0x00208E46u) {
                const uint32_t slot = w(2u);
                const uint32_t rows = w(3u);
                if (slot == 3u) {
                    cb3Count = rows;
                    if (token == 0x04000859u &&
                        (rows == kSuppressionNativeCb3Rows || rows == kSuppressionOwnedCb3Rows)) {
                        cb3Decl = true;
                    }
                } else if (slot == 2u && token == 0x04000859u && rows == kSuppressionProbeCb2Rows) {
                    probeBuf = true;
                } else if (slot == 4u) {
                    cb4Count = rows;
                }
            }

            // dcl_resource (op 88): Texture3D (5), TextureCube (6), Texture2DArray (8), TextureCubeArray (10)
            if (op == 88u && count >= 4u && w(1u) == 0x00107000u) {
                const uint32_t slot = w(2u);
                const uint32_t dim = (token >> 11u) & 0x1Fu;
                if (slot < 128u) {
                    if (dim == 5u) {
                        texture3dSlots.Set(slot);
                    } else if (dim == 6u) {
                        cubeSlots.Set(slot);
                    } else if (dim == 10u) {
                        cubeArraySlots.Set(slot);
                    } else if (dim == 8u && slot >= 1u && slot <= 3u) {
                        lightmapArrayMask |= (1u << (slot - 1u));
                    } else if (dim == 1u && slot == kSuppressionDefaultClusterSlot) {
                        rawBufferAt13 = true;
                    }
                }
            }

            // dcl_resource_structured (op 162 = 0xA2) & dcl_resource_raw (op 161 = 0xA1)
            if (token == 0x040000A2u && count >= 4u && w(1u) == 0x00107000u && w(2u) < 128u) {
                if (w(3u) == kSuppressionLightRecordBytes) {
                    fixtureBuf = true;
                    lightSlot = w(2u);
                    ++lightBuffers;
                } else if (w(2u) == kSuppressionDefaultClusterSlot) {
                    rawBufferAt13 = true;
                }
            }
            if ((op == 161u || op == 162u) && count >= 3u && w(1u) == 0x00107000u &&
                w(2u) == kSuppressionDefaultClusterSlot) {
                rawBufferAt13 = true;
            }

            // dcl_sampler (op 90), mode_comparison (bits 11..13 == 1)
            if (op == 90u && count >= 3u && w(1u) == 0x00106000u &&
                ((token >> 11u) & 7u) == 1u && w(2u) < 128u) {
                comparisonSampler = w(2u);
                ++comparisonSamplers;
            }

            // dp3 rN.c, cb3[1945].xyz, rM.<3> (either operand order)
            if (token == 0x08000010u && count == 8u && (w(1u) & ~0xF0u) == 0x00100002u) {
                const auto isTemp = [](uint32_t operand) { return (operand & ~0xFF0u) == 0x00100006u; };
                sunDir |= (w(3u) == 0x00208246u && w(4u) == 3u && w(5u) == 1945u && isTemp(w(6u))) ||
                          (isTemp(w(3u)) && w(5u) == 0x00208246u && w(6u) == 3u && w(7u) == 1945u);
            }

            // mul rN.<3>, rM.scalar, cb3[1946].xyz
            if (token == 0x08000038u && count == 8u &&
                detail::MatchesThreeLaneSunMul(w(1u), w(5u)) && w(6u) == 3u && w(7u) == 1946u) {
                const uint32_t s = w(3u);
                sunRad |= (s == 0x00100006u || s == 0x00100556u || s == 0x00100AA6u || s == 0x00100FF6u);
            }

            // Clustered light loop bound on cb3[19].z (loop; uge rN, rM, cb3[19].z; breakc_nz rN)
            if (token == 0x08000050u && count == 8u && w(5u) == 0x0020802Au && w(6u) == 3u &&
                w(7u) == 19u && i > 2u && detail::ReadU32LE(p, instrByte - 4u) == 0x01000030u &&
                i + count + 3u <= totalWords &&
                detail::ReadU32LE(p, start + (i + count) * 4u) == 0x03040003u &&
                (w(1u) & ~0xF0u) == 0x00100002u &&
                detail::ReadU32LE(p, start + (i + count + 2u) * 4u) == w(2u)) {
                fixtureLoop = true;
            }

            // Reversible HDR compression marker (0.99951171875f = 0x3F7FE000u used in opaque lit PS)
            if (op == 51u || op == 56u || op == 50u || op == 14u) { // min/mul/max/div
                for (size_t k = 1u; k < count; ++k) {
                    if (w(k) == 0x3F7FE000u) {
                        compressedHdr = true;
                    }
                }
            }

            // Shipped post_process.vfx_ps D_COLORBUFFER_TONEMAPSPACE decode sequence:
            //   max rT.c, rRgb.a, rRgb.b
            //   max rT.c, rRgb.d, rT.c
            //   add rT.c, -rT.c, l(1.0)
            //   rcp rT.c, rT.c
            //   mul rOut.xyz, rRgb.xyz, rT.cccc
            // (Exact structural match to EnvironmentNativePostMath.h::NativePostUsesCompressedHdr.)
            if (!compressedHdr && i + 34u <= totalWords &&
                token == 0x07000034u && w(7u) == 0x07000034u &&
                w(14u) == 0x08000000u && w(22u) == 0x05000081u && w(27u) == 0x07000038u) {
                const uint32_t dst = w(1u);
                const uint32_t reg = w(2u);
                const uint32_t rgb = w(4u);
                const uint32_t scalar = w(10u);
                const auto isTempScalar = [](uint32_t t) { return (t & ~0x30u) == 0x0010000Au; };
                const uint32_t mask = (dst >> 4u) & 15u;
                uint32_t comp = 0u;
                while (comp < 4u && mask != (1u << comp)) ++comp;
                const uint32_t sel = 0x0010000Au | (comp << 4u);
                const uint32_t channels =
                    (1u << ((w(3u) >> 4u) & 3u)) |
                    (1u << ((w(5u) >> 4u) & 3u)) |
                    (1u << ((scalar >> 4u) & 3u));
                if (channels == 7u && comp < 4u && dst == (0x00100002u | (mask << 4u)) &&
                    isTempScalar(w(3u)) && isTempScalar(w(5u)) && w(6u) == rgb &&
                    w(8u) == dst && w(9u) == reg && isTempScalar(scalar) && w(11u) == rgb &&
                    w(12u) == sel && w(13u) == reg &&
                    w(15u) == dst && w(16u) == reg && w(17u) == (sel | 0x80000000u) &&
                    w(18u) == 0x41u && w(19u) == reg && w(20u) == 0x00004001u && w(21u) == 0x3F800000u &&
                    w(23u) == dst && w(24u) == reg && w(25u) == sel && w(26u) == reg &&
                    (w(28u) == 0x00100072u || w(28u) == 0x00102072u) &&
                    w(30u) == 0x00100246u && w(31u) == rgb &&
                    w(32u) == (0x00100006u | ((comp * 0x55u) << 4u)) && w(33u) == reg) {
                    compressedHdr = true;
                }
            }

            // Fog opacity/scale read: cb4[25].w or cb4[33].w (any branch count, never rejects >1 guard!)
            if (op <= 86u && count >= 4u) {
                if (detail::InstructionReadsCbRowW(p, instrByte, count, 4u, 25u) ||
                    detail::InstructionReadsCbRowW(p, instrByte, count, 4u, 33u)) {
                    ++fogGuardCount;
                }
            }

            i += count;
        }
    }

    if (!foundProgram) return false;

    if (cb3Decl) flags |= kAbiCb3Lighting;
    if (sunDir) flags |= kAbiSunDirection;
    if (sunRad) flags |= kAbiSunRadiance;
    if (fixtureBuf && fixtureLoop) flags |= kAbiClusteredLights;
    if (probeBuf) flags |= kAbiProbeBuffer;
    if (compressedHdr) flags |= kAbiCompressedHdr;
    if (fogGuardCount > 0u) flags |= kAbiFogRead;

    SuppressionAbiInfo info{};
    info.flags = flags;
    info.cb3Count = cb3Count;
    info.cb4Count = cb4Count;
    info.lightmapArrayMask = lightmapArrayMask;
    info.fogGuardCount = fogGuardCount;
    info.programHash = hash;
    info.cubeSlots = cubeSlots;
    info.cubeArraySlots = cubeArraySlots;
    info.texture3dSlots = texture3dSlots;

    if (lightBuffers == 1u && comparisonSamplers == 1u) {
        info.lightSlot = lightSlot;
        info.comparisonSampler = comparisonSampler;
        info.hasLightSlot = true;
        if (rawBufferAt13 || (fixtureBuf && fixtureLoop)) {
            info.clusterMaskSlot = kSuppressionDefaultClusterSlot;
        }
        // Canonical CS2 probe layout adjacent to lightSlot
        if (cb3Decl && probeBuf && lightSlot >= 2u &&
            texture3dSlots.Test(lightSlot - 2u) && texture3dSlots.Test(lightSlot - 1u)) {
            info.probeSlot = lightSlot - 2u;
            info.probeOcclusionSlot = lightSlot - 1u;
            info.hasProbeSlot = true;
            info.hasProbeOcclusionSlot = true;
        } else if (cb3Decl && probeBuf && lightSlot >= 1u && texture3dSlots.Test(lightSlot - 1u)) {
            // First-person weapon/glove shader: single probe volume directly below lightSlot.
            info.probeSlot = lightSlot - 1u;
            info.hasProbeSlot = true;
        }
    }

    // CRITICAL FIX (#36/#62): Un-gated probeSlot detection when cb2[3600] is declared WITHOUT
    // lightBuffers == 1 && comparisonSamplers == 1 (e.g., glass, translucent, probe-only ambient).
    if (probeBuf && !info.hasProbeSlot && texture3dSlots.Any()) {
        std::vector<uint32_t> slots3d;
        slots3d.reserve(8u);
        texture3dSlots.ForEachSet([&](uint32_t s) { slots3d.push_back(s); });
        if (slots3d.size() == 1u) {
            info.probeSlot = slots3d[0];
            info.hasProbeSlot = true;
        } else if (slots3d.size() == 2u && slots3d[1] == slots3d[0] + 1u) {
            info.probeSlot = slots3d[0];
            info.probeOcclusionSlot = slots3d[1];
            info.hasProbeSlot = true;
            info.hasProbeOcclusionSlot = true;
        } else {
            // Prefer first adjacent pair if present; record all Texture3Ds in probeCandidateSlots
            // so Layer 2 still neutralizes probes cleanly without leaking.
            bool foundPair = false;
            for (size_t k = 0u; k + 1u < slots3d.size(); ++k) {
                if (slots3d[k + 1u] == slots3d[k] + 1u) {
                    info.probeSlot = slots3d[k];
                    info.probeOcclusionSlot = slots3d[k + 1u];
                    info.hasProbeSlot = true;
                    info.hasProbeOcclusionSlot = true;
                    foundPair = true;
                    break;
                }
            }
            if (!foundPair) {
                info.probeSlot = slots3d[0];
                info.hasProbeSlot = true;
            }
            info.flags |= kAbiProbeAmbiguous;
            for (uint32_t s : slots3d) {
                info.probeCandidateSlots.Set(s);
            }
        }
    }

    // Cookie slot: single remaining Texture3D outside probeSlot/probeOcclusionSlot
    if (info.hasLightSlot) {
        uint32_t extra3d = 0u;
        uint32_t lastExtra = 0u;
        texture3dSlots.ForEachSet([&](uint32_t s) {
            if ((info.hasProbeSlot && s == info.probeSlot) ||
                (info.hasProbeOcclusionSlot && s == info.probeOcclusionSlot)) {
                return;
            }
            ++extra3d;
            lastExtra = s;
        });
        if (extra3d == 1u) {
            info.cookieSlot = lastExtra;
            info.hasCookie = true;
        }
    }

    // Volumetric smoke shader signature: no 480B lightSlot, declares cb3[1990]
    if (!info.hasLightSlot && info.cb3Count == kSuppressionNativeCb3Rows) {
        info.flags |= kAbiSmokeShader;
    }

    if (outInfo) *outInfo = info;
    return true;
}

inline bool NeedsLightingSuppression(const SuppressionAbiInfo& info) {
    if ((info.flags & kAbiValidProgram) == 0u) return false;
    return (info.flags & (kAbiCb3Lighting | kAbiSunDirection | kAbiSunRadiance |
                          kAbiClusteredLights | kAbiProbeBuffer | kAbiFogRead)) != 0u ||
           info.hasLightSlot ||
           info.hasProbeSlot ||
           info.lightmapArrayMask != 0u ||
           info.cubeSlots.Any() ||
           info.cubeArraySlots.Any();
}

// ----------------------------------------------------------------------------
// Selective Per-Feature Native Lighting Suppression Config (#327 / v18)
// Enables clean Eevee ("Raster + GI"), Hybrid RT, Full RT, and Cycles modes
// without double-lighting or breaking doorway sun shadows on dynamic actors.
// ----------------------------------------------------------------------------
struct RtSuppressionConfig {
    bool enabled = false;
    bool suppressSun = false;          // RT_FEAT_DIRECT_SUN (sun/CSM/t1/probeOcclusion/cb2)
    bool suppressLocalLights = false;  // RT_FEAT_LOCAL_LIGHTS (clustered lamps, fake emissives, additive decals)
    bool suppressGi = false;           // RT_FEAT_RTGI || DIRECT_SUN || LOCAL_LIGHTS (t2, probeSlot, cb3[7..9,18], cb4 SSAO)
    bool suppressSpec = false;         // RT_FEAT_REFLECTIONS (cubemaps, cb3[20,25..33], native water)
    bool captureGlass = false;         // RT_FEAT_GLASS (frontmost GlassGBuffer capture)
    bool suppressFog = false;          // volActive (C_GradientFog/C_EnvCubemapFog, cb4[25,33].w, cb12, map haze cards)
    bool suppressSky = false;          // RT_FEAT_SKY_REPLACEMENT (SunFx, CloudFx, SkipNativeSky)
    bool replaceTonemap = true;        // false in Eevee Path A so native post_process runs after InjectEeveeGi
    bool suppressFrost = true;         // r_csgo_frost_force + Hook_FrostPack

    uint8_t Cb3ProfileMask() const noexcept {
        return static_cast<uint8_t>(
            (suppressSun ? 1u : 0u) |
            (suppressLocalLights ? 2u : 0u) |
            (suppressGi ? 4u : 0u) |
            (suppressSpec ? 8u : 0u));
    }

    uint8_t Cb4ProfileMask() const noexcept {
        return static_cast<uint8_t>(
            (suppressGi ? 1u : 0u) |  // CS2 SSAO (cb4[1].x)
            (suppressFog ? 2u : 0u)); // CS2 Fog  (cb4[0].z, cb4[25].w, cb4[33].w)
    }

    bool AnyLightingSuppression() const noexcept {
        return suppressSun || suppressLocalLights || suppressGi || suppressSpec;
    }

    bool operator==(const RtSuppressionConfig& rhs) const noexcept {
        return enabled == rhs.enabled &&
               suppressSun == rhs.suppressSun &&
               suppressLocalLights == rhs.suppressLocalLights &&
               suppressGi == rhs.suppressGi &&
               suppressSpec == rhs.suppressSpec &&
               captureGlass == rhs.captureGlass &&
               suppressFog == rhs.suppressFog &&
               suppressSky == rhs.suppressSky &&
               replaceTonemap == rhs.replaceTonemap &&
               suppressFrost == rhs.suppressFrost;
    }
    bool operator!=(const RtSuppressionConfig& rhs) const noexcept { return !(*this == rhs); }
};

inline RtSuppressionConfig MakeFullSuppressionConfig(bool enabled, bool suppressFrost = true,
                                                     bool suppressSky = true) noexcept {
    RtSuppressionConfig cfg{};
    if (!enabled) return cfg;
    cfg.enabled = true;
    cfg.suppressSun = true;
    cfg.suppressLocalLights = true;
    cfg.suppressGi = true;
    cfg.suppressSpec = true;
    cfg.captureGlass = true;
    cfg.suppressFog = true;
    cfg.suppressSky = suppressSky;
    cfg.replaceTonemap = true;
    cfg.suppressFrost = suppressFrost;
    return cfg;
}

inline RtSuppressionConfig RtSuppressionConfigFromFeatures(uint32_t featureMask,
                                                           bool volActive,
                                                           bool replaceTonemap,
                                                           bool suppressFrost = true) noexcept {
    RtSuppressionConfig cfg{};
    if (featureMask == RT_FEAT_NONE) return cfg;
    cfg.enabled = true;
    cfg.suppressSun = (featureMask & RT_FEAT_DIRECT_SUN) != 0u;
    cfg.suppressLocalLights = (featureMask & RT_FEAT_LOCAL_LIGHTS) != 0u;
    cfg.suppressGi = (featureMask & (RT_FEAT_RTGI | RT_FEAT_DIRECT_SUN | RT_FEAT_LOCAL_LIGHTS)) != 0u;
    cfg.suppressSpec = (featureMask & RT_FEAT_REFLECTIONS) != 0u;
    cfg.captureGlass = (featureMask & RT_FEAT_GLASS) != 0u;
    // CS2 colours its fog from its own sky. Once the sun is ours, a native draw's colour holds only
    // emissive, so native fog would be added on top of the ray-traced lighting: distant buildings
    // glowed white under bright skyboxes. It stays only while CS2 still lights the world.
    cfg.suppressFog = cfg.suppressSun || (((featureMask & RT_FEAT_VOLUMETRICS) != 0u) && volActive);
    cfg.suppressSky = (featureMask & RT_FEAT_SKY_REPLACEMENT) != 0u;
    cfg.replaceTonemap = replaceTonemap;
    cfg.suppressFrost = suppressFrost;
    return cfg;
}

// Pure Layer 0 engine-side suppression policy derived from RtSuppressionConfig.
// Crucially, LightFx_SetSceneLightsEnabled(false) zeroes ALL lights INCLUDING lightType == 0
// (the map sun) in LightFx.cpp:593, and BakedShadowFx_SetEnabled(false) strips static sun shadows.
// Therefore both are disabled ONLY when cfg.suppressSun is true; when (!suppressSun && suppressLocalLights),
// Layer 2 (lightSlot/clusterMaskSlot/cb3[19].z=0) + RtGBuffer breakc_z strip 100% of local clustered
// lights without killing native CS2 sunlight.
struct Layer0TakeoverPolicy {
    bool suppressEnvSun = false;        // LightFx_SetEnvironmentSunSuppressed
    bool disableDynamicShadows = false; // DynamicShadowFx_SetEnabled(false)
    bool disableBakedShadows = false;   // BakedShadowFx_SetEnabled(false)
    bool disableAllSceneLights = false; // LightFx_SetSceneLightsEnabled(false)
    bool hideSunDisc = false;           // SunFx_SetVisible(false)
    bool hideClouds = false;            // CloudFx_SetEnvironmentHidden(true)
    bool suppressFogEntities = false;   // C_GradientFog / C_EnvCubemapFog
    bool suppressFakeEmissives = false; // Fake daytime baked-bounce emissives
    bool suppressFrost = false;         // r_csgo_frost_force + Hook_FrostPack
};

inline Layer0TakeoverPolicy ComputeLayer0TakeoverPolicy(const RtSuppressionConfig& cfg) noexcept {
    Layer0TakeoverPolicy p{};
    if (!cfg.enabled) return p;
    p.suppressEnvSun        = cfg.suppressSun;
    p.disableDynamicShadows = cfg.suppressSun;
    p.disableBakedShadows   = cfg.suppressSun;
    p.disableAllSceneLights = cfg.suppressSun && cfg.suppressLocalLights;
    p.hideSunDisc           = cfg.suppressSky;
    p.hideClouds            = cfg.suppressSky;
    p.suppressFogEntities   = cfg.suppressFog;
    p.suppressFakeEmissives = cfg.suppressSun || cfg.suppressLocalLights;
    p.suppressFrost         = cfg.suppressFrost;
    return p;
}

// CS2 binds cubemap fog on TextureCube t12 (0x1000) in shaders reading cb4[25|33].w, while
// environment reflection probes live on TextureCubeArray t10 (0x0400). Splitting t12 cubemap fog
// out of suppressSpec into suppressFog prevents Hybrid / Fog-OFF modes from blacking out CS2 fog.
inline bool IsCubemapFogSlot(uint32_t slot, const SuppressionAbiInfo& abi) noexcept {
    return slot == kSuppressionCubemapFogSlot && (abi.flags & kAbiFogRead) != 0u;
}

inline bool ShouldNeutralizeCubeSlot(uint32_t slot, const SuppressionAbiInfo& abi,
                                     const RtSuppressionConfig& cfg) noexcept {
    if (IsCubemapFogSlot(slot, abi)) {
        return cfg.suppressFog;
    }
    return cfg.suppressSpec;
}

// ----------------------------------------------------------------------------
// Sub-Range-Safe CB Clone Cache Key & Mutation Epoch Tracker (#45/#62/#327)
// Keyed strictly by (ID3D11Buffer*, mutationEpoch, firstConstant, numConstants,
// patchProfileMask) so dynamic Map/UpdateSubresource reuse across passes AND
// live Eevee/Hybrid/Full feature toggles NEVER hit a stale CB clone.
// ----------------------------------------------------------------------------
struct CbCloneCacheKey {
    uintptr_t bufferKey = 0u;
    uint64_t  mutationEpoch = 0u;
    uint32_t  firstConstant = 0u; // in 16-byte float4 constants
    uint32_t  numConstants = 0u;  // in 16-byte float4 constants
    uint8_t   patchProfileMask = 0u;

    bool operator==(const CbCloneCacheKey& rhs) const {
        return bufferKey == rhs.bufferKey &&
               mutationEpoch == rhs.mutationEpoch &&
               firstConstant == rhs.firstConstant &&
               numConstants == rhs.numConstants &&
               patchProfileMask == rhs.patchProfileMask;
    }
    bool operator!=(const CbCloneCacheKey& rhs) const { return !(*this == rhs); }
};

struct CbCloneCacheKeyHash {
    size_t operator()(const CbCloneCacheKey& k) const noexcept {
        uint64_t h = uint64_t(k.bufferKey) * 11400714819323198485ull;
        h ^= k.mutationEpoch * 0x9E3779B97F4A7C15ull;
        h ^= (uint64_t(k.firstConstant) << 32u) | uint64_t(k.numConstants);
        h ^= uint64_t(k.patchProfileMask) * 0x517CC1B727220A95ull;
        h ^= (h >> 33u);
        h *= 0xFF51AFD7ED558CCDull;
        h ^= (h >> 33u);
        return size_t(h);
    }
};

class CbBufferMutationTracker {
public:
    uint64_t NoteMutation(uintptr_t bufferKey) {
        if (bufferKey == 0u) return 0u;
        const uint64_t next = ++m_globalEpoch;
        m_epochs[bufferKey] = next;
        return next;
    }

    uint64_t EpochOf(uintptr_t bufferKey) const {
        if (bufferKey == 0u) return 0u;
        const auto it = m_epochs.find(bufferKey);
        return (it != m_epochs.end()) ? it->second : 0u;
    }

    void Forget(uintptr_t bufferKey) {
        if (bufferKey != 0u) m_epochs.erase(bufferKey);
    }

    void Clear() {
        m_epochs.clear();
        // Keep m_globalEpoch monotonic across resets so old keys never collide.
        ++m_globalEpoch;
    }

    size_t TrackedCount() const { return m_epochs.size(); }

private:
    uint64_t m_globalEpoch = 1u;
    std::unordered_map<uintptr_t, uint64_t> m_epochs;
};

struct CbCopyBox {
    uint32_t leftByte = 0u;
    uint32_t rightByte = 0u;
    uint32_t windowBytes = 0u;
    bool     valid = false;
};

// Computes the exact byte-range box to copy from native CB to clone offset 0.
// Rejects invalid/empty/misaligned windows and clamps to bufferByteWidth.
inline CbCopyBox ComputeCbWindowBox(uint32_t bufferByteWidth, uint32_t firstConstant,
                                    uint32_t numConstants) {
    CbCopyBox out{};
    if (bufferByteWidth < 16u || (bufferByteWidth % 16u) != 0u) return out;
    const uint64_t startByte = uint64_t(firstConstant) * 16ull;
    if (startByte >= uint64_t(bufferByteWidth)) return out;
    const uint64_t availBytes = uint64_t(bufferByteWidth) - startByte;
    const uint64_t reqBytes = (numConstants == 0u)
                                  ? availBytes
                                  : (std::min)(availBytes, uint64_t(numConstants) * 16ull);
    const uint64_t alignedBytes = reqBytes & ~15ull;
    if (alignedBytes == 0u || alignedBytes > 65536ull) return out;
    out.leftByte = uint32_t(startByte);
    out.windowBytes = uint32_t(alignedBytes);
    out.rightByte = out.leftByte + out.windowBytes;
    out.valid = true;
    return out;
}

// ----------------------------------------------------------------------------
// Sparse Zero-Lit cb3 & Zero-Fog cb4 Patch Builders (NaN-Safe!)
// Never overwrites non-owned camera/projection/screen/time rows.
// ----------------------------------------------------------------------------
struct CbRowPatch {
    uint32_t offsetBytes = 0u;
    uint32_t sizeBytes = 0u;
    float    values[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

inline void AppendZeroRows(std::vector<CbRowPatch>& out, uint32_t firstRow, uint32_t rowCount,
                           uint32_t windowBytes) {
    for (uint32_t r = 0u; r < rowCount; ++r) {
        const uint32_t off = (firstRow + r) * 16u;
        if (off + 16u <= windowBytes) {
            out.push_back(CbRowPatch{off, 16u, {0.0f, 0.0f, 0.0f, 0.0f}});
        }
    }
}

inline void AppendPartialPatch(std::vector<CbRowPatch>& out, uint32_t offsetBytes,
                               uint32_t sizeBytes, float x, float y, float z, float w,
                               uint32_t windowBytes) {
    if (sizeBytes > 0u && sizeBytes <= 16u && offsetBytes + sizeBytes <= windowBytes) {
        out.push_back(CbRowPatch{offsetBytes, sizeBytes, {x, y, z, w}});
    }
}

// Builds sparse selective patches relative to clone window offset 0 for CS2's cb3 lighting CB.
// Strictly preserves CS2 native direct/probe-occlusion rows (`cb3[0..3]`, `cb3[21]`,
// `cb3[1177..1182]`, `cb3[1945..1947]`, `cb3[1953]`) when `cfg.suppressSun == false` (Eevee
// doorway-shadow invariant, #327 §2).
inline std::vector<CbRowPatch> BuildSelectiveCb3Patches(uint32_t windowBytes,
                                                        const RtSuppressionConfig& cfg,
                                                        bool writeNeutralProbeTransform) {
    std::vector<CbRowPatch> patches;
    patches.reserve(40u);

    if (cfg.suppressSun) {
        // cb3[0..3]: shadow filter kernel
        AppendZeroRows(patches, 0u, 4u, windowBytes);
    }
    if (cfg.suppressLocalLights) {
        // cb3[6].xy: clustered light count mask
        AppendPartialPatch(patches, 6u * 16u, 8u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes);
    }
    if (cfg.suppressGi) {
        // cb3[7..9]: ambient fill rows
        AppendZeroRows(patches, 7u, 3u, windowBytes);
        // cb3[18]: flat ambient floor term
        AppendZeroRows(patches, 18u, 1u, windowBytes);
    }
    if (cfg.suppressLocalLights) {
        // cb3[19]: clustered light loop mask word count (cb3[19].z = 0 => 0 iterations!)
        AppendZeroRows(patches, 19u, 1u, windowBytes);
    }
    if (cfg.suppressSpec) {
        // cb3[20]: reflection-cube list count
        AppendZeroRows(patches, 20u, 1u, windowBytes);
    }
    if (cfg.suppressSun) {
        // cb3[21]: probe list count — kept intact when !suppressSun so probeOcclusionSlot
        // still delivers native CS2 doorway sun shadows on dynamic actors & props!
        AppendZeroRows(patches, 21u, 1u, windowBytes);
    }
    if (cfg.suppressLocalLights) {
        // cb3[22..23]: cluster tiles & slices
        AppendZeroRows(patches, 22u, 2u, windowBytes);
    }
    if (cfg.suppressSun || cfg.suppressLocalLights) {
        // cb3[24].y: lighting control flag
        AppendPartialPatch(patches, 24u * 16u + 4u, 4u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes);
    }
    if (cfg.suppressSpec) {
        // cb3[25..32]: reflection probe record
        AppendZeroRows(patches, 25u, 8u, windowBytes);
        // cb3[33]: reflection normalization row — (0,0,0,1) prevents dp4(..., cb3[33]) == 0 NaN!
        AppendPartialPatch(patches, 33u * 16u, 16u, 0.0f, 0.0f, 0.0f, 1.0f, windowBytes);
    }

    if (cfg.suppressSun && writeNeutralProbeTransform) {
        // cb3[1177..1182]: valid single-cell neutral probe mapping into 1x1x6 black Texture3D
        // (matching Relight::PackProbe bounds [-32768..+32768] so UVs stay finite in [0,1]).
        constexpr float kInvExtent = 1.0f / 65536.0f;
        AppendPartialPatch(patches, 1177u * 16u, 16u, kInvExtent, 0.0f, 0.0f, 0.5f, windowBytes);
        AppendPartialPatch(patches, 1178u * 16u, 16u, 0.0f, kInvExtent, 0.0f, 0.5f, windowBytes);
        AppendPartialPatch(patches, 1179u * 16u, 16u, 0.0f, 0.0f, kInvExtent, 0.5f, windowBytes);
        AppendPartialPatch(patches, 1180u * 16u, 16u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes);
        AppendPartialPatch(patches, 1181u * 16u, 16u, 1.0f, 1.0f, 1.0f, 0.0f, windowBytes);
        AppendPartialPatch(patches, 1182u * 16u, 16u, 10000.0f, 10000.0f, 10000.0f, 0.0f, windowBytes);
    }

    if (cfg.suppressSun) {
        // cb3[1945]: sun direction — unit vector (0,0,1,0) avoids normalize(0) NaN!
        AppendPartialPatch(patches, 1945u * 16u, 16u, 0.0f, 0.0f, 1.0f, 0.0f, windowBytes);
        // cb3[1946].xyz: sun radiance = 0
        AppendPartialPatch(patches, 1946u * 16u, 12u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes);
        // cb3[1947]: sun secondary/ambient radiance = 0
        AppendZeroRows(patches, 1947u, 1u, windowBytes);
        // cb3[1953].xyz: cascade count = 0, screen-shadow flag = 0, bias = 0
        AppendPartialPatch(patches, 1953u * 16u, 12u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes);
    }
    return patches;
}

// Backward-compatible Full-RT cb3 patch builder.
inline std::vector<CbRowPatch> BuildZeroLitCb3Patches(uint32_t windowBytes,
                                                      bool writeNeutralProbeTransform) {
    return BuildSelectiveCb3Patches(windowBytes, MakeFullSuppressionConfig(true),
                                    writeNeutralProbeTransform);
}

// Sparse selective patches for cb4 (PerView), cleanly splitting CS2 SSAO (`cb4[1].x`,
// verified in EnvironmentNativeAtmosphereMath.h:87) from native fog (`cb4[0].z` cubemap fog
// toggle verified in 24e09ebd966c4ef7-v5.gbdxbc:940, plus `cb4[25].w` and `cb4[33].w` opacity)
// so Eevee (`suppressGi=true, suppressFog=false`) zeroes SSAO while preserving gradient & cubemap fog!
inline std::vector<CbRowPatch> BuildSelectiveCb4Patches(uint32_t windowBytes,
                                                        bool suppressSsao,
                                                        bool suppressFog) {
    std::vector<CbRowPatch> patches;
    patches.reserve(4u);
    if (suppressSsao) {
        AppendPartialPatch(patches, 1u * 16u + 0u, 4u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes);  // cb4[1].x (SSAO)
    }
    if (suppressFog) {
        AppendPartialPatch(patches, 0u * 16u + 8u, 4u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes);  // cb4[0].z (cubemap fog enable)
        AppendPartialPatch(patches, 25u * 16u + 12u, 4u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes); // cb4[25].w (gradient fog opacity)
        AppendPartialPatch(patches, 33u * 16u + 12u, 4u, 0.0f, 0.0f, 0.0f, 0.0f, windowBytes); // cb4[33].w (cubemap fog opacity)
    }
    return patches;
}

// Backward-compatible Full-RT cb4 patch builder (zeroes both SSAO and fog).
inline std::vector<CbRowPatch> BuildZeroFogCb4Patches(uint32_t windowBytes) {
    return BuildSelectiveCb4Patches(windowBytes, true, true);
}

// ----------------------------------------------------------------------------
// Boundary Shader, Viewport, Shader Family & Material Classifiers
// ----------------------------------------------------------------------------
enum class BoundaryShaderKind : uint8_t {
    None = 0,
    Tonemap,              // post_process.vfx_ps
    SniperScope,          // legacy_sniper_scope.vfx_ps
    Crosshair,            // csgo_crosshair.vfx_ps
    Flashbang,            // csgo_flashbang_overlay.vfx_ps
    UiOverlay,            // ui.vfx_ps
    Panorama,             // panorama*
    MboitCombine,         // mboit_mixed_combine.vfx_ps
    WaterReflectionSmoke, // write_smoke_depth_water_reflection.vfx_ps
    SkyBackdrop,          // sky.vfx_ps / sky_pc_50_ps
};

inline BoundaryShaderKind ClassifyBoundaryShader(const char* psDebugName) {
    if (!psDebugName || !psDebugName[0]) return BoundaryShaderKind::None;
    if (detail::EqualsCaseInsensitive(psDebugName, "post_process.vfx_ps")) {
        return BoundaryShaderKind::Tonemap;
    }
    if (detail::EqualsCaseInsensitive(psDebugName, "legacy_sniper_scope.vfx_ps")) {
        return BoundaryShaderKind::SniperScope;
    }
    if (detail::EqualsCaseInsensitive(psDebugName, "csgo_crosshair.vfx_ps")) {
        return BoundaryShaderKind::Crosshair;
    }
    if (detail::EqualsCaseInsensitive(psDebugName, "csgo_flashbang_overlay.vfx_ps")) {
        return BoundaryShaderKind::Flashbang;
    }
    if (detail::EqualsCaseInsensitive(psDebugName, "ui.vfx_ps")) {
        return BoundaryShaderKind::UiOverlay;
    }
    if (detail::StartsWithCaseInsensitive(psDebugName, "panorama")) {
        return BoundaryShaderKind::Panorama;
    }
    if (detail::EqualsCaseInsensitive(psDebugName, "mboit_mixed_combine.vfx_ps")) {
        return BoundaryShaderKind::MboitCombine;
    }
    if (detail::EqualsCaseInsensitive(psDebugName, "write_smoke_depth_water_reflection.vfx_ps")) {
        return BoundaryShaderKind::WaterReflectionSmoke;
    }
    if (detail::EqualsCaseInsensitive(psDebugName, "sky.vfx_ps") ||
        detail::EqualsCaseInsensitive(psDebugName, "sky_pc_50_ps")) {
        return BoundaryShaderKind::SkyBackdrop;
    }
    return BoundaryShaderKind::None;
}

inline bool IsHardUiOrOverlayBoundary(BoundaryShaderKind kind) {
    switch (kind) {
    case BoundaryShaderKind::SniperScope:
    case BoundaryShaderKind::Crosshair:
    case BoundaryShaderKind::Flashbang:
    case BoundaryShaderKind::UiOverlay:
    case BoundaryShaderKind::Panorama:
        return true;
    default:
        return false;
    }
}

enum class ViewportKind : uint8_t {
    SecondaryOrInvalid = 0,
    MainWorld,    // [0.00, 0.95], >= 256
    Viewmodel,    // [0.00, 0.10], >= 256
    Skybox3D,     // [0.95, 1.00], >= 256
    SkyBackdrop,  // [1.00, 1.00], >= 256
    ReducedSmoke, // [0..0.95 | 0..0.10 | 0.95..1.0], >= 64 and < 256
};

inline ViewportKind ClassifyViewport(float width, float height, float minDepth, float maxDepth) {
    if (!std::isfinite(width) || !std::isfinite(height) ||
        !std::isfinite(minDepth) || !std::isfinite(maxDepth)) {
        return ViewportKind::SecondaryOrInvalid;
    }
    auto nearVal = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    const bool bigEnough = (width >= kSuppressionViewSmallest && height >= kSuppressionViewSmallest);
    const bool smokeEnough = (width >= kSuppressionSmokeViewSmallest && height >= kSuppressionSmokeViewSmallest);

    if (bigEnough && nearVal(minDepth, 1.0f) && nearVal(maxDepth, 1.0f)) {
        return ViewportKind::SkyBackdrop;
    }
    const bool worldDepth = nearVal(minDepth, 0.0f) && nearVal(maxDepth, 0.95f);
    const bool vmDepth = nearVal(minDepth, 0.0f) && nearVal(maxDepth, 0.10f);
    const bool sky3dDepth = nearVal(minDepth, 0.95f) && nearVal(maxDepth, 1.0f);
    if (!worldDepth && !vmDepth && !sky3dDepth) {
        return ViewportKind::SecondaryOrInvalid;
    }
    if (bigEnough) {
        if (worldDepth) return ViewportKind::MainWorld;
        if (vmDepth) return ViewportKind::Viewmodel;
        return ViewportKind::Skybox3D;
    }
    if (smokeEnough) {
        return ViewportKind::ReducedSmoke;
    }
    return ViewportKind::SecondaryOrInvalid;
}

enum ShaderFamilyFlags : uint32_t {
    kFamilyNone         = 0u,
    kFamilyCharacter    = 1u << 0,
    kFamilyWeapon       = 1u << 1,
    kFamilyFoliage      = 1u << 2,
    kFamilyDecal        = 1u << 3, // csgo_static_overlay / csgo_projected_decals
    kFamilyGlass        = 1u << 4, // csgo_glass / _glass.vfx
    kFamilyWater        = 1u << 5, // csgo_water*
    kFamilyEffects      = 1u << 6, // csgo_effects
    kFamilyUnlitGeneric = 1u << 7, // csgo_unlitgeneric
    kFamilySpritecard   = 1u << 8, // spritecard.vfx
    kFamilySky          = 1u << 9, // sky.vfx / sky_pc_50
    kFamilySmoke        = 1u << 10, // volumetric smoke shaders
    kFamilyFakeInterior = 1u << 11, // csgo_simple_3layer_parallax: painted windows
};

inline uint32_t ClassifyShaderFamily(const char* vsDebugName, const char* psDebugName) {
    uint32_t f = kFamilyNone;
    auto check = [&](const char* name) {
        if (!name || !name[0]) return;
        if (detail::ContainsCaseInsensitive(name, "csgo_character")) f |= kFamilyCharacter;
        if (detail::ContainsCaseInsensitive(name, "csgo_weapon") ||
            detail::ContainsCaseInsensitive(name, "weapon_")) {
            f |= kFamilyWeapon;
        }
        if (detail::ContainsCaseInsensitive(name, "csgo_foliage") ||
            detail::ContainsCaseInsensitive(name, "foliage")) {
            f |= kFamilyFoliage;
        }
        if (detail::ContainsCaseInsensitive(name, "csgo_static_overlay") ||
            detail::ContainsCaseInsensitive(name, "projected_decal") ||
            detail::ContainsCaseInsensitive(name, "decal")) {
            f |= kFamilyDecal;
        }
        if (detail::ContainsCaseInsensitive(name, "csgo_glass") ||
            detail::ContainsCaseInsensitive(name, "_glass.vfx") ||
            detail::ContainsCaseInsensitive(name, "glass.vfx")) {
            f |= kFamilyGlass;
        }
        if (detail::ContainsCaseInsensitive(name, "csgo_water") ||
            detail::ContainsCaseInsensitive(name, "water_fancy")) {
            f |= kFamilyWater;
        }
        if (detail::ContainsCaseInsensitive(name, "csgo_effects")) f |= kFamilyEffects;
        if (detail::ContainsCaseInsensitive(name, "3layer_parallax")) f |= kFamilyFakeInterior;
        if (detail::ContainsCaseInsensitive(name, "csgo_unlitgeneric") ||
            detail::ContainsCaseInsensitive(name, "unlitgeneric")) {
            f |= kFamilyUnlitGeneric;
        }
        if (detail::ContainsCaseInsensitive(name, "spritecard")) f |= kFamilySpritecard;
        if (detail::EqualsCaseInsensitive(name, "sky.vfx_ps") ||
            detail::EqualsCaseInsensitive(name, "sky.vfx_vs") ||
            detail::EqualsCaseInsensitive(name, "sky_pc_50_ps")) {
            f |= kFamilySky;
        }
        if (detail::ContainsCaseInsensitive(name, "smoke_volume") ||
            detail::ContainsCaseInsensitive(name, "csgo_smoke") ||
            detail::ContainsCaseInsensitive(name, "write_smoke_depth")) {
            f |= kFamilySmoke;
        }
    };
    check(vsDebugName);
    check(psDebugName);
    return f;
}

// Identifies fake daytime baked bounce/window emissive materials to zero in Layer 0,
// while leaving true physical emissives (neon signs, monitors, bomb LEDs, reticles) intact.
inline bool IsFakeBakedEmissiveMaterial(const char* materialName) {
    if (!materialName || !materialName[0]) return false;
    return detail::ContainsCaseInsensitive(materialName, "glass_stained") ||
           detail::ContainsCaseInsensitive(materialName, "window_glow") ||
           detail::ContainsCaseInsensitive(materialName, "baked_bounce") ||
           detail::ContainsCaseInsensitive(materialName, "sky_lightcard");
}

// ----------------------------------------------------------------------------
// Hardware Z-Tested Frontmost GlassGBuffer Depth Policy & Slot Layout (#62/#74)
// Slot 0 MUST be TintOpacity so unmodified single-output csgo_glass.vfx_ps
// writes RGBA tint/opacity safely to o0 without corrupting NormalRough (o1).
// ----------------------------------------------------------------------------
inline constexpr uint32_t kGlassRtvSlotTintOpacity = 0u; // o0: RGBA16F glass tint + opacity
inline constexpr uint32_t kGlassRtvSlotNormalRough = 1u; // o1: RGBA16F world normal + roughness
inline constexpr uint32_t kGlassRtvSlotMotion      = 2u; // o2: RG16F glass motion vectors

struct GlassDepthPolicy {
    bool  reversedDepth = true;
    bool  depthEnable = true;
    bool  depthWriteAll = true;           // D3D11_DEPTH_WRITE_MASK_ALL
    bool  useGreaterEqual = true;         // reversed ? GREATER_EQUAL : LESS_EQUAL
    float clearDepth = 0.0f;              // reversed ? 0.0f : 1.0f
    bool  suppressColorWriteToMboit = true;
};

inline GlassDepthPolicy ComputeGlassDepthPolicy(bool reversedDepth) {
    GlassDepthPolicy p{};
    p.reversedDepth = reversedDepth;
    p.depthEnable = true;
    p.depthWriteAll = true;
    p.useGreaterEqual = reversedDepth;
    p.clearDepth = reversedDepth ? 0.0f : 1.0f;
    p.suppressColorWriteToMboit = true;
    return p;
}

inline bool IsGlassCloser(float candidateZ, float existingZ, bool reversedDepth) {
    return reversedDepth ? (candidateZ >= existingZ) : (candidateZ <= existingZ);
}

// ----------------------------------------------------------------------------
// Stage A-F Frame Boundary State Machine (#45/#62)
// ----------------------------------------------------------------------------
enum class RenderStage : uint8_t {
    Idle = 0,
    StageA_DepthPrepass,
    StageB_OpaqueGBuffer,
    StageC_SyncA_OpaqueLit,
    StageD_Translucents,
    StageE_SyncB_Tonemap,
    StageF_OverlaysAndUi,
};

struct FrameBoundaryState {
    bool enabled = false;
    bool reversedDepth = true;
    RtSuppressionConfig config{};
    RenderStage stage = RenderStage::Idle;

    // Hard exclusion latches (#36/#45/#62)
    bool worldTonemappedThisPresent = false; // g_WorldTonemappedThisPresent
    bool beforeUiFiredThisPresent = false;   // g_BeforeUiFiredThisPresent
    bool syncADispatchedThisPresent = false;
    bool syncBDispatchedThisPresent = false;
    bool glassCapturedThisPresent = false;
    bool translucentsBegan = false; // CS2 finished the opaque world; the rays run a little later

    // Per-frame telemetry
    uint32_t opaqueSuppressedDraws = 0u;
    uint32_t decalSuppressedDraws = 0u;
    uint32_t glassCapturedDraws = 0u;
    uint32_t smokeRelitDraws = 0u;
    uint32_t skippedDraws = 0u;
    uint32_t uiExcludedDraws = 0u;

    void BeginPresent(const RtSuppressionConfig& cfg, bool isReversedDepth) {
        config = cfg;
        enabled = cfg.enabled;
        reversedDepth = isReversedDepth;
        stage = cfg.enabled ? RenderStage::StageA_DepthPrepass : RenderStage::Idle;
        worldTonemappedThisPresent = false;
        beforeUiFiredThisPresent = false;
        syncADispatchedThisPresent = false;
        syncBDispatchedThisPresent = false;
        glassCapturedThisPresent = false;
        translucentsBegan = false;
        opaqueSuppressedDraws = 0u;
        decalSuppressedDraws = 0u;
        glassCapturedDraws = 0u;
        smokeRelitDraws = 0u;
        skippedDraws = 0u;
        uiExcludedDraws = 0u;
    }

    void BeginPresent(bool suppressionEnabled, bool isReversedDepth) {
        BeginPresent(MakeFullSuppressionConfig(suppressionEnabled), isReversedDepth);
    }

    void EndPresent() {
        stage = RenderStage::Idle;
        worldTonemappedThisPresent = false;
        beforeUiFiredThisPresent = false;
    }

    bool IsSuppressionAllowed() const {
        return enabled &&
               !worldTonemappedThisPresent &&
               !beforeUiFiredThisPresent &&
               stage != RenderStage::Idle &&
               stage != RenderStage::StageE_SyncB_Tonemap &&
               stage != RenderStage::StageF_OverlaysAndUi;
    }

    bool IsGlassCaptureAllowed() const {
        return config.captureGlass &&
               IsSuppressionAllowed() &&
               (stage == RenderStage::StageD_Translucents ||
                stage == RenderStage::StageB_OpaqueGBuffer);
    }

    void OnOpaqueColorDraw() {
        if (enabled && stage == RenderStage::StageA_DepthPrepass) {
            stage = RenderStage::StageB_OpaqueGBuffer;
        }
    }

    // Fired at CAfxRenderCallbackBeforeMaybeDrawSmoke
    bool OnBeforeMaybeDrawSmoke() {
        if (!IsSuppressionAllowed() || syncADispatchedThisPresent) {
            return false;
        }
        stage = RenderStage::StageC_SyncA_OpaqueLit;
        translucentsBegan = true;
        syncADispatchedThisPresent = true;
        return true;
    }

    void MarkSyncAComplete() {
        if (enabled && stage == RenderStage::StageC_SyncA_OpaqueLit) {
            stage = RenderStage::StageD_Translucents;
        }
    }

    // Fired on PSSetShader for a classified boundary pixel shader.
    // Returns true ONLY on the first post_process.vfx_ps bind of the frame (triggers Sync B + bypass).
    bool OnBoundaryPixelShaderBound(BoundaryShaderKind kind) {
        if (!enabled) return false;
        if (kind == BoundaryShaderKind::Tonemap) {
            const bool firstTonemap = !worldTonemappedThisPresent && !beforeUiFiredThisPresent;
            worldTonemappedThisPresent = true;
            if (firstTonemap) {
                stage = RenderStage::StageE_SyncB_Tonemap;
                syncBDispatchedThisPresent = true;
                return true;
            }
            stage = RenderStage::StageF_OverlaysAndUi;
            return false;
        }
        if (IsHardUiOrOverlayBoundary(kind)) {
            ++uiExcludedDraws;
            if (worldTonemappedThisPresent || beforeUiFiredThisPresent) {
                stage = RenderStage::StageF_OverlaysAndUi;
            }
            return false;
        }
        return false;
    }

    void MarkSyncBComplete() {
        if (enabled && stage == RenderStage::StageE_SyncB_Tonemap) {
            stage = RenderStage::StageF_OverlaysAndUi;
        }
    }

    void OnBeforeUi() {
        beforeUiFiredThisPresent = true;
        if (enabled) {
            stage = RenderStage::StageF_OverlaysAndUi;
        }
    }
};

// ----------------------------------------------------------------------------
// Unified Per-Draw Classifier & Router (Layer 1/2/3 + Edge Cases)
// ----------------------------------------------------------------------------
enum class DrawRoute : uint8_t {
    Passthrough = 0,           // Depth prepass, secondary views, Stage F UI/overlays, water-refl smoke
    OpaqueSuppressAndGBuffer,  // World, props, characters, viewmodels, cutout foliage, 3D skybox
    DecalSuppressAlbedo,       // Blended albedo/normal decals (RT4 WriteMask=0 preserved)
    SkipBakedAdditiveDecal,    // Additive baked light-spill decals
    SkipNativeSky,             // 2D sky.vfx_ps & csgo_effects sky cube
    SkipMapHazeCard,           // Static map rooftop haze cards (replaced by froxels)
    GlassCaptureFrontmost,     // Hardware Z-tested frontmost GlassGBuffer (suppresses MBOIT color)
    ViewmodelOpticGlass,       // Viewmodel translucent optic (preserves reticle emissive, suppresses cube)
    WaterCaptureMask,          // Suppresses native cubemap/planar reflection & native water shade
    SmokeRelight,              // NativeSmokeAbi (including reduced-res >=64px passes)
    ParticleAdditiveLinearHdr, // Emissive additive VFX (muzzle flash, fire, sparks, tracers): NO dimming
    ParticleAlphaRelight,      // Lit alpha-blended smoke/dust/gunsmoke: Layer 2 zero-light
    TonemapReplaceBoundary,    // post_process.vfx_ps bypass after Sync B blit
};

struct DrawClassificationInput {
    SuppressionAbiInfo abi{};
    BoundaryShaderKind boundaryKind = BoundaryShaderKind::None;
    uint32_t shaderFamily = kFamilyNone;
    ViewportKind viewport = ViewportKind::SecondaryOrInvalid;
    bool hasColorTarget = false;
    bool isBlendEnabled = false;
    bool isAdditiveBlend = false;
    bool hasExtraStages = false; // GS / HS / DS bound
    bool samplesSkyEffectCube = false; // csgo_effects sampling >=256^2 cube at MinDepth>=0.95
    bool isMboitTarget = false;
};

struct DrawClassificationResult {
    DrawRoute route = DrawRoute::Passthrough;
    bool suppressLightingInputs = false;
    bool suppressSsaoInputs = false;
    bool suppressFogInputs = false;
    bool skipNativeDraw = false;
    bool redirectToGlassGBuffer = false;
    bool preserveDecalMetaMask = false; // RT4 WriteMask = 0 for blended decals
    // A painted window: its reflection inputs are the picture itself, so RT reflections have
    // nothing to replace them with and blanking them turned the panes black.
    bool keepNativeReflections = false;
    bool isViewmodel = false;
    bool isSkybox3D = false;
};

// Strict frontmost glass capture eligibility guard (#62):
// Explicitly excludes smoke, MBOIT combine, water-reflection smoke, decals, particles,
// water, sky, depth-only passes, and post-tonemap UI/overlays.
inline bool IsEligibleForGlassCapture(const DrawClassificationInput& in,
                                      const FrameBoundaryState& state) {
    if (!state.IsGlassCaptureAllowed()) return false;
    if (!in.hasColorTarget) return false;
    if (in.viewport != ViewportKind::MainWorld && in.viewport != ViewportKind::Skybox3D) {
        return false;
    }
    if (IsHardUiOrOverlayBoundary(in.boundaryKind) ||
        in.boundaryKind == BoundaryShaderKind::Tonemap ||
        in.boundaryKind == BoundaryShaderKind::MboitCombine ||
        in.boundaryKind == BoundaryShaderKind::WaterReflectionSmoke ||
        in.boundaryKind == BoundaryShaderKind::SkyBackdrop) {
        return false;
    }
    if ((in.abi.flags & kAbiSmokeShader) != 0u) return false;
    if ((in.shaderFamily & (kFamilySmoke | kFamilyDecal | kFamilySpritecard |
                            kFamilyEffects | kFamilyWater | kFamilySky)) != 0u) {
        return false;
    }
    return (in.shaderFamily & kFamilyGlass) != 0u;
}

inline DrawClassificationResult ClassifyDraw(const DrawClassificationInput& in,
                                             const FrameBoundaryState& state) {
    DrawClassificationResult out{};
    out.isViewmodel = (in.viewport == ViewportKind::Viewmodel);
    out.isSkybox3D = (in.viewport == ViewportKind::Skybox3D);

    if (!state.enabled) {
        return out;
    }

    // Hard UI / Scope / Crosshair / Flashbang / Panorama exclusion — NEVER suppress or redirect.
    if (IsHardUiOrOverlayBoundary(in.boundaryKind) || state.beforeUiFiredThisPresent) {
        return out;
    }

    // post_process.vfx_ps boundary replaces native tonemap once per frame in Stage E
    // when replaceTonemap == true; in Eevee Path A (replaceTonemap == false), native
    // post_process.vfx_ps executes on the GI-injected t0 without skipping!
    if (in.boundaryKind == BoundaryShaderKind::Tonemap) {
        if (state.stage == RenderStage::StageE_SyncB_Tonemap) {
            out.route = DrawRoute::TonemapReplaceBoundary;
            out.skipNativeDraw = state.config.replaceTonemap;
        }
        return out;
    }

    // Once world tonemap ran, everything else is Stage F overlay/UI passthrough.
    if (!state.IsSuppressionAllowed()) {
        return out;
    }

    // Water-reflection off-screen smoke pass must NEVER enter suppression or main smoke capture.
    if (in.boundaryKind == BoundaryShaderKind::WaterReflectionSmoke) {
        return out;
    }

    // Depth prepass (no RTV or WriteMask == 0): 100% native passthrough.
    if (!in.hasColorTarget) {
        return out;
    }

    // Non-main viewports (PIP, off-screen planar reflections, thumbnails) bypass suppression.
    if (in.viewport == ViewportKind::SecondaryOrInvalid) {
        return out;
    }

    const RtSuppressionConfig& cfg = state.config;

    // 2D sky backdrop and csgo_effects sky cube skipped ONLY when RT Sky Replacement is enabled.
    if (in.boundaryKind == BoundaryShaderKind::SkyBackdrop ||
        (in.shaderFamily & kFamilySky) != 0u ||
        in.viewport == ViewportKind::SkyBackdrop ||
        ((in.shaderFamily & kFamilyEffects) != 0u && in.samplesSkyEffectCube)) {
        if (cfg.suppressSky) {
            out.route = DrawRoute::SkipNativeSky;
            out.skipNativeDraw = true;
        }
        return out;
    }

    // Distant 3D skybox geometry (ViewportKind::Skybox3D, depth [0.95, 1.00]):
    // When RT Sky Replacement is OFF (`!cfg.suppressSky`, e.g., Eevee or Hybrid with native sky),
    // pass 3D skybox draws straight through so distant skyline/buildings/trees retain 100% native
    // CS2 lighting & aerial haze (#386 / #400 #2). When RT Sky Replacement is ON (`cfg.suppressSky`),
    // keep routing into OpaqueSuppressAndGBuffer so RtGBuffer feeds unlit PBR to live-HDRI 3D skybox relighting.
    if (out.isSkybox3D && !cfg.suppressSky) {
        return out;
    }

    // MBOIT combine pass runs natively on already-relit smoke / translucent accumulation.
    if (in.boundaryKind == BoundaryShaderKind::MboitCombine) {
        return out;
    }

    // Volumetric smoke shaders (including reduced-res >= 64px passes).
    // In Eevee / native-direct modes (!suppressLocalLights && !suppressSun && !suppressFog),
    // CS2's native smoke renders cleanly untouched.
    if ((in.abi.flags & kAbiSmokeShader) != 0u || (in.shaderFamily & kFamilySmoke) != 0u) {
        if (cfg.suppressLocalLights || cfg.suppressSun || cfg.suppressFog) {
            out.route = DrawRoute::SmokeRelight;
            out.suppressLightingInputs = cfg.AnyLightingSuppression();
            out.suppressFogInputs = cfg.suppressFog;
        }
        return out;
    }

    // Reduced-res viewport (< 256px) is ONLY valid for smoke; skip everything else there.
    if (in.viewport == ViewportKind::ReducedSmoke) {
        return out;
    }

    // Water surface: skip native water color write ONLY when RT Reflections owns water.
    if ((in.shaderFamily & kFamilyWater) != 0u) {
        if (cfg.suppressSpec) {
            out.route = DrawRoute::WaterCaptureMask;
            out.suppressLightingInputs = cfg.AnyLightingSuppression();
            out.suppressFogInputs = cfg.suppressFog;
            out.skipNativeDraw = true;
        }
        return out;
    }

    // First-person weapon optic glass: suppress lens cubemap/probes when Glass or Reflections active.
    if (out.isViewmodel && (in.shaderFamily & kFamilyGlass) != 0u && in.isBlendEnabled) {
        if (cfg.captureGlass || cfg.suppressSpec) {
            out.route = DrawRoute::ViewmodelOpticGlass;
            out.suppressLightingInputs = cfg.AnyLightingSuppression();
            out.suppressSsaoInputs = cfg.suppressGi;
            out.suppressFogInputs = cfg.suppressFog;
        }
        return out;
    }

    // World architectural glass: capture into hardware Z-tested frontmost GlassGBuffer ONLY when
    // RT_FEAT_GLASS is enabled; otherwise return Passthrough so native CS2 glass renders intact!
    if ((in.shaderFamily & kFamilyGlass) != 0u && !out.isViewmodel) {
        if (IsEligibleForGlassCapture(in, state)) {
            out.route = DrawRoute::GlassCaptureFrontmost;
            out.suppressLightingInputs = cfg.AnyLightingSuppression();
            out.suppressSsaoInputs = cfg.suppressGi;
            out.suppressFogInputs = cfg.suppressFog;
            out.redirectToGlassGBuffer = true;
        }
        return out;
    }

    // Decals: distinguish baked additive light-spill vs albedo/normal decals.
    if ((in.shaderFamily & kFamilyDecal) != 0u) {
        if (in.isAdditiveBlend) {
            if (cfg.suppressLocalLights || cfg.suppressSun) {
                out.route = DrawRoute::SkipBakedAdditiveDecal;
                out.skipNativeDraw = true;
            }
        } else {
            out.route = DrawRoute::DecalSuppressAlbedo;
            out.suppressLightingInputs = cfg.AnyLightingSuppression() && NeedsLightingSuppression(in.abi);
            out.suppressSsaoInputs = cfg.suppressGi;
            out.suppressFogInputs = cfg.suppressFog;
            out.preserveDecalMetaMask = true;
        }
        return out;
    }

    // Particles / VFX / unlit haze cards
    if ((in.shaderFamily & (kFamilySpritecard | kFamilyEffects | kFamilyUnlitGeneric)) != 0u) {
        if (in.isAdditiveBlend && (in.shaderFamily & (kFamilySpritecard | kFamilyEffects)) != 0u) {
            // Muzzle flashes, molotov fire, sparks, tracers: linear HDR, zero fog (if RT vol), NO dimming!
            out.route = DrawRoute::ParticleAdditiveLinearHdr;
            out.suppressFogInputs = cfg.suppressFog;
            return out;
        }
        if (in.isBlendEnabled && (in.shaderFamily & kFamilyUnlitGeneric) != 0u &&
            !out.isViewmodel && !NeedsLightingSuppression(in.abi)) {
            // Static map haze cards (e.g., rooftop fog cards) skipped ONLY when RT Volumetrics owns fog.
            if (cfg.suppressFog) {
                out.route = DrawRoute::SkipMapHazeCard;
                out.skipNativeDraw = true;
            }
            return out;
        }
        if (in.isBlendEnabled && (in.shaderFamily & (kFamilySpritecard | kFamilyEffects)) != 0u) {
            if (cfg.suppressLocalLights || cfg.suppressSun || cfg.suppressFog) {
                out.route = DrawRoute::ParticleAlphaRelight;
                out.suppressLightingInputs = cfg.AnyLightingSuppression() && NeedsLightingSuppression(in.abi);
                out.suppressFogInputs = cfg.suppressFog;
            }
            return out;
        }
    }

    // Order-independent translucency from any other shader (glass panes on csgo_complex, etc.)
    // stays native: in the G-buffer it became an opaque copy of the pane over the wall behind it.
    if (in.isMboitTarget) {
        return out;
    }
    // So does the second half of that draw, which lights the same surfaces (wire fences, for one) into a
    // single target: with its light taken away the fence came out black and vanished.
    if (in.isBlendEnabled && !out.isViewmodel && state.translucentsBegan) {
        out.suppressFogInputs = cfg.suppressFog;
        return out;
    }

    // Opaque & alpha-cutout world, props, characters, viewmodels, foliage, 3D skybox.
    // Even with extra stages (GS/HS/DS) or without full clustered lightSlot, Layer 2 still
    // suppresses every enabled lighting/probe/cubemap/SSAO/fog input!
    if (NeedsLightingSuppression(in.abi) || !in.isBlendEnabled) {
        out.route = DrawRoute::OpaqueSuppressAndGBuffer;
        out.suppressLightingInputs = cfg.AnyLightingSuppression() && NeedsLightingSuppression(in.abi);
        out.suppressSsaoInputs = cfg.suppressGi;
        out.suppressFogInputs = cfg.suppressFog;
        out.keepNativeReflections = (in.shaderFamily & kFamilyFakeInterior) != 0u;
        return out;
    }

    return out;
}

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_SUPPRESSION_MATH_H
