#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RtDisplayBlit.h"

#include "../Environment/EnvironmentShaderCompiler.h"
#include "../Render/RenderPrivateTextureScope.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Filmmaker::RtLighting {
namespace {

struct DisplayBlitCbGpu {
    float srcDims[2];      // x = srcW, y = srcH
    float dstDims[2];      // x = vpW, y = vpH
    float vpOrigin[2];     // x = vp.TopLeftX, y = vp.TopLeftY
    float rcasSharpness;   // [0..1] Perceptual CAS/RCAS strength (native 1:1 & FSR < 100%)
    uint32_t flags;        // bit0=targetIsSrgb, bit1=enableRcas, bit2=exactOneToOne
    uint32_t frameIndex;   // dither seed
    uint32_t pad[3];
};
static_assert(sizeof(DisplayBlitCbGpu) == 48u, "DisplayBlitCbGpu must be 16-byte aligned");

struct EeveeInjectCbGpu {
    float dims[2];         // x = width, y = height
    float giScale;         // indirect GI bounce scale
    uint32_t flags;        // bit0 = compressedHdr, bit1 = hasSmoke
};
static_assert(sizeof(EeveeInjectCbGpu) == 16u, "EeveeInjectCbGpu must be 16-byte aligned");

constexpr uint32_t kBlitFlagTargetIsSrgb  = 1u << 0;
constexpr uint32_t kBlitFlagEnableRcas    = 1u << 1;
constexpr uint32_t kBlitFlagExactOneToOne = 1u << 2;

constexpr uint32_t kEeveeFlagCompressedHdr = 1u << 0;
constexpr uint32_t kEeveeFlagHasSmoke      = 1u << 1;

void RestorePsCb0Safe(
    ID3D11DeviceContext* ctx,
    ID3D11DeviceContext1* ctx1,
    ID3D11Buffer* buf,
    UINT firstConst,
    UINT numConsts)
{
    ID3D11Buffer* arr[1] = {buf};
    // D3D11.1 PSSetConstantBuffers1 rejects non-16-constant counts (Error 3146020) and drops
    // the entire CB bind on CS2's non-256B-multiple CBs (#426 #2). Use classic PSSetConstantBuffers
    // whenever firstConst == 0 or buf == nullptr, and 16-const aligned PSSetConstantBuffers1
    // strictly for non-zero ring-buffer offsets.
    if (ctx1 && buf && firstConst > 0u && (firstConst & 15u) == 0u && numConsts > 0u) {
        UINT alignedNum = (numConsts + 15u) & ~15u;
        if (alignedNum > 4096u) alignedNum = 4096u;
        ctx1->PSSetConstantBuffers1(0u, 1u, arr, &firstConst, &alignedNum);
    } else {
        ctx->PSSetConstantBuffers(0u, 1u, arr);
    }
}

const char kDisplayBlitShaderSource[] = R"HLSL(
cbuffer DisplayBlitCB : register(b0) {
    float2 g_srcDims;
    float2 g_dstDims;
    float2 g_vpOrigin;
    float  g_rcasSharpness;
    uint   g_flags;
    uint   g_frameIndex;
    uint3  g_pad;
};

Texture2D<float4> g_srcTex    : register(t0);
SamplerState      g_linClamp  : register(s0);
SamplerState      g_ptClamp   : register(s1);

struct VsOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

// Fullscreen triangle (Draw(3, 0)): zero VB/IB required, works cleanly with any MSAA RTV.
VsOut DisplayBlitVS(uint vid : SV_VertexID) {
    VsOut o;
    float2 p = float2((vid == 1u) ? 3.0 : -1.0, (vid == 2u) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

float3 LinearToSrgbExact(float3 c) {
    c = saturate(c);
    float3 lo = 12.92 * c;
    float3 hi = 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055;
    return float3(
        c.x <= 0.0031308 ? lo.x : hi.x,
        c.y <= 0.0031308 ? lo.y : hi.y,
        c.z <= 0.0031308 ? lo.z : hi.z);
}

uint DitherHash(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

// Half-step dither for banding-free 8-bit UNORM output. Every pixel is hashed on its own:
// gradient-noise dithers line up as diagonal hatching on dark walls when the camera is still.
float UnormDither(uint2 px, uint frameIdx) {
    uint h = DitherHash(px.x + DitherHash(px.y + DitherHash(frameIdx)));
    return (float(h >> 8u) * (1.0 / 16777216.0) - 0.5) * (1.0 / 255.0);
}

// Impulse-gated, silhouette-damped perceptual (sqrt-domain) 5-tap AMD FidelityFX CAS.
//   - Operates in sqrt(linear) perceptual space so shadowed brick mortar, rusted
//     metal, and dark cloth get balanced local contrast without highlight haloing.
//   - Suppresses isolated 1px firefly/noise spikes via 4-neighbor envelope gate so
//     CAS NEVER amplifies residual Monte-Carlo noise.
//   - Damps sharpening on high-contrast silhouette/specular edges (dark puddle debris,
//     grass blades against sky, un-antialiased window mullions, #391) so 1px bright
//     white ringing halos NEVER form while fine texture micro-contrast stays crisp.
float3 ApplyPerceptualCas(float3 eLin, float3 nLin, float3 sLin, float3 wLin, float3 rLin) {
    float3 e = sqrt(saturate(eLin));
    float3 n = sqrt(saturate(nLin));
    float3 s = sqrt(saturate(sLin));
    float3 w = sqrt(saturate(wLin));
    float3 r = sqrt(saturate(rLin));

    float3 nMin = min(min(n, s), min(w, r));
    float3 nMax = max(max(n, s), max(w, r));
    float3 mn = min(e, nMin);
    float3 mx = max(e, nMax);

    float3 outHi = max(e - nMax, 0.0);
    float3 outLo = max(nMin - e, 0.0);
    float outlier = max(max(outHi.r, max(outHi.g, outHi.b)),
                        max(outLo.r, max(outLo.g, outLo.b)));
    float impulseGate = 1.0 - smoothstep(0.020, 0.055, outlier);

    float3 delta = mx - mn;
    float localContrast = max(delta.r, max(delta.g, delta.b));
    float contrastDamp = 1.0 - smoothstep(0.20, 0.42, localContrast);

    float3 amp = sqrt(saturate(min(mn, 1.0 - mx) / max(mx, 1e-4)));
    float peak = -lerp(0.0, 0.125, saturate(g_rcasSharpness)) * impulseGate * contrastDamp;
    float3 wLobe = amp * peak;
    float wScalar = (wLobe.r + wLobe.g + wLobe.b) * (1.0 / 3.0);

    float3 sharp = (e + wScalar * (n + s + w + r)) / max(1.0 + 4.0 * wScalar, 1e-4);
    float3 maxOver = delta * (0.025 * contrastDamp);
    sharp = clamp(sharp, max(mn - maxOver, 0.0), min(mx + maxOver, 1.0));
    return saturate(sharp * sharp);
}

// Native 1:1 exact integer Load CAS (zero bilinear softening).
float3 SampleCas1To1(int2 px) {
    int2 maxPx = max(int2(g_srcDims) - 1, int2(0, 0));
    int2 c = clamp(px, int2(0, 0), maxPx);
    int2 cn = int2(c.x, max(c.y - 1, 0));
    int2 cs = int2(c.x, min(c.y + 1, maxPx.y));
    int2 cw = int2(max(c.x - 1, 0), c.y);
    int2 cr = int2(min(c.x + 1, maxPx.x), c.y);
    return ApplyPerceptualCas(
        g_srcTex.Load(int3(c, 0)).rgb,
        g_srcTex.Load(int3(cn, 0)).rgb,
        g_srcTex.Load(int3(cs, 0)).rgb,
        g_srcTex.Load(int3(cw, 0)).rgb,
        g_srcTex.Load(int3(cr, 0)).rgb);
}

// Upscaling (<100% FSR) perceptual 5-tap RCAS.
float3 SampleRcasUpscale(float2 uv) {
    float2 invSrc = 1.0 / max(g_srcDims, float2(1.0, 1.0));
    return ApplyPerceptualCas(
        g_srcTex.SampleLevel(g_linClamp, uv, 0.0).rgb,
        g_srcTex.SampleLevel(g_linClamp, uv + float2( 0.0, -invSrc.y), 0.0).rgb,
        g_srcTex.SampleLevel(g_linClamp, uv + float2( 0.0,  invSrc.y), 0.0).rgb,
        g_srcTex.SampleLevel(g_linClamp, uv + float2(-invSrc.x,  0.0), 0.0).rgb,
        g_srcTex.SampleLevel(g_linClamp, uv + float2( invSrc.x,  0.0), 0.0).rgb);
}

float4 DisplayBlitPS(VsOut i) : SV_Target0 {
    float2 dstPx = i.pos.xy - g_vpOrigin;
    float2 uv = saturate(dstPx / max(g_dstDims, float2(1.0, 1.0)));

    float3 linearCol;
    if ((g_flags & 4u) != 0u) {
        if ((g_flags & 2u) != 0u && g_rcasSharpness > 1e-3) {
            // Native 1:1 perceptual CAS using exact integer Load (zero bilinear blur)
            linearCol = SampleCas1To1(int2(dstPx));
        } else {
            // Pure 1:1 exact point fetch when sharpness == 0 (e.g. Offline Cycles)
            int2 srcPx = clamp(int2(dstPx), int2(0, 0), max(int2(g_srcDims) - 1, int2(0, 0)));
            linearCol = g_srcTex.Load(int3(srcPx, 0)).rgb;
        }
    } else if ((g_flags & 2u) != 0u && g_rcasSharpness > 1e-3) {
        // FSR < 100% upscaling: bilinear + perceptual CAS/RCAS sharpening
        linearCol = SampleRcasUpscale(uv);
    } else {
        linearCol = g_srcTex.SampleLevel(g_linClamp, uv, 0.0).rgb;
    }

    linearCol = saturate(linearCol);

    if ((g_flags & 1u) != 0u) {
        // *_SRGB RTV: hardware converts linear -> sRGB automatically on write (zero double-gamma).
        return float4(linearCol, 1.0);
    }

    // *_UNORM RTV: exact IEC 61966-2-1 sRGB + hashed half-step dither.
    float3 srgb = LinearToSrgbExact(linearCol);
    srgb = saturate(srgb + UnormDither(uint2(dstPx), g_frameIndex).xxx);
    return float4(srgb, 1.0);
}
)HLSL";

const char kEeveeInjectShaderSource[] = R"HLSL(
cbuffer EeveeInjectCB : register(b0) {
    float2 g_eeveeDims;
    float  g_giScale;
    uint   g_eeveeFlags;
};

Texture2D<float4> g_stageDHdr : register(t0);
Texture2D<float4> g_eeveeGi   : register(t1);
Texture2D<float4> g_smokeAbs  : register(t2);
SamplerState      g_linClamp  : register(s0);

struct VsOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

float3 UncompressNativeHdr(float3 c, bool comp) {
    if (!comp) return max(c, 0.0);
    float p = max(max(c.r, c.g), c.b);
    return max(c, 0.0) * rcp(max(1.0 - p, 1e-4));
}

float3 CompressNativeHdr(float3 c, bool comp) {
    c = max(c, 0.0);
    if (!comp) return c;
    float p = max(max(c.r, c.g), c.b);
    return c * rcp(1.0 + p);
}

float4 EeveeInjectGiPS(VsOut i) : SV_Target0 {
    int2 maxPx = max(int2(g_eeveeDims) - 1, int2(0, 0));
    int2 px = clamp(int2(i.pos.xy), int2(0, 0), maxPx);
    float2 uv = (float2(px) + 0.5) / max(g_eeveeDims, float2(1.0, 1.0));
    bool comp = (g_eeveeFlags & 1u) != 0u;
    bool hasSmoke = (g_eeveeFlags & 2u) != 0u;

    float4 base4 = g_stageDHdr.Load(int3(px, 0));
    float3 base = UncompressNativeHdr(base4.rgb, comp);
    float3 gi = g_eeveeGi.Load(int3(px, 0)).rgb;
    gi = float3(
        isfinite(gi.x) ? max(gi.x, 0.0) : 0.0,
        isfinite(gi.y) ? max(gi.y, 0.0) : 0.0,
        isfinite(gi.z) ? max(gi.z, 0.0) : 0.0) * max(g_giScale, 0.0);
    float tSmk = hasSmoke
        ? exp(-max(g_smokeAbs.SampleLevel(g_linClamp, uv, 0.0).r, 0.0))
        : 1.0;
    float3 outLin = max(base + gi * tSmk, 0.0);
    return float4(CompressNativeHdr(outLin, comp), base4.a);
}
)HLSL";

} // namespace

RtDisplayBlit::~RtDisplayBlit() {
    Shutdown();
}

bool RtDisplayBlit::IsSrgbFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
        return true;
    default:
        return false;
    }
}

bool RtDisplayBlit::Initialize(ID3D11Device* device) {
    Shutdown();
    if (!device) {
        lastError_ = "RtDisplayBlit::Initialize received null ID3D11Device";
        return false;
    }

    // Guard all private D3D11 shader/state/buffer creation from engine render-target hooks.
    RenderPrivateTextureScope privateScope;

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob, eeveePsBlob, errBlob;
    const UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;

    HRESULT hr = Environment::CompileEnvironmentShader(
        kDisplayBlitShaderSource, sizeof(kDisplayBlitShaderSource) - 1u,
        "RtDisplayBlit.hlsl", nullptr, "DisplayBlitVS", "vs_5_0",
        compileFlags, &vsBlob, &errBlob);
    if (FAILED(hr) || !vsBlob) {
        lastError_ = "Failed to compile DisplayBlitVS";
        if (errBlob && errBlob->GetBufferPointer()) {
            lastError_ += ": ";
            lastError_.append(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        }
        return false;
    }

    errBlob.Reset();
    hr = Environment::CompileEnvironmentShader(
        kDisplayBlitShaderSource, sizeof(kDisplayBlitShaderSource) - 1u,
        "RtDisplayBlit.hlsl", nullptr, "DisplayBlitPS", "ps_5_0",
        compileFlags, &psBlob, &errBlob);
    if (FAILED(hr) || !psBlob) {
        lastError_ = "Failed to compile DisplayBlitPS";
        if (errBlob && errBlob->GetBufferPointer()) {
            lastError_ += ": ";
            lastError_.append(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        }
        return false;
    }

    errBlob.Reset();
    hr = Environment::CompileEnvironmentShader(
        kEeveeInjectShaderSource, sizeof(kEeveeInjectShaderSource) - 1u,
        "RtEeveeInjectGi.hlsl", nullptr, "EeveeInjectGiPS", "ps_5_0",
        compileFlags, &eeveePsBlob, &errBlob);
    if (FAILED(hr) || !eeveePsBlob) {
        lastError_ = "Failed to compile EeveeInjectGiPS";
        if (errBlob && errBlob->GetBufferPointer()) {
            lastError_ += ": ";
            lastError_.append(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        }
        return false;
    }

    if (FAILED(device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_)) ||
        FAILED(device->CreatePixelShader(eeveePsBlob->GetBufferPointer(), eeveePsBlob->GetBufferSize(), nullptr, &eeveeInjectPs_))) {
        lastError_ = "Failed to create D3D11 DisplayBlit shaders";
        Shutdown();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(DisplayBlitCbGpu);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateBuffer(&cbDesc, nullptr, &cb_))) {
        lastError_ = "Failed to create DisplayBlit constant buffer";
        Shutdown();
        return false;
    }

    cbDesc.ByteWidth = sizeof(EeveeInjectCbGpu);
    if (FAILED(device->CreateBuffer(&cbDesc, nullptr, &eeveeCb_))) {
        lastError_ = "Failed to create EeveeInject constant buffer";
        Shutdown();
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sampDesc, &linearClampSampler_))) {
        lastError_ = "Failed to create linear clamp sampler";
        Shutdown();
        return false;
    }

    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(device->CreateSamplerState(&sampDesc, &pointClampSampler_))) {
        lastError_ = "Failed to create point clamp sampler";
        Shutdown();
        return false;
    }

    D3D11_BLEND_DESC blendDesc{};
    blendDesc.RenderTarget[0].BlendEnable = FALSE;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&blendDesc, &opaqueBlend_))) {
        lastError_ = "Failed to create opaque blend state";
        Shutdown();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsDesc{};
    dsDesc.DepthEnable = FALSE;
    dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dsDesc.StencilEnable = FALSE;
    if (FAILED(device->CreateDepthStencilState(&dsDesc, &depthDisabled_))) {
        lastError_ = "Failed to create depth-disabled state";
        Shutdown();
        return false;
    }

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.DepthClipEnable = FALSE;
    rsDesc.ScissorEnable = FALSE;
    if (FAILED(device->CreateRasterizerState(&rsDesc, &noCullSolid_))) {
        lastError_ = "Failed to create no-cull rasterizer state";
        Shutdown();
        return false;
    }

    rsDesc.ScissorEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&rsDesc, &noCullScissor_))) {
        lastError_ = "Failed to create no-cull scissor rasterizer state";
        Shutdown();
        return false;
    }

    lastError_.clear();
    initialized_ = true;
    return true;
}

void RtDisplayBlit::Shutdown() {
    eeveeOutSrv_.Reset();
    eeveeOutRtv_.Reset();
    eeveeOutTex_.Reset();
    eeveeOutW_ = 0u;
    eeveeOutH_ = 0u;
    eeveeOutFmt_ = DXGI_FORMAT_UNKNOWN;
    noCullScissor_.Reset();
    noCullSolid_.Reset();
    depthDisabled_.Reset();
    opaqueBlend_.Reset();
    pointClampSampler_.Reset();
    linearClampSampler_.Reset();
    eeveeCb_.Reset();
    cb_.Reset();
    eeveeInjectPs_.Reset();
    ps_.Reset();
    vs_.Reset();
    initialized_ = false;
}

bool RtDisplayBlit::OpenSharedTonemapOutput(
    ID3D11Device* device,
    HANDLE ntHandle,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>& outTex,
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outSrv,
    std::string* outError)
{
    outTex.Reset();
    outSrv.Reset();
    if (!device || !ntHandle) {
        if (outError) *outError = "OpenSharedTonemapOutput received null device or NT handle";
        return false;
    }

    RenderPrivateTextureScope privateScope;

    Microsoft::WRL::ComPtr<ID3D11Device1> dev1;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dev1))) || !dev1) {
        if (outError) *outError = "ID3D11Device1 not supported for OpenSharedResource1";
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    if (FAILED(dev1->OpenSharedResource1(ntHandle, IID_PPV_ARGS(&tex))) || !tex) {
        if (outError) *outError = "OpenSharedResource1 failed for postOutputShared";
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if (td.SampleDesc.Count != 1u ||
        (td.Format != DXGI_FORMAT_R10G10B10A2_UNORM &&
         td.Format != DXGI_FORMAT_R16G16B16A16_FLOAT &&
         td.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) {
        if (outError) *outError = "Shared tonemap output has unsupported format or MSAA count";
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = td.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1u;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(device->CreateShaderResourceView(tex.Get(), &srvDesc, &srv)) || !srv) {
        if (outError) *outError = "Failed creating SRV for shared tonemap output";
        return false;
    }

    outTex = std::move(tex);
    outSrv = std::move(srv);
    return true;
}

bool RtDisplayBlit::BlitToBoundTarget(
    ID3D11DeviceContext* ctx,
    ID3D11ShaderResourceView* postOutputSrv,
    uint32_t srcWidth,
    uint32_t srcHeight,
    uint32_t frameIndex,
    float rcasSharpness)
{
    if (!initialized_ || !ctx || !postOutputSrv || srcWidth == 0u || srcHeight == 0u) {
        return false;
    }

    // Inspect CS2's currently bound RTV0 & Viewport0 WITHOUT altering OM targets or viewports.
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> boundRtv0;
    ctx->OMGetRenderTargets(1u, &boundRtv0, nullptr);
    if (!boundRtv0) {
        return false;
    }

    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
    boundRtv0->GetDesc(&rtvDesc);
    DXGI_FORMAT targetFmt = rtvDesc.Format;
    uint32_t fallbackW = srcWidth;
    uint32_t fallbackH = srcHeight;

    Microsoft::WRL::ComPtr<ID3D11Resource> rtvRes;
    boundRtv0->GetResource(&rtvRes);
    if (rtvRes) {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> rtvTex;
        if (SUCCEEDED(rtvRes.As(&rtvTex)) && rtvTex) {
            D3D11_TEXTURE2D_DESC td{};
            rtvTex->GetDesc(&td);
            fallbackW = td.Width;
            fallbackH = td.Height;
            if (targetFmt == DXGI_FORMAT_UNKNOWN) {
                targetFmt = td.Format;
            }
        }
    }

    UINT vpCount = 1u;
    D3D11_VIEWPORT vp{};
    ctx->RSGetViewports(&vpCount, &vp);
    const float vpW = (vpCount > 0u && vp.Width > 0.5f) ? vp.Width : float(fallbackW);
    const float vpH = (vpCount > 0u && vp.Height > 0.5f) ? vp.Height : float(fallbackH);
    const float vpX = (vpCount > 0u) ? vp.TopLeftX : 0.0f;
    const float vpY = (vpCount > 0u) ? vp.TopLeftY : 0.0f;

    const uint32_t dstW = (std::max)(1u, uint32_t(std::lround(vpW)));
    const uint32_t dstH = (std::max)(1u, uint32_t(std::lround(vpH)));
    const bool exactOneToOne = (srcWidth == dstW && srcHeight == dstH);
    const bool isUpscaling = (srcWidth < dstW || srcHeight < dstH);
    const bool enableSharp = (rcasSharpness > 1e-3f) && (exactOneToOne || isUpscaling);

    uint32_t flags = 0u;
    if (IsSrgbFormat(targetFmt)) flags |= kBlitFlagTargetIsSrgb;
    if (enableSharp)             flags |= kBlitFlagEnableRcas;
    if (exactOneToOne)           flags |= kBlitFlagExactOneToOne;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(cb_.Get(), 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
        return false;
    }
    DisplayBlitCbGpu cbData{};
    cbData.srcDims[0] = float(srcWidth);
    cbData.srcDims[1] = float(srcHeight);
    cbData.dstDims[0] = vpW;
    cbData.dstDims[1] = vpH;
    cbData.vpOrigin[0] = vpX;
    cbData.vpOrigin[1] = vpY;
    cbData.rcasSharpness = std::clamp(rcasSharpness, 0.0f, 1.0f);
    cbData.flags = flags;
    cbData.frameIndex = frameIndex;
    std::memcpy(mapped.pData, &cbData, sizeof(cbData));
    ctx->Unmap(cb_.Get(), 0u);

    // Save EVERY D3D11 pipeline state slot we touch (preserve CS2's exact state, including D3D11.1 CB1 ring offsets!).
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ctx1;
    ctx->QueryInterface(IID_PPV_ARGS(&ctx1));

    Microsoft::WRL::ComPtr<ID3D11VertexShader> prevVs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> prevPs;
    Microsoft::WRL::ComPtr<ID3D11GeometryShader> prevGs;
    Microsoft::WRL::ComPtr<ID3D11HullShader> prevHs;
    Microsoft::WRL::ComPtr<ID3D11DomainShader> prevDs;
    Microsoft::WRL::ComPtr<ID3D11Buffer> prevPsCb;
    UINT prevPsCbFirst = 0u;
    UINT prevPsCbNum = 0u;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prevPsSrv;
    ID3D11SamplerState* prevPsSamplers[2] = {nullptr, nullptr};
    Microsoft::WRL::ComPtr<ID3D11BlendState> prevBlend;
    FLOAT prevBlendFactor[4]{};
    UINT prevSampleMask = 0xFFFFFFFFu;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> prevDsState;
    UINT prevStencilRef = 0u;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> prevRs;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> prevLayout;
    D3D11_PRIMITIVE_TOPOLOGY prevTopology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

    ctx->VSGetShader(&prevVs, nullptr, nullptr);
    ctx->PSGetShader(&prevPs, nullptr, nullptr);
    ctx->GSGetShader(&prevGs, nullptr, nullptr);
    ctx->HSGetShader(&prevHs, nullptr, nullptr);
    ctx->DSGetShader(&prevDs, nullptr, nullptr);
    if (ctx1) {
        ctx1->PSGetConstantBuffers1(0u, 1u, &prevPsCb, &prevPsCbFirst, &prevPsCbNum);
    } else {
        ctx->PSGetConstantBuffers(0u, 1u, &prevPsCb);
    }
    ctx->PSGetShaderResources(0u, 1u, &prevPsSrv);
    ctx->PSGetSamplers(0u, 2u, prevPsSamplers);
    ctx->OMGetBlendState(&prevBlend, prevBlendFactor, &prevSampleMask);
    ctx->OMGetDepthStencilState(&prevDsState, &prevStencilRef);
    ctx->RSGetState(&prevRs);
    ctx->IAGetInputLayout(&prevLayout);
    ctx->IAGetPrimitiveTopology(&prevTopology);

    // Bind DisplayBlit fullscreen triangle pipeline and draw into bound RTV0 (1x/2x/4x/8x MSAA safe).
    ID3D11Buffer* psCbs[1] = {cb_.Get()};
    ID3D11ShaderResourceView* psSrvs[1] = {postOutputSrv};
    ID3D11SamplerState* psSamplers[2] = {linearClampSampler_.Get(), pointClampSampler_.Get()};
    const FLOAT zeroBlend[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    ctx->VSSetShader(vs_.Get(), nullptr, 0u);
    ctx->PSSetShader(ps_.Get(), nullptr, 0u);
    ctx->GSSetShader(nullptr, nullptr, 0u);
    ctx->HSSetShader(nullptr, nullptr, 0u);
    ctx->DSSetShader(nullptr, nullptr, 0u);
    ctx->PSSetConstantBuffers(0u, 1u, psCbs);
    ctx->PSSetShaderResources(0u, 1u, psSrvs);
    ctx->PSSetSamplers(0u, 2u, psSamplers);
    bool useScissor = false;
    if (prevRs) {
        D3D11_RASTERIZER_DESC prevRsDesc{};
        prevRs->GetDesc(&prevRsDesc);
        useScissor = (prevRsDesc.ScissorEnable != FALSE);
    }

    ctx->OMSetBlendState(opaqueBlend_.Get(), zeroBlend, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(depthDisabled_.Get(), 0u);
    ctx->RSSetState(useScissor ? noCullScissor_.Get() : noCullSolid_.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->Draw(3u, 0u);

    // Restore every saved D3D11 state slot cleanly (preserving D3D11.1 CB1 ring offsets safely).
    ID3D11ShaderResourceView* restoreSrv[1] = {prevPsSrv.Get()};
    ctx->PSSetShaderResources(0u, 1u, restoreSrv);
    RestorePsCb0Safe(ctx, ctx1.Get(), prevPsCb.Get(), prevPsCbFirst, prevPsCbNum);
    ctx->PSSetSamplers(0u, 2u, prevPsSamplers);
    if (prevPsSamplers[0]) prevPsSamplers[0]->Release();
    if (prevPsSamplers[1]) prevPsSamplers[1]->Release();

    ctx->VSSetShader(prevVs.Get(), nullptr, 0u);
    ctx->PSSetShader(prevPs.Get(), nullptr, 0u);
    ctx->GSSetShader(prevGs.Get(), nullptr, 0u);
    ctx->HSSetShader(prevHs.Get(), nullptr, 0u);
    ctx->DSSetShader(prevDs.Get(), nullptr, 0u);
    ctx->OMSetBlendState(prevBlend.Get(), prevBlendFactor, prevSampleMask);
    ctx->OMSetDepthStencilState(prevDsState.Get(), prevStencilRef);
    ctx->RSSetState(prevRs.Get());
    ctx->IASetInputLayout(prevLayout.Get());
    ctx->IASetPrimitiveTopology(prevTopology);

    return true;
}

ID3D11ShaderResourceView* RtDisplayBlit::InjectEeveeGi(
    ID3D11Device* device,
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* stageDHdrTex,
    ID3D11ShaderResourceView* stageDHdrSrv,
    ID3D11ShaderResourceView* eeveeGiSrv,
    ID3D11ShaderResourceView* smokeAbsSrv,
    bool compressedHdr,
    float giScale)
{
    if (!initialized_ || !device || !ctx || !stageDHdrTex || !stageDHdrSrv || !eeveeGiSrv || !eeveeInjectPs_ || !eeveeCb_) {
        return nullptr;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    stageDHdrTex->GetDesc(&srcDesc);
    if (srcDesc.Width == 0u || srcDesc.Height == 0u || srcDesc.SampleDesc.Count != 1u) {
        return nullptr;
    }

    DXGI_FORMAT outFmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (srcDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
        srcDesc.Format == DXGI_FORMAT_R11G11B10_FLOAT ||
        srcDesc.Format == DXGI_FORMAT_R16G16B16A16_UNORM ||
        srcDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
        outFmt = srcDesc.Format;
    }

    if (!eeveeOutTex_ || eeveeOutW_ != srcDesc.Width || eeveeOutH_ != srcDesc.Height || eeveeOutFmt_ != outFmt) {
        RenderPrivateTextureScope privateScope;
        eeveeOutSrv_.Reset();
        eeveeOutRtv_.Reset();
        eeveeOutTex_.Reset();

        D3D11_TEXTURE2D_DESC td{};
        td.Width = srcDesc.Width;
        td.Height = srcDesc.Height;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = outFmt;
        td.SampleDesc.Count = 1u;
        td.SampleDesc.Quality = 0u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        Microsoft::WRL::ComPtr<ID3D11Texture2D> newTex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> newRtv;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> newSrv;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &newTex)) || !newTex ||
            FAILED(device->CreateRenderTargetView(newTex.Get(), nullptr, &newRtv)) || !newRtv ||
            FAILED(device->CreateShaderResourceView(newTex.Get(), nullptr, &newSrv)) || !newSrv) {
            eeveeOutW_ = 0u;
            eeveeOutH_ = 0u;
            eeveeOutFmt_ = DXGI_FORMAT_UNKNOWN;
            return nullptr;
        }
        eeveeOutTex_ = std::move(newTex);
        eeveeOutRtv_ = std::move(newRtv);
        eeveeOutSrv_ = std::move(newSrv);
        eeveeOutW_ = srcDesc.Width;
        eeveeOutH_ = srcDesc.Height;
        eeveeOutFmt_ = outFmt;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(eeveeCb_.Get(), 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
        return nullptr;
    }
    EeveeInjectCbGpu cbData{};
    cbData.dims[0] = float(srcDesc.Width);
    cbData.dims[1] = float(srcDesc.Height);
    cbData.giScale = std::isfinite(giScale) ? (std::max)(giScale, 0.0f) : 1.0f;
    cbData.flags = (compressedHdr ? kEeveeFlagCompressedHdr : 0u) | (smokeAbsSrv ? kEeveeFlagHasSmoke : 0u);
    std::memcpy(mapped.pData, &cbData, sizeof(cbData));
    ctx->Unmap(eeveeCb_.Get(), 0u);

    // Save EVERY touched D3D11 slot (including RTVs, DSV, Viewports, and D3D11.1 CB1 ring offsets).
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ctx1;
    ctx->QueryInterface(IID_PPV_ARGS(&ctx1));

    ID3D11RenderTargetView* prevRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> prevDsv;
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtvs, &prevDsv);

    UINT prevVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT prevVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    ctx->RSGetViewports(&prevVpCount, prevVps);

    Microsoft::WRL::ComPtr<ID3D11VertexShader> prevVs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> prevPs;
    Microsoft::WRL::ComPtr<ID3D11GeometryShader> prevGs;
    Microsoft::WRL::ComPtr<ID3D11HullShader> prevHs;
    Microsoft::WRL::ComPtr<ID3D11DomainShader> prevDs;
    Microsoft::WRL::ComPtr<ID3D11Buffer> prevPsCb;
    UINT prevPsCbFirst = 0u;
    UINT prevPsCbNum = 0u;
    ID3D11ShaderResourceView* prevPsSrvs[3] = {nullptr, nullptr, nullptr};
    Microsoft::WRL::ComPtr<ID3D11SamplerState> prevPsSampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState> prevBlend;
    FLOAT prevBlendFactor[4]{};
    UINT prevSampleMask = 0xFFFFFFFFu;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> prevDsState;
    UINT prevStencilRef = 0u;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> prevRs;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> prevLayout;
    D3D11_PRIMITIVE_TOPOLOGY prevTopology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

    ctx->VSGetShader(&prevVs, nullptr, nullptr);
    ctx->PSGetShader(&prevPs, nullptr, nullptr);
    ctx->GSGetShader(&prevGs, nullptr, nullptr);
    ctx->HSGetShader(&prevHs, nullptr, nullptr);
    ctx->DSGetShader(&prevDs, nullptr, nullptr);
    if (ctx1) {
        ctx1->PSGetConstantBuffers1(0u, 1u, &prevPsCb, &prevPsCbFirst, &prevPsCbNum);
    } else {
        ctx->PSGetConstantBuffers(0u, 1u, &prevPsCb);
    }
    ctx->PSGetShaderResources(0u, 3u, prevPsSrvs);
    ctx->PSGetSamplers(0u, 1u, &prevPsSampler);
    ctx->OMGetBlendState(&prevBlend, prevBlendFactor, &prevSampleMask);
    ctx->OMGetDepthStencilState(&prevDsState, &prevStencilRef);
    ctx->RSGetState(&prevRs);
    ctx->IAGetInputLayout(&prevLayout);
    ctx->IAGetPrimitiveTopology(&prevTopology);

    // Clear SRV slots first to avoid any RTV/SRV binding hazard, then bind our private output RTV.
    ID3D11ShaderResourceView* nullSrvs[3] = {nullptr, nullptr, nullptr};
    ctx->PSSetShaderResources(0u, 3u, nullSrvs);

    ID3D11RenderTargetView* outRtv[1] = {eeveeOutRtv_.Get()};
    ctx->OMSetRenderTargets(1u, outRtv, nullptr);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = float(srcDesc.Width);
    vp.Height = float(srcDesc.Height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1u, &vp);

    ID3D11Buffer* psCbs[1] = {eeveeCb_.Get()};
    ID3D11ShaderResourceView* psSrvs[3] = {stageDHdrSrv, eeveeGiSrv, smokeAbsSrv};
    ID3D11SamplerState* psSamplers[1] = {linearClampSampler_.Get()};
    const FLOAT zeroBlend[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    ctx->VSSetShader(vs_.Get(), nullptr, 0u);
    ctx->PSSetShader(eeveeInjectPs_.Get(), nullptr, 0u);
    ctx->GSSetShader(nullptr, nullptr, 0u);
    ctx->HSSetShader(nullptr, nullptr, 0u);
    ctx->DSSetShader(nullptr, nullptr, 0u);
    ctx->PSSetConstantBuffers(0u, 1u, psCbs);
    ctx->PSSetShaderResources(0u, 3u, psSrvs);
    ctx->PSSetSamplers(0u, 1u, psSamplers);
    ctx->OMSetBlendState(opaqueBlend_.Get(), zeroBlend, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(depthDisabled_.Get(), 0u);
    ctx->RSSetState(noCullSolid_.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->Draw(3u, 0u);

    // Unbind our private RTV first (restoring CS2's exact RTVs + DSV) so returned SRV has zero hazard!
    ctx->PSSetShaderResources(0u, 3u, nullSrvs);
    ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtvs, prevDsv.Get());
    for (ID3D11RenderTargetView* rtv : prevRtvs) {
        if (rtv) rtv->Release();
    }
    ctx->RSSetViewports(prevVpCount, prevVps);

    ctx->PSSetShaderResources(0u, 3u, prevPsSrvs);
    for (ID3D11ShaderResourceView* s : prevPsSrvs) {
        if (s) s->Release();
    }
    RestorePsCb0Safe(ctx, ctx1.Get(), prevPsCb.Get(), prevPsCbFirst, prevPsCbNum);
    ID3D11SamplerState* restoreSamp[1] = {prevPsSampler.Get()};
    ctx->PSSetSamplers(0u, 1u, restoreSamp);

    ctx->VSSetShader(prevVs.Get(), nullptr, 0u);
    ctx->PSSetShader(prevPs.Get(), nullptr, 0u);
    ctx->GSSetShader(prevGs.Get(), nullptr, 0u);
    ctx->HSSetShader(prevHs.Get(), nullptr, 0u);
    ctx->DSSetShader(prevDs.Get(), nullptr, 0u);
    ctx->OMSetBlendState(prevBlend.Get(), prevBlendFactor, prevSampleMask);
    ctx->OMSetDepthStencilState(prevDsState.Get(), prevStencilRef);
    ctx->RSSetState(prevRs.Get());
    ctx->IASetInputLayout(prevLayout.Get());
    ctx->IASetPrimitiveTopology(prevTopology);

    return eeveeOutSrv_.Get();
}

} // namespace Filmmaker::RtLighting
