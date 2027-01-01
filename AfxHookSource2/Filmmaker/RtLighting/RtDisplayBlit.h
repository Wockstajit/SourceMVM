#pragma once
#ifndef AFX_RT_DISPLAY_BLIT_H
#define AFX_RT_DISPLAY_BLIT_H

// ============================================================================
// RtDisplayBlit — D3D11 MSAA & FSR-Safe Fullscreen Display Blit for Sync B.
//
// Invariants enforced (#41, #46):
//   - NEVER calls ID3D11DeviceContext::CopyResource into CS2's g_TonemapTarget
//     (which fails silently or mismatches whenever MSAA is 2x/4x/8x or FSR
//     render scale < 100%).
//   - Draws a fullscreen triangle (Draw(3, 0)) directly into CS2's currently
//     bound RTV0, preserving MSAA SampleDesc, bound viewport, and scissor rect.
//   - Inspects RTV0's exact DXGI_FORMAT:
//       * *_SRGB RTVs receive linear [0, 1] directly (zero double-gamma).
//       * *_UNORM RTVs receive exact piecewise sRGB + hashed half-step
//         dithering to prevent 8-bit sky banding.
//   - When srcDims == viewportDims (100% scale): exact integer Load with
//     optional impulse-gated perceptual 5-tap FidelityFX CAS (zero bilinear
//     softening, zero firefly amplification, <8.5% edge overshoot).
//   - When srcDims < viewportDims (FSR < 100%): bilinear + perceptual 5-tap
//     AMD CAS/RCAS contrast-adaptive sharpening.
//   - InjectEeveeGi(): demand-allocated private D3D11 pass for Raster + GI
//     ("Eevee") Path A that adds demodulated RTGI onto CS2's Stage D HDR scene
//     buffer (respecting D_COLORBUFFER_TONEMAPSPACE & smoke transmittance)
//     before CS2's native post_process.vfx_ps executes.
//   - Wraps all D3D11 object creation in RenderPrivateTextureScope and compiles
//     SM 5.0 shaders via Environment::CompileEnvironmentShader (CS2 -tools safe).
//   - Saves and restores every touched D3D11 pipeline state slot.
// ============================================================================

#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace Filmmaker::RtLighting {

class RtDisplayBlit {
public:
    RtDisplayBlit() = default;
    ~RtDisplayBlit();

    RtDisplayBlit(const RtDisplayBlit&) = delete;
    RtDisplayBlit& operator=(const RtDisplayBlit&) = delete;

    bool Initialize(ID3D11Device* device);
    void Shutdown();

    bool IsReady() const { return initialized_; }
    const std::string& LastError() const { return lastError_; }

    // Safely opens the DX12 shared NT-handle R10G10B10A2_UNORM post-tonemap output
    // on CS2's D3D11 device inside RenderPrivateTextureScope.
    static bool OpenSharedTonemapOutput(
        ID3D11Device* device,
        HANDLE ntHandle,
        Microsoft::WRL::ComPtr<ID3D11Texture2D>& outTex,
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outSrv,
        std::string* outError = nullptr);

    // Returns true if a DXGI_FORMAT performs automatic hardware linear->sRGB on RTV write.
    static bool IsSrgbFormat(DXGI_FORMAT fmt) noexcept;

    // Blits linear [0, 1] R10G10B10A2_UNORM postOutputSrv into CS2's currently bound RTV0.
    // Preserves bound RTV, viewport, scissor rect, and restores all modified D3D11 state.
    bool BlitToBoundTarget(
        ID3D11DeviceContext* ctx,
        ID3D11ShaderResourceView* postOutputSrv,
        uint32_t srcWidth,
        uint32_t srcHeight,
        uint32_t frameIndex,
        float rcasSharpness = 0.20f);

    // Raster + GI ("Eevee") Path A native-post injection (#330):
    // Adds demodulated RTGI bounce (eeveeGiSrv, attenuated by optional smokeAbsSrv)
    // onto CS2's Stage D HDR buffer (stageDHdrTex / stageDHdrSrv), handling
    // D_COLORBUFFER_TONEMAPSPACE compression round-trip cleanly.
    // Demand-allocates a private output texture+RTV+SRV matching stageDHdrTex;
    // saves & restores ALL D3D11 pipeline state including RTVs/DSV/viewports.
    // Returns nullptr on failure so callers safely fall back to stageDHdrSrv.
    ID3D11ShaderResourceView* InjectEeveeGi(
        ID3D11Device* device,
        ID3D11DeviceContext* ctx,
        ID3D11Texture2D* stageDHdrTex,
        ID3D11ShaderResourceView* stageDHdrSrv,
        ID3D11ShaderResourceView* eeveeGiSrv,
        ID3D11ShaderResourceView* smokeAbsSrv,
        bool compressedHdr,
        float giScale = 1.0f);

private:
    bool initialized_ = false;
    std::string lastError_;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> eeveeInjectPs_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> eeveeCb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linearClampSampler_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> pointClampSampler_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> opaqueBlend_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthDisabled_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> noCullSolid_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> noCullScissor_;

    // Demand-allocated private target for InjectEeveeGi (0 MiB when Eevee inactive).
    Microsoft::WRL::ComPtr<ID3D11Texture2D> eeveeOutTex_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> eeveeOutRtv_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> eeveeOutSrv_;
    uint32_t eeveeOutW_ = 0u;
    uint32_t eeveeOutH_ = 0u;
    DXGI_FORMAT eeveeOutFmt_ = DXGI_FORMAT_UNKNOWN;
};

} // namespace Filmmaker::RtLighting

#endif // AFX_RT_DISPLAY_BLIT_H
