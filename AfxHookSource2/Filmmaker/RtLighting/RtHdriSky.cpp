#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RtHdriSky.h"

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>

#if __has_include(<ImfInputFile.h>) && __has_include(<ImfFrameBuffer.h>) && __has_include(<ImfChannelList.h>)
#ifndef IMATH_HALF_NO_LOOKUP_TABLE
#define IMATH_HALF_NO_LOOKUP_TABLE 1
#endif
#include <ImfChannelList.h>
#include <ImfFrameBuffer.h>
#include <ImfHeader.h>
#include <ImfInputFile.h>
#include <ImfNamespace.h>
#define RT_HAS_OPENEXR_SDK 1
#else
#define RT_HAS_OPENEXR_SDK 0
#endif

namespace Filmmaker::RtLighting {
namespace {

constexpr uint32_t kCbAlign = 256u;
constexpr uint32_t kComputeCbSlots = 32u;
constexpr uint32_t kPostCbSubPasses = 16u;
constexpr uint32_t kDescHeapCapacity = RtHdriSky::kRequiredDescriptorCount;

// Descriptor heap layout inside RtHdriSky::descHeap_ (zero aliasing across passes & slots)
constexpr uint32_t kDescComputeSrvBase = 256u; // [256..265] t0..t9 for RtHdriCompute.hlsl
constexpr uint32_t kDescUavCloudShape  = 266u; // [266..273] u4=cloudShapeTex
constexpr uint32_t kDescUavCloudDetail = 274u; // [274..281] u4=cloudDetailTex
constexpr uint32_t kDescUavTrans      = 8u;   // [8..15]    u0=transLut
constexpr uint32_t kDescUavMultiScat   = 16u;  // [16..23]   u0=multiScatLut
constexpr uint32_t kDescUavSkyView     = 24u;  // [24..31]   u0=skyViewLut
constexpr uint32_t kDescUavEnvMaps     = 32u;  // [32..39]   u0=envMapLighting, u1=envMapBackdrop
constexpr uint32_t kDescUavWorkFp32    = 40u;  // [40..47]   u0=envWorkFp32
constexpr uint32_t kDescUavSunBuf      = 48u;  // [48..55]   u5=sunExtractBuf
constexpr uint32_t kDescUavCdfRow      = 56u;  // [56..63]   u2=envCondCdf, u6=envRowSums
constexpr uint32_t kDescUavCdfMarg     = 64u;  // [64..71]   u6=envMarginalCdf
constexpr uint32_t kDescUavGgxMipBase  = 72u;  // [72..127]  7 * 8 slots, u3=envSpecularCube mip m
constexpr uint32_t kDescUavBrdfLut     = 128u; // [128..135] u0=brdfLut
constexpr uint32_t kDescUavSh9         = 136u; // [136..143] u5=diffuseSh9Buf
constexpr uint32_t kDescUavAerial      = 144u; // [144..151] u4=aerialLut

// Per-frameSlot SkyBackdrop descriptors: 14 slots per frameSlot (t0..t11, u0, u1) -> [282..323]
constexpr uint32_t kDescSkyBase        = 282u;
constexpr uint32_t kDescSkyStride      = 14u;
constexpr uint32_t kDescSkyUav         = 12u; // offset of u0 inside a slot
static_assert(kDescSkyBase + RT_FRAME_RING_SLOTS * kDescSkyStride <= kDescHeapCapacity, "RtHdriSky heap too small");

constexpr uint32_t kCloudShapeSize  = 128u;
constexpr uint32_t kCloudDetailSize = 32u;
constexpr uint32_t kCloudMarchSteps = 56u;

// Per-frameSlot PostProcess main SRV(5)+UAV(3) tables: 8 slots per frameSlot
constexpr uint32_t kDescPostFrameBase  = 176u; // [176..199]
constexpr uint32_t kDescPostFrameStride = 8u;

// Static 6-mip bloom SRV(5)+UAV(3) tables: 6 * 8 = 48 slots
constexpr uint32_t kDescPostBloomBase  = 200u; // [200..247]
constexpr uint32_t kDescPostBloomStride = 8u;

// Exact HLSL HdriComputeCB layout (RtHdriCompute.hlsl b0)
struct HdriComputeCbGpu {
    RtFloat4 sunDirAndElev;
    RtFloat4 atmoParams;
    RtFloat4 horizonParams;
    RtFloat4 groundColorAndFlags;
    RtUint4  srcDstDims;
    RtUint4  passParams;
    RtFloat4x4 invViewProj;
    RtFloat4 cameraAndFar;
    RtCloudParams clouds;
};
static_assert(sizeof(HdriComputeCbGpu) <= kCbAlign, "HdriComputeCbGpu must fit 256B CB slot");

// Exact HLSL SkyBackdropExtraCb layout (RtSkyBackdrop.hlsl b2)
struct SkyBackdropExtraCbGpu {
    RtFloat4 skyExtra;    // x=saturation, y=horizonSoftness, z=sun illuminance, w=1 when drawn live
    RtFloat4 skyGround;   // rgb=ground albedo, w=horizon offset
    RtFloat4 skySunLocal; // xyz=sun or moon direction in the sky's frame, w=angular radius
    RtUint4  skyCloudDims;
    RtCloudParams clouds;
};
static_assert(sizeof(SkyBackdropExtraCbGpu) <= kCbAlign, "SkyBackdropExtraCbGpu must fit 256B CB slot");

// Exact HLSL PostProcessCb layout (RtPostProcess.hlsl b2)
struct PostProcessCbGpu {
    RtFloat4 exposureCfg0; // x=lowPct, y=highPct, z=partialRefLog2, w=partialStrength
    RtFloat4 exposureCfg1; // x=brightSpeed, y=darkSpeed, z=minScale, w=maxScale
    RtFloat4 exposureCfg2; // x=manualScale, y=compensationEv, z=dtOverride, w=asfloat(flags)
    RtFloat4 bloomCfg;     // x=threshold, y=knee, z=filterRadiusTexels, w=upsampleWeight
    RtFloat4 gradeCfg;     // x=contrast, y=saturation, z=vignette, w=lutBlend
    RtFloat4 gradeTint;    // rgb=Color & lens tint x exposure
    RtUint4  passDims;    // x=srcW, y=srcH, z=dstW, w=dstH
};
static_assert(sizeof(PostProcessCbGpu) <= kCbAlign, "PostProcessCbGpu must fit 256B CB slot");

constexpr uint32_t kPostFlagAutoExposure    = 1u << 0;
constexpr uint32_t kPostFlagResetHistory    = 1u << 1;
constexpr uint32_t kPostFlagHas3DLut        = 1u << 2;
constexpr uint32_t kPostFlagPreserveGrading = 1u << 3;

float AsFloat(uint32_t bits) {
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

uint32_t DivUp(uint32_t a, uint32_t b) {
    return (a + b - 1u) / b;
}

D3D12_RESOURCE_BARRIER MakeTransition(
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after,
    UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.Transition.pResource = res;
    b.Transition.Subresource = subresource;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

void TransitionTracked(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource* res,
    D3D12_RESOURCE_STATES& state,
    D3D12_RESOURCE_STATES target)
{
    if (!res || state == target) return;
    D3D12_RESOURCE_BARRIER b = MakeTransition(res, state, target);
    cmdList->ResourceBarrier(1, &b);
    state = target;
}

D3D12_RESOURCE_BARRIER MakeUavBarrier(ID3D12Resource* res = nullptr) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b.UAV.pResource = res;
    return b;
}

void WriteNullTex2DSrv(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst, DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1u;
    dev->CreateShaderResourceView(nullptr, &d, dst);
}

void WriteNullTex3DSrv(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst, DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture3D.MipLevels = 1u;
    dev->CreateShaderResourceView(nullptr, &d, dst);
}

void WriteNullBufferSrv(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst, DXGI_FORMAT fmt = DXGI_FORMAT_R32_FLOAT) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.NumElements = 1u;
    dev->CreateShaderResourceView(nullptr, &d, dst);
}

void WriteNullTex2DUav(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst, DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, dst);
}

void WriteNullTex2DArrayUav(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    d.Texture2DArray.ArraySize = 6u;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, dst);
}

void WriteNullTex3DUav(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
    d.Texture3D.WSize = 1u;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, dst);
}

void WriteNullStructBufUav(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.NumElements = 1u;
    d.Buffer.StructureByteStride = 16u;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, dst);
}

void WriteNullTypedBufUav(ID3D12Device* dev, D3D12_CPU_DESCRIPTOR_HANDLE dst, DXGI_FORMAT fmt) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = fmt;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.NumElements = 1u;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &d, dst);
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring LowerExtension(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return {};
    std::wstring ext = path.substr(dot);
    for (wchar_t& ch : ext) {
        if (ch >= L'A' && ch <= L'Z') ch = wchar_t(ch - L'A' + L'a');
    }
    return ext;
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out, std::string& error) {
    out.clear();
    std::ifstream f(path.c_str(), std::ios::binary | std::ios::ate);
    if (!f) {
        error = "Failed to open HDRI file";
        return false;
    }
    const std::streamoff sz = f.tellg();
    if (sz <= 0 || sz > (512LL << 20)) {
        error = "HDRI file is empty or exceeds 512 MiB safety cap";
        return false;
    }
    out.resize(size_t(sz));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(out.data()), sz)) {
        out.clear();
        error = "Failed reading HDRI bytes";
        return false;
    }
    return true;
}

// Inline CLSID_WICImagingFactory2 / CLSID_WICImagingFactory avoids extra linker dependency on windowscodecs.lib.
bool DecodeLdrViaWic(const std::wstring& path, RtHdriImageFp32& out, std::string& error) {
    static constexpr GUID kClsidWicFactory = {
        0xcacaf262u, 0x9370u, 0x4615u, {0xa1u, 0x3bu, 0x9fu, 0x55u, 0x39u, 0xdau, 0x4cu, 0x0au}
    };
    static constexpr GUID kWicPixelFmt32bppRgba = {
        0xf5c7ad2du, 0x6a8du, 0x43ddu, {0xa7u, 0xa8u, 0xa2u, 0x99u, 0x35u, 0x26u, 0x1au, 0xe9u}
    };

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didCoInit = SUCCEEDED(hrCo);
    auto coGuard = [&]() {
        if (didCoInit) CoUninitialize();
    };

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(kClsidWicFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        coGuard();
        error = "Failed to initialize WIC imaging factory";
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr) || !decoder) {
        coGuard();
        error = "WIC failed to decode LDR sky image";
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || !frame) {
        coGuard();
        error = "WIC failed to fetch frame 0";
        return false;
    }

    UINT w = 0u, h = 0u;
    frame->GetSize(&w, &h);
    if (w == 0u || h == 0u || w > 16384u || h > 8192u) {
        coGuard();
        error = "LDR sky image dimensions out of bounds";
        return false;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        coGuard();
        error = "WIC failed to create format converter";
        return false;
    }

    hr = converter->Initialize(frame.Get(), kWicPixelFmt32bppRgba, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        coGuard();
        error = "WIC failed to convert LDR image to RGBA8";
        return false;
    }

    std::vector<uint8_t> rgba8(size_t(w) * size_t(h) * 4u);
    hr = converter->CopyPixels(nullptr, w * 4u, UINT(rgba8.size()), rgba8.data());
    coGuard();
    if (FAILED(hr)) {
        error = "WIC CopyPixels failed";
        return false;
    }

    out.width = w;
    out.height = h;
    out.rgba.resize(size_t(w) * size_t(h) * 4u);
    for (size_t i = 0u; i < size_t(w) * size_t(h); ++i) {
        out.rgba[i * 4u + 0u] = RtSrgbToLinear(float(rgba8[i * 4u + 0u]) * (1.0f / 255.0f));
        out.rgba[i * 4u + 1u] = RtSrgbToLinear(float(rgba8[i * 4u + 1u]) * (1.0f / 255.0f));
        out.rgba[i * 4u + 2u] = RtSrgbToLinear(float(rgba8[i * 4u + 2u]) * (1.0f / 255.0f));
        out.rgba[i * 4u + 3u] = 1.0f;
    }
    return true;
}

bool DecodeHdriFileOnWorker(const std::wstring& path, RtHdriImageFp32& out, std::string& error) {
    const std::wstring ext = LowerExtension(path);
    if (ext == L".hdr" || ext == L".pic") {
        std::vector<uint8_t> bytes;
        if (!ReadFileBytes(path, bytes, error)) return false;
        return RtDecodeRadianceHdr(bytes.data(), bytes.size(), out, error);
    }

    if (ext == L".exr") {
        std::vector<uint8_t> bytes;
        if (!ReadFileBytes(path, bytes, error)) return false;
        bool unsupportedCompression = false;
        if (RtDecodeOpenExrMemory(bytes.data(), bytes.size(), out, error, &unsupportedCompression)) {
            return true;
        }
#if RT_HAS_OPENEXR_SDK
        if (unsupportedCompression) {
            try {
                namespace IMF = OPENEXR_IMF_NAMESPACE;
                const std::string utf8Path = WideToUtf8(path);
                IMF::InputFile file(utf8Path.c_str());
                const Imath::Box2i dw = file.header().dataWindow();
                const int w = dw.max.x - dw.min.x + 1;
                const int h = dw.max.y - dw.min.y + 1;
                if (w <= 0 || h <= 0 || w > 16384 || h > 8192) {
                    error = "OpenEXR dimensions out of bounds";
                    return false;
                }
                out.width = uint32_t(w);
                out.height = uint32_t(h);
                out.rgba.assign(size_t(w) * size_t(h) * 4u, 0.0f);

                const size_t xStride = 4u * sizeof(float);
                const size_t yStride = size_t(w) * xStride;
                char* basePtr = reinterpret_cast<char*>(out.rgba.data())
                    - ptrdiff_t(dw.min.x) * ptrdiff_t(xStride)
                    - ptrdiff_t(dw.min.y) * ptrdiff_t(yStride);

                const IMF::ChannelList& chs = file.header().channels();
                const bool hasRgb = (chs.findChannel("R") != nullptr ||
                                     chs.findChannel("G") != nullptr ||
                                     chs.findChannel("B") != nullptr);
                const bool isGray = !hasRgb && (chs.findChannel("Y") != nullptr);

                // Read directly into FP32 FLOAT slices (zero Imath::half / imath_half_to_float_table
                // dependency -> /DELAYLOAD safe, and preserves >65504 solar discs without FP16 +INF!).
                IMF::FrameBuffer fb;
                if (isGray) {
                    fb.insert("Y", IMF::Slice(IMF::FLOAT, basePtr, xStride, yStride, 1, 1, 0.0));
                } else {
                    fb.insert("R", IMF::Slice(IMF::FLOAT, basePtr + 0u * sizeof(float), xStride, yStride, 1, 1, 0.0));
                    fb.insert("G", IMF::Slice(IMF::FLOAT, basePtr + 1u * sizeof(float), xStride, yStride, 1, 1, 0.0));
                    fb.insert("B", IMF::Slice(IMF::FLOAT, basePtr + 2u * sizeof(float), xStride, yStride, 1, 1, 0.0));
                }
                file.setFrameBuffer(fb);
                file.readPixels(dw.min.y, dw.max.y);

                const size_t nPx = size_t(w) * size_t(h);
                for (size_t i = 0u; i < nPx; ++i) {
                    const size_t idx = i * 4u;
                    if (isGray) {
                        const float yv = RtSanitizeRadiance(out.rgba[idx + 0u], kRtRawFp32Max);
                        out.rgba[idx + 0u] = yv;
                        out.rgba[idx + 1u] = yv;
                        out.rgba[idx + 2u] = yv;
                    } else {
                        out.rgba[idx + 0u] = RtSanitizeRadiance(out.rgba[idx + 0u], kRtRawFp32Max);
                        out.rgba[idx + 1u] = RtSanitizeRadiance(out.rgba[idx + 1u], kRtRawFp32Max);
                        out.rgba[idx + 2u] = RtSanitizeRadiance(out.rgba[idx + 2u], kRtRawFp32Max);
                    }
                    out.rgba[idx + 3u] = 1.0f;
                }
                error.clear();
                return true;
            } catch (const std::exception& ex) {
                error = std::string("OpenEXR SDK decode failed: ") + ex.what();
                return false;
            }
        }
#endif
        return false;
    }

    return DecodeLdrViaWic(path, out, error);
}

// Analytical Hillaire 2020 sun transmittance approximation for immediate Frame 0 CPU sun color
RtFloat3 EvalHillaireSunTransmittanceCpu(float cosZenith, float turbidity, float ozoneScale) {
    if (cosZenith <= -0.02f) return {0.0f, 0.0f, 0.0f};
    const float mu = std::max(cosZenith, 0.015f);
    // Kasten-Young optical airmass approximation
    const float elevDeg = std::asin(RtClamp(cosZenith, 0.0f, 1.0f)) * kRtRadToDeg;
    const float airmass = 1.0f / (mu + 0.50572f * std::pow(std::max(elevDeg + 6.07995f, 0.5f), -1.6364f));

    // Optical depth at sea level (Hillaire 2020 scale heights: R=8km, M=1.2km, O3~15km)
    const float tauR[3] = {5.802e-3f * 8.0f, 13.558e-3f * 8.0f, 33.1e-3f * 8.0f};
    const float tauM = 4.40e-3f * turbidity * 1.2f;
    const float tauO[3] = {0.650e-3f * 15.0f * ozoneScale, 1.881e-3f * 15.0f * ozoneScale, 0.085e-3f * 15.0f * ozoneScale};

    const float vis = RtSmoothstep(-0.02f, 0.03f, cosZenith);
    return {
        std::exp(-airmass * (tauR[0] + tauM + tauO[0])) * vis,
        std::exp(-airmass * (tauR[1] + tauM + tauO[1])) * vis,
        std::exp(-airmass * (tauR[2] + tauM + tauO[2])) * vis,
    };
}

} // namespace

RtHdriSky::~RtHdriSky() {
    Shutdown();
}

bool RtHdriSky::Initialize(
    ID3D12Device* device,
    const RtHdriShaderBytecode& shaders,
    ID3D12DescriptorHeap* externalSharedHeap,
    uint32_t externalDescBase)
{
    Shutdown();
    if (!device) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastError_ = "RtHdriSky::Initialize received null ID3D12Device";
        return false;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS opts{};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts))) ||
        !opts.TypedUAVLoadAdditionalFormats) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastError_ = "DX12 device lacks TypedUAVLoadAdditionalFormats required for R11G11B10_FLOAT bloom upsample";
        return false;
    }

    device_ = device;
    descSize_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    if (externalSharedHeap) {
        activeDescHeap_ = externalSharedHeap;
        descBase_ = externalDescBase;
        ownsDescHeap_ = false;
    } else {
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heapDesc.NumDescriptors = kDescHeapCapacity;
        heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(device_->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&ownedDescHeap_)))) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastError_ = "Failed to create RtHdriSky CBV/SRV/UAV descriptor heap";
            Shutdown();
            return false;
        }
        activeDescHeap_ = ownedDescHeap_.Get();
        descBase_ = 0u;
        ownsDescHeap_ = true;
    }

    if (!CreateRootSignatures() || !CreatePipelines(shaders) || !CreatePersistentResources()) {
        Shutdown();
        return false;
    }

    ComputeProceduralSunLocal();
    RefreshStaticDescriptors();
    contentDirty_ = true;
    brdfLutBuilt_ = false;
    exposureNeedsReset_ = true;
    dirtyFlags_ = RT_DIRTY_SKY_CONTENT | RT_DIRTY_SKY_TRANSFORM | RT_DIRTY_SUN;
    initialized_ = true;
    return true;
}

bool RtHdriSky::OnResize(uint32_t renderWidth, uint32_t renderHeight) {
    if (!initialized_ || !device_ || renderWidth == 0u || renderHeight == 0u) {
        return false;
    }
    if (renderWidth == renderWidth_ && renderHeight == renderHeight_ && bloomMips_[0]) {
        return true;
    }
    renderWidth_ = renderWidth;
    renderHeight_ = renderHeight;
    exposureNeedsReset_ = true;
    hasPrevPostCamera_ = false;

    // Half-resolution cumulus layer; without it the sky falls back to the baked backdrop.
    cloudLayerWidth_ = (renderWidth + 1u) / 2u;
    cloudLayerHeight_ = (renderHeight + 1u) / 2u;
    cloudLayerTex_ = CreateDefaultTex2D(
        cloudLayerWidth_, cloudLayerHeight_, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    return CreateBloomResources(renderWidth, renderHeight);
}

void RtHdriSky::Shutdown() {
    loadRequestGen_.fetch_add(1u, std::memory_order_acq_rel);
    if (loadThread_.joinable()) {
        loadThread_.join();
    }

    if (computeCbUpload_ && computeCbMapped_) {
        computeCbUpload_->Unmap(0, nullptr);
        computeCbMapped_ = nullptr;
    }
    if (hdriParamsCbUpload_ && hdriParamsCbMapped_) {
        hdriParamsCbUpload_->Unmap(0, nullptr);
        hdriParamsCbMapped_ = nullptr;
    }
    if (skyExtraCbUpload_ && skyExtraCbMapped_) {
        skyExtraCbUpload_->Unmap(0, nullptr);
        skyExtraCbMapped_ = nullptr;
    }
    if (postCbUpload_ && postCbMapped_) {
        postCbUpload_->Unmap(0, nullptr);
        postCbMapped_ = nullptr;
    }

    ReleaseBloomResources();
    computeCbUpload_.Reset();
    hdriParamsCbUpload_.Reset();
    skyExtraCbUpload_.Reset();
    postCbUpload_.Reset();

    gradeLut3D_.Reset();
    lutUploadBuf_.Reset();
    hasGradeLut3D_ = false;
    lutUploadReleaseFence_ = 0u;

    histogramBuf_.Reset();
    exposureStateBuf_.Reset();

    envRawFp32_.Reset();
    envWorkFp32_.Reset();
    rawUploadBuf_.Reset();
    envWorkFp32State_ = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    rawFp32Width_ = 0u;
    rawFp32Height_ = 0u;
    transientReleaseFence_ = 0u;

    transLut_.Reset();
    multiScatLut_.Reset();
    skyViewLut_.Reset();
    envMapLighting_.Reset();
    envMapBackdrop_.Reset();
    envCondCdf_.Reset();
    envRowSums_.Reset();
    envMarginalCdf_.Reset();
    envSpecularCube_.Reset();
    brdfLut_.Reset();
    diffuseSh9Buf_.Reset();
    sunExtractBuf_.Reset();
    aerialLut_.Reset();

    cloudShapeTex_.Reset();
    cloudDetailTex_.Reset();
    cloudLayerTex_.Reset();
    cloudLayerWidth_ = 0u;
    cloudLayerHeight_ = 0u;
    cloudNoiseBuilt_ = false;
    psoCloudLayer_.Reset();
    psoCloudNoiseShape_.Reset();
    psoCloudNoiseDetail_.Reset();

    psoHillaireTrans_.Reset();
    psoHillaireMultiScat_.Reset();
    psoHillaireSkyView_.Reset();
    psoHillaireBake_.Reset();
    psoDownsampleFp32_.Reset();
    psoSunPeakReduce_.Reset();
    psoSunCluster_.Reset();
    psoSunSubtract_.Reset();
    psoBuildCdfRow_.Reset();
    psoBuildCdfMarginal_.Reset();
    psoPrefilterGgx_.Reset();
    psoBrdfLut_.Reset();
    psoIrradianceSh_.Reset();
    psoAerialLut_.Reset();
    psoSkyBackdrop_.Reset();
    psoLumHistogram_.Reset();
    psoExposureAdapt_.Reset();
    psoBloomPrefilter_.Reset();
    psoBloomDownsample_.Reset();
    psoBloomUpsample_.Reset();
    psoTonemapGrade_.Reset();

    computeRootSig_.Reset();
    skyBackdropRootSig_.Reset();
    postProcessRootSig_.Reset();
    ownedDescHeap_.Reset();
    activeDescHeap_ = nullptr;
    descBase_ = 0u;
    ownsDescHeap_ = false;

    envRowSumsState_ = D3D12_RESOURCE_STATE_COMMON;
    envMarginalCdfState_ = D3D12_RESOURCE_STATE_COMMON;
    diffuseSh9State_ = D3D12_RESOURCE_STATE_COMMON;
    sunExtractState_ = D3D12_RESOURCE_STATE_COMMON;
    histogramState_ = D3D12_RESOURCE_STATE_COMMON;
    exposureState_ = D3D12_RESOURCE_STATE_COMMON;

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        pendingLoad_.reset();
        pendingLut_.reset();
    }

    device_ = nullptr;
    renderWidth_ = 0u;
    renderHeight_ = 0u;
    initialized_ = false;
    brdfLutBuilt_ = false;
    hasLoadedHdri_ = false;
    hasPrevPostCamera_ = false;
    loadState_.store(RtHdriLoadState::Idle, std::memory_order_release);
}

bool RtHdriSky::LoadHdriFileAsync(const std::wstring& path) {
    if (path.empty()) return false;

    const uint64_t gen = loadRequestGen_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    if (loadThread_.joinable()) {
        loadThread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        loadedPathW_ = path;
    }
    loadState_.store(RtHdriLoadState::Loading, std::memory_order_release);
    loadThread_ = std::thread([this, path, gen]() {
        RtHdriImageFp32 decoded;
        std::string err;
        if (!DecodeHdriFileOnWorker(path, decoded, err) || !decoded.Valid()) {
            if (loadRequestGen_.load(std::memory_order_acquire) == gen) {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lastError_ = err.empty() ? "HDRI decode failed" : err;
                loadState_.store(RtHdriLoadState::Failed, std::memory_order_release);
            }
            return;
        }

        // Cap extreme 8K/16K EXRs to 4096x2048 so transient FP32 VRAM never exceeds ~128 MiB
        if (decoded.width > kMaxRawHdriWidth || decoded.height > kMaxRawHdriHeight) {
            const uint32_t capW = std::min(decoded.width, kMaxRawHdriWidth);
            const uint32_t capH = std::min(decoded.height, kMaxRawHdriHeight);
            decoded = RtDownsampleFp32(decoded, capW, capH);
        }

        // Run CPU FP32 sun analysis immediately on the worker thread -> Frame 0 accurate sun with zero GPU stall!
        RtExtractedSun cpuSun = RtExtractSunAndSeparateFp32(decoded, settings_, nullptr, nullptr);

        if (loadRequestGen_.load(std::memory_order_acquire) != gen) {
            return;
        }

        auto job = std::make_unique<PendingHdriLoad>();
        job->requestGen = gen;
        job->image = std::move(decoded);
        job->cpuSun = cpuSun;
        job->sourceLabel = WideToUtf8(path);

        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            pendingLoad_ = std::move(job);
            lastError_.clear();
        }
        loadState_.store(RtHdriLoadState::Ready, std::memory_order_release);
    });
    return true;
}

bool RtHdriSky::SetHdriFromMemoryFp32(RtHdriImageFp32&& image, const std::string& label) {
    if (!image.Valid()) return false;
    if (image.width > kMaxRawHdriWidth || image.height > kMaxRawHdriHeight) {
        image = RtDownsampleFp32(image, std::min(image.width, kMaxRawHdriWidth), std::min(image.height, kMaxRawHdriHeight));
    }

    RtExtractedSun cpuSun = RtExtractSunAndSeparateFp32(image, settings_, nullptr, nullptr);

    auto job = std::make_unique<PendingHdriLoad>();
    job->requestGen = loadRequestGen_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    job->image = std::move(image);
    job->cpuSun = cpuSun;
    job->sourceLabel = label;

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        pendingLoad_ = std::move(job);
        lastError_.clear();
    }
    loadState_.store(RtHdriLoadState::Ready, std::memory_order_release);
    return true;
}

void RtHdriSky::SetProceduralSky() {
    settings_.useProcedural = true;
    ComputeProceduralSunLocal();
    ++contentGen_;
    contentDirty_ = true;
    dirtyFlags_ |= (RT_DIRTY_SKY_CONTENT | RT_DIRTY_SUN);
}

void RtHdriSky::SeedMapDefaultSkySunBalance(
    float mapSunBrightness,
    float mapSkyIntensity,
    RtFloat3 mapSkyColor,
    float mapSunAzimuthDeg,
    float mapSunElevationDeg)
{
    if (!settings_.useProcedural && hasLoadedHdri_) {
        return;
    }
    RtHdriSettings next = settings_;
    RtApplyMapDefaultSkySunBalance(
        next, mapSunBrightness, mapSkyIntensity, mapSkyColor, mapSunAzimuthDeg, mapSunElevationDeg);
    SetSettings(next);
}

void RtHdriSky::SetSettings(const RtHdriSettings& next) {
    auto diffF = [](float a, float b) { return std::fabs(a - b) > 1e-5f; };
    auto diff3 = [&](RtFloat3 a, RtFloat3 b) {
        return diffF(a.x, b.x) || diffF(a.y, b.y) || diffF(a.z, b.z);
    };

    const bool transformChanged =
        diffF(settings_.yawDeg, next.yawDeg) ||
        diffF(settings_.tiltPitchDeg, next.tiltPitchDeg) ||
        (settings_.mirror != next.mirror) ||
        diffF(settings_.exposureEv, next.exposureEv) ||
        diff3(settings_.tint, next.tint) ||
        diffF(settings_.saturation, next.saturation);

    const bool sunOverrideChanged =
        diffF(settings_.sunIntensityScale, next.sunIntensityScale) ||
        diffF(settings_.sunAngleOverrideDeg, next.sunAngleOverrideDeg) ||
        diff3(settings_.sunTintOverride, next.sunTintOverride);

    const bool contentChanged =
        (settings_.useProcedural != next.useProcedural) ||
        diffF(settings_.horizonOffset, next.horizonOffset) ||
        diffF(settings_.horizonSoftness, next.horizonSoftness) ||
        diffF(settings_.domeRadius, next.domeRadius) ||
        (settings_.groundMode != next.groundMode) ||
        diff3(settings_.groundAlbedo, next.groundAlbedo) ||
        diffF(settings_.procSunAzimuthDeg, next.procSunAzimuthDeg) ||
        diffF(settings_.procSunElevationDeg, next.procSunElevationDeg) ||
        diffF(settings_.procSunAngularDiamDeg, next.procSunAngularDiamDeg) ||
        diffF(settings_.procSunIlluminance, next.procSunIlluminance) ||
        diffF(settings_.procTurbidity, next.procTurbidity) ||
        diffF(settings_.procOzoneScale, next.procOzoneScale) ||
        diffF(settings_.skyCloudAmount, next.skyCloudAmount) ||
        diffF(settings_.skyStormDarkness, next.skyStormDarkness) ||
        diffF(settings_.skyCloudDensity, next.skyCloudDensity) ||
        diffF(settings_.skyCloudHeightM, next.skyCloudHeightM) ||
        diffF(settings_.skyWindSpeedMs, next.skyWindSpeedMs) ||
        diffF(settings_.skyWindDirDeg, next.skyWindDirDeg) ||
        diffF(settings_.skyWisps, next.skyWisps) ||
        diffF(settings_.skyContrails, next.skyContrails) ||
        diffF(settings_.skyStars, next.skyStars) ||
        diffF(settings_.moonBrightness, next.moonBrightness) ||
        diffF(settings_.moonPhase, next.moonPhase) ||
        diffF(settings_.moonSizeDeg, next.moonSizeDeg) ||
        (settings_.autoExtractSun != next.autoExtractSun);

    settings_ = next;

    if (transformChanged) {
        ++transformGen_;
        dirtyFlags_ |= RT_DIRTY_SKY_TRANSFORM;
        dirtyFlags_ |= RT_DIRTY_SUN; // Rotating the sky rotates the extracted sun direction!
    }
    if (sunOverrideChanged) {
        dirtyFlags_ |= RT_DIRTY_SUN;
    }
    if (contentChanged) {
        if (settings_.useProcedural || !hasLoadedHdri_) {
            ComputeProceduralSunLocal();
        }
        ++contentGen_;
        contentDirty_ = true;
        dirtyFlags_ |= (RT_DIRTY_SKY_CONTENT | RT_DIRTY_SUN);
    }
}

uint32_t RtHdriSky::ConsumeDirtyFlags() {
    const uint32_t out = dirtyFlags_;
    dirtyFlags_ = 0u;
    return out;
}

bool RtHdriSky::SetGradeLut3D(const uint8_t* rgba8Data, size_t byteSize) {
    constexpr size_t kExpected = 33u * 33u * 33u * 4u;
    if (!rgba8Data || byteSize != kExpected) return false;
    auto lut = std::make_unique<PendingLutUpload>();
    lut->rgba8.assign(rgba8Data, rgba8Data + byteSize);
    std::lock_guard<std::mutex> lock(stateMutex_);
    pendingLut_ = std::move(lut);
    return true;
}

void RtHdriSky::ClearGradeLut3D() {
    std::lock_guard<std::mutex> lock(stateMutex_);
    pendingLut_.reset();
    hasGradeLut3D_ = false;
}

HdriLightingParams RtHdriSky::BuildLightingParams() const {
    return RtBuildHdriLightingParams(
        settings_, extractedSunLocal_, kBackdropWidth, kBackdropHeight, contentGen_, hasLoadedHdri_);
}

RtExtractedSun RtHdriSky::ExtractedSunWorld() const {
    RtFloat4x4 w2l{}, l2w{};
    RtBuildHdriTransform(settings_.yawDeg, settings_.tiltPitchDeg, settings_.mirror, w2l, l2w);
    RtExtractedSun out = extractedSunLocal_;
    out.directionLocal = RtNormalize3(RtTransformDir(l2w, extractedSunLocal_.directionLocal));
    const float expScale = std::exp2(RtClamp(settings_.exposureEv, -10.0f, 10.0f));
    const float sunGain = expScale * std::max(0.0f, settings_.sunIntensityScale);
    out.illuminance = {
        extractedSunLocal_.illuminance.x * settings_.tint.x * settings_.sunTintOverride.x * sunGain,
        extractedSunLocal_.illuminance.y * settings_.tint.y * settings_.sunTintOverride.y * sunGain,
        extractedSunLocal_.illuminance.z * settings_.tint.z * settings_.sunTintOverride.z * sunGain,
    };
    if (settings_.sunAngleOverrideDeg > 0.01f) {
        out.angularRadiusRad = RtClamp(settings_.sunAngleOverrideDeg, 0.1f, 15.0f) * 0.5f * kRtDegToRad;
        out.solidAngleSr = kRtTwoPi * (1.0f - std::cos(out.angularRadiusRad));
    }
    return out;
}

D3D12_GPU_VIRTUAL_ADDRESS RtHdriSky::HdriParamsCbv(uint32_t frameSlot) const {
    if (!hdriParamsCbUpload_) return 0u;
    return hdriParamsCbUpload_->GetGPUVirtualAddress() + uint64_t(frameSlot % RT_FRAME_RING_SLOTS) * kCbAlign;
}

std::string RtHdriSky::LoadedPathUtf8() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return loadedPathUtf8_;
}

std::string RtHdriSky::LastError() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return lastError_;
}

void RtHdriSky::ComputeProceduralSunLocal() {
    // At night the moon takes over as the key light.
    const bool moonKey = RtMoonIsKeyLight(settings_);
    const RtFloat3 sunDir = RtNormalize3(moonKey
        ? RtMoonDirection(settings_)
        : RtAzimuthElevationToDir(settings_.procSunAzimuthDeg, settings_.procSunElevationDeg));
    const float diamDeg = moonKey ? settings_.moonSizeDeg : settings_.procSunAngularDiamDeg;
    const float halfAngle = RtClamp(diamDeg, 0.25f, 10.0f) * 0.5f * kRtDegToRad;
    const RtFloat3 trans = EvalHillaireSunTransmittanceCpu(sunDir.z, settings_.procTurbidity, settings_.procOzoneScale);

    // Softly veil direct illuminance & warm its tint under storm or closed overcast, so sunlit pale
    // stucco + volumetric shafts never clip to stark flat white against dark stormy streets.
    const float veil = RtSunVeil(settings_);
    const float illum = RtKeyIlluminance(settings_) * (1.0f - 0.50f * veil);
    const RtFloat3 tint = moonKey ? RtFloat3{0.62f, 0.74f, 1.0f}
                                  : RtFloat3{1.0f, 1.0f - 0.12f * veil, 1.0f - 0.26f * veil};

    extractedSunLocal_ = {};
    extractedSunLocal_.directionLocal = sunDir;
    extractedSunLocal_.angularRadiusRad = halfAngle;
    extractedSunLocal_.solidAngleSr = kRtTwoPi * (1.0f - std::cos(halfAngle));
    extractedSunLocal_.illuminance = {
        trans.x * illum * tint.x,
        trans.y * illum * tint.y,
        trans.z * illum * tint.z,
    };
    const float lum = RtLuminance(extractedSunLocal_.illuminance);
    if (lum > 1e-6f) {
        extractedSunLocal_.colorNormalized = {
            extractedSunLocal_.illuminance.x / lum,
            extractedSunLocal_.illuminance.y / lum,
            extractedSunLocal_.illuminance.z / lum,
        };
    } else {
        extractedSunLocal_.colorNormalized = {1.0f, 1.0f, 1.0f};
    }
    extractedSunLocal_.confidence = (sunDir.z > -0.02f) ? 1.0f : 0.0f;
}

void RtHdriSky::UpdateIfDirty(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot, uint64_t pendingFenceValue) {
    if (!initialized_ || !cmdList) return;

    // 1. Always refresh per-frame HdriLightingParams CBV (0 ms live yaw/pitch/mirror/exposure/tint!)
    const uint32_t slot = frameSlot % RT_FRAME_RING_SLOTS;
    const HdriLightingParams params = BuildLightingParams();
    if (hdriParamsCbMapped_) {
        std::memcpy(hdriParamsCbMapped_ + size_t(slot) * kCbAlign, &params, sizeof(params));
    }

    // 2. Check for pending 33^3 artist 3D LUT upload
    std::unique_ptr<PendingLutUpload> lutJob;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (pendingLut_) lutJob = std::move(pendingLut_);
    }
    if (lutJob && gradeLut3D_) {
        constexpr uint32_t kDim = 33u;
        D3D12_RESOURCE_DESC dstDesc = gradeLut3D_->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT numRows = 0u;
        UINT64 rowBytes = 0u, totalBytes = 0u;
        device_->GetCopyableFootprints(&dstDesc, 0u, 1u, 0u, &fp, &numRows, &rowBytes, &totalBytes);

        lutUploadBuf_ = CreateBuffer(totalBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (lutUploadBuf_) {
            uint8_t* mapped = nullptr;
            if (SUCCEEDED(lutUploadBuf_->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
                for (uint32_t z = 0u; z < kDim; ++z) {
                    for (uint32_t y = 0u; y < kDim; ++y) {
                        const uint8_t* srcRow = lutJob->rgba8.data() + (size_t(z) * kDim * kDim + size_t(y) * kDim) * 4u;
                        uint8_t* dstRow = mapped + fp.Offset + (size_t(z) * numRows + size_t(y)) * fp.Footprint.RowPitch;
                        std::memcpy(dstRow, srcRow, kDim * 4u);
                    }
                }
                lutUploadBuf_->Unmap(0, nullptr);

                D3D12_RESOURCE_BARRIER toCopy = MakeTransition(gradeLut3D_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                cmdList->ResourceBarrier(1, &toCopy);

                D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                dstLoc.pResource = gradeLut3D_.Get();
                dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dstLoc.SubresourceIndex = 0u;

                D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                srcLoc.pResource = lutUploadBuf_.Get();
                srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                srcLoc.PlacedFootprint = fp;
                cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

                D3D12_RESOURCE_BARRIER toSrv = MakeTransition(gradeLut3D_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                cmdList->ResourceBarrier(1, &toSrv);

                hasGradeLut3D_ = true;
                lutUploadReleaseFence_ = pendingFenceValue;
            }
        }
    }

    // 3. Check for newly decoded async HDRI image
    std::unique_ptr<PendingHdriLoad> hdriJob;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (pendingLoad_) hdriJob = std::move(pendingLoad_);
    }

    BindHeapIfOwned(cmdList);

    // 4. One-time split-sum BRDF LUT generation (256x256 RG16F)
    if (!brdfLutBuilt_ && psoBrdfLut_ && brdfLut_) {
        D3D12_RESOURCE_BARRIER toUav = MakeTransition(brdfLut_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &toUav);

        HdriComputeCbGpu cb{};
        cb.srcDstDims = {256u, 256u, 256u, 256u};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(slot, 0u, &cb, sizeof(cb));

        cmdList->SetComputeRootSignature(computeRootSig_.Get());
        cmdList->SetPipelineState(psoBrdfLut_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(1u, DescGpu(kDescComputeSrvBase));
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavBrdfLut));
        cmdList->Dispatch(DivUp(256u, 8u), DivUp(256u, 8u), 1u);

        D3D12_RESOURCE_BARRIER toSrv = MakeTransition(brdfLut_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &toSrv);
        brdfLutBuilt_ = true;
    }

    // One-time cloud noise (needed by the procedural bake below).
    if (!cloudNoiseBuilt_) {
        RecordCloudNoise(cmdList, slot);
    }

    // 5. Handle HDRI upload or procedural/content rebuild
    if (hdriJob && hdriJob->image.Valid()) {
        settings_.useProcedural = false;
        hasLoadedHdri_ = true;
        extractedSunLocal_ = hdriJob->cpuSun;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            loadedPathUtf8_ = hdriJob->sourceLabel;
        }
        ++contentGen_;
        dirtyFlags_ |= (RT_DIRTY_SKY_CONTENT | RT_DIRTY_SUN);

        // Refresh CBV immediately with the newly extracted sun so same-frame consumers see it!
        const HdriLightingParams updated = BuildLightingParams();
        if (hdriParamsCbMapped_) {
            std::memcpy(hdriParamsCbMapped_ + size_t(slot) * kCbAlign, &updated, sizeof(updated));
        }

        UploadPendingRawFp32(cmdList, hdriJob->image);
        RecordHdriRebuild(cmdList, slot);
        RecordCommonIblBuild(cmdList, slot);

        // Schedule transient FP32 buffer release as soon as this command list's fence retires!
        transientReleaseFence_ = pendingFenceValue;
        contentDirty_ = false;
    } else if (contentDirty_) {
        if (settings_.useProcedural || !hasLoadedHdri_) {
            ComputeProceduralSunLocal();
            const HdriLightingParams updated = BuildLightingParams();
            if (hdriParamsCbMapped_) {
                std::memcpy(hdriParamsCbMapped_ + size_t(slot) * kCbAlign, &updated, sizeof(updated));
            }
            RecordProceduralRebuild(cmdList, slot);
            RecordCommonIblBuild(cmdList, slot);
        } else if (envRawFp32_) {
            // Transient FP32 still alive on same frame: rerun HDRI separation directly
            RecordHdriRebuild(cmdList, slot);
            RecordCommonIblBuild(cmdList, slot);
            transientReleaseFence_ = pendingFenceValue;
        } else {
            // Transient FP32 was freed to enforce 0 MiB steady-state FP32 VRAM:
            // re-stream HDRI asynchronously when horizon/ground/sun-extraction settings change.
            std::wstring reloadPath;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                reloadPath = loadedPathW_;
            }
            if (!reloadPath.empty() && loadState_.load(std::memory_order_acquire) != RtHdriLoadState::Loading) {
                LoadHdriFileAsync(reloadPath);
            }
        }
        contentDirty_ = false;
    }
}

void RtHdriSky::ReleaseCompletedTransients(uint64_t completedFenceValue) {
    // Strictly 0 MiB steady-state FP32 VRAM once contentGen fence retires!
    if (transientReleaseFence_ != 0u && completedFenceValue >= transientReleaseFence_) {
        envRawFp32_.Reset();
        envWorkFp32_.Reset();
        rawUploadBuf_.Reset();
        envWorkFp32State_ = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        rawFp32Width_ = 0u;
        rawFp32Height_ = 0u;
        transientReleaseFence_ = 0u;

        if (device_ && activeDescHeap_) {
            WriteNullTex2DSrv(device_, DescCpu(kDescComputeSrvBase + 0u), DXGI_FORMAT_R32G32B32A32_FLOAT);
            WriteNullTex2DSrv(device_, DescCpu(kDescComputeSrvBase + 1u), DXGI_FORMAT_R32G32B32A32_FLOAT);
            WriteNullTex2DUav(device_, DescCpu(kDescUavWorkFp32 + 0u), DXGI_FORMAT_R32G32B32A32_FLOAT);
        }
    }

    if (lutUploadReleaseFence_ != 0u && completedFenceValue >= lutUploadReleaseFence_) {
        lutUploadBuf_.Reset();
        lutUploadReleaseFence_ = 0u;
    }
}

void RtHdriSky::UpdateAerialPerspective(
    ID3D12GraphicsCommandList* cmdList,
    const RtLightingFrameParams& frameParams,
    uint32_t frameSlot,
    float farDistSourceUnits)
{
    if (!initialized_ || !cmdList || !psoAerialLut_ || !aerialLut_) return;

    BindHeapIfOwned(cmdList);

    D3D12_RESOURCE_BARRIER toUav = MakeTransition(aerialLut_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmdList->ResourceBarrier(1, &toUav);

    const RtExtractedSun sunW = ExtractedSunWorld();
    HdriComputeCbGpu cb{};
    cb.sunDirAndElev = {sunW.directionLocal.x, sunW.directionLocal.y, sunW.directionLocal.z, sunW.angularRadiusRad};
    cb.atmoParams = {settings_.procTurbidity, settings_.procOzoneScale, std::max(RtLuminance(sunW.illuminance), 0.2f), 0.0f};
    cb.passParams = {0u, 0u, 0u, (frameParams.depthParams.z > 0.5f) ? 1u : 0u};
    cb.invViewProj = frameParams.invViewProj;
    cb.cameraAndFar = {frameParams.cameraPosAndTime.x, frameParams.cameraPosAndTime.y, frameParams.cameraPosAndTime.z, farDistSourceUnits};
    const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 31u, &cb, sizeof(cb));

    cmdList->SetComputeRootSignature(computeRootSig_.Get());
    cmdList->SetPipelineState(psoAerialLut_.Get());
    cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
    cmdList->SetComputeRootDescriptorTable(1u, DescGpu(kDescComputeSrvBase));
    cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavAerial));
    cmdList->Dispatch(DivUp(32u, 8u), DivUp(32u, 8u), 32u);

    D3D12_RESOURCE_BARRIER toSrv = MakeTransition(aerialLut_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cmdList->ResourceBarrier(1, &toSrv);
}

void RtHdriSky::RecordSkyBackdrop(
    ID3D12GraphicsCommandList* cmdList,
    D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbv,
    ID3D12Resource* sceneDepth,
    DXGI_FORMAT sceneDepthSrvFormat,
    ID3D12Resource* litOpaqueHdr,
    uint32_t renderWidth,
    uint32_t renderHeight,
    uint32_t frameSlot,
    ID3D12Resource* matMetaNg,
    ID3D12Resource* gbufDiffuseAo,
    ID3D12Resource* gbufNormalRough,
    ID3D12Resource* gbufEmissive)
{
    if (!initialized_ || !cmdList || !psoSkyBackdrop_ || !sceneDepth || !litOpaqueHdr || renderWidth == 0u || renderHeight == 0u) {
        return;
    }

    TransitionTracked(cmdList, diffuseSh9Buf_.Get(), diffuseSh9State_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    const uint32_t slot = frameSlot % RT_FRAME_RING_SLOTS;
    const uint32_t descBase = kDescSkyBase + slot * kDescSkyStride;

    // Write per-slot SRVs (t0..t11) & UAVs (u0, u1) (no hazard across 3-frame ring)
    D3D12_SHADER_RESOURCE_VIEW_DESC depthSrv{};
    depthSrv.Format = (sceneDepthSrvFormat != DXGI_FORMAT_UNKNOWN) ? sceneDepthSrvFormat : DXGI_FORMAT_R32_FLOAT;
    depthSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depthSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depthSrv.Texture2D.MipLevels = 1u;
    device_->CreateShaderResourceView(sceneDepth, &depthSrv, DescCpu(descBase + 0u));

    D3D12_SHADER_RESOURCE_VIEW_DESC envSrv{};
    envSrv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    envSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    envSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    envSrv.Texture2D.MipLevels = 1u;
    device_->CreateShaderResourceView(envMapBackdrop_.Get(), &envSrv, DescCpu(descBase + 1u));

    D3D12_SHADER_RESOURCE_VIEW_DESC metaSrv{};
    metaSrv.Format = DXGI_FORMAT_R32_UINT;
    metaSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    metaSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    metaSrv.Texture2D.MipLevels = 1u;
    device_->CreateShaderResourceView(matMetaNg, &metaSrv, DescCpu(descBase + 2u));

    if (gbufDiffuseAo) {
        D3D12_SHADER_RESOURCE_VIEW_DESC diffSrv{};
        DXGI_FORMAT fmt = gbufDiffuseAo->GetDesc().Format;
        if (fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS) fmt = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        diffSrv.Format = fmt;
        diffSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        diffSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        diffSrv.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(gbufDiffuseAo, &diffSrv, DescCpu(descBase + 3u));
    } else {
        WriteNullTex2DSrv(device_, DescCpu(descBase + 3u), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
    }

    if (gbufNormalRough) {
        D3D12_SHADER_RESOURCE_VIEW_DESC normSrv{};
        normSrv.Format = gbufNormalRough->GetDesc().Format;
        normSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        normSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        normSrv.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(gbufNormalRough, &normSrv, DescCpu(descBase + 4u));
    } else {
        WriteNullTex2DSrv(device_, DescCpu(descBase + 4u), DXGI_FORMAT_R16G16B16A16_FLOAT);
    }

    if (gbufEmissive) {
        D3D12_SHADER_RESOURCE_VIEW_DESC emSrv{};
        emSrv.Format = gbufEmissive->GetDesc().Format;
        emSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        emSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        emSrv.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(gbufEmissive, &emSrv, DescCpu(descBase + 5u));
    } else {
        WriteNullTex2DSrv(device_, DescCpu(descBase + 5u), DXGI_FORMAT_R16G16B16A16_FLOAT);
    }

    {
        D3D12_SHADER_RESOURCE_VIEW_DESC shSrv{};
        shSrv.Format = DXGI_FORMAT_UNKNOWN;
        shSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        shSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        shSrv.Buffer.NumElements = 7u;
        shSrv.Buffer.StructureByteStride = 16u;
        device_->CreateShaderResourceView(diffuseSh9Buf_.Get(), &shSrv, DescCpu(descBase + 6u));
    }

    // The weather layer draws live over the procedural sky.
    const bool live = (settings_.useProcedural || !hasLoadedHdri_) && psoCloudLayer_ && cloudLayerTex_ &&
                      cloudNoiseBuilt_ && cloudLayerWidth_ == (renderWidth + 1u) / 2u &&
                      cloudLayerHeight_ == (renderHeight + 1u) / 2u;

    auto writeTex = [&](uint32_t idx, ID3D12Resource* res, DXGI_FORMAT fmt, bool volume) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = fmt;
        d.ViewDimension = volume ? D3D12_SRV_DIMENSION_TEXTURE3D : D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (volume) d.Texture3D.MipLevels = 1u;
        else d.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(res, &d, DescCpu(idx));
    };
    writeTex(descBase + 7u, cloudShapeTex_.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, true);
    writeTex(descBase + 8u, cloudDetailTex_.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, true);
    writeTex(descBase + 9u, skyViewLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    writeTex(descBase + 10u, transLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    writeTex(descBase + 11u, cloudLayerTex_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, false);

    D3D12_UNORDERED_ACCESS_VIEW_DESC outUav{};
    outUav.Format = litOpaqueHdr->GetDesc().Format;
    outUav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device_->CreateUnorderedAccessView(litOpaqueHdr, nullptr, &outUav, DescCpu(descBase + kDescSkyUav));
    if (cloudLayerTex_) {
        outUav.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        device_->CreateUnorderedAccessView(cloudLayerTex_.Get(), nullptr, &outUav, DescCpu(descBase + kDescSkyUav + 1u));
    } else {
        WriteNullTex2DUav(device_, DescCpu(descBase + kDescSkyUav + 1u), DXGI_FORMAT_R16G16B16A16_FLOAT);
    }

    // Refresh SkyExtra CBV
    const RtFloat3 key = extractedSunLocal_.directionLocal;
    SkyBackdropExtraCbGpu extra{};
    extra.skyExtra = {settings_.saturation, settings_.horizonSoftness, RtKeyIlluminance(settings_), live ? 1.0f : 0.0f};
    extra.skyGround = {settings_.groundAlbedo.x, settings_.groundAlbedo.y, settings_.groundAlbedo.z, settings_.horizonOffset};
    extra.skySunLocal = {key.x, key.y, key.z, extractedSunLocal_.angularRadiusRad};
    extra.skyCloudDims = {cloudLayerWidth_, cloudLayerHeight_, kCloudMarchSteps, 0u};
    extra.clouds = RtBuildCloudParams(settings_, skyTimeSec_);
    if (skyExtraCbMapped_) {
        std::memcpy(skyExtraCbMapped_ + size_t(slot) * kCbAlign, &extra, sizeof(extra));
    }

    BindHeapIfOwned(cmdList);
    cmdList->SetComputeRootSignature(skyBackdropRootSig_.Get());
    cmdList->SetComputeRootConstantBufferView(0u, frameParamsCbv);
    cmdList->SetComputeRootConstantBufferView(1u, HdriParamsCbv(slot));
    cmdList->SetComputeRootConstantBufferView(2u, skyExtraCbUpload_->GetGPUVirtualAddress() + uint64_t(slot) * kCbAlign);
    cmdList->SetComputeRootDescriptorTable(3u, DescGpu(descBase + 0u));
    cmdList->SetComputeRootDescriptorTable(4u, DescGpu(descBase + kDescSkyUav));

    if (live) {
        D3D12_RESOURCE_BARRIER toUav = MakeTransition(cloudLayerTex_.Get(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &toUav);
        cmdList->SetPipelineState(psoCloudLayer_.Get());
        cmdList->Dispatch(DivUp(cloudLayerWidth_, 8u), DivUp(cloudLayerHeight_, 8u), 1u);
        D3D12_RESOURCE_BARRIER toSrv = MakeTransition(cloudLayerTex_.Get(),
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &toSrv);
    }

    cmdList->SetPipelineState(psoSkyBackdrop_.Get());
    cmdList->Dispatch(DivUp(renderWidth, 8u), DivUp(renderHeight, 8u), 1u);
}

void RtHdriSky::RecordPostProcess(
    ID3D12GraphicsCommandList* cmdList,
    D3D12_GPU_VIRTUAL_ADDRESS frameParamsCbv,
    const RtLightingFrameParams& frameParams,
    ID3D12Resource* hdrInput,
    ID3D12Resource* postOutputShared,
    D3D12_RESOURCE_STATES postOutputInitialState,
    uint32_t renderWidth,
    uint32_t renderHeight,
    uint32_t frameSlot)
{
    if (!initialized_ || !cmdList || !hdrInput || !postOutputShared || renderWidth == 0u || renderHeight == 0u) {
        return;
    }

    if (renderWidth != renderWidth_ || renderHeight != renderHeight_ || !bloomMips_[0]) {
        if (!OnResize(renderWidth, renderHeight)) return;
    }

    const uint32_t slot = frameSlot % RT_FRAME_RING_SLOTS;
    const uint32_t frameDescBase = kDescPostFrameBase + slot * kDescPostFrameStride;

    // Populate per-slot main post SRV table (t0..t4)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = hdrInput->GetDesc().Format;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(hdrInput, &d, DescCpu(frameDescBase + 0u));

        d.Format = DXGI_FORMAT_R11G11B10_FLOAT;
        device_->CreateShaderResourceView(bloomMips_[0].Get(), &d, DescCpu(frameDescBase + 1u));
        device_->CreateShaderResourceView(bloomMips_[1].Get(), &d, DescCpu(frameDescBase + 2u));

        D3D12_SHADER_RESOURCE_VIEW_DESC expSrv{};
        expSrv.Format = DXGI_FORMAT_UNKNOWN;
        expSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        expSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        expSrv.Buffer.NumElements = 1u;
        expSrv.Buffer.StructureByteStride = 16u;
        device_->CreateShaderResourceView(exposureStateBuf_.Get(), &expSrv, DescCpu(frameDescBase + 3u));

        if (hasGradeLut3D_ && gradeLut3D_) {
            D3D12_SHADER_RESOURCE_VIEW_DESC lutSrv{};
            lutSrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            lutSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            lutSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            lutSrv.Texture3D.MipLevels = 1u;
            device_->CreateShaderResourceView(gradeLut3D_.Get(), &lutSrv, DescCpu(frameDescBase + 4u));
        } else {
            WriteNullTex3DSrv(device_, DescCpu(frameDescBase + 4u), DXGI_FORMAT_R8G8B8A8_UNORM);
        }
    }

    // Populate per-slot main post UAV table (u0..u2)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC outUav{};
        outUav.Format = postOutputShared->GetDesc().Format;
        outUav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device_->CreateUnorderedAccessView(postOutputShared, nullptr, &outUav, DescCpu(frameDescBase + 5u));

        D3D12_UNORDERED_ACCESS_VIEW_DESC histUav{};
        histUav.Format = DXGI_FORMAT_R32_UINT;
        histUav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        histUav.Buffer.NumElements = 256u;
        device_->CreateUnorderedAccessView(histogramBuf_.Get(), nullptr, &histUav, DescCpu(frameDescBase + 6u));

        D3D12_UNORDERED_ACCESS_VIEW_DESC expUav{};
        expUav.Format = DXGI_FORMAT_UNKNOWN;
        expUav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        expUav.Buffer.NumElements = 1u;
        expUav.Buffer.StructureByteStride = 16u;
        device_->CreateUnorderedAccessView(exposureStateBuf_.Get(), nullptr, &expUav, DescCpu(frameDescBase + 7u));
    }

    const bool cameraCut = (frameParams.modeAndFlags.z & RT_DIRTY_CAMERA_CUT) != 0u;
    const bool resetExp = exposureNeedsReset_ || cameraCut;
    exposureNeedsReset_ = false;

    uint32_t postFlags = 0u;
    if (settings_.autoExposure) postFlags |= kPostFlagAutoExposure;
    if (resetExp) postFlags |= kPostFlagResetHistory;
    if (hasGradeLut3D_) postFlags |= kPostFlagHas3DLut;
    if (settings_.preserveGameplayGrading) postFlags |= kPostFlagPreserveGrading;

    const float manualScale = RtPhysicalCameraExposure(
        settings_.manualApertureF, settings_.manualShutterSec, settings_.manualIso, 0.0f);

    // Paused-demo orbit safeguard (#325 P1-1 / #328):
    // When game dt == 0 (paused demo), pass wall-clock realDt in dtOverride ONLY while
    // the camera is orbiting/moving so exposure adapts smoothly across dark<->bright views,
    // while keeping dt == 0 (100% locked exposure) when paused and stationary.
    const auto nowSteady = std::chrono::steady_clock::now();
    float realDt = 1.0f / 60.0f;
    if (hasPrevPostCamera_) {
        const float elapsed = std::chrono::duration<float>(nowSteady - lastPostTime_).count();
        if (std::isfinite(elapsed) && elapsed > 1e-4f) {
            realDt = RtClamp(elapsed, 0.001f, 0.1f);
        }
    }
    const RtFloat3 curPos = {
        frameParams.cameraPosAndTime.x,
        frameParams.cameraPosAndTime.y,
        frameParams.cameraPosAndTime.z,
    };
    const RtFloat3 curFwd = RtNormalize3({
        frameParams.cameraForwardAndFov.x,
        frameParams.cameraForwardAndFov.y,
        frameParams.cameraForwardAndFov.z,
    });
    bool cameraMoved = !hasPrevPostCamera_;
    if (hasPrevPostCamera_) {
        const float dx = curPos.x - prevPostCamPos_.x;
        const float dy = curPos.y - prevPostCamPos_.y;
        const float dz = curPos.z - prevPostCamPos_.z;
        const float distSq = dx * dx + dy * dy + dz * dz;
        const float fwdDot = RtDot3(curFwd, prevPostCamFwd_);
        cameraMoved = (distSq > 1e-4f) || (fwdDot < 0.99995f);
    }
    prevPostCamPos_ = curPos;
    prevPostCamFwd_ = curFwd;
    hasPrevPostCamera_ = true;
    lastPostTime_ = nowSteady;

    const float frameDt = frameParams.prevCameraPosAndDt.w;
    const float dtOverride = (frameDt <= 1e-6f && cameraMoved) ? realDt : 0.0f;

    PostProcessCbGpu baseCb{};
    baseCb.exposureCfg0 = {settings_.autoExpLowPct, settings_.autoExpHighPct, settings_.autoExpPartialRefLog2, settings_.autoExpPartialStrength};
    baseCb.exposureCfg1 = {settings_.autoExpBrightSpeed, settings_.autoExpDarkSpeed, settings_.autoExpMinScale, settings_.autoExpMaxScale};
    baseCb.exposureCfg2 = {manualScale, settings_.exposureCompensationEv, dtOverride, AsFloat(postFlags)};
    baseCb.bloomCfg = {settings_.bloomThreshold, settings_.bloomKnee, 1.35f, 0.62f};
    baseCb.gradeCfg = {settings_.contrast, settings_.postSaturation, settings_.vignette, hasGradeLut3D_ ? 1.0f : 0.0f};
    const float gradeScale = std::exp2(settings_.gradeExposureEv);
    baseCb.gradeTint = {settings_.gradeTint.x * gradeScale, settings_.gradeTint.y * gradeScale, settings_.gradeTint.z * gradeScale, 0.0f};
    baseCb.passDims = {renderWidth, renderHeight, renderWidth, renderHeight};

    auto writePostCb = [&](uint32_t subIdx, const PostProcessCbGpu& cb) -> D3D12_GPU_VIRTUAL_ADDRESS {
        const size_t cbIdx = size_t(slot) * kPostCbSubPasses + size_t(subIdx);
        if (postCbMapped_) {
            std::memcpy(postCbMapped_ + cbIdx * kCbAlign, &cb, sizeof(cb));
        }
        return postCbUpload_->GetGPUVirtualAddress() + uint64_t(cbIdx) * kCbAlign;
    };

    BindHeapIfOwned(cmdList);
    cmdList->SetComputeRootSignature(postProcessRootSig_.Get());
    cmdList->SetComputeRootConstantBufferView(0u, frameParamsCbv);
    cmdList->SetComputeRootConstantBufferView(1u, HdriParamsCbv(slot));

    uint32_t cbCursor = 0u;

    // 1. LuminanceHistogramCS (256 bins over [-12, +14] EV)
    if (psoLumHistogram_) {
        TransitionTracked(cmdList, histogramBuf_.Get(), histogramState_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = writePostCb(cbCursor++, baseCb);
        cmdList->SetPipelineState(psoLumHistogram_.Get());
        cmdList->SetComputeRootConstantBufferView(2u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(3u, DescGpu(frameDescBase + 0u));
        cmdList->SetComputeRootDescriptorTable(4u, DescGpu(frameDescBase + 5u));
        cmdList->Dispatch(DivUp(renderWidth, 16u), DivUp(renderHeight, 16u), 1u);

        D3D12_RESOURCE_BARRIER b = MakeUavBarrier(histogramBuf_.Get());
        cmdList->ResourceBarrier(1, &b);
    }

    // 2. ExposureAdaptCS (trimmed percentile + Krawczyk PartialMeter + UE Adapt; clears histogram in-place)
    if (psoExposureAdapt_) {
        TransitionTracked(cmdList, histogramBuf_.Get(), histogramState_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        TransitionTracked(cmdList, exposureStateBuf_.Get(), exposureState_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = writePostCb(cbCursor++, baseCb);
        cmdList->SetPipelineState(psoExposureAdapt_.Get());
        cmdList->SetComputeRootConstantBufferView(2u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(3u, DescGpu(frameDescBase + 0u));
        cmdList->SetComputeRootDescriptorTable(4u, DescGpu(frameDescBase + 5u));
        cmdList->Dispatch(1u, 1u, 1u);
    }

    // Transition exposureStateBuf_ -> SRV for BloomPrefilterKarisCS & TonemapAndGradeCS
    TransitionTracked(cmdList, exposureStateBuf_.Get(), exposureState_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // 3. 6-Mip Karis/Jimenez Bloom Downsample + Tent Upsample Chain
    const bool runBloom = (settings_.bloomMix > 1e-4f || settings_.halationStrength > 1e-4f) &&
                          psoBloomPrefilter_ && psoBloomDownsample_ && psoBloomUpsample_;
    if (runBloom) {
        // 3a. Prefilter + Karis average: hdrInput -> bloomMips_[0]
        {
            D3D12_RESOURCE_BARRIER toUav = MakeTransition(
                bloomMips_[0].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmdList->ResourceBarrier(1, &toUav);

            PostProcessCbGpu cb = baseCb;
            cb.passDims = {renderWidth, renderHeight, bloomWidths_[0], bloomHeights_[0]};
            const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = writePostCb(cbCursor++, cb);

            cmdList->SetPipelineState(psoBloomPrefilter_.Get());
            cmdList->SetComputeRootConstantBufferView(2u, cbAddr);
            cmdList->SetComputeRootDescriptorTable(3u, DescGpu(frameDescBase + 0u));
            cmdList->SetComputeRootDescriptorTable(4u, DescGpu(kDescPostBloomBase + 0u * kDescPostBloomStride + 5u));
            cmdList->Dispatch(DivUp(bloomWidths_[0], 8u), DivUp(bloomHeights_[0], 8u), 1u);

            D3D12_RESOURCE_BARRIER toSrv = MakeTransition(
                bloomMips_[0].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmdList->ResourceBarrier(1, &toSrv);
        }

        // 3b. Downsample mips 1..5
        cmdList->SetPipelineState(psoBloomDownsample_.Get());
        for (uint32_t m = 1u; m < kBloomMipCount; ++m) {
            D3D12_RESOURCE_BARRIER toUav = MakeTransition(
                bloomMips_[m].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmdList->ResourceBarrier(1, &toUav);

            PostProcessCbGpu cb = baseCb;
            cb.passDims = {bloomWidths_[m - 1u], bloomHeights_[m - 1u], bloomWidths_[m], bloomHeights_[m]};
            const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = writePostCb(cbCursor++, cb);

            cmdList->SetComputeRootConstantBufferView(2u, cbAddr);
            cmdList->SetComputeRootDescriptorTable(3u, DescGpu(kDescPostBloomBase + (m - 1u) * kDescPostBloomStride + 0u));
            cmdList->SetComputeRootDescriptorTable(4u, DescGpu(kDescPostBloomBase + m * kDescPostBloomStride + 5u));
            cmdList->Dispatch(DivUp(bloomWidths_[m], 8u), DivUp(bloomHeights_[m], 8u), 1u);

            D3D12_RESOURCE_BARRIER toSrv = MakeTransition(
                bloomMips_[m].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmdList->ResourceBarrier(1, &toSrv);
        }

        // 3c. Progressive 3x3 tent upsample mips 4..0
        cmdList->SetPipelineState(psoBloomUpsample_.Get());
        for (int m = int(kBloomMipCount) - 2; m >= 0; --m) {
            const uint32_t dstM = uint32_t(m);
            const uint32_t srcM = dstM + 1u;
            D3D12_RESOURCE_BARRIER toUav = MakeTransition(
                bloomMips_[dstM].Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmdList->ResourceBarrier(1, &toUav);

            PostProcessCbGpu cb = baseCb;
            cb.passDims = {bloomWidths_[srcM], bloomHeights_[srcM], bloomWidths_[dstM], bloomHeights_[dstM]};
            const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = writePostCb(cbCursor++, cb);

            cmdList->SetComputeRootConstantBufferView(2u, cbAddr);
            cmdList->SetComputeRootDescriptorTable(3u, DescGpu(kDescPostBloomBase + srcM * kDescPostBloomStride + 0u));
            cmdList->SetComputeRootDescriptorTable(4u, DescGpu(kDescPostBloomBase + dstM * kDescPostBloomStride + 5u));
            cmdList->Dispatch(DivUp(bloomWidths_[dstM], 8u), DivUp(bloomHeights_[dstM], 8u), 1u);

            D3D12_RESOURCE_BARRIER toSrv = MakeTransition(
                bloomMips_[dstM].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmdList->ResourceBarrier(1, &toSrv);
        }
    }

    // 4. TonemapAndGradeCS -> postOutputShared (R10G10B10A2_UNORM linear [0, 1])
    if (postOutputInitialState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
        D3D12_RESOURCE_BARRIER toUav = MakeTransition(
            postOutputShared, postOutputInitialState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &toUav);
    }

    if (psoTonemapGrade_) {
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = writePostCb(cbCursor++, baseCb);
        cmdList->SetPipelineState(psoTonemapGrade_.Get());
        cmdList->SetComputeRootConstantBufferView(2u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(3u, DescGpu(frameDescBase + 0u));
        cmdList->SetComputeRootDescriptorTable(4u, DescGpu(frameDescBase + 5u));
        cmdList->Dispatch(DivUp(renderWidth, 8u), DivUp(renderHeight, 8u), 1u);
    }

    // 5. Transition postOutputShared -> COMMON (ready for D3D11 DisplayBlitPS) & exposureStateBuf_ -> UAV
    {
        D3D12_RESOURCE_BARRIER outCommon = MakeTransition(
            postOutputShared, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
        cmdList->ResourceBarrier(1, &outCommon);
    }
    TransitionTracked(cmdList, exposureStateBuf_.Get(), exposureState_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

void RtHdriSky::WriteExternalIblSrvs(D3D12_CPU_DESCRIPTOR_HANDLE firstCpuHandle, UINT descriptorSize) const {
    if (!initialized_ || !device_) return;

    auto at = [&](uint32_t i) -> D3D12_CPU_DESCRIPTOR_HANDLE {
        D3D12_CPU_DESCRIPTOR_HANDLE h = firstCpuHandle;
        h.ptr += SIZE_T(i) * SIZE_T(descriptorSize);
        return h;
    };

    // [0] EnvMap_Lighting (Texture2D RGBA16F)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(envMapLighting_.Get(), &d, at(0u));
        device_->CreateShaderResourceView(envMapBackdrop_.Get(), &d, at(1u));
    }

    // [2] EnvConditionalCdf (Texture2D R32_FLOAT)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(envCondCdf_.Get(), &d, at(2u));
    }

    // [3] EnvMarginalCdf (Buffer<float>, 257 elements)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Buffer.NumElements = kRtCdfHeight + 1u;
        device_->CreateShaderResourceView(envMarginalCdf_.Get(), &d, at(3u));
    }

    // [4] EnvSpecularCube (TextureCube RGBA16F, 7 mips)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.TextureCube.MipLevels = kRtSpecularCubeMips;
        device_->CreateShaderResourceView(envSpecularCube_.Get(), &d, at(4u));
    }

    // [5] BrdfLut (Texture2D RG16F)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R16G16_FLOAT;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(brdfLut_.Get(), &d, at(5u));
    }

    // [6] DiffuseSh9 (StructuredBuffer<float4>, 7 elements)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Buffer.NumElements = 7u;
        d.Buffer.StructureByteStride = 16u;
        device_->CreateShaderResourceView(diffuseSh9Buf_.Get(), &d, at(6u));
    }

    // [7] AerialPerspectiveLut (Texture3D RGBA16F, 32x32x32)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture3D.MipLevels = 1u;
        device_->CreateShaderResourceView(aerialLut_.Get(), &d, at(7u));
    }
}

bool RtHdriSky::CreateRootSignatures() {
    auto serializeAndCreate = [&](const D3D12_ROOT_SIGNATURE_DESC& desc,
                                  Microsoft::WRL::ComPtr<ID3D12RootSignature>& outSig,
                                  const char* label) -> bool {
        Microsoft::WRL::ComPtr<ID3DBlob> sigBlob, errBlob;
        HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
        if (FAILED(hr)) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastError_ = std::string("Failed to serialize root signature ") + label;
            if (errBlob && errBlob->GetBufferPointer()) {
                lastError_ += ": ";
                lastError_.append(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
            }
            return false;
        }
        hr = device_->CreateRootSignature(0u, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&outSig));
        if (FAILED(hr)) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastError_ = std::string("Failed to create root signature ") + label;
            return false;
        }
        return true;
    };

    // 1. Compute root signature (RtHdriCompute.hlsl: b0, t0..t9, u0..u7, s0=wrap/clamp, s1=clamp, s2=wrap)
    {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 10u;
        srvRange.BaseShaderRegister = 0u;
        srvRange.RegisterSpace = 0u;
        srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 8u;
        uavRange.BaseShaderRegister = 0u;
        uavRange.RegisterSpace = 0u;
        uavRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor = {0u, 0u};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1u, &srvRange};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {1u, &uavRange};
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_STATIC_SAMPLER_DESC samplers[3]{};
        samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[0].ShaderRegister = 0u;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        samplers[1] = samplers[0];
        samplers[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[1].ShaderRegister = 1u;

        samplers[2] = samplers[0];
        samplers[2].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[2].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[2].ShaderRegister = 2u;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 3u;
        desc.pParameters = params;
        desc.NumStaticSamplers = 3u;
        desc.pStaticSamplers = samplers;
        if (!serializeAndCreate(desc, computeRootSig_, "RtHdriCompute")) return false;
    }

    // 2. SkyBackdrop root signature (RtSkyBackdrop.hlsl: b0, b1, b2, t0..t11, u0, u1, s0, s1, s2)
    {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 12u;
        srvRange.BaseShaderRegister = 0u;
        srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 2u;
        uavRange.BaseShaderRegister = 0u;
        uavRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_ROOT_PARAMETER params[5]{};
        for (UINT i = 0u; i < 3u; ++i) {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor = {i, 0u};
            params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable = {1u, &srvRange};
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[4].DescriptorTable = {1u, &uavRange};
        params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_STATIC_SAMPLER_DESC samplers[3]{};
        samplers[0].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[0].MaxLOD = D3D12_FLOAT32_MAX;
        samplers[0].ShaderRegister = 0u;
        samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        samplers[1] = samplers[0];
        samplers[1].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[1].ShaderRegister = 1u;

        samplers[2] = samplers[0];
        samplers[2].AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[2].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[2].ShaderRegister = 2u;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 5u;
        desc.pParameters = params;
        desc.NumStaticSamplers = 3u;
        desc.pStaticSamplers = samplers;
        if (!serializeAndCreate(desc, skyBackdropRootSig_, "RtSkyBackdrop")) return false;
    }

    // 3. PostProcess root signature (RtPostProcess.hlsl: b0, b1, b2, t0..t4, u0..u2, s0)
    {
        D3D12_DESCRIPTOR_RANGE srvRange{};
        srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        srvRange.NumDescriptors = 5u;
        srvRange.BaseShaderRegister = 0u;
        srvRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_DESCRIPTOR_RANGE uavRange{};
        uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        uavRange.NumDescriptors = 3u;
        uavRange.BaseShaderRegister = 0u;
        uavRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_ROOT_PARAMETER params[5]{};
        for (UINT i = 0u; i < 3u; ++i) {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor = {i, 0u};
            params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[3].DescriptorTable = {1u, &srvRange};
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[4].DescriptorTable = {1u, &uavRange};
        params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = 0u;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 5u;
        desc.pParameters = params;
        desc.NumStaticSamplers = 1u;
        desc.pStaticSamplers = &sampler;
        if (!serializeAndCreate(desc, postProcessRootSig_, "RtPostProcess")) return false;
    }

    return true;
}

bool RtHdriSky::CreateComputePso(
    ID3D12RootSignature* rootSig,
    RtShaderBlobView blob,
    Microsoft::WRL::ComPtr<ID3D12PipelineState>& outPso,
    const char* name)
{
    if (!blob.Valid()) {
        outPso.Reset();
        return true; // Allow partial initialization during progressive bring-up
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rootSig;
    desc.CS.pShaderBytecode = blob.data;
    desc.CS.BytecodeLength = blob.size;
    if (FAILED(device_->CreateComputePipelineState(&desc, IID_PPV_ARGS(&outPso)))) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastError_ = std::string("CreateComputePipelineState failed for ") + name;
        return false;
    }
    return true;
}

bool RtHdriSky::CreatePipelines(const RtHdriShaderBytecode& s) {
    return CreateComputePso(computeRootSig_.Get(), s.hillaireTransmittance, psoHillaireTrans_, "HillaireTransmittanceCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hillaireMultiScatter,  psoHillaireMultiScat_, "HillaireMultiScatterCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hillaireSkyView,       psoHillaireSkyView_, "HillaireSkyViewCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hillaireBakeEquirect,  psoHillaireBake_, "HillaireBakeEquirectCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hdriDownsampleFp32,    psoDownsampleFp32_, "HdriDownsampleFp32CS") &&
           CreateComputePso(computeRootSig_.Get(), s.sunPeakReduce,         psoSunPeakReduce_, "SunPeakReduceCS") &&
           CreateComputePso(computeRootSig_.Get(), s.sunCluster,            psoSunCluster_, "SunClusterCS") &&
           CreateComputePso(computeRootSig_.Get(), s.sunSubtractAndQuantize,psoSunSubtract_, "SunSubtractAndQuantizeCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hdriBuildCdfRow,       psoBuildCdfRow_, "HdriBuildCdfRowCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hdriBuildCdfMarginal,  psoBuildCdfMarginal_, "HdriBuildCdfMarginalCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hdriPrefilterGgx,      psoPrefilterGgx_, "HdriPrefilterGgxCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hdriBrdfLut,           psoBrdfLut_, "HdriBrdfLutCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hdriIrradianceSh,      psoIrradianceSh_, "HdriIrradianceShCS") &&
           CreateComputePso(computeRootSig_.Get(), s.hillaireAerialLut,     psoAerialLut_, "HillaireAerialLutCS") &&
           CreateComputePso(computeRootSig_.Get(), s.cloudNoiseShape,       psoCloudNoiseShape_, "CloudNoiseShapeCS") &&
           CreateComputePso(computeRootSig_.Get(), s.cloudNoiseDetail,      psoCloudNoiseDetail_, "CloudNoiseDetailCS") &&
           CreateComputePso(skyBackdropRootSig_.Get(), s.skyBackdrop,       psoSkyBackdrop_, "SkyBackdropCS") &&
           CreateComputePso(skyBackdropRootSig_.Get(), s.cloudLayer,        psoCloudLayer_, "CloudLayerCS") &&
           CreateComputePso(postProcessRootSig_.Get(), s.luminanceHistogram,psoLumHistogram_, "LuminanceHistogramCS") &&
           CreateComputePso(postProcessRootSig_.Get(), s.exposureAdapt,     psoExposureAdapt_, "ExposureAdaptCS") &&
           CreateComputePso(postProcessRootSig_.Get(), s.bloomPrefilterKaris,psoBloomPrefilter_, "BloomPrefilterKarisCS") &&
           CreateComputePso(postProcessRootSig_.Get(), s.bloomDownsample,   psoBloomDownsample_, "BloomDownsampleCS") &&
           CreateComputePso(postProcessRootSig_.Get(), s.bloomUpsampleTent, psoBloomUpsample_, "BloomUpsampleTentCS") &&
           CreateComputePso(postProcessRootSig_.Get(), s.tonemapAndGrade,   psoTonemapGrade_, "TonemapAndGradeCS");
}

bool RtHdriSky::CreatePersistentResources() {
    const D3D12_RESOURCE_FLAGS uavFlag = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const D3D12_RESOURCE_STATES srvInit = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    transLut_        = CreateDefaultTex2D(256u, 64u, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, uavFlag, srvInit);
    multiScatLut_    = CreateDefaultTex2D(32u, 32u, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, uavFlag, srvInit);
    skyViewLut_      = CreateDefaultTex2D(256u, 128u, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, uavFlag, srvInit);
    envMapLighting_  = CreateDefaultTex2D(kRtLightingWidth, kRtLightingHeight, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, uavFlag, srvInit);
    envMapBackdrop_  = CreateDefaultTex2D(kBackdropWidth, kBackdropHeight, 1u, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, uavFlag, srvInit);
    envCondCdf_      = CreateDefaultTex2D(kRtCdfWidth, kRtCdfHeight, 1u, 1u, DXGI_FORMAT_R32_FLOAT, uavFlag, srvInit);
    envRowSums_      = CreateBuffer(uint64_t(kRtCdfHeight + 1u) * 4u, D3D12_HEAP_TYPE_DEFAULT, uavFlag, D3D12_RESOURCE_STATE_COMMON);
    envMarginalCdf_  = CreateBuffer(uint64_t(kRtCdfHeight + 1u) * 4u, D3D12_HEAP_TYPE_DEFAULT, uavFlag, D3D12_RESOURCE_STATE_COMMON);
    envSpecularCube_ = CreateDefaultTex2D(kRtSpecularCubeSize, kRtSpecularCubeSize, 6u, uint16_t(kRtSpecularCubeMips), DXGI_FORMAT_R16G16B16A16_FLOAT, uavFlag, srvInit);
    brdfLut_         = CreateDefaultTex2D(256u, 256u, 1u, 1u, DXGI_FORMAT_R16G16_FLOAT, uavFlag, srvInit);
    diffuseSh9Buf_   = CreateBuffer(7u * 16u, D3D12_HEAP_TYPE_DEFAULT, uavFlag, D3D12_RESOURCE_STATE_COMMON);
    sunExtractBuf_   = CreateBuffer(4u * 16u, D3D12_HEAP_TYPE_DEFAULT, uavFlag, D3D12_RESOURCE_STATE_COMMON);
    cloudShapeTex_   = CreateDefaultTex3D(kCloudShapeSize, kCloudShapeSize, uint16_t(kCloudShapeSize),
                                          DXGI_FORMAT_R8G8B8A8_UNORM, uavFlag, srvInit);
    cloudDetailTex_  = CreateDefaultTex3D(kCloudDetailSize, kCloudDetailSize, uint16_t(kCloudDetailSize),
                                          DXGI_FORMAT_R8G8B8A8_UNORM, uavFlag, srvInit);
    aerialLut_       = CreateDefaultTex3D(32u, 32u, 32u, DXGI_FORMAT_R16G16B16A16_FLOAT, uavFlag, srvInit);
    gradeLut3D_      = CreateDefaultTex3D(33u, 33u, 33u, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE, srvInit);

    histogramBuf_     = CreateBuffer(256u * 4u, D3D12_HEAP_TYPE_DEFAULT, uavFlag, D3D12_RESOURCE_STATE_COMMON);
    exposureStateBuf_ = CreateBuffer(16u, D3D12_HEAP_TYPE_DEFAULT, uavFlag, D3D12_RESOURCE_STATE_COMMON);

    computeCbUpload_    = CreateBuffer(uint64_t(RT_FRAME_RING_SLOTS) * kComputeCbSlots * kCbAlign, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    hdriParamsCbUpload_ = CreateBuffer(uint64_t(RT_FRAME_RING_SLOTS) * kCbAlign, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    skyExtraCbUpload_   = CreateBuffer(uint64_t(RT_FRAME_RING_SLOTS) * kCbAlign, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    postCbUpload_       = CreateBuffer(uint64_t(RT_FRAME_RING_SLOTS) * kPostCbSubPasses * kCbAlign, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);

    if (!transLut_ || !multiScatLut_ || !skyViewLut_ || !envMapLighting_ || !envMapBackdrop_ ||
        !envCondCdf_ || !envRowSums_ || !envMarginalCdf_ || !envSpecularCube_ || !brdfLut_ ||
        !diffuseSh9Buf_ || !sunExtractBuf_ || !aerialLut_ || !gradeLut3D_ ||
        !cloudShapeTex_ || !cloudDetailTex_ ||
        !histogramBuf_ || !exposureStateBuf_ ||
        !computeCbUpload_ || !hdriParamsCbUpload_ || !skyExtraCbUpload_ || !postCbUpload_) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastError_ = "Failed creating persistent DX12 HDRI/IBL resources";
        return false;
    }

    D3D12_RANGE emptyRead{0u, 0u};
    if (FAILED(computeCbUpload_->Map(0, &emptyRead, reinterpret_cast<void**>(&computeCbMapped_))) ||
        FAILED(hdriParamsCbUpload_->Map(0, &emptyRead, reinterpret_cast<void**>(&hdriParamsCbMapped_))) ||
        FAILED(skyExtraCbUpload_->Map(0, &emptyRead, reinterpret_cast<void**>(&skyExtraCbMapped_))) ||
        FAILED(postCbUpload_->Map(0, &emptyRead, reinterpret_cast<void**>(&postCbMapped_)))) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lastError_ = "Failed mapping DX12 upload CB pools";
        return false;
    }

    return true;
}

bool RtHdriSky::CreateBloomResources(uint32_t renderWidth, uint32_t renderHeight) {
    ReleaseBloomResources();

    uint32_t w = std::max(renderWidth / 2u, 1u);
    uint32_t h = std::max(renderHeight / 2u, 1u);
    for (uint32_t m = 0u; m < kBloomMipCount; ++m) {
        bloomWidths_[m] = w;
        bloomHeights_[m] = h;
        bloomMips_[m] = CreateDefaultTex2D(
            w, h, 1u, 1u, DXGI_FORMAT_R11G11B10_FLOAT,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (!bloomMips_[m]) {
            ReleaseBloomResources();
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastError_ = "Failed creating 6-mip bloom pyramid";
            return false;
        }

        const uint32_t base = kDescPostBloomBase + m * kDescPostBloomStride;
        WriteNullTex2DSrv(device_, DescCpu(base + 0u), DXGI_FORMAT_R16G16B16A16_FLOAT);

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R11G11B10_FLOAT;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(bloomMips_[m].Get(), &srv, DescCpu(base + 1u));
        device_->CreateShaderResourceView(bloomMips_[m].Get(), &srv, DescCpu(base + 2u));

        D3D12_SHADER_RESOURCE_VIEW_DESC expSrv{};
        expSrv.Format = DXGI_FORMAT_UNKNOWN;
        expSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        expSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        expSrv.Buffer.NumElements = 1u;
        expSrv.Buffer.StructureByteStride = 16u;
        device_->CreateShaderResourceView(exposureStateBuf_.Get(), &expSrv, DescCpu(base + 3u));
        WriteNullTex3DSrv(device_, DescCpu(base + 4u), DXGI_FORMAT_R8G8B8A8_UNORM);

        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_R11G11B10_FLOAT;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device_->CreateUnorderedAccessView(bloomMips_[m].Get(), nullptr, &uav, DescCpu(base + 5u));
        WriteNullTypedBufUav(device_, DescCpu(base + 6u), DXGI_FORMAT_R32_UINT);
        WriteNullStructBufUav(device_, DescCpu(base + 7u));

        w = std::max(w / 2u, 1u);
        h = std::max(h / 2u, 1u);
    }
    return true;
}

void RtHdriSky::ReleaseBloomResources() {
    for (uint32_t m = 0u; m < kBloomMipCount; ++m) {
        bloomMips_[m].Reset();
        bloomWidths_[m] = 0u;
        bloomHeights_[m] = 0u;
        if (device_ && activeDescHeap_) {
            const uint32_t base = kDescPostBloomBase + m * kDescPostBloomStride;
            WriteNullTex2DSrv(device_, DescCpu(base + 0u), DXGI_FORMAT_R16G16B16A16_FLOAT);
            WriteNullTex2DSrv(device_, DescCpu(base + 1u), DXGI_FORMAT_R11G11B10_FLOAT);
            WriteNullTex2DSrv(device_, DescCpu(base + 2u), DXGI_FORMAT_R11G11B10_FLOAT);
            WriteNullBufferSrv(device_, DescCpu(base + 3u), DXGI_FORMAT_R32_FLOAT);
            WriteNullTex3DSrv(device_, DescCpu(base + 4u), DXGI_FORMAT_R8G8B8A8_UNORM);
            WriteNullTex2DUav(device_, DescCpu(base + 5u), DXGI_FORMAT_R11G11B10_FLOAT);
            WriteNullTypedBufUav(device_, DescCpu(base + 6u), DXGI_FORMAT_R32_UINT);
            WriteNullStructBufUav(device_, DescCpu(base + 7u));
        }
    }
}

void RtHdriSky::RefreshStaticDescriptors() {
    // 1. Compute SRV table [0..7]
    WriteNullTex2DSrv(device_, DescCpu(kDescComputeSrvBase + 0u), DXGI_FORMAT_R32G32B32A32_FLOAT);
    WriteNullTex2DSrv(device_, DescCpu(kDescComputeSrvBase + 1u), DXGI_FORMAT_R32G32B32A32_FLOAT);

    auto makeTex2DSrv = [&](uint32_t idx, ID3D12Resource* res, DXGI_FORMAT fmt) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = fmt;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture2D.MipLevels = 1u;
        device_->CreateShaderResourceView(res, &d, DescCpu(idx));
    };
    makeTex2DSrv(kDescComputeSrvBase + 2u, transLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    makeTex2DSrv(kDescComputeSrvBase + 3u, multiScatLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    makeTex2DSrv(kDescComputeSrvBase + 4u, skyViewLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    makeTex2DSrv(kDescComputeSrvBase + 5u, envMapLighting_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    {
        D3D12_SHADER_RESOURCE_VIEW_DESC sunSrv{};
        sunSrv.Format = DXGI_FORMAT_UNKNOWN;
        sunSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sunSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sunSrv.Buffer.NumElements = 4u;
        sunSrv.Buffer.StructureByteStride = 16u;
        device_->CreateShaderResourceView(sunExtractBuf_.Get(), &sunSrv, DescCpu(kDescComputeSrvBase + 6u));

        D3D12_SHADER_RESOURCE_VIEW_DESC rowSrv{};
        rowSrv.Format = DXGI_FORMAT_R32_FLOAT;
        rowSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        rowSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        rowSrv.Buffer.NumElements = kRtCdfHeight + 1u;
        device_->CreateShaderResourceView(envRowSums_.Get(), &rowSrv, DescCpu(kDescComputeSrvBase + 7u));
    }

    auto makeTex3DSrv = [&](uint32_t idx, ID3D12Resource* res) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Texture3D.MipLevels = 1u;
        device_->CreateShaderResourceView(res, &d, DescCpu(idx));
    };
    makeTex3DSrv(kDescComputeSrvBase + 8u, cloudShapeTex_.Get());
    makeTex3DSrv(kDescComputeSrvBase + 9u, cloudDetailTex_.Get());

    // Helper to fill an 8-descriptor compute UAV table (u0..u7) with valid null views first
    auto initNullUavTable = [&](uint32_t base) {
        WriteNullTex2DUav(device_, DescCpu(base + 0u), DXGI_FORMAT_R16G16B16A16_FLOAT);
        WriteNullTex2DUav(device_, DescCpu(base + 1u), DXGI_FORMAT_R16G16B16A16_FLOAT);
        WriteNullTex2DUav(device_, DescCpu(base + 2u), DXGI_FORMAT_R32_FLOAT);
        WriteNullTex2DArrayUav(device_, DescCpu(base + 3u));
        WriteNullTex3DUav(device_, DescCpu(base + 4u));
        WriteNullStructBufUav(device_, DescCpu(base + 5u));
        WriteNullTypedBufUav(device_, DescCpu(base + 6u), DXGI_FORMAT_R32_FLOAT);
        WriteNullTypedBufUav(device_, DescCpu(base + 7u), DXGI_FORMAT_R32_UINT);
    };

    auto makeTex2DUav = [&](uint32_t idx, ID3D12Resource* res, DXGI_FORMAT fmt) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = fmt;
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device_->CreateUnorderedAccessView(res, nullptr, &d, DescCpu(idx));
    };

    initNullUavTable(kDescUavTrans);
    makeTex2DUav(kDescUavTrans + 0u, transLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    initNullUavTable(kDescUavMultiScat);
    makeTex2DUav(kDescUavMultiScat + 0u, multiScatLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    initNullUavTable(kDescUavSkyView);
    makeTex2DUav(kDescUavSkyView + 0u, skyViewLut_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    initNullUavTable(kDescUavEnvMaps);
    makeTex2DUav(kDescUavEnvMaps + 0u, envMapLighting_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    makeTex2DUav(kDescUavEnvMaps + 1u, envMapBackdrop_.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    initNullUavTable(kDescUavWorkFp32);

    initNullUavTable(kDescUavSunBuf);
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        d.Buffer.NumElements = 4u;
        d.Buffer.StructureByteStride = 16u;
        device_->CreateUnorderedAccessView(sunExtractBuf_.Get(), nullptr, &d, DescCpu(kDescUavSunBuf + 5u));
    }

    initNullUavTable(kDescUavCdfRow);
    makeTex2DUav(kDescUavCdfRow + 2u, envCondCdf_.Get(), DXGI_FORMAT_R32_FLOAT);
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        d.Buffer.NumElements = kRtCdfHeight + 1u;
        device_->CreateUnorderedAccessView(envRowSums_.Get(), nullptr, &d, DescCpu(kDescUavCdfRow + 6u));
    }

    initNullUavTable(kDescUavCdfMarg);
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        d.Buffer.NumElements = kRtCdfHeight + 1u;
        device_->CreateUnorderedAccessView(envMarginalCdf_.Get(), nullptr, &d, DescCpu(kDescUavCdfMarg + 6u));
    }

    for (uint32_t m = 0u; m < kRtSpecularCubeMips; ++m) {
        const uint32_t base = kDescUavGgxMipBase + m * 8u;
        initNullUavTable(base);
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        d.Texture2DArray.MipSlice = m;
        d.Texture2DArray.FirstArraySlice = 0u;
        d.Texture2DArray.ArraySize = 6u;
        device_->CreateUnorderedAccessView(envSpecularCube_.Get(), nullptr, &d, DescCpu(base + 3u));
    }

    initNullUavTable(kDescUavBrdfLut);
    makeTex2DUav(kDescUavBrdfLut + 0u, brdfLut_.Get(), DXGI_FORMAT_R16G16_FLOAT);

    initNullUavTable(kDescUavSh9);
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        d.Buffer.NumElements = 7u;
        d.Buffer.StructureByteStride = 16u;
        device_->CreateUnorderedAccessView(diffuseSh9Buf_.Get(), nullptr, &d, DescCpu(kDescUavSh9 + 5u));
    }

    initNullUavTable(kDescUavAerial);
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        d.Texture3D.MipSlice = 0u;
        d.Texture3D.FirstWSlice = 0u;
        d.Texture3D.WSize = 32u;
        device_->CreateUnorderedAccessView(aerialLut_.Get(), nullptr, &d, DescCpu(kDescUavAerial + 4u));
    }

    auto makeNoiseUav = [&](uint32_t base, ID3D12Resource* res, uint32_t size) {
        initNullUavTable(base);
        D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        d.Texture3D.WSize = size;
        device_->CreateUnorderedAccessView(res, nullptr, &d, DescCpu(base + 4u));
    };
    makeNoiseUav(kDescUavCloudShape, cloudShapeTex_.Get(), kCloudShapeSize);
    makeNoiseUav(kDescUavCloudDetail, cloudDetailTex_.Get(), kCloudDetailSize);
}

void RtHdriSky::RecordCloudNoise(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot) {
    if (!psoCloudNoiseShape_ || !psoCloudNoiseDetail_ || !cloudShapeTex_ || !cloudDetailTex_) return;

    cmdList->SetComputeRootSignature(computeRootSig_.Get());
    cmdList->SetComputeRootDescriptorTable(1u, DescGpu(kDescComputeSrvBase));

    auto build = [&](ID3D12Resource* tex, ID3D12PipelineState* pso, uint32_t uavBase, uint32_t size, uint32_t cbSlot) {
        HdriComputeCbGpu cb{};
        cb.passParams = {0u, 0u, size, 0u};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, cbSlot, &cb, sizeof(cb));
        D3D12_RESOURCE_BARRIER toUav = MakeTransition(tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &toUav);
        cmdList->SetPipelineState(pso);
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(uavBase));
        cmdList->Dispatch(DivUp(size, 4u), DivUp(size, 4u), DivUp(size, 4u));
        D3D12_RESOURCE_BARRIER toSrv = MakeTransition(tex, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &toSrv);
    };
    build(cloudShapeTex_.Get(), psoCloudNoiseShape_.Get(), kDescUavCloudShape, kCloudShapeSize, 19u);
    build(cloudDetailTex_.Get(), psoCloudNoiseDetail_.Get(), kDescUavCloudDetail, kCloudDetailSize, 20u);
    cloudNoiseBuilt_ = true;
}

void RtHdriSky::UploadPendingRawFp32(ID3D12GraphicsCommandList* cmdList, const RtHdriImageFp32& img) {
    envRawFp32_ = CreateDefaultTex2D(
        img.width, img.height, 1u, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT,
        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    envWorkFp32_ = CreateDefaultTex2D(
        kRtCdfWidth, kRtCdfHeight, 1u, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (!envRawFp32_ || !envWorkFp32_) return;

    envWorkFp32State_ = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    rawFp32Width_ = img.width;
    rawFp32Height_ = img.height;

    D3D12_RESOURCE_DESC dstDesc = envRawFp32_->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT numRows = 0u;
    UINT64 rowBytes = 0u, totalBytes = 0u;
    device_->GetCopyableFootprints(&dstDesc, 0u, 1u, 0u, &fp, &numRows, &rowBytes, &totalBytes);

    rawUploadBuf_ = CreateBuffer(totalBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (!rawUploadBuf_) return;

    uint8_t* mapped = nullptr;
    if (SUCCEEDED(rawUploadBuf_->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
        const size_t srcRowBytes = size_t(img.width) * 16u;
        for (uint32_t y = 0u; y < img.height; ++y) {
            std::memcpy(
                mapped + fp.Offset + size_t(y) * fp.Footprint.RowPitch,
                img.rgba.data() + size_t(y) * size_t(img.width) * 4u,
                srcRowBytes);
        }
        rawUploadBuf_->Unmap(0, nullptr);
    }

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = envRawFp32_.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0u;

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = rawUploadBuf_.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = fp;
    cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    D3D12_RESOURCE_BARRIER toSrv = MakeTransition(
        envRawFp32_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cmdList->ResourceBarrier(1, &toSrv);

    // Update transient SRV/UAV descriptors (t0=envRawFp32_, t1=envWorkFp32_, u0(WorkFp32)=envWorkFp32_)
    D3D12_SHADER_RESOURCE_VIEW_DESC fp32Srv{};
    fp32Srv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    fp32Srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    fp32Srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    fp32Srv.Texture2D.MipLevels = 1u;
    device_->CreateShaderResourceView(envRawFp32_.Get(), &fp32Srv, DescCpu(kDescComputeSrvBase + 0u));
    device_->CreateShaderResourceView(envWorkFp32_.Get(), &fp32Srv, DescCpu(kDescComputeSrvBase + 1u));

    D3D12_UNORDERED_ACCESS_VIEW_DESC fp32Uav{};
    fp32Uav.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    fp32Uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device_->CreateUnorderedAccessView(envWorkFp32_.Get(), nullptr, &fp32Uav, DescCpu(kDescUavWorkFp32 + 0u));
}

D3D12_GPU_VIRTUAL_ADDRESS RtHdriSky::UploadComputeCb(uint32_t frameSlot, uint32_t subPassIdx, const void* data, size_t bytes) {
    const uint32_t slot = frameSlot % RT_FRAME_RING_SLOTS;
    const uint32_t flatIdx = slot * kComputeCbSlots + std::min(subPassIdx, kComputeCbSlots - 1u);
    if (computeCbMapped_ && bytes <= kCbAlign) {
        std::memcpy(computeCbMapped_ + size_t(flatIdx) * kCbAlign, data, bytes);
    }
    return computeCbUpload_->GetGPUVirtualAddress() + uint64_t(flatIdx) * kCbAlign;
}

void RtHdriSky::BindHeapIfOwned(ID3D12GraphicsCommandList* cmdList) const {
    if (ownsDescHeap_ && activeDescHeap_) {
        ID3D12DescriptorHeap* heaps[] = {activeDescHeap_};
        cmdList->SetDescriptorHeaps(1, heaps);
    }
}

void RtHdriSky::RecordProceduralRebuild(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot) {
    if (!psoHillaireTrans_ || !psoHillaireMultiScat_ || !psoHillaireSkyView_ || !psoHillaireBake_) return;

    const RtFloat3 sunDir = extractedSunLocal_.directionLocal;
    HdriComputeCbGpu baseCb{};
    baseCb.sunDirAndElev = {sunDir.x, sunDir.y, sunDir.z, extractedSunLocal_.angularRadiusRad};
    baseCb.atmoParams = {settings_.procTurbidity, settings_.procOzoneScale, RtKeyIlluminance(settings_), 0.0f};
    baseCb.clouds = RtBuildCloudParams(settings_, skyTimeSec_);
    baseCb.horizonParams = {settings_.horizonOffset, settings_.horizonSoftness, settings_.domeRadius, AsFloat(uint32_t(settings_.groundMode))};
    baseCb.groundColorAndFlags = {settings_.groundAlbedo.x, settings_.groundAlbedo.y, settings_.groundAlbedo.z, AsFloat(settings_.autoExtractSun ? 1u : 0u)};

    cmdList->SetComputeRootSignature(computeRootSig_.Get());
    cmdList->SetComputeRootDescriptorTable(1u, DescGpu(kDescComputeSrvBase));

    // 1. Transmittance LUT (256x64) — dedicated CB slot 15 with exact 256x64 dims
    {
        HdriComputeCbGpu cb = baseCb;
        cb.srcDstDims = {256u, 64u, 256u, 64u};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 15u, &cb, sizeof(cb));

        D3D12_RESOURCE_BARRIER b0 = MakeTransition(transLut_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &b0);
        cmdList->SetPipelineState(psoHillaireTrans_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavTrans));
        cmdList->Dispatch(DivUp(256u, 8u), DivUp(64u, 8u), 1u);
        D3D12_RESOURCE_BARRIER b1 = MakeTransition(transLut_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &b1);
    }

    // 2. Multi-Scattering LUT (32x32) — dedicated CB slot 16 with exact 32x32 dims
    {
        HdriComputeCbGpu cb = baseCb;
        cb.srcDstDims = {32u, 32u, 32u, 32u};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 16u, &cb, sizeof(cb));

        D3D12_RESOURCE_BARRIER b0 = MakeTransition(multiScatLut_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &b0);
        cmdList->SetPipelineState(psoHillaireMultiScat_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavMultiScat));
        cmdList->Dispatch(DivUp(32u, 8u), DivUp(32u, 8u), 1u);
        D3D12_RESOURCE_BARRIER b1 = MakeTransition(multiScatLut_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &b1);
    }

    // 3. Sky-View LUT (256x128) — dedicated CB slot 17 with exact 256x128 dims
    {
        HdriComputeCbGpu cb = baseCb;
        cb.srcDstDims = {256u, 128u, 256u, 128u};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 17u, &cb, sizeof(cb));

        D3D12_RESOURCE_BARRIER b0 = MakeTransition(skyViewLut_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &b0);
        cmdList->SetPipelineState(psoHillaireSkyView_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavSkyView));
        cmdList->Dispatch(DivUp(256u, 8u), DivUp(128u, 8u), 1u);
        D3D12_RESOURCE_BARRIER b1 = MakeTransition(skyViewLut_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &b1);
    }

    // 4. Bake EnvMap_Lighting (1024x512 <= 4096) & EnvMap_Backdrop (2048x1024 <= 65000) — dedicated CB slot 18
    {
        HdriComputeCbGpu cb = baseCb;
        cb.srcDstDims = {kRtLightingWidth, kRtLightingHeight, kBackdropWidth, kBackdropHeight};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 18u, &cb, sizeof(cb));

        D3D12_RESOURCE_BARRIER b0[2] = {
            MakeTransition(envMapLighting_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            MakeTransition(envMapBackdrop_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmdList->ResourceBarrier(2, b0);

        cmdList->SetPipelineState(psoHillaireBake_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavEnvMaps));
        cmdList->Dispatch(DivUp(kBackdropWidth, 8u), DivUp(kBackdropHeight, 8u), 1u);

        D3D12_RESOURCE_BARRIER b1[2] = {
            MakeTransition(envMapLighting_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(envMapBackdrop_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmdList->ResourceBarrier(2, b1);
    }
}

void RtHdriSky::RecordHdriRebuild(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot) {
    if (!envRawFp32_ || !envWorkFp32_ || !psoDownsampleFp32_ || !psoSunPeakReduce_ || !psoSunCluster_ || !psoSunSubtract_) {
        return;
    }

    cmdList->SetComputeRootSignature(computeRootSig_.Get());
    cmdList->SetComputeRootDescriptorTable(1u, DescGpu(kDescComputeSrvBase));

    // 1. FP32 Raw HDRI Box Downsample -> transient 512x256 RGBA32F (zero FP16 +INF)
    {
        TransitionTracked(cmdList, envWorkFp32_.Get(), envWorkFp32State_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        HdriComputeCbGpu cb{};
        cb.srcDstDims = {rawFp32Width_, rawFp32Height_, kRtCdfWidth, kRtCdfHeight};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 2u, &cb, sizeof(cb));

        cmdList->SetPipelineState(psoDownsampleFp32_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavWorkFp32));
        cmdList->Dispatch(DivUp(kRtCdfWidth, 8u), DivUp(kRtCdfHeight, 8u), 1u);

        TransitionTracked(cmdList, envWorkFp32_.Get(), envWorkFp32State_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    // 2. FP32 Sun Peak & Sky90 Reduction + 3. FP32 Sun Lobe Cluster Integration
    {
        TransitionTracked(cmdList, sunExtractBuf_.Get(), sunExtractState_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        HdriComputeCbGpu cb{};
        cb.srcDstDims = {kRtCdfWidth, kRtCdfHeight, kRtCdfWidth, kRtCdfHeight};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 3u, &cb, sizeof(cb));

        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavSunBuf));

        cmdList->SetPipelineState(psoSunPeakReduce_.Get());
        cmdList->Dispatch(1u, 1u, 1u);

        D3D12_RESOURCE_BARRIER uavB = MakeUavBarrier(sunExtractBuf_.Get());
        cmdList->ResourceBarrier(1, &uavB);

        cmdList->SetPipelineState(psoSunCluster_.Get());
        cmdList->Dispatch(1u, 1u, 1u);

        TransitionTracked(cmdList, sunExtractBuf_.Get(), sunExtractState_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    // 4. FP32 Sun Subtraction + Ground Projection + FP16-safe Quantization -> EnvMap_Lighting & EnvMap_Backdrop
    {
        D3D12_RESOURCE_BARRIER b0[2] = {
            MakeTransition(envMapLighting_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            MakeTransition(envMapBackdrop_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        };
        cmdList->ResourceBarrier(2, b0);

        HdriComputeCbGpu cb{};
        cb.horizonParams = {settings_.horizonOffset, settings_.horizonSoftness, settings_.domeRadius, AsFloat(uint32_t(settings_.groundMode))};
        cb.groundColorAndFlags = {settings_.groundAlbedo.x, settings_.groundAlbedo.y, settings_.groundAlbedo.z, AsFloat(settings_.autoExtractSun ? 1u : 0u)};
        cb.srcDstDims = {kRtLightingWidth, kRtLightingHeight, kBackdropWidth, kBackdropHeight};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 4u, &cb, sizeof(cb));

        cmdList->SetPipelineState(psoSunSubtract_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavEnvMaps));
        cmdList->Dispatch(DivUp(kBackdropWidth, 8u), DivUp(kBackdropHeight, 8u), 1u);

        D3D12_RESOURCE_BARRIER b1[2] = {
            MakeTransition(envMapLighting_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(envMapBackdrop_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmdList->ResourceBarrier(2, b1);
    }
}

void RtHdriSky::RecordCommonIblBuild(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot) {
    cmdList->SetComputeRootSignature(computeRootSig_.Get());
    cmdList->SetComputeRootDescriptorTable(1u, DescGpu(kDescComputeSrvBase));

    // Ensure sunExtractBuf_ is in SRV state before HdriBuildCdfRowCS reads g_sunBuf[3].w
    TransitionTracked(cmdList, sunExtractBuf_.Get(), sunExtractState_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // 1. 2D CDF Conditional Row Scan (512x256)
    D3D12_GPU_VIRTUAL_ADDRESS cdfCbAddr = 0u;
    if (psoBuildCdfRow_) {
        D3D12_RESOURCE_BARRIER b0 = MakeTransition(envCondCdf_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &b0);
        TransitionTracked(cmdList, envRowSums_.Get(), envRowSumsState_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        HdriComputeCbGpu cb{};
        cb.srcDstDims = {kRtLightingWidth, kRtLightingHeight, kRtCdfWidth, kRtCdfHeight};
        cdfCbAddr = UploadComputeCb(frameSlot, 5u, &cb, sizeof(cb));

        cmdList->SetPipelineState(psoBuildCdfRow_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cdfCbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavCdfRow));
        cmdList->Dispatch(1u, kRtCdfHeight, 1u);

        D3D12_RESOURCE_BARRIER b1 = MakeTransition(envCondCdf_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &b1);
        TransitionTracked(cmdList, envRowSums_.Get(), envRowSumsState_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    // 2. 2D CDF Marginal Column Scan (256 + totalWeight)
    if (psoBuildCdfMarginal_) {
        if (cdfCbAddr == 0u) {
            HdriComputeCbGpu cb{};
            cb.srcDstDims = {kRtLightingWidth, kRtLightingHeight, kRtCdfWidth, kRtCdfHeight};
            cdfCbAddr = UploadComputeCb(frameSlot, 5u, &cb, sizeof(cb));
        }
        TransitionTracked(cmdList, envMarginalCdf_.Get(), envMarginalCdfState_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        cmdList->SetPipelineState(psoBuildCdfMarginal_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cdfCbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavCdfMarg));
        cmdList->Dispatch(1u, 1u, 1u);

        TransitionTracked(cmdList, envMarginalCdf_.Get(), envMarginalCdfState_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    // 3. 256x256x6 7-Mip Prefiltered GGX Specular Cubemap
    if (psoPrefilterGgx_) {
        D3D12_RESOURCE_BARRIER b0 = MakeTransition(envSpecularCube_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1, &b0);

        cmdList->SetPipelineState(psoPrefilterGgx_.Get());
        for (uint32_t mip = 0u; mip < kRtSpecularCubeMips; ++mip) {
            const uint32_t mipSize = std::max(kRtSpecularCubeSize >> mip, 1u);
            HdriComputeCbGpu cb{};
            cb.srcDstDims = {kRtLightingWidth, kRtLightingHeight, mipSize, mipSize};
            cb.passParams = {mip, kRtSpecularCubeMips, kRtSpecularCubeSize, 0u};
            const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 6u + mip, &cb, sizeof(cb));

            cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
            cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavGgxMipBase + mip * 8u));
            cmdList->Dispatch(DivUp(mipSize, 8u), DivUp(mipSize, 8u), 6u);
        }

        D3D12_RESOURCE_BARRIER b1 = MakeTransition(envSpecularCube_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1, &b1);
    }

    // 4. Cosine-Convolved Diffuse L2 SH9 (Sloan 7xfloat4)
    if (psoIrradianceSh_) {
        TransitionTracked(cmdList, diffuseSh9Buf_.Get(), diffuseSh9State_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        HdriComputeCbGpu cb{};
        cb.srcDstDims = {kRtLightingWidth, kRtLightingHeight, 128u, 64u};
        const D3D12_GPU_VIRTUAL_ADDRESS cbAddr = UploadComputeCb(frameSlot, 14u, &cb, sizeof(cb));

        cmdList->SetPipelineState(psoIrradianceSh_.Get());
        cmdList->SetComputeRootConstantBufferView(0u, cbAddr);
        cmdList->SetComputeRootDescriptorTable(2u, DescGpu(kDescUavSh9));
        cmdList->Dispatch(1u, 1u, 1u);

        TransitionTracked(cmdList, diffuseSh9Buf_.Get(), diffuseSh9State_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
}

Microsoft::WRL::ComPtr<ID3D12Resource> RtHdriSky::CreateDefaultTex2D(
    uint32_t w, uint32_t h, uint16_t arraySize, uint16_t mipLevels,
    DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = w;
    desc.Height = h;
    desc.DepthOrArraySize = arraySize;
    desc.MipLevels = mipLevels;
    desc.Format = fmt;
    desc.SampleDesc = {1u, 0u};
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = flags;

    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &desc, initState, nullptr, IID_PPV_ARGS(&res)))) {
        return nullptr;
    }
    return res;
}

Microsoft::WRL::ComPtr<ID3D12Resource> RtHdriSky::CreateDefaultTex3D(
    uint32_t w, uint32_t h, uint16_t d,
    DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    desc.Width = w;
    desc.Height = h;
    desc.DepthOrArraySize = d;
    desc.MipLevels = 1u;
    desc.Format = fmt;
    desc.SampleDesc = {1u, 0u};
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = flags;

    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &desc, initState, nullptr, IID_PPV_ARGS(&res)))) {
        return nullptr;
    }
    return res;
}

Microsoft::WRL::ComPtr<ID3D12Resource> RtHdriSky::CreateBuffer(
    uint64_t bytes, D3D12_HEAP_TYPE heapType, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState)
{
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heapType;

    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = std::max<uint64_t>(bytes, 16u);
    desc.Height = 1u;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels = 1u;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc = {1u, 0u};
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;

    Microsoft::WRL::ComPtr<ID3D12Resource> res;
    if (FAILED(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &desc, initState, nullptr, IID_PPV_ARGS(&res)))) {
        return nullptr;
    }
    return res;
}

D3D12_CPU_DESCRIPTOR_HANDLE RtHdriSky::DescCpu(uint32_t idx) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = activeDescHeap_->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(descBase_ + idx) * SIZE_T(descSize_);
    return h;
}

D3D12_GPU_DESCRIPTOR_HANDLE RtHdriSky::DescGpu(uint32_t idx) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = activeDescHeap_->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64(descBase_ + idx) * UINT64(descSize_);
    return h;
}

} // namespace Filmmaker::RtLighting
