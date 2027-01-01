#pragma once
#ifndef AFX_RT_FSR_RR_BACKEND_H
#define AFX_RT_FSR_RR_BACKEND_H

// ============================================================================
// RtFsrRrBackend.h — Zero-Hard-Link DX12 AMD FSR Ray Regeneration ("Redstone" /
// FidelityFX SDK v2.4.0, FSR Ray Regeneration 1.2.1) Backend for SourceMVM
//
// Design invariants:
//   - ZERO link-time dependency on amd_fidelityfx_loader_dx12.lib.
//   - Pure runtime LoadLibraryW / GetProcAddress against AMD-signed
//     amd_fidelityfx_loader_dx12.dll + amd_fidelityfx_denoiser_dx12.dll.
//   - Exact hardware gating: AMD Radeon RX 9000 Series (RDNA 4+, VendorId 0x1002)
//     on Windows 11 (build >= 22000) with DX12 SM 6.6+ and live ffxQuery
//     capability verification.
//   - 0 crashes / 0 leaks on NVIDIA, Intel, AMD RX 6000/7000, Ryzen iGPUs,
//     WARP, Windows 10, or when FidelityFX DLLs are absent.
//   - Wires all decoupled FSR-RR 1.2.1 DX12 signals (DIRECT_DIFFUSE,
//     INDIRECT_DIFFUSE, DIRECT_SPECULAR, INDIRECT_SPECULAR,
//     DOMINANT_LIGHT_VISIBILITY) at 1:1 native resolution (zero camera jitter),
//     resets cleanly on camera cut / resize / map switch, and restores caller's
//     unified bindless ID3D12DescriptorHeap after every ffxDispatch.
//
// Header hygiene: 100% <windows.h> (no NOMINMAX) & /std:c++17 /W4 /WX safe.
// FidelityFX SDK headers are intentionally hidden behind PIMPL in the .cpp.
// ============================================================================

#include "RtAiDenoiser.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace Filmmaker::RtLighting {

// Optional dynamic key-value overrides mapped to FfxApiConfigureDenoiserKey.
// Leave fields < 0 to preserve AMD FSR Ray Regeneration's queried defaults.
struct RtFsrRrTuningConfig {
    float crossBilateralNormalStrength = -1.0f; // [0..1]
    float stabilityBias                = -1.0f; // [0..1]
    float maxRadiance                  = -1.0f; // [0..65504]
    float radianceClipStdK             = -1.0f; // [0..65504]
    float gaussianKernelRelaxation     = -1.0f; // [0..1]
    float disocclusionThreshold        = -1.0f; // [0.01..0.05]
};

class RtFsrRrBackend final : public IRtAiDenoiserBackend {
public:
    struct HardwareGateResult {
        bool        passed = false;
        std::string reason;
    };

    // Compiled FidelityFX SDK v2.4.0 (ffx_denoiser.h 1.2.1) ABI fingerprint
    // for standalone runtime/ABI verification tests without leaking SDK headers.
    struct CompiledAbiInfo {
        uint32_t denoiserVersionMajor       = 0u;
        uint32_t denoiserVersionMinor       = 0u;
        uint32_t denoiserVersionPatch       = 0u;
        uint32_t denoiserVersionPacked      = 0u;
        uint32_t effectIdDenoiser           = 0u;
        uint32_t createDescTypeDenoiser     = 0u;
        uint32_t dispatchDescTypeDenoiser   = 0u;
        uint32_t flagDispatchReset          = 0u;
        uint32_t flagNonEncodedAlbedo       = 0u;
        size_t   sizeofCreateContextDesc    = 0u;
        size_t   sizeofDispatchDesc         = 0u;
        size_t   sizeofDirectDiffuseDesc    = 0u;
        size_t   sizeofDirectSpecularDesc   = 0u;
        size_t   sizeofIndirectDiffuseDesc  = 0u;
        size_t   sizeofIndirectSpecularDesc = 0u;
        size_t   sizeofDominantLightDesc    = 0u;
        size_t   sizeofApiResource          = 0u;
        size_t   sizeofApiMatrix4x4         = 0u;
    };

    struct RuntimeLoaderProbeResult {
        bool        loaderFound            = false;
        bool        denoiserDllFound       = false;
        bool        signaturesValid        = false;
        bool        loaderLoaded           = false;
        bool        denoiserModuleLoaded   = false;
        bool        exportsResolved        = false;
        uint32_t    queryReturnCode        = 0u;
        uint64_t    supportedVersionCount  = 0u;
        uint32_t    createReturnCode       = 0u;
        std::string loaderPath;
        std::string denoiserPath;
        std::string providerVersion;
        std::string detail;
    };

    RtFsrRrBackend();
    ~RtFsrRrBackend() override;

    RtFsrRrBackend(const RtFsrRrBackend&) = delete;
    RtFsrRrBackend& operator=(const RtFsrRrBackend&) = delete;

    static std::unique_ptr<IRtAiDenoiserBackend> Create();

    // IRtAiDenoiserBackend implementation
    RtAiDenoiserBackendId Id() const noexcept override {
        return RtAiDenoiserBackendId::FsrRayRegeneration;
    }
    const char* Name() const noexcept override {
        return "AMD FSR Ray Regeneration";
    }
    bool OutputsCombinedHdr() const noexcept override {
        return false; // Decoupled multi-signal denoiser; RtAiDenoiser composites output
    }

    RtAiDenoiserBackendStatus Probe(
        ID3D12Device* device,
        const RtGpuDenoiserCaps& gpuCaps,
        const wchar_t* searchDir = nullptr) override;

    bool Initialize(
        ID3D12Device5* device,
        ID3D12CommandQueue* cmdQueue,
        const RtGpuDenoiserCaps& gpuCaps,
        const wchar_t* searchDir,
        std::string& outError) override;

    bool EnsureFeature(
        ID3D12GraphicsCommandList4* cmdList,
        uint32_t renderWidth,
        uint32_t renderHeight,
        uint32_t outputWidth,
        uint32_t outputHeight,
        RtAiDenoiserQuality quality,
        bool reversedDepth,
        uint32_t signalMask,
        std::string& outError) override;

    bool Evaluate(
        ID3D12GraphicsCommandList4* cmdList,
        const RtAiDenoiserInputs& inputs,
        std::string& outError) override;

    void ResetHistory() override;
    void Shutdown() override;
    void ReleaseFeature() override;

    RtAiDenoiserBackendStatus GetStatus() const override;

    // Optional FSR-RR tuning overrides (applied immediately if context active, else cached).
    void SetTuningConfig(const RtFsrRrTuningConfig& cfg);
    RtFsrRrTuningConfig TuningConfig() const;

    // Pure-logic hardware/OS/DLL gating & signal mapping helpers (for deterministic tests).
    static bool IsAmdRdna4OrNewer(
        uint32_t vendorId,
        uint32_t deviceId,
        const char* adapterName) noexcept;

    static HardwareGateResult EvaluateHardwareGate(
        const RtGpuDenoiserCaps& caps,
        bool loaderDllPresent,
        bool denoiserDllPresent,
        bool dllSignaturesValid = true);

    static uint32_t MapRtSignalMaskToFfx(uint32_t rtSignalMask) noexcept;

    static CompiledAbiInfo QueryCompiledAbiInfo() noexcept;

    // Live dynamic LoadLibrary -> ffxQuery -> safe FreeLibrary verification helper.
    // Safe on ANY GPU (RTX 5070, RX 6000/7000, Ryzen iGPU, Intel, WARP) and when DLLs are absent.
    static RuntimeLoaderProbeResult ProbeRuntimeLoader(
        ID3D12Device* device,
        const wchar_t* searchDir = nullptr,
        bool testCreateContextRejection = false);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_FSR_RR_BACKEND_H
