#pragma once
#ifndef AFX_RT_DLSS_RR_BACKEND_H
#define AFX_RT_DLSS_RR_BACKEND_H

// ============================================================================
// RtDlssRrBackend.h — Zero-Hard-Link Direct NVIDIA NGX DX12 Backend for
// NVIDIA DLSS Ray Reconstruction (DLSS-RR / NVSDK_NGX_Feature_RayReconstruction)
//
// Key Architecture Properties:
//   - Direct NGX on RtDxrContext's private ID3D12Device5 (ZERO Streamline /
//     ZERO DXGI or swapchain hooking — 100% safe inside DX11 cs2.exe).
//   - Pure dynamic LoadLibraryW + GetProcAddress of driver `_nvngx.dll`
//     (resolved via D3DKMTQueryAdapterInfo + registry fallbacks):
//     ZERO static `.lib` links and ZERO link-time vendor DLL imports.
//   - Exact hardware gating:
//       * Auto mode: NVIDIA RTX 30-series (Ampere) or newer (RTX 30/40/50+).
//       * Manual mode: NVIDIA RTX 20-series (Turing) or newer.
//       * Non-NVIDIA / non-RTX / missing DLL: clean unavailable status, 0 crashes.
//   - Native 1:1 DLAA Ray Reconstruction (RenderSize == OutputSize, zero CS2
//     projection jitter) plus Quality / Balanced / Performance / UltraPerformance.
//   - Full DX12 command-list hygiene: unconditional caller descriptor heap
//     restore + UAV barrier after EvaluateFeature.
//
// Header hygiene: 100% <windows.h> (no NOMINMAX) & /std:c++17 /W4 /WX safe.
// ============================================================================

#include "RtAiDenoiser.h"

#include <cstdint>
#include <memory>
#include <string>

namespace Filmmaker::RtLighting {

enum class RtDlssRrPreset : uint32_t {
    Default = 0u, // SDK default (RR2 / OTA-recommended Transformer model)
    PresetD = 4u, // Transformer model D
    PresetE = 5u, // Latest Transformer model E
    PresetF = 6u, // Transformer model F (RR2 default)
};

struct RtDlssRrOptimalSettings {
    bool     supported     = false;
    uint32_t optimalWidth  = 0u;
    uint32_t optimalHeight = 0u;
    uint32_t minWidth      = 0u;
    uint32_t minHeight     = 0u;
    uint32_t maxWidth      = 0u;
    uint32_t maxHeight     = 0u;
};

class RtDlssRrBackend final : public IRtAiDenoiserBackend {
public:
    RtDlssRrBackend();
    ~RtDlssRrBackend() override;

    RtDlssRrBackend(const RtDlssRrBackend&) = delete;
    RtDlssRrBackend& operator=(const RtDlssRrBackend&) = delete;

    // Convenience factory for RtAiDenoiser::RegisterBackend().
    static std::unique_ptr<IRtAiDenoiserBackend> Create();

    // Hardware gating helpers matching exact SourceMVM v19 policy:
    //   - Auto:   NVIDIA RTX 30 / 40 / 50+ (Ampere or newer)
    //   - Manual: NVIDIA RTX 20+ (Turing RTX or newer)
    static bool IsAutoEligible(const RtGpuDenoiserCaps& gpuCaps) noexcept;
    static bool IsManualEligible(const RtGpuDenoiserCaps& gpuCaps) noexcept;

    // IRtAiDenoiserBackend interface
    RtAiDenoiserBackendId Id() const noexcept override;
    const char*           Name() const noexcept override;
    bool                  OutputsCombinedHdr() const noexcept override;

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

    // Optional DLSS-RR controls & queries
    void           SetRenderPreset(RtDlssRrPreset preset);
    RtDlssRrPreset RenderPreset() const noexcept;

    bool QueryOptimalSettings(
        uint32_t outputWidth,
        uint32_t outputHeight,
        RtAiDenoiserQuality quality,
        RtDlssRrOptimalSettings& outSettings) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_DLSS_RR_BACKEND_H
