#define NOMINMAX
#include "RtRayScene.h"

#include "../Environment/EnvironmentShadowMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

#if __has_include("RtDeformFoliageBytecode.h")
#include "RtDeformFoliageBytecode.h"
#define MVM_RT_HAS_DEFORM_BYTECODE 1
#else
#define MVM_RT_HAS_DEFORM_BYTECODE 0
#endif

#if __has_include("RtDebugViewBytecode.h")
#include "RtDebugViewBytecode.h"
#define MVM_RT_HAS_DEBUG_BYTECODE 1
#else
#define MVM_RT_HAS_DEBUG_BYTECODE 0
#endif

namespace Filmmaker::RtLighting {
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT64 AlignUp64(UINT64 v, UINT64 align) {
    return (v + align - 1ull) & ~(align - 1ull);
}

void RequireHr(HRESULT hr, const char *op) {
    if (FAILED(hr)) {
        std::ostringstream oss;
        oss << op << " failed (HRESULT=0x" << std::hex << uint32_t(hr) << ")";
        throw std::runtime_error(oss.str());
    }
}

void SetDebugNameA(ID3D12Object *obj, const char *name) {
    if (!obj || !name || !*name) {
        return;
    }
    wchar_t wbuf[128]{};
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wbuf, 128);
    obj->SetName(wbuf);
}

DXGI_FORMAT ToDxgiFormat(RtTextureFormat fmt) {
    switch (fmt) {
    case RtTextureFormat::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case RtTextureFormat::RGBA8_SRGB:  return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case RtTextureFormat::BGRA8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case RtTextureFormat::BGRA8_SRGB:  return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case RtTextureFormat::R8_UNORM:    return DXGI_FORMAT_R8_UNORM;
    case RtTextureFormat::BC1_UNORM:   return DXGI_FORMAT_BC1_UNORM;
    case RtTextureFormat::BC1_SRGB:    return DXGI_FORMAT_BC1_UNORM_SRGB;
    case RtTextureFormat::BC3_UNORM:   return DXGI_FORMAT_BC3_UNORM;
    case RtTextureFormat::BC3_SRGB:    return DXGI_FORMAT_BC3_UNORM_SRGB;
    case RtTextureFormat::BC4_UNORM:   return DXGI_FORMAT_BC4_UNORM;
    case RtTextureFormat::BC5_UNORM:   return DXGI_FORMAT_BC5_UNORM;
    case RtTextureFormat::BC7_UNORM:   return DXGI_FORMAT_BC7_UNORM;
    case RtTextureFormat::BC7_SRGB:    return DXGI_FORMAT_BC7_UNORM_SRGB;
    default:                           return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

bool IsBlockCompressed(RtTextureFormat fmt) {
    switch (fmt) {
    case RtTextureFormat::BC1_UNORM:
    case RtTextureFormat::BC1_SRGB:
    case RtTextureFormat::BC3_UNORM:
    case RtTextureFormat::BC3_SRGB:
    case RtTextureFormat::BC4_UNORM:
    case RtTextureFormat::BC5_UNORM:
    case RtTextureFormat::BC7_UNORM:
    case RtTextureFormat::BC7_SRGB:
        return true;
    default:
        return false;
    }
}

bool IsSingleChannelFormat(RtTextureFormat fmt) {
    return fmt == RtTextureFormat::R8_UNORM || fmt == RtTextureFormat::BC4_UNORM;
}

uint32_t ComputeRowPitch(RtTextureFormat fmt, uint32_t w) {
    if (IsBlockCompressed(fmt)) {
        const uint32_t blocksX = std::max(1u, (w + 3u) / 4u);
        const uint32_t blockBytes =
            (fmt == RtTextureFormat::BC1_UNORM || fmt == RtTextureFormat::BC1_SRGB || fmt == RtTextureFormat::BC4_UNORM)
                ? 8u
                : 16u;
        return blocksX * blockBytes;
    }
    const uint32_t bpp = (fmt == RtTextureFormat::R8_UNORM) ? 1u : 4u;
    return std::max(1u, w) * bpp;
}

uint32_t ComputeRowCount(RtTextureFormat fmt, uint32_t h) {
    if (IsBlockCompressed(fmt)) {
        return std::max(1u, (h + 3u) / 4u);
    }
    return std::max(1u, h);
}

// Fast 2x2 box downsample for uncompressed single-mip assets exceeding maxDim.
void DownsampleUncompressed2x(const uint8_t *src, uint32_t sw, uint32_t sh, uint32_t channels,
                              std::vector<uint8_t> &dst, uint32_t &dw, uint32_t &dh) {
    dw = std::max(1u, sw / 2u);
    dh = std::max(1u, sh / 2u);
    dst.resize(size_t(dw) * size_t(dh) * channels);
    for (uint32_t y = 0; y < dh; ++y) {
        const uint32_t sy0 = std::min(y * 2u, sh - 1u);
        const uint32_t sy1 = std::min(y * 2u + 1u, sh - 1u);
        for (uint32_t x = 0; x < dw; ++x) {
            const uint32_t sx0 = std::min(x * 2u, sw - 1u);
            const uint32_t sx1 = std::min(x * 2u + 1u, sw - 1u);
            for (uint32_t c = 0; c < channels; ++c) {
                const uint32_t sum =
                    uint32_t(src[(size_t(sy0) * sw + sx0) * channels + c]) +
                    uint32_t(src[(size_t(sy0) * sw + sx1) * channels + c]) +
                    uint32_t(src[(size_t(sy1) * sw + sx0) * channels + c]) +
                    uint32_t(src[(size_t(sy1) * sw + sx1) * channels + c]);
                dst[(size_t(y) * dw + x) * channels + c] = uint8_t((sum + 2u) >> 2u);
            }
        }
    }
}

// Deterministic tileable 32x32x32 3D value noise fallback when VPK perlin_a_z000_tga is absent.
std::vector<uint8_t> GenerateProceduralNoise3D(uint32_t dim) {
    auto hash3 = [](uint32_t x, uint32_t y, uint32_t z, uint32_t salt) -> float {
        uint32_t h = x * 374761393u + y * 668265263u + z * 2147483647u + salt * 1597334677u;
        h = (h ^ (h >> 13u)) * 1274126177u;
        h ^= (h >> 16u);
        return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
    };
    auto smooth3 = [&](float fx, float fy, float fz, uint32_t period, uint32_t salt) -> float {
        const uint32_t x0 = uint32_t(std::floor(fx)) % period;
        const uint32_t y0 = uint32_t(std::floor(fy)) % period;
        const uint32_t z0 = uint32_t(std::floor(fz)) % period;
        const uint32_t x1 = (x0 + 1u) % period;
        const uint32_t y1 = (y0 + 1u) % period;
        const uint32_t z1 = (z0 + 1u) % period;
        const float tx = fx - std::floor(fx);
        const float ty = fy - std::floor(fy);
        const float tz = fz - std::floor(fz);
        const float sx = tx * tx * (3.0f - 2.0f * tx);
        const float sy = ty * ty * (3.0f - 2.0f * ty);
        const float sz = tz * tz * (3.0f - 2.0f * tz);
        auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
        const float c00 = lerp(hash3(x0, y0, z0, salt), hash3(x1, y0, z0, salt), sx);
        const float c10 = lerp(hash3(x0, y1, z0, salt), hash3(x1, y1, z0, salt), sx);
        const float c01 = lerp(hash3(x0, y0, z1, salt), hash3(x1, y0, z1, salt), sx);
        const float c11 = lerp(hash3(x0, y1, z1, salt), hash3(x1, y1, z1, salt), sx);
        return lerp(lerp(c00, c10, sy), lerp(c01, c11, sy), sz);
    };

    std::vector<uint8_t> out(size_t(dim) * dim * dim * 4u, 128u);
    for (uint32_t z = 0; z < dim; ++z) {
        for (uint32_t y = 0; y < dim; ++y) {
            for (uint32_t x = 0; x < dim; ++x) {
                const size_t idx = (size_t(z) * dim * dim + size_t(y) * dim + x) * 4u;
                for (uint32_t c = 0; c < 4u; ++c) {
                    const float n0 = smooth3(float(x) * 0.25f, float(y) * 0.25f, float(z) * 0.25f, dim / 4u, c * 3u + 1u);
                    const float n1 = smooth3(float(x) * 0.50f, float(y) * 0.50f, float(z) * 0.50f, dim / 2u, c * 3u + 2u);
                    const float v = std::clamp(n0 * 0.65f + n1 * 0.35f, 0.0f, 1.0f);
                    out[idx + c] = uint8_t(std::lround(v * 255.0f));
                }
            }
        }
    }
    return out;
}

std::vector<uint32_t> PackTriMaterialIds(const std::vector<uint16_t> &triMats, uint32_t triCount, uint32_t fallbackMat) {
    const uint32_t wordCount = std::max(1u, (triCount + 1u) / 2u);
    std::vector<uint32_t> words(wordCount, 0u);
    for (uint32_t t = 0; t < triCount; ++t) {
        const uint32_t m = (t < triMats.size()) ? uint32_t(triMats[t]) : (fallbackMat & 0xFFFFu);
        words[t >> 1u] |= (m & 0xFFFFu) << ((t & 1u) * 16u);
    }
    return words;
}

D3D12_STATIC_SAMPLER_DESC MakeStaticSampler(UINT shaderRegister, D3D12_TEXTURE_ADDRESS_MODE mode) {
    D3D12_STATIC_SAMPLER_DESC s{};
    s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = mode;
    s.AddressV = mode;
    s.AddressW = mode;
    s.MipLODBias = 0.0f;
    s.MaxAnisotropy = 1;
    s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    s.BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    s.MinLOD = 0.0f;
    s.MaxLOD = D3D12_FLOAT32_MAX;
    s.ShaderRegister = shaderRegister;
    s.RegisterSpace = 0;
    s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    return s;
}

void ComputeAreaWeightedNormals(const std::vector<Environment::Vec3> &positions,
                                const std::vector<uint32_t> &indices,
                                std::vector<uint32_t> &outOctNormals) {
    std::vector<Environment::Vec3> accum(positions.size(), {0.0f, 0.0f, 0.0f});
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        const uint32_t i0 = indices[i + 0];
        const uint32_t i1 = indices[i + 1];
        const uint32_t i2 = indices[i + 2];
        if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) {
            continue;
        }
        const auto e1 = positions[i1] - positions[i0];
        const auto e2 = positions[i2] - positions[i0];
        const auto fn = Environment::Cross(e1, e2);
        accum[i0] = accum[i0] + fn;
        accum[i1] = accum[i1] + fn;
        accum[i2] = accum[i2] + fn;
    }
    outOctNormals.resize(positions.size());
    for (size_t v = 0; v < positions.size(); ++v) {
        outOctNormals[v] = RtPackOctNormal(accum[v].x, accum[v].y, accum[v].z);
    }
}

RayMaterial MakeDefaultMaterial() {
    RayMaterial m{};
    m.albedo_normalTex = RtPackU16Pair(RT_INVALID_TEX16, RT_INVALID_TEX16);
    m.roughMetal_emissiveTex = RtPackU16Pair(RT_INVALID_TEX16, RT_INVALID_TEX16);
    m.albedo2_overrideIdx = RtPackU16Pair(RT_INVALID_TEX16, RT_INVALID_TEX16);
    m.flagsAndClass = RtPackMatFlagsAndClass(RT_MAT_FLAG_OPAQUE, RT_MAT_CLASS_CONCRETE);
    m.albedoTint = {0.5f, 0.5f, 0.5f, 0.0f};
    m.emissiveHdr = {0.0f, 0.0f, 0.0f};
    m.roughnessScale = 0.7f;
    m.metallicScale = 0.0f;
    m.translucency = 0.0f;
    m.addressModes = 0u;
    m.blendMetaIdx = RT_INVALID_INDEX;
    return m;
}

} // namespace

RtRayScene::~RtRayScene() {
    Shutdown();
}

void RtRayScene::SetDeformFoliageBytecode(const void *bytes, size_t byteSize) {
    if (bytes && byteSize > 0) {
        const auto *p = static_cast<const uint8_t *>(bytes);
        customDeformBytecode_.assign(p, p + byteSize);
    } else {
        customDeformBytecode_.clear();
    }
}

void RtRayScene::SetDebugViewBytecode(const void *bytes, size_t byteSize) {
    if (bytes && byteSize > 0) {
        const auto *p = static_cast<const uint8_t *>(bytes);
        customDebugBytecode_.assign(p, p + byteSize);
    } else {
        customDebugBytecode_.clear();
    }
}

bool RtRayScene::ReloadShadersFromDisk(const wchar_t *dxilDir) {
    lastError_.clear();
    if (!initialized_ || !ctx_ || !ctx_->IsReady() || !deformRootSig_ || !debugRootSig_) {
        lastError_ = "ReloadShadersFromDisk: RtRayScene is not initialized";
        return false;
    }
    if (!dxilDir || !*dxilDir) {
        lastError_ = "ReloadShadersFromDisk: null or empty dxilDir";
        return false;
    }

    auto readBinaryFile = [](const std::filesystem::path &path, std::vector<uint8_t> &out) -> bool {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            return false;
        }
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f) {
            return false;
        }
        const auto sz = f.tellg();
        if (sz <= 0 || sz > 32 * 1024 * 1024) {
            return false;
        }
        out.resize(size_t(sz));
        f.seekg(0, std::ios::beg);
        return bool(f.read(reinterpret_cast<char *>(out.data()), sz));
    };

    const std::filesystem::path dir(dxilDir);
    auto loadFirst = [&](const wchar_t *csoName, const wchar_t *dxilName, std::vector<uint8_t> &out) -> bool {
        return readBinaryFile(dir / csoName, out) || readBinaryFile(dir / dxilName, out);
    };

    std::vector<uint8_t> deformBytes;
    std::vector<uint8_t> debugBytes;
    const bool hasDeform = loadFirst(L"RtDeformFoliage.cso", L"RtDeformFoliage.dxil", deformBytes);
    const bool hasDebug = loadFirst(L"RtDebugView.cso", L"RtDebugView.dxil", debugBytes);

    if (!hasDeform && !hasDebug) {
        lastError_ = "ReloadShadersFromDisk: no RtDeformFoliage or RtDebugView .cso/.dxil found in directory";
        return false;
    }

    try {
        auto *dev = ctx_->Device5();
        ComPtr<ID3D12PipelineState> nextDeformPso;
        ComPtr<ID3D12PipelineState> nextDebugPso;

        // Build candidate PSOs before touching live PSOs so invalid bytecode never breaks rendering.
        if (hasDeform) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = deformRootSig_.Get();
            pd.CS = {deformBytes.data(), deformBytes.size()};
            RequireHr(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&nextDeformPso)),
                      "HotReload CreatePSO(RtDeformFoliage)");
            SetDebugNameA(nextDeformPso.Get(), "RtDeformFoliagePSO_Reloaded");
        }
        if (hasDebug) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = debugRootSig_.Get();
            pd.CS = {debugBytes.data(), debugBytes.size()};
            RequireHr(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&nextDebugPso)),
                      "HotReload CreatePSO(RtDebugView)");
            SetDebugNameA(nextDebugPso.Get(), "RtDebugViewPSO_Reloaded");
        }

        // Wait for in-flight GPU work referencing old PSOs, then swap atomically.
        ctx_->WaitIdle();
        if (nextDeformPso) {
            deformPso_ = std::move(nextDeformPso);
            customDeformBytecode_ = std::move(deformBytes);
        }
        if (nextDebugPso) {
            debugPso_ = std::move(nextDebugPso);
            customDebugBytecode_ = std::move(debugBytes);
        }
        ++shaderReloadGeneration_;
        return true;
    } catch (const std::exception &e) {
        lastError_ = e.what();
        return false;
    }
}

std::string RtRayScene::StatusSummary() const {
    std::ostringstream oss;
    oss << "init=" << (initialized_ ? 1 : 0)
        << " hasScene=" << (hasScene_ ? 1 : 0)
        << " opaqueTris=" << stats_.staticOpaqueTris
        << " cutoutTris=" << stats_.staticCutoutTris
        << " foliageTris=" << stats_.animFoliageTris
        << " stainedGlassTris=" << stats_.stainedGlassTris
        << " clearGlassWaterTris=" << stats_.clearGlassWaterTris
        << " emissiveTris=" << stats_.emissiveTris
        << " mats=" << stats_.materialCount
        << " tex=" << stats_.uploadedTextureCount
        << " tlasInst=" << stats_.activeTlasInstances
        << " blasMB=" << (double(stats_.blasCompactedBytes) / (1024.0 * 1024.0))
        << " uncompactedMB=" << (double(stats_.blasUncompactedBytes) / (1024.0 * 1024.0))
        << " texMB=" << (double(stats_.textureVramBytes) / (1024.0 * 1024.0));
    if (!lastError_.empty()) {
        oss << " error=\"" << lastError_ << "\"";
    }
    return oss.str();
}

bool RtRayScene::CreatePipelines() {
    auto *dev = ctx_->Device5();

    // 1. RtDeformFoliage root signature:
    //   [0] Root 32-bit constants b0 (8 DWORDs: windAndStrength + timeAndMeta)
    //   [1] Root SRV t0 (g_restVerts)
    //   [2] Root SRV t1 (g_batches)
    //   [3] Root SRV t2 (g_vertBatchMap)
    //   [4] SRV table t3 (g_foliageNoise Texture3D)
    //   [5] Root UAV u0 (g_deformedVerts)
    //   s0: linear wrap static sampler
    {
        D3D12_DESCRIPTOR_RANGE1 noiseRange{};
        noiseRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        noiseRange.NumDescriptors = 1;
        noiseRange.BaseShaderRegister = 3;
        noiseRange.RegisterSpace = 0;
        noiseRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

        D3D12_ROOT_PARAMETER1 params[6]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, 8};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[2].Descriptor = {1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[3].Descriptor = {2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[4].DescriptorTable = {1, &noiseRange};
        params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[5].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};

        D3D12_STATIC_SAMPLER_DESC noiseSamp = MakeStaticSampler(0, D3D12_TEXTURE_ADDRESS_MODE_WRAP);

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rsDesc.Desc_1_1.NumParameters = 6;
        rsDesc.Desc_1_1.pParameters = params;
        rsDesc.Desc_1_1.NumStaticSamplers = 1;
        rsDesc.Desc_1_1.pStaticSamplers = &noiseSamp;

        ComPtr<ID3DBlob> sigBlob, errBlob;
        RequireHr(D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob),
                  "SerializeVersionedRootSignature(DeformFoliage)");
        RequireHr(dev->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                           IID_PPV_ARGS(&deformRootSig_)),
                  "CreateRootSignature(DeformFoliage)");
        SetDebugNameA(deformRootSig_.Get(), "RtDeformFoliageRootSig");
    }

    // 2. RtDebugView root signature (SM 6.5 unbounded bindless tables with DESCRIPTORS_VOLATILE):
    //   [0] Root CBV b0 (RtLightingFrameParams)
    //   [1] Root 32-bit constants b1 (4 DWORDs: debugMode, width, height, traceMask)
    //   [2] Root SRV t0, space0 (TLAS)
    //   [3] Root SRV t1, space0 (g_materials)
    //   [4] Root SRV t2, space0 (g_instances)
    //   [5] Root SRV t3, space0 (g_blendMetas)
    //   [6] SRV table t0[], space1 (bindless Texture2D g_tex[])
    //   [7] SRV table t0[], space2 (bindless RayVertex[] g_vbs[])
    //   [8] SRV table t0[], space3 (bindless uint[] g_ibs[])
    //   [9] SRV table t0[], space4 (bindless ByteAddressBuffer g_triMats[])
    //  [10] UAV table u0, space0 (g_outDebug)
    //  s0..s4: static samplers (WRAP, MIRROR, CLAMP, BORDER, MIRROR_ONCE)
    {
        auto makeUnbounded = [](UINT space) {
            D3D12_DESCRIPTOR_RANGE1 r{};
            r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            r.NumDescriptors = UINT_MAX;
            r.BaseShaderRegister = 0;
            r.RegisterSpace = space;
            r.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
            r.OffsetInDescriptorsFromTableStart = 0;
            return r;
        };
        D3D12_DESCRIPTOR_RANGE1 rangeTex = makeUnbounded(1);
        D3D12_DESCRIPTOR_RANGE1 rangeVbs = makeUnbounded(2);
        D3D12_DESCRIPTOR_RANGE1 rangeIbs = makeUnbounded(3);
        D3D12_DESCRIPTOR_RANGE1 rangeTri = makeUnbounded(4);

        D3D12_DESCRIPTOR_RANGE1 rangeOut{};
        rangeOut.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        rangeOut.NumDescriptors = 1;
        rangeOut.BaseShaderRegister = 0;
        rangeOut.RegisterSpace = 0;
        rangeOut.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

        D3D12_ROOT_PARAMETER1 params[11]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[1].Constants = {1, 0, 4};
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[2].Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[3].Descriptor = {1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[4].Descriptor = {2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[5].Descriptor = {3, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
        params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[6].DescriptorTable = {1, &rangeTex};
        params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[7].DescriptorTable = {1, &rangeVbs};
        params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[8].DescriptorTable = {1, &rangeIbs};
        params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[9].DescriptorTable = {1, &rangeTri};
        params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[10].DescriptorTable = {1, &rangeOut};

        D3D12_STATIC_SAMPLER_DESC samplers[5] = {
            MakeStaticSampler(0, D3D12_TEXTURE_ADDRESS_MODE_WRAP),
            MakeStaticSampler(1, D3D12_TEXTURE_ADDRESS_MODE_MIRROR),
            MakeStaticSampler(2, D3D12_TEXTURE_ADDRESS_MODE_CLAMP),
            MakeStaticSampler(3, D3D12_TEXTURE_ADDRESS_MODE_BORDER),
            MakeStaticSampler(4, D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE),
        };

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rsDesc.Desc_1_1.NumParameters = 11;
        rsDesc.Desc_1_1.pParameters = params;
        rsDesc.Desc_1_1.NumStaticSamplers = 5;
        rsDesc.Desc_1_1.pStaticSamplers = samplers;

        ComPtr<ID3DBlob> sigBlob, errBlob;
        RequireHr(D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob),
                  "SerializeVersionedRootSignature(DebugView)");
        RequireHr(dev->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                           IID_PPV_ARGS(&debugRootSig_)),
                  "CreateRootSignature(DebugView)");
        SetDebugNameA(debugRootSig_.Get(), "RtDebugViewRootSig");
    }

    // 3. Create Compute PSOs from custom overrides or build-time compiled DXIL headers.
    const void *deformCode = nullptr;
    size_t deformSize = 0;
    if (!customDeformBytecode_.empty()) {
        deformCode = customDeformBytecode_.data();
        deformSize = customDeformBytecode_.size();
    }
#if MVM_RT_HAS_DEFORM_BYTECODE
    else {
        deformCode = g_RtDeformFoliage;
        deformSize = sizeof(g_RtDeformFoliage);
    }
#endif
    if (deformCode && deformSize > 0) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = deformRootSig_.Get();
        pd.CS = {deformCode, deformSize};
        RequireHr(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&deformPso_)), "CreatePSO(RtDeformFoliage)");
        SetDebugNameA(deformPso_.Get(), "RtDeformFoliagePSO");
    }

    const void *debugCode = nullptr;
    size_t debugSize = 0;
    if (!customDebugBytecode_.empty()) {
        debugCode = customDebugBytecode_.data();
        debugSize = customDebugBytecode_.size();
    }
#if MVM_RT_HAS_DEBUG_BYTECODE
    else {
        debugCode = g_RtDebugView;
        debugSize = sizeof(g_RtDebugView);
    }
#endif
    if (debugCode && debugSize > 0) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = debugRootSig_.Get();
        pd.CS = {debugCode, debugSize};
        RequireHr(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&debugPso_)), "CreatePSO(RtDebugView)");
        SetDebugNameA(debugPso_.Get(), "RtDebugViewPSO");
    }

    return true;
}

bool RtRayScene::Initialize(RtDxrContext *context) {
    Shutdown();
    lastError_.clear();

    if (!context || !context->IsReady()) {
        lastError_ = "RtRayScene::Initialize requires a ready RtDxrContext";
        return false;
    }

    ctx_ = context;
    try {
        if (!CreatePipelines()) {
            return false;
        }

        auto *dev = ctx_->Device5();

        // Preallocate TLAS buffer + scratch + per-slot upload instance descriptors for RT_MAX_TLAS_INSTANCES.
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
        tlasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlasInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        tlasInputs.NumDescs = RT_MAX_TLAS_INSTANCES;
        tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasPrebuild{};
        dev->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &tlasPrebuild);
        if (tlasPrebuild.ResultDataMaxSizeInBytes == 0) {
            throw std::runtime_error("Invalid TLAS prebuild size");
        }

        tlasBuf_ = ctx_->CreateBuffer(
            AlignUp64(tlasPrebuild.ResultDataMaxSizeInBytes, 256ull),
            D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        SetDebugNameA(tlasBuf_.Get(), "RtUnifiedTLAS");

        tlasScratchBuf_ = ctx_->CreateBuffer(
            AlignUp64(std::max<UINT64>(tlasPrebuild.ScratchDataSizeInBytes, 256ull), 256ull),
            D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        SetDebugNameA(tlasScratchBuf_.Get(), "RtUnifiedTLASScratch");

        const UINT64 instDescBytes = UINT64(RT_MAX_TLAS_INSTANCES) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
        const UINT64 rayInstBytes = UINT64(RT_MAX_TLAS_INSTANCES) * sizeof(RayInstanceInfo);
        rayInstancesBuf_ = ctx_->CreateBuffer(
            rayInstBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        rayInstancesState_ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        SetDebugNameA(rayInstancesBuf_.Get(), "RtRayInstancesBuf");

        for (UINT s = 0; s < RtDxrContext::kFrameSlots; ++s) {
            tlasInstDescUpload_[s] = ctx_->CreateBuffer(
                instDescBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            D3D12_RANGE empty{};
            RequireHr(tlasInstDescUpload_[s]->Map(0, &empty, &tlasInstDescMapped_[s]), "Map tlasInstDescUpload");
            std::memset(tlasInstDescMapped_[s], 0, size_t(instDescBytes));

            rayInstInfoUpload_[s] = ctx_->CreateBuffer(
                rayInstBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            RequireHr(rayInstInfoUpload_[s]->Map(0, &empty, &rayInstInfoMapped_[s]), "Map rayInstInfoUpload");
            std::memset(rayInstInfoMapped_[s], 0, size_t(rayInstBytes));
        }

        // Default 1-entry tables so descriptors are valid before a map loads.
        RayMaterial defaultMat = MakeDefaultMaterial();
        BlendMaterialMeta defaultBlend{};
        std::vector<MaterialOverrideEntry> defaultOverrides(RT_MAX_MATERIAL_OVERRIDES);
        for (auto &o : defaultOverrides) {
            o.albedoTintGain = {1.0f, 1.0f, 1.0f, 1.0f};
            o.roughMetalPorosity = {1.0f, 0.0f, 0.0f, -1.0f};
            o.coatAnisoWet = {0.0f, 0.0f, 1.0f, 1.0f};
            o.glassFoliage = {1.0f, 0.0f, 1.0f, 0.0f};
        }

        auto matUp = ctx_->CreateBuffer(
            sizeof(RayMaterial), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
            D3D12_RESOURCE_FLAG_NONE, &defaultMat);
        auto blendUp = ctx_->CreateBuffer(
            sizeof(BlendMaterialMeta), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
            D3D12_RESOURCE_FLAG_NONE, &defaultBlend);
        auto ovrUp = ctx_->CreateBuffer(
            defaultOverrides.size() * sizeof(MaterialOverrideEntry), D3D12_HEAP_TYPE_UPLOAD,
            D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, defaultOverrides.data());

        materialsBuf_ = ctx_->CreateBuffer(sizeof(RayMaterial), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        blendMetasBuf_ = ctx_->CreateBuffer(sizeof(BlendMaterialMeta), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        overridesBuf_ = ctx_->CreateBuffer(
            defaultOverrides.size() * sizeof(MaterialOverrideEntry), D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_COPY_DEST);

        if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                cmd->CopyResource(materialsBuf_.Get(), matUp.Get());
                cmd->CopyResource(blendMetasBuf_.Get(), blendUp.Get());
                cmd->CopyResource(overridesBuf_.Get(), ovrUp.Get());
                D3D12_RESOURCE_BARRIER barriers[3] = {
                    RtDxrContext::Transition(materialsBuf_.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(blendMetasBuf_.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(overridesBuf_.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                cmd->ResourceBarrier(3, barriers);

                // Seed tlasBuf_ with a valid 0-instance empty TLAS so tracing before map load is always safe.
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC emptyTlas{};
                emptyTlas.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
                emptyTlas.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
                emptyTlas.Inputs.NumDescs = 0;
                emptyTlas.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
                emptyTlas.Inputs.InstanceDescs = tlasInstDescUpload_[0]->GetGPUVirtualAddress();
                emptyTlas.DestAccelerationStructureData = tlasBuf_->GetGPUVirtualAddress();
                emptyTlas.ScratchAccelerationStructureData = tlasScratchBuf_->GetGPUVirtualAddress();
                cmd->BuildRaytracingAccelerationStructure(&emptyTlas, 0, nullptr);
                auto tlasUav = RtDxrContext::UavBarrier(tlasBuf_.Get());
                cmd->ResourceBarrier(1, &tlasUav);
            })) {
            throw std::runtime_error("Initial scene table upload failed: " + ctx_->LastError());
        }

        // Allocate permanent general descriptor heap slots for core scene SRVs.
        tlasSrvHeapIdx_ = ctx_->AllocateGeneralDescriptor();
        materialsSrvHeapIdx_ = ctx_->AllocateGeneralDescriptor();
        instancesSrvHeapIdx_ = ctx_->AllocateGeneralDescriptor();
        blendMetasSrvHeapIdx_ = ctx_->AllocateGeneralDescriptor();
        overridesSrvHeapIdx_ = ctx_->AllocateGeneralDescriptor();
        foliageNoiseSrvHeapIdx_ = ctx_->AllocateGeneralDescriptor();
        if (tlasSrvHeapIdx_ == RT_INVALID_INDEX || materialsSrvHeapIdx_ == RT_INVALID_INDEX ||
            instancesSrvHeapIdx_ == RT_INVALID_INDEX || blendMetasSrvHeapIdx_ == RT_INVALID_INDEX ||
            overridesSrvHeapIdx_ == RT_INVALID_INDEX || foliageNoiseSrvHeapIdx_ == RT_INVALID_INDEX) {
            throw std::runtime_error("Failed to allocate general descriptors for RtRayScene");
        }

        D3D12_SHADER_RESOURCE_VIEW_DESC tlasSrv{};
        tlasSrv.Format = DXGI_FORMAT_UNKNOWN;
        tlasSrv.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
        tlasSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        tlasSrv.RaytracingAccelerationStructure.Location = tlasBuf_->GetGPUVirtualAddress();
        dev->CreateShaderResourceView(nullptr, &tlasSrv, ctx_->CpuHandle(tlasSrvHeapIdx_));

        D3D12_SHADER_RESOURCE_VIEW_DESC instSrv{};
        instSrv.Format = DXGI_FORMAT_UNKNOWN;
        instSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        instSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        instSrv.Buffer.NumElements = RT_MAX_TLAS_INSTANCES;
        instSrv.Buffer.StructureByteStride = sizeof(RayInstanceInfo);
        dev->CreateShaderResourceView(rayInstancesBuf_.Get(), &instSrv, ctx_->CpuHandle(instancesSrvHeapIdx_));

        D3D12_SHADER_RESOURCE_VIEW_DESC ovrSrv{};
        ovrSrv.Format = DXGI_FORMAT_UNKNOWN;
        ovrSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        ovrSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ovrSrv.Buffer.NumElements = RT_MAX_MATERIAL_OVERRIDES;
        ovrSrv.Buffer.StructureByteStride = sizeof(MaterialOverrideEntry);
        dev->CreateShaderResourceView(overridesBuf_.Get(), &ovrSrv, ctx_->CpuHandle(overridesSrvHeapIdx_));

        RefreshTableSrvs(1u, 1u);

        if (!EnsureDefaultFoliageNoise()) {
            return false;
        }

        initialized_ = true;
        return true;
    } catch (const std::exception &e) {
        lastError_ = e.what();
        Shutdown();
        return false;
    }
}

void RtRayScene::RefreshTableSrvs(uint32_t materialCount, uint32_t blendMetaCount) {
    if (!ctx_ || !ctx_->Device5()) {
        return;
    }
    auto *dev = ctx_->Device5();

    if (materialsBuf_ && materialsSrvHeapIdx_ != RT_INVALID_INDEX) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_UNKNOWN;
        sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Buffer.NumElements = std::max(1u, materialCount);
        sd.Buffer.StructureByteStride = sizeof(RayMaterial);
        dev->CreateShaderResourceView(materialsBuf_.Get(), &sd, ctx_->CpuHandle(materialsSrvHeapIdx_));
    }

    if (blendMetasBuf_ && blendMetasSrvHeapIdx_ != RT_INVALID_INDEX) {
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_UNKNOWN;
        sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Buffer.NumElements = std::max(1u, blendMetaCount);
        sd.Buffer.StructureByteStride = sizeof(BlendMaterialMeta);
        dev->CreateShaderResourceView(blendMetasBuf_.Get(), &sd, ctx_->CpuHandle(blendMetasSrvHeapIdx_));
    }
}

bool RtRayScene::EnsureDefaultFoliageNoise() {
    if (foliageNoiseTex_) {
        return true;
    }
    RtFoliageNoise3DDesc desc{};
    desc.width = 32;
    desc.height = 32;
    desc.depth = 32;
    desc.rgba8 = GenerateProceduralNoise3D(32);
    return UploadFoliageNoise3D(desc);
}

bool RtRayScene::UploadFoliageNoise3D(const RtFoliageNoise3DDesc &desc) {
    if (desc.width == 0 || desc.height == 0 || desc.depth == 0 ||
        desc.rgba8.size() < size_t(desc.width) * desc.height * desc.depth * 4u) {
        return EnsureDefaultFoliageNoise();
    }

    try {
        auto *dev = ctx_->Device5();
        D3D12_HEAP_PROPERTIES defHeap{};
        defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        td.Width = desc.width;
        td.Height = desc.height;
        td.DepthOrArraySize = UINT16(desc.depth);
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;

        ComPtr<ID3D12Resource> tex;
        RequireHr(dev->CreateCommittedResource(
                      &defHeap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                      IID_PPV_ARGS(&tex)),
                  "CreateCommittedResource(FoliageNoise3D)");
        SetDebugNameA(tex.Get(), "RtFoliageNoise3D");

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT numRows = 0;
        UINT64 rowSize = 0;
        UINT64 totalBytes = 0;
        dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

        auto upload = ctx_->CreateBuffer(totalBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        uint8_t *mapped = nullptr;
        D3D12_RANGE empty{};
        RequireHr(upload->Map(0, &empty, reinterpret_cast<void **>(&mapped)), "Map FoliageNoise3D upload");

        const size_t srcRowPitch = size_t(desc.width) * 4u;
        const size_t srcSlicePitch = srcRowPitch * desc.height;
        const size_t dstSlicePitch = size_t(fp.Footprint.RowPitch) * desc.height;
        for (uint32_t z = 0; z < desc.depth; ++z) {
            for (uint32_t y = 0; y < desc.height; ++y) {
                std::memcpy(
                    mapped + fp.Offset + z * dstSlicePitch + y * fp.Footprint.RowPitch,
                    desc.rgba8.data() + z * srcSlicePitch + y * srcRowPitch,
                    srcRowPitch);
            }
        }
        upload->Unmap(0, nullptr);

        if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                dstLoc.pResource = tex.Get();
                dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dstLoc.SubresourceIndex = 0;

                D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                srcLoc.pResource = upload.Get();
                srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                srcLoc.PlacedFootprint = fp;

                cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
                auto b = RtDxrContext::Transition(tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                cmd->ResourceBarrier(1, &b);
            })) {
            throw std::runtime_error("UploadFoliageNoise3D GPU upload failed: " + ctx_->LastError());
        }

        foliageNoiseTex_ = std::move(tex);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture3D.MipLevels = 1;
        dev->CreateShaderResourceView(foliageNoiseTex_.Get(), &srv, ctx_->CpuHandle(foliageNoiseSrvHeapIdx_));
        return true;
    } catch (const std::exception &e) {
        lastError_ = e.what();
        return false;
    }
}

void RtRayScene::ReleaseStaticBundle(StaticBlasBundle &bundle) {
    if (ctx_) {
        ID3D12Device5 *dev = ctx_->IsReady() ? ctx_->Device5() : nullptr;
        auto clearGeoStructured = [&](uint32_t localIdx, UINT stride) {
            if (dev && localIdx != RT_INVALID_INDEX) {
                D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
                nullSrv.Format = DXGI_FORMAT_UNKNOWN;
                nullSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                nullSrv.Buffer.NumElements = 1;
                nullSrv.Buffer.StructureByteStride = stride;
                dev->CreateShaderResourceView(nullptr, &nullSrv, ctx_->GeoCpuHandle(localIdx));
            }
        };
        auto clearGeoRaw = [&](uint32_t localIdx) {
            if (dev && localIdx != RT_INVALID_INDEX) {
                D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
                nullSrv.Format = DXGI_FORMAT_R32_TYPELESS;
                nullSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                nullSrv.Buffer.NumElements = 1;
                nullSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
                dev->CreateShaderResourceView(nullptr, &nullSrv, ctx_->GeoCpuHandle(localIdx));
            }
        };
        if (bundle.vbGeoIdx != RT_INVALID_INDEX) {
            clearGeoStructured(bundle.vbGeoIdx, sizeof(RayVertex));
            ctx_->FreeGeoDescriptor(bundle.vbGeoIdx);
        }
        if (bundle.ibGeoIdx != RT_INVALID_INDEX) {
            clearGeoStructured(bundle.ibGeoIdx, sizeof(uint32_t));
            ctx_->FreeGeoDescriptor(bundle.ibGeoIdx);
        }
        if (bundle.triMatGeoIdx != RT_INVALID_INDEX) {
            clearGeoRaw(bundle.triMatGeoIdx);
            ctx_->FreeGeoDescriptor(bundle.triMatGeoIdx);
        }
    }
    bundle = StaticBlasBundle{};
}

void RtRayScene::ReleaseAnimFoliage() {
    if (ctx_) {
        ID3D12Device5 *dev = ctx_->IsReady() ? ctx_->Device5() : nullptr;
        auto clearGeoStructured = [&](uint32_t localIdx, UINT stride) {
            if (dev && localIdx != RT_INVALID_INDEX) {
                D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
                nullSrv.Format = DXGI_FORMAT_UNKNOWN;
                nullSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                nullSrv.Buffer.NumElements = 1;
                nullSrv.Buffer.StructureByteStride = stride;
                dev->CreateShaderResourceView(nullptr, &nullSrv, ctx_->GeoCpuHandle(localIdx));
            }
        };
        for (int i = 0; i < 2; ++i) {
            if (animFoliage_.deformedGeoIdx[i] != RT_INVALID_INDEX) {
                clearGeoStructured(animFoliage_.deformedGeoIdx[i], sizeof(RayVertex));
                ctx_->FreeGeoDescriptor(animFoliage_.deformedGeoIdx[i]);
            }
        }
        if (animFoliage_.ibGeoIdx != RT_INVALID_INDEX) {
            clearGeoStructured(animFoliage_.ibGeoIdx, sizeof(uint32_t));
            ctx_->FreeGeoDescriptor(animFoliage_.ibGeoIdx);
        }
        if (animFoliage_.triMatGeoIdx != RT_INVALID_INDEX) {
            if (dev) {
                D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
                nullSrv.Format = DXGI_FORMAT_R32_TYPELESS;
                nullSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                nullSrv.Buffer.NumElements = 1;
                nullSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
                dev->CreateShaderResourceView(nullptr, &nullSrv, ctx_->GeoCpuHandle(animFoliage_.triMatGeoIdx));
            }
            ctx_->FreeGeoDescriptor(animFoliage_.triMatGeoIdx);
        }
    }
    animFoliage_ = AnimFoliageBundle{};
}

void RtRayScene::ReleaseBindlessTextures() {
    if (ctx_) {
        ID3D12Device5 *dev = ctx_->IsReady() ? ctx_->Device5() : nullptr;
        D3D12_SHADER_RESOURCE_VIEW_DESC nullTexSrv{};
        nullTexSrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        nullTexSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        nullTexSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        nullTexSrv.Texture2D.MipLevels = 1;
        for (const auto &t : bindlessTextures_) {
            if (t.texIdx != RT_INVALID_INDEX) {
                if (dev) {
                    dev->CreateShaderResourceView(nullptr, &nullTexSrv, ctx_->TexCpuHandle(t.texIdx));
                }
                ctx_->FreeTexDescriptor(t.texIdx);
            }
        }
    }
    bindlessTextures_.clear();
    stats_.uploadedTextureCount = 0;
    stats_.textureVramBytes = 0;
}

void RtRayScene::BuildEmptyTlasOnGpu() {
    if (!ctx_ || !ctx_->IsReady() || !tlasBuf_ || !tlasScratchBuf_ || !tlasInstDescUpload_[0]) {
        return;
    }
    ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC emptyTlas{};
        emptyTlas.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        emptyTlas.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        emptyTlas.Inputs.NumDescs = 0;
        emptyTlas.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        emptyTlas.Inputs.InstanceDescs = tlasInstDescUpload_[0]->GetGPUVirtualAddress();
        emptyTlas.DestAccelerationStructureData = tlasBuf_->GetGPUVirtualAddress();
        emptyTlas.ScratchAccelerationStructureData = tlasScratchBuf_->GetGPUVirtualAddress();
        cmd->BuildRaytracingAccelerationStructure(&emptyTlas, 0, nullptr);
        auto tlasUav = RtDxrContext::UavBarrier(tlasBuf_.Get());
        cmd->ResourceBarrier(1, &tlasUav);
    });
}

void RtRayScene::UnloadMapInternal(bool clearTlasOnGpu) {
    if (ctx_ && ctx_->IsReady()) {
        ctx_->Drain();
        if (clearTlasOnGpu) {
            // Rebuild an empty 0-instance TLAS BEFORE freeing BLASes so no shader can ever trace
            // stale GPU VAs pointing to freed map BLAS memory across a map switch.
            BuildEmptyTlasOnGpu();
        }
    }
    ReleaseStaticBundle(staticOpaque_);
    ReleaseStaticBundle(staticCutout_);
    ReleaseStaticBundle(stainedGlass_);
    ReleaseStaticBundle(clearGlassWater_);
    ReleaseStaticBundle(emissiveOnly_);
    ReleaseAnimFoliage();
    ReleaseBindlessTextures();
    dynamicInstances_.clear();
    loadedContentKey_.clear();
    hasScene_ = false;
    stats_ = RtRaySceneStats{};
}

void RtRayScene::UnloadMap() {
    UnloadMapInternal(/*clearTlasOnGpu=*/true);
}

void RtRayScene::Shutdown() {
    if (ctx_ && ctx_->IsReady()) {
        ctx_->Drain();
    }
    UnloadMapInternal(/*clearTlasOnGpu=*/false);

    if (ctx_) {
        ctx_->ReleasePrivateTexture2D(debugPrivateOut_);
        ctx_->ReleaseSharedTexture2D(debugSharedOut_);

        auto freeGen = [&](uint32_t &idx) {
            if (idx != RT_INVALID_INDEX) {
                ctx_->FreeGeneralDescriptor(idx);
                idx = RT_INVALID_INDEX;
            }
        };
        freeGen(tlasSrvHeapIdx_);
        freeGen(materialsSrvHeapIdx_);
        freeGen(instancesSrvHeapIdx_);
        freeGen(blendMetasSrvHeapIdx_);
        freeGen(overridesSrvHeapIdx_);
        freeGen(foliageNoiseSrvHeapIdx_);
    }

    for (UINT s = 0; s < RtDxrContext::kFrameSlots; ++s) {
        if (tlasInstDescUpload_[s] && tlasInstDescMapped_[s]) {
            tlasInstDescUpload_[s]->Unmap(0, nullptr);
        }
        tlasInstDescMapped_[s] = nullptr;
        tlasInstDescUpload_[s].Reset();

        if (rayInstInfoUpload_[s] && rayInstInfoMapped_[s]) {
            rayInstInfoUpload_[s]->Unmap(0, nullptr);
        }
        rayInstInfoMapped_[s] = nullptr;
        rayInstInfoUpload_[s].Reset();
    }

    tlasBuf_.Reset();
    tlasScratchBuf_.Reset();
    rayInstancesBuf_.Reset();
    materialsBuf_.Reset();
    blendMetasBuf_.Reset();
    overridesBuf_.Reset();
    foliageNoiseTex_.Reset();
    deformPso_.Reset();
    deformRootSig_.Reset();
    debugPso_.Reset();
    debugRootSig_.Reset();

    ctx_ = nullptr;
    initialized_ = false;
}

bool RtRayScene::OnResize(UINT width, UINT height) {
    if (!initialized_ || !ctx_ || !ctx_->IsReady()) {
        return false;
    }
    if (width == 0 || height == 0) {
        return false;
    }
    if (!ctx_->OnResize(width, height)) {
        lastError_ = ctx_->LastError();
        return false;
    }
    return EnsureDebugTargets(width, height);
}

bool RtRayScene::EnsureDebugTargets(UINT width, UINT height) {
    if (width == 0 || height == 0 || !ctx_ || !ctx_->IsReady()) {
        return false;
    }
    if (debugPrivateOut_.IsValid() && debugSharedOut_.IsValid() &&
        debugPrivateOut_.width == width && debugPrivateOut_.height == height) {
        return true;
    }
    ctx_->WaitIdle();
    if (!ctx_->CreatePrivateTexture2D(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, /*allowUav=*/true,
                                      debugPrivateOut_, "RtDebugViewPrivate")) {
        lastError_ = ctx_->LastError();
        return false;
    }
    if (!ctx_->CreateSharedTexture2D(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, /*createD3D11Rtv=*/false,
                                     debugSharedOut_, "RtDebugViewShared")) {
        ctx_->ReleasePrivateTexture2D(debugPrivateOut_);
        lastError_ = ctx_->LastError();
        return false;
    }
    return true;
}

bool RtRayScene::BuildStaticBlasCompacted(const RtStaticMeshDesc &mesh, bool opaque, StaticBlasBundle &out,
                                          const char *name) {
    ReleaseStaticBundle(out);
    if (mesh.Empty()) {
        return true;
    }

    auto *dev = ctx_->Device5();
    const uint32_t vertCount = uint32_t(mesh.vertices.size());
    const uint32_t idxCount = uint32_t(mesh.indices.size());
    const uint32_t triCount = idxCount / 3u;

    const UINT64 vbBytes = UINT64(vertCount) * sizeof(RayVertex);
    const UINT64 ibBytes = UINT64(idxCount) * sizeof(uint32_t);
    const std::vector<uint32_t> triMatWords = PackTriMaterialIds(mesh.triMaterialIds, triCount, mesh.uniformMaterialId);
    const UINT64 triMatBytes = UINT64(triMatWords.size()) * sizeof(uint32_t);

    ComPtr<ID3D12Resource> vb = ctx_->CreateBuffer(vbBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    ComPtr<ID3D12Resource> ib = ctx_->CreateBuffer(ibBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    ComPtr<ID3D12Resource> tm = ctx_->CreateBuffer(triMatBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);

    // Stage 1: Upload geometry buffers only and release staging UPLOAD heaps immediately
    // BEFORE allocating uncompacted BLAS + scratch (cuts peak VRAM by ~258 MiB on de_ancient
    // and keeps each GPU submission short to prevent WDDM 2s TDR on map switches).
    {
        auto vbUpload = ctx_->CreateBuffer(vbBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           D3D12_RESOURCE_FLAG_NONE, mesh.vertices.data());
        auto ibUpload = ctx_->CreateBuffer(ibBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           D3D12_RESOURCE_FLAG_NONE, mesh.indices.data());
        auto tmUpload = ctx_->CreateBuffer(triMatBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           D3D12_RESOURCE_FLAG_NONE, triMatWords.data());

        if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                cmd->CopyBufferRegion(vb.Get(), 0, vbUpload.Get(), 0, vbBytes);
                cmd->CopyBufferRegion(ib.Get(), 0, ibUpload.Get(), 0, ibBytes);
                cmd->CopyBufferRegion(tm.Get(), 0, tmUpload.Get(), 0, triMatBytes);
                D3D12_RESOURCE_BARRIER geoReady[3] = {
                    RtDxrContext::Transition(vb.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(ib.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(tm.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                cmd->ResourceBarrier(3, geoReady);
            })) {
            throw std::runtime_error(std::string("Static geometry upload failed for ") + name + ": " + ctx_->LastError());
        }
    }

    D3D12_RAYTRACING_GEOMETRY_DESC geom{};
    geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geom.Flags = opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
    geom.Triangles.VertexBuffer.StartAddress = vb->GetGPUVirtualAddress();
    geom.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);
    geom.Triangles.VertexCount = vertCount;
    geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geom.Triangles.IndexBuffer = ib->GetGPUVirtualAddress();
    geom.Triangles.IndexCount = idxCount;
    geom.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
                   D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
    inputs.NumDescs = 1;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.pGeometryDescs = &geom;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
    dev->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
    if (prebuild.ResultDataMaxSizeInBytes == 0) {
        throw std::runtime_error(std::string("Zero BLAS prebuild size for ") + name);
    }

    const UINT64 uncompactedSize = AlignUp64(prebuild.ResultDataMaxSizeInBytes, 256ull);
    auto uncompactedBlas = ctx_->CreateBuffer(
        uncompactedSize, D3D12_HEAP_TYPE_DEFAULT,
        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

    // Stage 2: Dedicated uncompacted BLAS build + compacted-size query; release build scratch
    // immediately BEFORE allocating compactBlas (cuts peak VRAM by another ~104 MiB on de_ancient).
    UINT64 compactedSize = uncompactedSize;
    {
        auto scratch = ctx_->CreateBuffer(
            AlignUp64(std::max<UINT64>(prebuild.ScratchDataSizeInBytes, 256ull), 256ull),
            D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto postbuildUav = ctx_->CreateBuffer(
            sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC),
            D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto postbuildReadback = ctx_->CreateBuffer(
            sizeof(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC),
            D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

        if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
                buildDesc.Inputs = inputs;
                buildDesc.DestAccelerationStructureData = uncompactedBlas->GetGPUVirtualAddress();
                buildDesc.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
                cmd->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);

                D3D12_RESOURCE_BARRIER blasUav = RtDxrContext::UavBarrier(uncompactedBlas.Get());
                cmd->ResourceBarrier(1, &blasUav);

                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postDesc{};
                postDesc.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
                postDesc.DestBuffer = postbuildUav->GetGPUVirtualAddress();
                D3D12_GPU_VIRTUAL_ADDRESS srcVa = uncompactedBlas->GetGPUVirtualAddress();
                cmd->EmitRaytracingAccelerationStructurePostbuildInfo(&postDesc, 1, &srcVa);

                D3D12_RESOURCE_BARRIER postToCopy = RtDxrContext::Transition(
                    postbuildUav.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                cmd->ResourceBarrier(1, &postToCopy);
                cmd->CopyResource(postbuildReadback.Get(), postbuildUav.Get());
            })) {
            throw std::runtime_error(std::string("Static BLAS build failed for ") + name + ": " + ctx_->LastError());
        }

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC *mapped = nullptr;
        D3D12_RANGE range{0, sizeof(*mapped)};
        RequireHr(postbuildReadback->Map(0, &range, reinterpret_cast<void **>(&mapped)), "Map compacted size readback");
        if (mapped && mapped->CompactedSizeInBytes > 0) {
            compactedSize = AlignUp64(mapped->CompactedSizeInBytes, 256ull);
        }
        D3D12_RANGE writeNone{};
        postbuildReadback->Unmap(0, &writeNone);
    }

    // Stage 3: Compact into tightly sized final BLAS and immediately drop uncompactedBlas.
    ComPtr<ID3D12Resource> finalBlas;
    if (compactedSize > 0 && compactedSize < uncompactedSize) {
        auto compactBlas = ctx_->CreateBuffer(
            compactedSize, D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                cmd->CopyRaytracingAccelerationStructure(
                    compactBlas->GetGPUVirtualAddress(),
                    uncompactedBlas->GetGPUVirtualAddress(),
                    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
                auto b = RtDxrContext::UavBarrier(compactBlas.Get());
                cmd->ResourceBarrier(1, &b);
            })) {
            throw std::runtime_error(std::string("Static BLAS compaction failed for ") + name + ": " + ctx_->LastError());
        }
        finalBlas = std::move(compactBlas);
        uncompactedBlas.Reset();
    } else {
        compactedSize = uncompactedSize;
        finalBlas = std::move(uncompactedBlas);
    }
    SetDebugNameA(finalBlas.Get(), name);

    const uint32_t vbIdx = ctx_->AllocateGeoDescriptor();
    const uint32_t ibIdx = ctx_->AllocateGeoDescriptor();
    const uint32_t tmIdx = ctx_->AllocateGeoDescriptor();
    if (vbIdx == RT_INVALID_INDEX || ibIdx == RT_INVALID_INDEX || tmIdx == RT_INVALID_INDEX) {
        if (vbIdx != RT_INVALID_INDEX) ctx_->FreeGeoDescriptor(vbIdx);
        if (ibIdx != RT_INVALID_INDEX) ctx_->FreeGeoDescriptor(ibIdx);
        if (tmIdx != RT_INVALID_INDEX) ctx_->FreeGeoDescriptor(tmIdx);
        throw std::runtime_error("Bindless geometry descriptor pool exhausted");
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC vbSrv{};
    vbSrv.Format = DXGI_FORMAT_UNKNOWN;
    vbSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    vbSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    vbSrv.Buffer.NumElements = vertCount;
    vbSrv.Buffer.StructureByteStride = sizeof(RayVertex);
    dev->CreateShaderResourceView(vb.Get(), &vbSrv, ctx_->GeoCpuHandle(vbIdx));

    D3D12_SHADER_RESOURCE_VIEW_DESC ibSrv{};
    ibSrv.Format = DXGI_FORMAT_UNKNOWN;
    ibSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    ibSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ibSrv.Buffer.NumElements = idxCount;
    ibSrv.Buffer.StructureByteStride = sizeof(uint32_t);
    dev->CreateShaderResourceView(ib.Get(), &ibSrv, ctx_->GeoCpuHandle(ibIdx));

    D3D12_SHADER_RESOURCE_VIEW_DESC tmSrv{};
    tmSrv.Format = DXGI_FORMAT_R32_TYPELESS;
    tmSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    tmSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    tmSrv.Buffer.NumElements = UINT(triMatWords.size());
    tmSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    dev->CreateShaderResourceView(tm.Get(), &tmSrv, ctx_->GeoCpuHandle(tmIdx));

    out.vb = std::move(vb);
    out.ib = std::move(ib);
    out.triMat = std::move(tm);
    out.blas = std::move(finalBlas);
    out.vbGeoIdx = vbIdx;
    out.ibGeoIdx = ibIdx;
    out.triMatGeoIdx = tmIdx;
    out.vertexCount = vertCount;
    out.indexCount = idxCount;
    out.uniformMatId = mesh.uniformMaterialId;
    out.uncompactedBytes = uncompactedSize;
    out.compactedBytes = compactedSize;
    return true;
}

bool RtRayScene::BuildAnimFoliageBlas(const RtStaticSceneDesc &scene) {
    ReleaseAnimFoliage();
    if (scene.animFoliage.Empty()) {
        return true;
    }

    auto *dev = ctx_->Device5();
    const auto &mesh = scene.animFoliage;
    const uint32_t vertCount = uint32_t(mesh.vertices.size());
    const uint32_t idxCount = uint32_t(mesh.indices.size());
    const uint32_t triCount = idxCount / 3u;

    std::vector<FoliageAnimBatchParams> batches = scene.animFoliageBatches;
    if (batches.empty()) {
        FoliageAnimBatchParams fallback{};
        fallback.sway = {0.0f, 0.0f, 1.0f, 1.0f};
        fallback.flutter = {0.0f, 0.0f, 1.0f, 1.0f};
        fallback.vertRange = {0u, vertCount, mesh.uniformMaterialId, 0u};
        batches.push_back(fallback);
    }

    std::vector<uint32_t> vertBatchMap = scene.animFoliageVertBatchMap;
    if (vertBatchMap.size() != vertCount) {
        vertBatchMap.assign(vertCount, 0u);
        for (uint32_t b = 0; b < uint32_t(batches.size()); ++b) {
            const uint32_t start = std::min(batches[b].vertRange.x, vertCount);
            const uint32_t end = std::min(start + batches[b].vertRange.y, vertCount);
            for (uint32_t v = start; v < end; ++v) {
                vertBatchMap[v] = b;
            }
        }
    }

    const UINT64 vbBytes = UINT64(vertCount) * sizeof(RayVertex);
    const UINT64 ibBytes = UINT64(idxCount) * sizeof(uint32_t);
    const std::vector<uint32_t> triMatWords = PackTriMaterialIds(mesh.triMaterialIds, triCount, mesh.uniformMaterialId);
    const UINT64 triMatBytes = UINT64(triMatWords.size()) * sizeof(uint32_t);
    const UINT64 batchBytes = UINT64(batches.size()) * sizeof(FoliageAnimBatchParams);
    const UINT64 mapBytes = UINT64(vertBatchMap.size()) * sizeof(uint32_t);

    animFoliage_.restVb = ctx_->CreateBuffer(vbBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    for (int i = 0; i < 2; ++i) {
        animFoliage_.deformedVb[i] = ctx_->CreateBuffer(
            vbBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        animFoliage_.deformedState[i] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    }
    animFoliage_.ib = ctx_->CreateBuffer(ibBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    animFoliage_.triMat = ctx_->CreateBuffer(triMatBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    animFoliage_.batchesBuf = ctx_->CreateBuffer(batchBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    animFoliage_.vertBatchMapBuf = ctx_->CreateBuffer(mapBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);

    // Stage 1: Upload foliage buffers once over PCIe, replicate restVb -> deformedVb[0..1] via
    // high-bandwidth GPU-to-GPU DEFAULT copies (saving 2x vbBytes PCIe traffic), and immediately
    // release all 5 UPLOAD staging buffers BEFORE allocating the BLAS & scratch buffers.
    {
        auto vbUpload = ctx_->CreateBuffer(vbBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           D3D12_RESOURCE_FLAG_NONE, mesh.vertices.data());
        auto ibUpload = ctx_->CreateBuffer(ibBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           D3D12_RESOURCE_FLAG_NONE, mesh.indices.data());
        auto tmUpload = ctx_->CreateBuffer(triMatBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                           D3D12_RESOURCE_FLAG_NONE, triMatWords.data());
        auto batchUpload = ctx_->CreateBuffer(batchBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              D3D12_RESOURCE_FLAG_NONE, batches.data());
        auto mapUpload = ctx_->CreateBuffer(mapBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                            D3D12_RESOURCE_FLAG_NONE, vertBatchMap.data());

        if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                cmd->CopyBufferRegion(animFoliage_.restVb.Get(), 0, vbUpload.Get(), 0, vbBytes);
                cmd->CopyBufferRegion(animFoliage_.ib.Get(), 0, ibUpload.Get(), 0, ibBytes);
                cmd->CopyBufferRegion(animFoliage_.triMat.Get(), 0, tmUpload.Get(), 0, triMatBytes);
                cmd->CopyBufferRegion(animFoliage_.batchesBuf.Get(), 0, batchUpload.Get(), 0, batchBytes);
                cmd->CopyBufferRegion(animFoliage_.vertBatchMapBuf.Get(), 0, mapUpload.Get(), 0, mapBytes);

                auto restToSrc = RtDxrContext::Transition(
                    animFoliage_.restVb.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
                cmd->ResourceBarrier(1, &restToSrc);

                cmd->CopyBufferRegion(animFoliage_.deformedVb[0].Get(), 0, animFoliage_.restVb.Get(), 0, vbBytes);
                cmd->CopyBufferRegion(animFoliage_.deformedVb[1].Get(), 0, animFoliage_.restVb.Get(), 0, vbBytes);

                D3D12_RESOURCE_BARRIER ready[7] = {
                    RtDxrContext::Transition(animFoliage_.restVb.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(animFoliage_.deformedVb[0].Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(animFoliage_.deformedVb[1].Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(animFoliage_.ib.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(animFoliage_.triMat.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(animFoliage_.batchesBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    RtDxrContext::Transition(animFoliage_.vertBatchMapBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                };
                cmd->ResourceBarrier(7, ready);
            })) {
            throw std::runtime_error("AnimFoliage buffer upload failed: " + ctx_->LastError());
        }
    }

    D3D12_RAYTRACING_GEOMETRY_DESC geom{};
    geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE; // non-opaque alpha-tested leaves
    geom.Triangles.VertexBuffer.StartAddress = animFoliage_.deformedVb[0]->GetGPUVirtualAddress();
    geom.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);
    geom.Triangles.VertexCount = vertCount;
    geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geom.Triangles.IndexBuffer = animFoliage_.ib->GetGPUVirtualAddress();
    geom.Triangles.IndexCount = idxCount;
    geom.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

    // ALLOW_UPDATE | PREFER_FAST_TRACE (never compacted so in-place PERFORM_UPDATE refit is legal).
    // Stored on animFoliage_.buildFlags so initial build & per-frame PERFORM_UPDATE flags match 100%.
    animFoliage_.buildFlags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
                              D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.Flags = animFoliage_.buildFlags;
    inputs.NumDescs = 1;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.pGeometryDescs = &geom;

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
    dev->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
    if (prebuild.ResultDataMaxSizeInBytes == 0) {
        throw std::runtime_error("Zero prebuild size for animFoliageBlas");
    }

    const UINT64 blasSize = AlignUp64(prebuild.ResultDataMaxSizeInBytes, 256ull);
    const UINT64 buildScratchSize = AlignUp64(std::max<UINT64>(prebuild.ScratchDataSizeInBytes, 256ull), 256ull);
    const UINT64 updateScratchSize = AlignUp64(std::max<UINT64>(prebuild.UpdateScratchDataSizeInBytes, 256ull), 256ull);

    animFoliage_.blas = ctx_->CreateBuffer(
        blasSize, D3D12_HEAP_TYPE_DEFAULT,
        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    SetDebugNameA(animFoliage_.blas.Get(), "RtAnimFoliageBLAS");

    // Stage 2: Dedicated BLAS build submission; keep permanent blasScratch sized strictly to
    // UpdateScratchDataSizeInBytes when smaller than build scratch.
    auto buildScratch = ctx_->CreateBuffer(
        buildScratchSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

    if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
            buildDesc.Inputs = inputs;
            buildDesc.DestAccelerationStructureData = animFoliage_.blas->GetGPUVirtualAddress();
            buildDesc.ScratchAccelerationStructureData = buildScratch->GetGPUVirtualAddress();
            cmd->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);

            auto uav = RtDxrContext::UavBarrier(animFoliage_.blas.Get());
            cmd->ResourceBarrier(1, &uav);
        })) {
        throw std::runtime_error("AnimFoliage BLAS build failed: " + ctx_->LastError());
    }

    if (updateScratchSize < buildScratchSize) {
        buildScratch.Reset();
        animFoliage_.blasScratch = ctx_->CreateBuffer(
            updateScratchSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    } else {
        animFoliage_.blasScratch = std::move(buildScratch);
    }
    SetDebugNameA(animFoliage_.blasScratch.Get(), "RtAnimFoliageUpdateScratch");

    animFoliage_.deformedGeoIdx[0] = ctx_->AllocateGeoDescriptor();
    animFoliage_.deformedGeoIdx[1] = ctx_->AllocateGeoDescriptor();
    animFoliage_.ibGeoIdx = ctx_->AllocateGeoDescriptor();
    animFoliage_.triMatGeoIdx = ctx_->AllocateGeoDescriptor();
    if (animFoliage_.deformedGeoIdx[0] == RT_INVALID_INDEX || animFoliage_.deformedGeoIdx[1] == RT_INVALID_INDEX ||
        animFoliage_.ibGeoIdx == RT_INVALID_INDEX || animFoliage_.triMatGeoIdx == RT_INVALID_INDEX) {
        ReleaseAnimFoliage();
        throw std::runtime_error("Bindless geometry descriptors exhausted for animFoliage");
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC vbSrv{};
    vbSrv.Format = DXGI_FORMAT_UNKNOWN;
    vbSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    vbSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    vbSrv.Buffer.NumElements = vertCount;
    vbSrv.Buffer.StructureByteStride = sizeof(RayVertex);
    dev->CreateShaderResourceView(animFoliage_.deformedVb[0].Get(), &vbSrv,
                                  ctx_->GeoCpuHandle(animFoliage_.deformedGeoIdx[0]));
    dev->CreateShaderResourceView(animFoliage_.deformedVb[1].Get(), &vbSrv,
                                  ctx_->GeoCpuHandle(animFoliage_.deformedGeoIdx[1]));

    D3D12_SHADER_RESOURCE_VIEW_DESC ibSrv{};
    ibSrv.Format = DXGI_FORMAT_UNKNOWN;
    ibSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    ibSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ibSrv.Buffer.NumElements = idxCount;
    ibSrv.Buffer.StructureByteStride = sizeof(uint32_t);
    dev->CreateShaderResourceView(animFoliage_.ib.Get(), &ibSrv, ctx_->GeoCpuHandle(animFoliage_.ibGeoIdx));

    D3D12_SHADER_RESOURCE_VIEW_DESC tmSrv{};
    tmSrv.Format = DXGI_FORMAT_R32_TYPELESS;
    tmSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    tmSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    tmSrv.Buffer.NumElements = UINT(triMatWords.size());
    tmSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    dev->CreateShaderResourceView(animFoliage_.triMat.Get(), &tmSrv, ctx_->GeoCpuHandle(animFoliage_.triMatGeoIdx));

    animFoliage_.vertexCount = vertCount;
    animFoliage_.indexCount = idxCount;
    animFoliage_.batchCount = uint32_t(batches.size());
    animFoliage_.uniformMatId = mesh.uniformMaterialId;
    animFoliage_.ping = 0;

    stats_.blasUncompactedBytes += blasSize;
    stats_.blasCompactedBytes += blasSize;
    return true;
}

bool RtRayScene::UploadBindlessTextures(const std::vector<RtTextureAssetDesc> &textures) {
    ReleaseBindlessTextures();
    if (textures.empty()) {
        return true;
    }

    auto *dev = ctx_->Device5();
    const uint32_t count = std::min<uint32_t>(uint32_t(textures.size()), RtDxrContext::kBindlessTexCapacity);

    struct PendingCopy {
        ComPtr<ID3D12Resource> dst;
        ComPtr<ID3D12Resource> upload;
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints;
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        UINT mipCount = 1;
        UINT swizzle = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        uint32_t texIdx = RT_INVALID_INDEX;
        uint64_t bytes = 0;
    };

    std::vector<PendingCopy> batch;
    uint64_t batchUploadBytes = 0;
    constexpr uint64_t kMaxBatchUploadBytes = 32ull * 1024ull * 1024ull;

    auto flushBatch = [&]() {
        if (batch.empty()) {
            return;
        }
        if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                std::vector<D3D12_RESOURCE_BARRIER> barriers;
                barriers.reserve(batch.size());
                for (const auto &p : batch) {
                    for (UINT m = 0; m < p.mipCount; ++m) {
                        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                        dstLoc.pResource = p.dst.Get();
                        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                        dstLoc.SubresourceIndex = m;

                        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                        srcLoc.pResource = p.upload.Get();
                        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                        srcLoc.PlacedFootprint = p.footprints[m];

                        cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
                    }
                    barriers.push_back(RtDxrContext::Transition(
                        p.dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
                }
                cmd->ResourceBarrier(UINT(barriers.size()), barriers.data());
            })) {
            throw std::runtime_error("Bindless texture batch upload failed: " + ctx_->LastError());
        }

        for (auto &p : batch) {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = p.dxgiFormat;
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srv.Shader4ComponentMapping = p.swizzle;
            srv.Texture2D.MipLevels = p.mipCount;
            dev->CreateShaderResourceView(p.dst.Get(), &srv, ctx_->TexCpuHandle(p.texIdx));

            bindlessTextures_.push_back({std::move(p.dst), p.texIdx, p.bytes});
            stats_.uploadedTextureCount++;
            stats_.textureVramBytes += p.bytes;
        }
        batch.clear();
        batchUploadBytes = 0;
    };

    // Always upload in exact index order [0..count-1] so RayMaterial texture indices match bindless slot indices 1:1.
    ctx_->ResetTexDescriptors();
    for (uint32_t i = 0; i < count; ++i) {
        const auto &src = textures[i];
        const uint32_t texSlot = ctx_->AllocateTexDescriptor();
        if (texSlot != i) {
            throw std::runtime_error("Bindless texture slot mismatch during map load");
        }

        const uint32_t maxDim = std::max(4u, src.maxDim > 0 ? src.maxDim : RT_VPK_OPAQUE_TEX_MAX_DIM);
        const bool isBC = IsBlockCompressed(src.format);

        std::vector<RtTextureMipDesc> chosenMips;
        std::vector<uint8_t> downsampledStorage;
        RtTextureFormat finalFmt = src.format;

        if (!src.mips.empty()) {
            size_t firstMip = 0;
            while (firstMip + 1 < src.mips.size() &&
                   std::max(src.mips[firstMip].width, src.mips[firstMip].height) > maxDim) {
                ++firstMip;
            }
            // D3D12 requires top mip of BC textures to be multiple of 4 in both width and height.
            if (isBC) {
                while (firstMip > 0 &&
                       ((src.mips[firstMip].width & 3u) != 0u || (src.mips[firstMip].height & 3u) != 0u)) {
                    --firstMip;
                }
            }
            for (size_t m = firstMip; m < src.mips.size(); ++m) {
                const auto &mip = src.mips[m];
                if (!mip.data || mip.width == 0 || mip.height == 0) {
                    break;
                }
                const uint32_t pitch = mip.rowPitch ? mip.rowPitch : ComputeRowPitch(finalFmt, mip.width);
                const uint32_t rows = ComputeRowCount(finalFmt, mip.height);
                if (mip.byteSize < size_t(pitch) * rows) {
                    break;
                }
                chosenMips.push_back({mip.width, mip.height, pitch, mip.data, mip.byteSize});
            }
        } else if (!src.singleMipBytes.empty() && src.width > 0 && src.height > 0) {
            uint32_t w = src.width;
            uint32_t h = src.height;
            if (!isBC && std::max(w, h) > maxDim) {
                const uint32_t channels = (finalFmt == RtTextureFormat::R8_UNORM) ? 1u : 4u;
                std::vector<uint8_t> cur = src.singleMipBytes;
                while (std::max(w, h) > maxDim && (w > 1u || h > 1u)) {
                    std::vector<uint8_t> next;
                    uint32_t nw = 0, nh = 0;
                    DownsampleUncompressed2x(cur.data(), w, h, channels, next, nw, nh);
                    cur = std::move(next);
                    w = nw;
                    h = nh;
                }
                downsampledStorage = std::move(cur);
                const uint32_t pitch = ComputeRowPitch(finalFmt, w);
                chosenMips.push_back({w, h, pitch, downsampledStorage.data(), downsampledStorage.size()});
            } else {
                const uint32_t pitch = ComputeRowPitch(finalFmt, w);
                const uint32_t rows = ComputeRowCount(finalFmt, h);
                if (src.singleMipBytes.size() >= size_t(pitch) * rows) {
                    chosenMips.push_back({w, h, pitch, src.singleMipBytes.data(), src.singleMipBytes.size()});
                }
            }
        }

        // Validate BC top-mip alignment or fallback safely to a 1x1 white RGBA8 texel.
        if (chosenMips.empty() ||
            (isBC && ((chosenMips[0].width & 3u) != 0u || (chosenMips[0].height & 3u) != 0u))) {
            finalFmt = RtTextureFormat::RGBA8_UNORM;
            downsampledStorage = {255u, 255u, 255u, 255u};
            chosenMips.clear();
            chosenMips.push_back({1u, 1u, 4u, downsampledStorage.data(), 4u});
        }

        const DXGI_FORMAT dxgiFmt = ToDxgiFormat(finalFmt);
        D3D12_HEAP_PROPERTIES defHeap{};
        defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = chosenMips[0].width;
        td.Height = chosenMips[0].height;
        td.DepthOrArraySize = 1;
        td.MipLevels = UINT16(chosenMips.size());
        td.Format = dxgiFmt;
        td.SampleDesc.Count = 1;

        ComPtr<ID3D12Resource> tex;
        RequireHr(dev->CreateCommittedResource(
                      &defHeap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                      IID_PPV_ARGS(&tex)),
                  "CreateCommittedResource(BindlessTexture2D)");

        const UINT mipCount = UINT(chosenMips.size());
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(mipCount);
        std::vector<UINT> numRows(mipCount);
        std::vector<UINT64> rowSizes(mipCount);
        UINT64 totalBytes = 0;
        dev->GetCopyableFootprints(&td, 0, mipCount, 0, footprints.data(), numRows.data(), rowSizes.data(), &totalBytes);

        auto upload = ctx_->CreateBuffer(totalBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        uint8_t *mapped = nullptr;
        D3D12_RANGE empty{};
        RequireHr(upload->Map(0, &empty, reinterpret_cast<void **>(&mapped)), "Map bindless texture upload");

        for (UINT m = 0; m < mipCount; ++m) {
            const auto &mip = chosenMips[m];
            const size_t copyWidth = std::min<size_t>(mip.rowPitch, size_t(rowSizes[m]));
            const UINT rowsToCopy = std::min<UINT>(numRows[m], ComputeRowCount(finalFmt, mip.height));
            for (UINT r = 0; r < rowsToCopy; ++r) {
                std::memcpy(
                    mapped + footprints[m].Offset + size_t(r) * footprints[m].Footprint.RowPitch,
                    mip.data + size_t(r) * mip.rowPitch,
                    copyWidth);
            }
        }
        upload->Unmap(0, nullptr);

        UINT swizzle = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (IsSingleChannelFormat(finalFmt)) {
            if (src.alphaOnlySwizzle) {
                swizzle = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                    D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
                    D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
                    D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
                    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0);
            } else {
                swizzle = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                    D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0);
            }
        }

        PendingCopy pc{};
        pc.dst = std::move(tex);
        pc.upload = std::move(upload);
        pc.footprints = std::move(footprints);
        pc.dxgiFormat = dxgiFmt;
        pc.mipCount = mipCount;
        pc.swizzle = swizzle;
        pc.texIdx = texSlot;
        pc.bytes = totalBytes;
        batchUploadBytes += totalBytes;
        batch.push_back(std::move(pc));

        if (batchUploadBytes >= kMaxBatchUploadBytes) {
            flushBatch();
        }
    }

    flushBatch();
    return true;
}

bool RtRayScene::OnMapLoaded(const RtStaticSceneDesc &scene) {
    lastError_.clear();
    if (!initialized_ || !ctx_ || !ctx_->IsReady()) {
        lastError_ = "RtRayScene::OnMapLoaded called before Initialize";
        return false;
    }
    if (!scene.contentKey.empty() && hasScene_ && loadedContentKey_ == scene.contentKey) {
        return true;
    }

    try {
        UnloadMap();
        ctx_->ResetGeoDescriptors();

        // 1. Upload bindless mip-capped textures (space1)
        if (!UploadBindlessTextures(scene.textures)) {
            return false;
        }

        // 2. Upload optional 3D foliage wind noise texture (or keep procedural fallback)
        if (scene.foliageNoise3D.width > 0 && scene.foliageNoise3D.height > 0 && scene.foliageNoise3D.depth > 0) {
            if (!UploadFoliageNoise3D(scene.foliageNoise3D)) {
                return false;
            }
        } else if (!EnsureDefaultFoliageNoise()) {
            return false;
        }

        // 3. Upload RayMaterial[] (64 B) & BlendMaterialMeta[] (96 B)
        std::vector<RayMaterial> mats = scene.materials;
        if (mats.empty()) {
            mats.push_back(MakeDefaultMaterial());
        }
        std::vector<BlendMaterialMeta> blends = scene.blendMetas;
        if (blends.empty()) {
            blends.push_back(BlendMaterialMeta{});
        }

        const UINT64 matBytes = UINT64(mats.size()) * sizeof(RayMaterial);
        const UINT64 blendBytes = UINT64(blends.size()) * sizeof(BlendMaterialMeta);
        ComPtr<ID3D12Resource> newMats =
            ctx_->CreateBuffer(matBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        ComPtr<ID3D12Resource> newBlends =
            ctx_->CreateBuffer(blendBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        {
            auto matUp = ctx_->CreateBuffer(matBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                            D3D12_RESOURCE_FLAG_NONE, mats.data());
            auto blendUp = ctx_->CreateBuffer(blendBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                              D3D12_RESOURCE_FLAG_NONE, blends.data());

            if (!ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
                    cmd->CopyBufferRegion(newMats.Get(), 0, matUp.Get(), 0, matBytes);
                    cmd->CopyBufferRegion(newBlends.Get(), 0, blendUp.Get(), 0, blendBytes);
                    D3D12_RESOURCE_BARRIER b[2] = {
                        RtDxrContext::Transition(newMats.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                        RtDxrContext::Transition(newBlends.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    };
                    cmd->ResourceBarrier(2, b);
                })) {
                throw std::runtime_error("Material table upload failed: " + ctx_->LastError());
            }
        }
        materialsBuf_ = std::move(newMats);
        blendMetasBuf_ = std::move(newBlends);
        RefreshTableSrvs(uint32_t(mats.size()), uint32_t(blends.size()));

        // 4. Build compacted static BLASes per canonical 8-bit InstanceMask category
        BuildStaticBlasCompacted(scene.staticOpaque, /*opaque=*/true, staticOpaque_, "RtStaticOpaqueBLAS");
        BuildStaticBlasCompacted(scene.staticCutout, /*opaque=*/false, staticCutout_, "RtStaticCutoutBLAS");
        BuildStaticBlasCompacted(scene.stainedGlass, /*opaque=*/false, stainedGlass_, "RtStainedGlassBLAS");
        BuildStaticBlasCompacted(scene.clearGlassWater, /*opaque=*/true, clearGlassWater_, "RtClearGlassWaterBLAS");
        BuildStaticBlasCompacted(scene.emissiveOnly, /*opaque=*/false, emissiveOnly_, "RtEmissiveOnlyBLAS");

        // 5. Build ALLOW_UPDATE wind-animated foliage BLAS
        BuildAnimFoliageBlas(scene);

        stats_.staticOpaqueTris = staticOpaque_.indexCount / 3u;
        stats_.staticCutoutTris = staticCutout_.indexCount / 3u;
        stats_.animFoliageTris = animFoliage_.indexCount / 3u;
        stats_.stainedGlassTris = stainedGlass_.indexCount / 3u;
        stats_.clearGlassWaterTris = clearGlassWater_.indexCount / 3u;
        stats_.emissiveTris = emissiveOnly_.indexCount / 3u;
        stats_.materialCount = uint32_t(mats.size());
        stats_.blendMetaCount = uint32_t(blends.size());
        stats_.blasUncompactedBytes +=
            staticOpaque_.uncompactedBytes + staticCutout_.uncompactedBytes + stainedGlass_.uncompactedBytes +
            clearGlassWater_.uncompactedBytes + emissiveOnly_.uncompactedBytes;
        stats_.blasCompactedBytes +=
            staticOpaque_.compactedBytes + staticCutout_.compactedBytes + stainedGlass_.compactedBytes +
            clearGlassWater_.compactedBytes + emissiveOnly_.compactedBytes;

        loadedContentKey_ = scene.contentKey;
        hasScene_ = staticOpaque_.IsValid() || staticCutout_.IsValid() || animFoliage_.IsValid() ||
                    stainedGlass_.IsValid() || clearGlassWater_.IsValid() || emissiveOnly_.IsValid();
        return hasScene_;
    } catch (const std::exception &e) {
        lastError_ = e.what();
        UnloadMap();
        return false;
    }
}

bool RtRayScene::OnMapLoaded(const Environment::RtVisualScene &rtScene, const std::string &contentKey) {
    if (!contentKey.empty() && hasScene_ && loadedContentKey_ == contentKey) {
        return true;
    }

    auto toRtTexFormat = [](Environment::RtTextureFormat fmt, bool srgb) -> RtTextureFormat {
        switch (fmt) {
        case Environment::RtTextureFormat::BC1:   return srgb ? RtTextureFormat::BC1_SRGB : RtTextureFormat::BC1_UNORM;
        case Environment::RtTextureFormat::BC3:   return srgb ? RtTextureFormat::BC3_SRGB : RtTextureFormat::BC3_UNORM;
        case Environment::RtTextureFormat::BC4:   return RtTextureFormat::BC4_UNORM;
        case Environment::RtTextureFormat::BC5:   return RtTextureFormat::BC5_UNORM;
        case Environment::RtTextureFormat::BC7:   return srgb ? RtTextureFormat::BC7_SRGB : RtTextureFormat::BC7_UNORM;
        case Environment::RtTextureFormat::BGRA8: return srgb ? RtTextureFormat::BGRA8_SRGB : RtTextureFormat::BGRA8_UNORM;
        case Environment::RtTextureFormat::RGBA8:
        default:                                  return srgb ? RtTextureFormat::RGBA8_SRGB : RtTextureFormat::RGBA8_UNORM;
        }
    };

    auto copyPart = [](const Environment::RtMeshPartition &src, RtStaticMeshDesc &dst) {
        dst.vertices = src.vertices;
        dst.indices = src.indices;
        dst.triMaterialIds = src.triMaterialIds;
        dst.uniformMaterialId = 0u;
    };

    RtStaticSceneDesc scene{};
    scene.contentKey = contentKey;
    copyPart(rtScene.partitions[size_t(Environment::RtMeshCategory::StaticOpaque)], scene.staticOpaque);
    copyPart(rtScene.partitions[size_t(Environment::RtMeshCategory::StaticCutout)], scene.staticCutout);
    copyPart(rtScene.partitions[size_t(Environment::RtMeshCategory::AnimFoliage)], scene.animFoliage);
    copyPart(rtScene.partitions[size_t(Environment::RtMeshCategory::StainedGlass)], scene.stainedGlass);
    copyPart(rtScene.partitions[size_t(Environment::RtMeshCategory::ClearGlassWater)], scene.clearGlassWater);
    copyPart(rtScene.partitions[size_t(Environment::RtMeshCategory::EmissiveOnly)], scene.emissiveOnly);

    scene.materials = rtScene.materials;
    scene.blendMetas = rtScene.blendMeta;
    scene.animFoliageBatches = rtScene.foliageBatches;

    // Infer per-texture mip cap & alpha-only swizzle from material references.
    const size_t texCount = rtScene.textures.size();
    std::vector<uint32_t> texMaxDim(texCount, RT_VPK_OPAQUE_TEX_MAX_DIM);
    std::vector<uint8_t> texUsedAsColor(texCount, 0u);
    std::vector<uint8_t> texUsedAsNormal(texCount, 0u);
    std::vector<uint8_t> texUsedAsCutoutAlpha(texCount, 0u);

    for (const auto &m : rtScene.materials) {
        const uint32_t flags = m.flagsAndClass & 0x00FFFFFFu;
        const bool isCutoutOrStained =
            (flags & (RT_MAT_FLAG_ALPHA_TEST | RT_MAT_FLAG_GLASS_STAINED)) != 0u;
        const uint32_t tAlb = RtUnpackLo16(m.albedo_normalTex);
        const uint32_t tNrm = RtUnpackHi16(m.albedo_normalTex);
        const uint32_t tRm  = RtUnpackLo16(m.roughMetal_emissiveTex);
        const uint32_t tEm  = RtUnpackHi16(m.roughMetal_emissiveTex);
        const uint32_t tA2  = RtUnpackLo16(m.albedo2_overrideIdx);
        if (tAlb < texCount) {
            texUsedAsColor[tAlb] = 1u;
            if (isCutoutOrStained) {
                texMaxDim[tAlb] = std::max(texMaxDim[tAlb], RT_VPK_CUTOUT_TEX_MAX_DIM);
                if ((flags & RT_MAT_FLAG_ALPHA_TEST) != 0u) {
                    texUsedAsCutoutAlpha[tAlb] = 1u;
                }
            }
        }
        if (tNrm < texCount) texUsedAsNormal[tNrm] = 1u;
        if (tRm < texCount) texUsedAsColor[tRm] = 1u;
        if (tEm < texCount) {
            texUsedAsColor[tEm] = 1u;
            if ((flags & RT_MAT_FLAG_GLASS_STAINED) != 0u) {
                texMaxDim[tEm] = std::max(texMaxDim[tEm], RT_VPK_CUTOUT_TEX_MAX_DIM);
            }
        }
        if (tA2 < texCount) texUsedAsColor[tA2] = 1u;
    }

    scene.textures.reserve(texCount);
    for (size_t i = 0; i < texCount; ++i) {
        const auto &srcTex = rtScene.textures[i];
        RtTextureAssetDesc dstTex{};
        dstTex.format = toRtTexFormat(srcTex.format, srcTex.srgb != 0u);
        dstTex.width = srcTex.width;
        dstTex.height = srcTex.height;
        dstTex.maxDim = (texUsedAsNormal[i] && !texUsedAsColor[i]) ? RT_VPK_NORMAL_TEX_MAX_DIM : texMaxDim[i];
        dstTex.alphaOnlySwizzle =
            (texUsedAsCutoutAlpha[i] != 0u) && (srcTex.format == Environment::RtTextureFormat::BC4);
        dstTex.mips.reserve(srcTex.mips.size());
        for (size_t l = 0; l < srcTex.mips.size(); ++l) {
            const uint32_t mw = std::max(1u, srcTex.width >> l);
            const uint32_t mh = std::max(1u, srcTex.height >> l);
            RtTextureMipDesc mip{};
            mip.width = mw;
            mip.height = mh;
            mip.rowPitch = 0u;
            mip.data = srcTex.mips[l].data();
            mip.byteSize = srcTex.mips[l].size();
            dstTex.mips.push_back(mip);
        }
        scene.textures.push_back(std::move(dstTex));
    }

    if (rtScene.foliageNoise.width > 0 && rtScene.foliageNoise.height > 0 &&
        rtScene.foliageNoise.depth > 0 && !rtScene.foliageNoise.rgba.empty()) {
        scene.foliageNoise3D.width = rtScene.foliageNoise.width;
        scene.foliageNoise3D.height = rtScene.foliageNoise.height;
        scene.foliageNoise3D.depth = rtScene.foliageNoise.depth;
        scene.foliageNoise3D.rgba8 = rtScene.foliageNoise.rgba;
    }

    return OnMapLoaded(scene);
}

bool RtRayScene::OnMapLoaded(const Environment::OcclusionMesh &mesh) {
    if (!mesh.contentKey.empty() && hasScene_ && loadedContentKey_ == mesh.contentKey) {
        return true;
    }

    // Native MVMCAST8 fast-path: full VPK PBR materials, FP32 UVs, smooth normals,
    // bindless BC7/BC4 textures, stained/clear glass, emissives, and wind-animated foliage.
    if (mesh.visual && mesh.visual->hasRtScene && mesh.visual->rt) {
        return OnMapLoaded(*mesh.visual->rt, mesh.contentKey);
    }

    RtStaticSceneDesc scene{};
    scene.contentKey = mesh.contentKey;

    // 1. Static opaque world/props from VisualCasters (fallback to collision positions/indices)
    const bool hasVisual = mesh.visual && mesh.visual->renderGeometry &&
                           mesh.visual->rigidPositions.size() >= 3 &&
                           mesh.visual->rigidIndices.size() >= 3 &&
                           (mesh.visual->rigidIndices.size() % 3u) == 0u;
    const auto &rigidPos = hasVisual ? mesh.visual->rigidPositions : mesh.positions;
    const auto &rigidIdx = hasVisual ? mesh.visual->rigidIndices : mesh.indices;

    if (rigidPos.size() >= 3 && rigidIdx.size() >= 3 && (rigidIdx.size() % 3u) == 0u) {
        std::vector<uint32_t> octNormals;
        ComputeAreaWeightedNormals(rigidPos, rigidIdx, octNormals);

        scene.staticOpaque.vertices.resize(rigidPos.size());
        for (size_t i = 0; i < rigidPos.size(); ++i) {
            auto &v = scene.staticOpaque.vertices[i];
            v.pos = {rigidPos[i].x, rigidPos[i].y, rigidPos[i].z};
            v.uv = {0.0f, 0.0f};
            v.octNormal = octNormals[i];
            v.colorBlend = 0x00FFFFFFu;
        }
        scene.staticOpaque.indices = rigidIdx;

        const size_t triCount = rigidIdx.size() / 3u;
        scene.staticOpaque.triMaterialIds.resize(triCount, 0u);
        std::unordered_map<uint32_t, uint16_t> colorMatCache;

        for (size_t t = 0; t < triCount; ++t) {
            const uint32_t rawAlbedo =
                (hasVisual && t < mesh.visual->rigidAlbedo.size()) ? mesh.visual->rigidAlbedo[t] : 0x808080u;
            const auto it = colorMatCache.find(rawAlbedo);
            if (it != colorMatCache.end()) {
                scene.staticOpaque.triMaterialIds[t] = it->second;
            } else {
                if (scene.materials.size() >= 65534u) {
                    scene.staticOpaque.triMaterialIds[t] = 0u;
                    continue;
                }
                const uint16_t matId = uint16_t(scene.materials.size());
                RayMaterial m = MakeDefaultMaterial();
                const float r = float((rawAlbedo >> 16u) & 0xFFu) * (1.0f / 255.0f);
                const float g = float((rawAlbedo >> 8u) & 0xFFu) * (1.0f / 255.0f);
                const float b = float(rawAlbedo & 0xFFu) * (1.0f / 255.0f);
                m.albedoTint = {r, g, b, 0.0f};
                const bool transmissive = (rawAlbedo & 0x02000000u) != 0u;
                if (transmissive) {
                    m.flagsAndClass = RtPackMatFlagsAndClass(
                        RT_MAT_FLAG_OPAQUE | RT_MAT_FLAG_TRANSMISSIVE | RT_MAT_FLAG_DOUBLE_SIDED,
                        RT_MAT_CLASS_CLOTH_FABRIC);
                    m.translucency = 0.45f;
                }
                scene.materials.push_back(m);
                colorMatCache.emplace(rawAlbedo, matId);
                scene.staticOpaque.triMaterialIds[t] = matId;
            }
        }
    }

    // 2. Alpha-tested cutouts split into staticCutout vs wind-animated animFoliage
    if (mesh.visual && !mesh.visual->batches.empty()) {
        std::unordered_map<const std::vector<unsigned char> *, uint16_t> sharedAlphaTexIdx;
        for (const auto &batch : mesh.visual->batches) {
            if (batch.vertices.size() < 3 || batch.indices.size() < 3 || (batch.indices.size() % 3u) != 0u) {
                continue;
            }
            const bool isAnim = batch.animation.Active();
            const size_t expectedAlpha = size_t(batch.width) * size_t(batch.height);
            uint16_t alphaTexIdx = uint16_t(RT_INVALID_TEX16);
            if (batch.cutoff > 0.0f && batch.width > 0 && batch.height > 0 && batch.alpha.size() >= expectedAlpha) {
                const auto *ptr = batch.alpha.Shared().get();
                auto it = ptr ? sharedAlphaTexIdx.find(ptr) : sharedAlphaTexIdx.end();
                if (it != sharedAlphaTexIdx.end()) {
                    alphaTexIdx = it->second;
                } else if (scene.textures.size() < RtDxrContext::kBindlessTexCapacity) {
                    alphaTexIdx = uint16_t(scene.textures.size());
                    RtTextureAssetDesc td{};
                    td.format = RtTextureFormat::R8_UNORM;
                    td.width = batch.width;
                    td.height = batch.height;
                    td.maxDim = RT_VPK_CUTOUT_TEX_MAX_DIM;
                    td.alphaOnlySwizzle = true;
                    td.singleMipBytes.assign(batch.alpha.begin(), batch.alpha.begin() + expectedAlpha);
                    scene.textures.push_back(std::move(td));
                    if (ptr) {
                        sharedAlphaTexIdx.emplace(ptr, alphaTexIdx);
                    }
                }
            }

            if (scene.materials.size() >= 65534u) {
                continue;
            }
            const uint16_t matId = uint16_t(scene.materials.size());
            RayMaterial m = MakeDefaultMaterial();
            m.albedo_normalTex = RtPackU16Pair(alphaTexIdx, RT_INVALID_TEX16);
            const float r = float((batch.albedo >> 16u) & 0xFFu) * (1.0f / 255.0f);
            const float g = float((batch.albedo >> 8u) & 0xFFu) * (1.0f / 255.0f);
            const float b = float(batch.albedo & 0xFFu) * (1.0f / 255.0f);
            m.albedoTint = {r, g, b, batch.cutoff};
            uint32_t mFlags = RT_MAT_FLAG_DOUBLE_SIDED;
            if (batch.cutoff > 0.0f) mFlags |= RT_MAT_FLAG_ALPHA_TEST;
            if (isAnim) mFlags |= RT_MAT_FLAG_FOLIAGE_ANIM | RT_MAT_FLAG_TRANSMISSIVE;
            m.flagsAndClass = RtPackMatFlagsAndClass(mFlags, isAnim ? RT_MAT_CLASS_FOLIAGE_LEAF : RT_MAT_CLASS_FOLIAGE_LEAF);
            m.translucency = isAnim ? 0.45f : 0.0f;
            m.addressModes = (batch.addressU & 0x0Fu) | ((batch.addressV & 0x0Fu) << 4u);
            scene.materials.push_back(m);

            auto &dstMesh = isAnim ? scene.animFoliage : scene.staticCutout;
            const uint32_t baseVert = uint32_t(dstMesh.vertices.size());

            std::vector<Environment::Vec3> batchPos(batch.vertices.size());
            for (size_t v = 0; v < batch.vertices.size(); ++v) {
                batchPos[v] = batch.vertices[v].position;
            }
            std::vector<uint32_t> batchNormals;
            ComputeAreaWeightedNormals(batchPos, batch.indices, batchNormals);

            dstMesh.vertices.reserve(dstMesh.vertices.size() + batch.vertices.size());
            for (size_t v = 0; v < batch.vertices.size(); ++v) {
                const auto &cv = batch.vertices[v];
                RayVertex rv{};
                rv.pos = {cv.position.x, cv.position.y, cv.position.z};
                rv.uv = {cv.u, cv.v};
                rv.octNormal = batchNormals[v];
                rv.colorBlend = RtPackRgba8(cv.animationColor.x, cv.animationColor.y, cv.animationColor.z, 1.0f);
                dstMesh.vertices.push_back(rv);
            }
            for (uint32_t idx : batch.indices) {
                dstMesh.indices.push_back(baseVert + idx);
            }
            const size_t batchTris = batch.indices.size() / 3u;
            dstMesh.triMaterialIds.insert(dstMesh.triMaterialIds.end(), batchTris, matId);

            if (isAnim) {
                FoliageAnimBatchParams bp{};
                bp.sway = {batch.animation.sway[0], batch.animation.sway[1],
                           batch.animation.sway[2], batch.animation.sway[3]};
                bp.flutter = {batch.animation.flutter[0], batch.animation.flutter[1],
                              batch.animation.flutter[2], batch.animation.flutter[3]};
                bp.vertRange = {baseVert, uint32_t(batch.vertices.size()), uint32_t(matId), 0u};
                scene.animFoliageBatches.push_back(bp);
            }
        }
    }

    // 3. Stained glass (RT_MASK_STAINED_GLASS = 0x20)
    if (mesh.visual && !mesh.visual->glass.empty()) {
        for (const auto &g : mesh.visual->glass) {
            if (g.vertices.size() < 3 || g.indices.size() < 3 || (g.indices.size() % 3u) != 0u) {
                continue;
            }
            uint16_t glassTexIdx = uint16_t(RT_INVALID_TEX16);
            const size_t expectedRgba = size_t(g.width) * size_t(g.height) * 4u;
            if (g.width > 0 && g.height > 0 && g.rgba.size() >= expectedRgba &&
                scene.textures.size() < RtDxrContext::kBindlessTexCapacity) {
                glassTexIdx = uint16_t(scene.textures.size());
                RtTextureAssetDesc td{};
                td.format = RtTextureFormat::RGBA8_SRGB;
                td.width = g.width;
                td.height = g.height;
                td.maxDim = RT_VPK_CUTOUT_TEX_MAX_DIM;
                td.singleMipBytes.assign(g.rgba.begin(), g.rgba.begin() + expectedRgba);
                scene.textures.push_back(std::move(td));
            }
            if (scene.materials.size() >= 65534u) {
                continue;
            }
            const uint16_t matId = uint16_t(scene.materials.size());
            RayMaterial m = MakeDefaultMaterial();
            m.albedo_normalTex = RtPackU16Pair(glassTexIdx, RT_INVALID_TEX16);
            m.roughMetal_emissiveTex = RtPackU16Pair(RT_INVALID_TEX16, glassTexIdx);
            m.flagsAndClass = RtPackMatFlagsAndClass(
                RT_MAT_FLAG_GLASS_STAINED | RT_MAT_FLAG_DOUBLE_SIDED, RT_MAT_CLASS_GLASS);
            m.albedoTint = {1.0f, 1.0f, 1.0f, 0.0f};
            m.roughnessScale = 0.08f;
            m.translucency = 0.85f;
            scene.materials.push_back(m);

            const uint32_t baseVert = uint32_t(scene.stainedGlass.vertices.size());
            std::vector<Environment::Vec3> gPos(g.vertices.size());
            for (size_t v = 0; v < g.vertices.size(); ++v) gPos[v] = g.vertices[v].position;
            std::vector<uint32_t> gNorms;
            ComputeAreaWeightedNormals(gPos, g.indices, gNorms);

            for (size_t v = 0; v < g.vertices.size(); ++v) {
                RayVertex rv{};
                rv.pos = {g.vertices[v].position.x, g.vertices[v].position.y, g.vertices[v].position.z};
                rv.uv = {g.vertices[v].u, g.vertices[v].v};
                rv.octNormal = gNorms[v];
                rv.colorBlend = 0xFFFFFFFFu;
                scene.stainedGlass.vertices.push_back(rv);
            }
            for (uint32_t idx : g.indices) {
                scene.stainedGlass.indices.push_back(baseVert + idx);
            }
            scene.stainedGlass.triMaterialIds.insert(
                scene.stainedGlass.triMaterialIds.end(), g.indices.size() / 3u, matId);
        }
    }

    // 4. Water surfaces (RT_MASK_CLEAR_GLASS_WATER = 0x40)
    if (mesh.visual && mesh.visual->water.size() >= 3 && (mesh.visual->water.size() % 3u) == 0u &&
        scene.materials.size() < 65534u) {
        const uint16_t waterMatId = uint16_t(scene.materials.size());
        RayMaterial wm = MakeDefaultMaterial();
        wm.flagsAndClass = RtPackMatFlagsAndClass(RT_MAT_FLAG_WATER, RT_MAT_CLASS_WATER);
        wm.albedoTint = {0.06f, 0.14f, 0.18f, 0.0f};
        wm.roughnessScale = 0.04f;
        wm.translucency = 0.85f;
        scene.materials.push_back(wm);

        const uint32_t upOct = RtPackOctNormal(0.0f, 0.0f, 1.0f);
        const uint32_t baseVert = uint32_t(scene.clearGlassWater.vertices.size());
        const size_t vCount = mesh.visual->water.size();
        scene.clearGlassWater.vertices.reserve(baseVert + vCount);
        scene.clearGlassWater.indices.reserve(scene.clearGlassWater.indices.size() + vCount);
        for (size_t i = 0; i < vCount; ++i) {
            const auto &p = mesh.visual->water[i];
            RayVertex rv{};
            rv.pos = {p.x, p.y, p.z};
            rv.uv = {p.x * 0.01f, p.y * 0.01f};
            rv.octNormal = upOct;
            rv.colorBlend = 0xFFFFFFFFu;
            scene.clearGlassWater.vertices.push_back(rv);
            scene.clearGlassWater.indices.push_back(baseVert + uint32_t(i));
        }
        scene.clearGlassWater.triMaterialIds.insert(
            scene.clearGlassWater.triMaterialIds.end(), vCount / 3u, waterMatId);
    }

    return OnMapLoaded(scene);
}

bool RtRayScene::UpdateMaterialOverrides(const MaterialOverrideEntry *entries, uint32_t count) {
    if (!initialized_ || !ctx_ || !ctx_->IsReady() || !entries || count == 0) {
        return false;
    }
    const uint32_t clamped = std::min(count, RT_MAX_MATERIAL_OVERRIDES);
    const UINT64 bytes = UINT64(clamped) * sizeof(MaterialOverrideEntry);
    try {
        auto upload = ctx_->CreateBuffer(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                         D3D12_RESOURCE_FLAG_NONE, entries);
        return ctx_->ExecuteUploadAndWait([&](ID3D12GraphicsCommandList4 *cmd) {
            auto toCopy = RtDxrContext::Transition(overridesBuf_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                   D3D12_RESOURCE_STATE_COPY_DEST);
            cmd->ResourceBarrier(1, &toCopy);
            cmd->CopyBufferRegion(overridesBuf_.Get(), 0, upload.Get(), 0, bytes);
            auto toSrv = RtDxrContext::Transition(overridesBuf_.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmd->ResourceBarrier(1, &toSrv);
        });
    } catch (const std::exception &e) {
        lastError_ = e.what();
        return false;
    }
}

void RtRayScene::ClearDynamicInstances() {
    dynamicInstances_.clear();
}

bool RtRayScene::AddDynamicInstance(const RtDynamicInstanceDesc &desc) {
    if (desc.blasGpuVa == 0 || dynamicInstances_.size() >= RT_MAX_TLAS_INSTANCES) {
        return false;
    }
    dynamicInstances_.push_back(desc);
    return true;
}

bool RtRayScene::UpdateFoliageAndTlas(ID3D12GraphicsCommandList4 *cmdList, const RtLightingFrameParams &frameParams) {
    if (!initialized_ || !ctx_ || !cmdList) {
        return false;
    }

    // 1. Wind-animated foliage vertex deformation + in-place ALLOW_UPDATE BLAS refit
    uint32_t foliageCurrPing = animFoliage_.ping;
    uint32_t foliagePrevPing = animFoliage_.ping ^ 1u;

    if (animFoliage_.IsValid() && deformPso_ && deformRootSig_) {
        if (animFoliage_.deformedState[foliageCurrPing] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            auto toUav = RtDxrContext::Transition(
                animFoliage_.deformedVb[foliageCurrPing].Get(),
                animFoliage_.deformedState[foliageCurrPing],
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmdList->ResourceBarrier(1, &toUav);
            animFoliage_.deformedState[foliageCurrPing] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }

        uint32_t deformConsts[8]{};
        std::memcpy(&deformConsts[0], &frameParams.windAndStrength, sizeof(RtFloat4));
        const float gameTime = frameParams.cameraPosAndTime.w;
        std::memcpy(&deformConsts[4], &gameTime, sizeof(float));
        deformConsts[5] = animFoliage_.vertexCount;
        deformConsts[6] = animFoliage_.batchCount;
        deformConsts[7] = 0u;

        cmdList->SetComputeRootSignature(deformRootSig_.Get());
        cmdList->SetPipelineState(deformPso_.Get());
        cmdList->SetComputeRoot32BitConstants(0, 8, deformConsts, 0);
        cmdList->SetComputeRootShaderResourceView(1, animFoliage_.restVb->GetGPUVirtualAddress());
        cmdList->SetComputeRootShaderResourceView(2, animFoliage_.batchesBuf->GetGPUVirtualAddress());
        cmdList->SetComputeRootShaderResourceView(3, animFoliage_.vertBatchMapBuf->GetGPUVirtualAddress());
        cmdList->SetComputeRootDescriptorTable(4, ctx_->GpuHandle(foliageNoiseSrvHeapIdx_));
        cmdList->SetComputeRootUnorderedAccessView(5, animFoliage_.deformedVb[foliageCurrPing]->GetGPUVirtualAddress());
        cmdList->Dispatch((animFoliage_.vertexCount + 63u) / 64u, 1u, 1u);

        D3D12_RESOURCE_BARRIER postDeform[2] = {
            RtDxrContext::UavBarrier(animFoliage_.deformedVb[foliageCurrPing].Get()),
            RtDxrContext::Transition(
                animFoliage_.deformedVb[foliageCurrPing].Get(),
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmdList->ResourceBarrier(2, postDeform);
        animFoliage_.deformedState[foliageCurrPing] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

        D3D12_RAYTRACING_GEOMETRY_DESC refitGeom{};
        refitGeom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        refitGeom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        refitGeom.Triangles.VertexBuffer.StartAddress = animFoliage_.deformedVb[foliageCurrPing]->GetGPUVirtualAddress();
        refitGeom.Triangles.VertexBuffer.StrideInBytes = sizeof(RayVertex);
        refitGeom.Triangles.VertexCount = animFoliage_.vertexCount;
        refitGeom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        refitGeom.Triangles.IndexBuffer = animFoliage_.ib->GetGPUVirtualAddress();
        refitGeom.Triangles.IndexCount = animFoliage_.indexCount;
        refitGeom.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC refitDesc{};
        refitDesc.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        refitDesc.Inputs.Flags = animFoliage_.buildFlags |
                                 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        refitDesc.Inputs.NumDescs = 1;
        refitDesc.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        refitDesc.Inputs.pGeometryDescs = &refitGeom;
        refitDesc.SourceAccelerationStructureData = animFoliage_.blas->GetGPUVirtualAddress();
        refitDesc.DestAccelerationStructureData = animFoliage_.blas->GetGPUVirtualAddress();
        refitDesc.ScratchAccelerationStructureData = animFoliage_.blasScratch->GetGPUVirtualAddress();

        cmdList->BuildRaytracingAccelerationStructure(&refitDesc, 0, nullptr);
        auto blasUav = RtDxrContext::UavBarrier(animFoliage_.blas.Get());
        cmdList->ResourceBarrier(1, &blasUav);

        animFoliage_.ping ^= 1u;
    }

    // 2. Assemble canonical 8-bit InstanceMask TLAS + 80 B RayInstanceInfo table
    const UINT slot = ctx_->CurrentSlotIndex();
    auto *instDescs = static_cast<D3D12_RAYTRACING_INSTANCE_DESC *>(tlasInstDescMapped_[slot]);
    auto *instInfos = static_cast<RayInstanceInfo *>(rayInstInfoMapped_[slot]);
    uint32_t count = 0;

    auto setIdentity3x4 = [](float m[3][4]) {
        std::memset(m, 0, sizeof(float) * 12);
        m[0][0] = 1.0f;
        m[1][1] = 1.0f;
        m[2][2] = 1.0f;
    };

    auto pushStatic = [&](const StaticBlasBundle &bundle, uint8_t mask, uint32_t instFlags) {
        if (!bundle.IsValid() || count >= RT_MAX_TLAS_INSTANCES) {
            return;
        }
        D3D12_RAYTRACING_INSTANCE_DESC d{};
        setIdentity3x4(d.Transform);
        d.InstanceID = count;
        d.InstanceMask = mask;
        d.InstanceContributionToHitGroupIndex = 0;
        d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        d.AccelerationStructure = bundle.blas->GetGPUVirtualAddress();
        instDescs[count] = d;

        RayInstanceInfo info{};
        info.vbSrvIdx = bundle.vbGeoIdx;
        info.ibSrvIdx = bundle.ibGeoIdx;
        info.triMatSrvIdx = bundle.triMatGeoIdx;
        info.prevVbSrvIdx = RT_INVALID_INDEX;
        info.uniformMatId = bundle.uniformMatId;
        info.flags = instFlags | RT_INST_FLAG_INDEXED;
        info.vertexOffset = 0u;
        info.entitySlot = RT_INVALID_INDEX;
        setIdentity3x4(info.currToPrev.m);
        instInfos[count] = info;
        ++count;
    };

    pushStatic(staticOpaque_, uint8_t(RT_MASK_STATIC_OPAQUE), 0u);
    pushStatic(staticCutout_, uint8_t(RT_MASK_CUTOUT_FOLIAGE), RT_INST_FLAG_NON_OPAQUE);

    if (animFoliage_.IsValid() && count < RT_MAX_TLAS_INSTANCES) {
        D3D12_RAYTRACING_INSTANCE_DESC d{};
        setIdentity3x4(d.Transform);
        d.InstanceID = count;
        d.InstanceMask = uint8_t(RT_MASK_CUTOUT_FOLIAGE);
        d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        d.AccelerationStructure = animFoliage_.blas->GetGPUVirtualAddress();
        instDescs[count] = d;

        RayInstanceInfo info{};
        info.vbSrvIdx = animFoliage_.deformedGeoIdx[foliageCurrPing];
        info.ibSrvIdx = animFoliage_.ibGeoIdx;
        info.triMatSrvIdx = animFoliage_.triMatGeoIdx;
        info.prevVbSrvIdx = animFoliage_.deformedGeoIdx[foliagePrevPing];
        info.uniformMatId = animFoliage_.uniformMatId;
        info.flags = RT_INST_FLAG_INDEXED | RT_INST_FLAG_NON_OPAQUE | RT_INST_FLAG_FOLIAGE;
        info.vertexOffset = 0u;
        info.entitySlot = RT_INVALID_INDEX;
        setIdentity3x4(info.currToPrev.m);
        instInfos[count] = info;
        ++count;
    }

    pushStatic(stainedGlass_, uint8_t(RT_MASK_STAINED_GLASS), RT_INST_FLAG_NON_OPAQUE | RT_INST_FLAG_STAINED_GLASS);
    pushStatic(clearGlassWater_, uint8_t(RT_MASK_CLEAR_GLASS_WATER), RT_INST_FLAG_CLEAR_GLASS);
    pushStatic(emissiveOnly_, uint8_t(RT_MASK_EMISSIVE_AND_FX), RT_INST_FLAG_NON_OPAQUE | RT_INST_FLAG_EMISSIVE_ONLY);

    for (const auto &dyn : dynamicInstances_) {
        if (dyn.blasGpuVa == 0 || count >= RT_MAX_TLAS_INSTANCES) {
            break;
        }
        D3D12_RAYTRACING_INSTANCE_DESC d{};
        std::memcpy(d.Transform, dyn.transform.m, sizeof(d.Transform));
        d.InstanceID = count;
        d.InstanceMask = dyn.instanceMask;
        d.Flags = dyn.instanceFlags;
        d.AccelerationStructure = dyn.blasGpuVa;
        instDescs[count] = d;
        instInfos[count] = dyn.info;
        ++count;
    }

    stats_.activeTlasInstances = count;
    if (count == 0) {
        return true;
    }

    // Copy active RayInstanceInfo[] into DEFAULT heap buffer for high-bandwidth ray-hit lookup.
    if (rayInstancesState_ != D3D12_RESOURCE_STATE_COPY_DEST) {
        auto toCopy = RtDxrContext::Transition(rayInstancesBuf_.Get(), rayInstancesState_, D3D12_RESOURCE_STATE_COPY_DEST);
        cmdList->ResourceBarrier(1, &toCopy);
        rayInstancesState_ = D3D12_RESOURCE_STATE_COPY_DEST;
    }
    cmdList->CopyBufferRegion(
        rayInstancesBuf_.Get(), 0,
        rayInstInfoUpload_[slot].Get(), 0,
        UINT64(count) * sizeof(RayInstanceInfo));
    auto toSrv = RtDxrContext::Transition(
        rayInstancesBuf_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cmdList->ResourceBarrier(1, &toSrv);
    rayInstancesState_ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasBuild{};
    tlasBuild.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tlasBuild.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    tlasBuild.Inputs.NumDescs = count;
    tlasBuild.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    tlasBuild.Inputs.InstanceDescs = tlasInstDescUpload_[slot]->GetGPUVirtualAddress();
    tlasBuild.DestAccelerationStructureData = tlasBuf_->GetGPUVirtualAddress();
    tlasBuild.ScratchAccelerationStructureData = tlasScratchBuf_->GetGPUVirtualAddress();
    cmdList->BuildRaytracingAccelerationStructure(&tlasBuild, 0, nullptr);

    auto tlasUav = RtDxrContext::UavBarrier(tlasBuf_.Get());
    cmdList->ResourceBarrier(1, &tlasUav);
    return true;
}

bool RtRayScene::RecordDebugView(ID3D12GraphicsCommandList4 *cmdList,
                                 const RtLightingFrameParams &frameParams,
                                 uint32_t debugMode,
                                 uint32_t traceMask) {
    if (!initialized_ || !ctx_ || !cmdList || !debugPso_ || !debugRootSig_) {
        lastError_ = "RecordDebugView: scene or RtDebugView PSO not ready";
        return false;
    }
    const UINT width = frameParams.renderDims.x;
    const UINT height = frameParams.renderDims.y;
    if (width == 0 || height == 0) {
        lastError_ = "RecordDebugView: zero render dimensions";
        return false;
    }
    if (!debugPrivateOut_.IsValid() || !debugSharedOut_.IsValid() ||
        debugPrivateOut_.width != width || debugPrivateOut_.height != height) {
        lastError_ = "RecordDebugView: debug targets do not match render dimensions (call OnResize first)";
        return false;
    }
    if (stats_.activeTlasInstances == 0) {
        return false;
    }

    if (debugPrivateOut_.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        auto toUav = RtDxrContext::Transition(
            debugPrivateOut_.res.Get(), debugPrivateOut_.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &toUav);
        debugPrivateOut_.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }

    const uint32_t debugConsts[4] = {
        debugMode == RT_DEBUG_NONE ? RT_DEBUG_VPK_ALBEDO : debugMode,
        width,
        height,
        traceMask != 0u ? traceMask : RT_TRACE_REFLECTION_OPAQUE,
    };

    cmdList->SetComputeRootSignature(debugRootSig_.Get());
    cmdList->SetPipelineState(debugPso_.Get());
    cmdList->SetComputeRootConstantBufferView(0, ctx_->FrameParamsGpuAddress());
    cmdList->SetComputeRoot32BitConstants(1, 4, debugConsts, 0);
    cmdList->SetComputeRootShaderResourceView(2, TlasGpuVa());
    cmdList->SetComputeRootShaderResourceView(3, RayMaterialsGpuVa());
    cmdList->SetComputeRootShaderResourceView(4, RayInstancesGpuVa());
    cmdList->SetComputeRootShaderResourceView(5, BlendMetasGpuVa());
    cmdList->SetComputeRootDescriptorTable(6, ctx_->BindlessTexTableGpuHandle());
    cmdList->SetComputeRootDescriptorTable(7, ctx_->BindlessGeoTableGpuHandle());
    cmdList->SetComputeRootDescriptorTable(8, ctx_->BindlessGeoTableGpuHandle());
    cmdList->SetComputeRootDescriptorTable(9, ctx_->BindlessGeoTableGpuHandle());
    cmdList->SetComputeRootDescriptorTable(10, ctx_->GpuHandle(debugPrivateOut_.uavHeapIndex));

    cmdList->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);

    auto uavBar = RtDxrContext::UavBarrier(debugPrivateOut_.res.Get());
    cmdList->ResourceBarrier(1, &uavBar);

    ctx_->CopyPrivateToShared(cmdList, debugPrivateOut_, debugSharedOut_);
    return true;
}

ID3D11ShaderResourceView *RtRayScene::RenderDebugView(ID3D11DeviceContext *immediate,
                                                      const RtLightingFrameParams &frameParams,
                                                      uint32_t debugMode,
                                                      uint32_t traceMask) {
    if (!initialized_ || !ctx_ || !ctx_->IsReady() || !hasScene_ || !immediate) {
        return nullptr;
    }
    const UINT width = frameParams.renderDims.x;
    const UINT height = frameParams.renderDims.y;
    if (width == 0 || height == 0) {
        return nullptr;
    }
    if (!EnsureDebugTargets(width, height)) {
        return nullptr;
    }

    // Stamp authoritative scene counts into frame params before uploading to the ring slot CBV.
    RtLightingFrameParams resolvedParams = frameParams;
    uint32_t expectedInstances = 0;
    if (staticOpaque_.IsValid()) ++expectedInstances;
    if (staticCutout_.IsValid()) ++expectedInstances;
    if (animFoliage_.IsValid()) ++expectedInstances;
    if (stainedGlass_.IsValid()) ++expectedInstances;
    if (clearGlassWater_.IsValid()) ++expectedInstances;
    if (emissiveOnly_.IsValid()) ++expectedInstances;
    expectedInstances = std::min(expectedInstances + uint32_t(dynamicInstances_.size()), RT_MAX_TLAS_INSTANCES);

    resolvedParams.sceneCounts.x = expectedInstances;
    resolvedParams.sceneCounts.y = std::max(stats_.materialCount, 1u);
    resolvedParams.modeAndFlags.y = debugMode;

    if (!ctx_->SyncA_Begin(immediate, resolvedParams)) {
        lastError_ = ctx_->LastError();
        return nullptr;
    }

    bool ok = UpdateFoliageAndTlas(ctx_->CmdList(), resolvedParams);
    if (ok) {
        ok = RecordDebugView(ctx_->CmdList(), resolvedParams, debugMode, traceMask);
    }

    if (!ctx_->SyncA_End(immediate)) {
        lastError_ = ctx_->LastError();
        return nullptr;
    }
    return ok ? debugSharedOut_.d3d11Srv.Get() : nullptr;
}

D3D12_GPU_VIRTUAL_ADDRESS RtRayScene::TlasGpuVa() const {
    return tlasBuf_ ? tlasBuf_->GetGPUVirtualAddress() : 0;
}

D3D12_CPU_DESCRIPTOR_HANDLE RtRayScene::TlasSrvCpuHandle() const {
    return (ctx_ && tlasSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->CpuHandle(tlasSrvHeapIdx_)
                                                         : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

D3D12_GPU_DESCRIPTOR_HANDLE RtRayScene::TlasSrvGpuHandle() const {
    return (ctx_ && tlasSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->GpuHandle(tlasSrvHeapIdx_)
                                                         : D3D12_GPU_DESCRIPTOR_HANDLE{};
}

D3D12_GPU_VIRTUAL_ADDRESS RtRayScene::RayMaterialsGpuVa() const {
    return materialsBuf_ ? materialsBuf_->GetGPUVirtualAddress() : 0;
}

D3D12_CPU_DESCRIPTOR_HANDLE RtRayScene::RayMaterialsSrvCpuHandle() const {
    return (ctx_ && materialsSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->CpuHandle(materialsSrvHeapIdx_)
                                                              : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

D3D12_GPU_DESCRIPTOR_HANDLE RtRayScene::RayMaterialsSrvGpuHandle() const {
    return (ctx_ && materialsSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->GpuHandle(materialsSrvHeapIdx_)
                                                              : D3D12_GPU_DESCRIPTOR_HANDLE{};
}

D3D12_GPU_VIRTUAL_ADDRESS RtRayScene::RayInstancesGpuVa() const {
    return rayInstancesBuf_ ? rayInstancesBuf_->GetGPUVirtualAddress() : 0;
}

D3D12_CPU_DESCRIPTOR_HANDLE RtRayScene::RayInstancesSrvCpuHandle() const {
    return (ctx_ && instancesSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->CpuHandle(instancesSrvHeapIdx_)
                                                              : D3D12_CPU_DESCRIPTOR_HANDLE{};
}

D3D12_GPU_DESCRIPTOR_HANDLE RtRayScene::RayInstancesSrvGpuHandle() const {
    return (ctx_ && instancesSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->GpuHandle(instancesSrvHeapIdx_)
                                                              : D3D12_GPU_DESCRIPTOR_HANDLE{};
}

D3D12_GPU_VIRTUAL_ADDRESS RtRayScene::BlendMetasGpuVa() const {
    return blendMetasBuf_ ? blendMetasBuf_->GetGPUVirtualAddress() : 0;
}

D3D12_GPU_DESCRIPTOR_HANDLE RtRayScene::BlendMetasSrvGpuHandle() const {
    return (ctx_ && blendMetasSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->GpuHandle(blendMetasSrvHeapIdx_)
                                                               : D3D12_GPU_DESCRIPTOR_HANDLE{};
}

D3D12_GPU_VIRTUAL_ADDRESS RtRayScene::MaterialOverridesGpuVa() const {
    return overridesBuf_ ? overridesBuf_->GetGPUVirtualAddress() : 0;
}

D3D12_GPU_DESCRIPTOR_HANDLE RtRayScene::MaterialOverridesSrvGpuHandle() const {
    return (ctx_ && overridesSrvHeapIdx_ != RT_INVALID_INDEX) ? ctx_->GpuHandle(overridesSrvHeapIdx_)
                                                              : D3D12_GPU_DESCRIPTOR_HANDLE{};
}

} // namespace Filmmaker::RtLighting
