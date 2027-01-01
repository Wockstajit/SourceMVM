#define NOMINMAX
#include "EnvironmentShaderCompiler.h"
#include "EnvironmentRender.h"
#include "EnvironmentViewmodel.h"
#include "EnvironmentNativeMaterial.h"
#include "../Render/OwnShaderCreationScope.h"
#include "../Render/RenderPrivateTextureScope.h"
#include "EnvironmentNativeRain.h"
#include "EnvironmentNativeFog.h"
#include "EnvironmentWeatherMath.h"
#include "EnvironmentShaders.h"
#include "EnvironmentShaderPrograms.h"
#include "EnvironmentShadowMaps.h"
#include "EnvironmentAmbientOcclusion.h"
#include "EnvironmentSunVisibility.h"
#include "../Relight/RelightLightEditor.h"
#include "EnvironmentGi.h"
#include "EnvironmentGroundFog.h"
#include "EnvironmentWindFluid.h"
#include "EnvironmentWeatherMaps.h"
#include "EnvironmentGameTextures.h"
#include "EnvironmentTumbleweeds.h"
#include "EnvironmentReflectionProbes.h"
#include "EnvironmentFootprints.h"
#include "EnvironmentFootprintMath.h"
#include "EnvironmentStorm.h"
#include "EnvironmentRayProbe.h"
#include "EnvironmentPuddleLampMath.h"
#include "EnvironmentSkyMath.h"
#include "../Debug/MvmDebugLog.h"
#include "../Debug/GpuPassProfiler.h"
#include "../Render/WorldDepthExtentMath.h"
#include <optional>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <map>
#include <set>
#include <unordered_map>
#include <cstring>
#include <future>
#include <chrono>
#include <atomic>
#include <thread>

namespace Filmmaker::Environment {
using Microsoft::WRL::ComPtr;
namespace {
struct Float4 {
    float x = 0, y = 0, z = 0, w = 0;
};
Float4 Pack(Vec3 v, float w = 0) { return {v.x, v.y, v.z, w}; }
struct Constants {
    Matrix vp, inverse;
    Float4 camera, dimensions, depthRange, fog, tint, weatherCenter, weatherParams, weatherOffset,
        weatherColor, weatherVelocity, right, up, lighting;
    Float4 lightPosition[16], lightColor[16], lightDirection[16];
    Float4 lightRight[16], lightUp[16], lightStudio[16], lightPatternTime[16];
    std::array<float, kShaderClimateVectors * 4> climate;
    Float4 climateClock, volumeDimensions;
    Float4 stormSource, stormPoints[kStormPointCount], stormLinks[kStormPointCount];
    // Coating actors: the players the world coatings skip. Must match COATING_ACTORS in the shader
    // defines and Frame::kMaxActors -- all three are the same number.
    Float4 coatingActors[12];
    Float4 coatingActorCount;
    Float4 footInfo;
    Float4 footSteps[32]; // kFootSteps and FOOT_STEPS
    Float4 footLive[24];  // kFootLive and FOOT_LIVE: the foot view's feet (footInfo.y = 1 when it is on)
    Float4 footImpact[8]; // FOOT_STEPS / 4: how hard each step came down (FootImpact), four to a row
    Float4 smokeInfo; // x = smoke absorbance bound, yz = its size, w = debug view; matches the shader
    Float4 smokeVolumes[8]; // xyz centre, w radius; Frame::kMaxSmokes and SMOKE_VOLUMES
    Float4 smokeVolumeCount;
    Float4 viewmodelInfo;
    Float4 relightDebug; // x view mode, y record count, z replacement ceiling
    Float4 relightSun;      // xyz direction to the sun
    Float4 relightSunColor; // xyz sun radiance
    Float4 relightSky;      // xyz sky ambient
    // x != 0 false-colours which sun cascade each pixel's shadow lookup actually resolved to.
    // Which tier a surface lands in is invisible in a finished frame, and inferring it from mean
    // brightness got the wrong answer three times; this reads it off the shader directly.
    Float4 shadowDebug;
    // PrecipitationLattice(): {cell, across, layers, veil optical density}, {reach, reachUp, veil
    // distance, 0}; the region is the map's precipitation box (w = mapped).
    Float4 weatherLattice, weatherReach, weatherRegionLow, weatherRegionHigh;
    // Ground fog (EnvironmentGroundFog.h) and the fogs' sky light; match the shader's FrameConstants.
    Float4 groundFogWindow, groundFogFloor, groundFogFloorSize, fogAmbient;
    Float4 effectAnchors[kFogEffectAnchors], effectAnchorCount;
    Float4 windFluidWindow; // EnvironmentWindFluid.h
    Float4 actorBones[12 * kBodyBones]; // coatingActors' bones for their ground fog shadows
    Matrix previousVp;                  // the volume's temporal blend (VolumeTemporalPS)
    Float4 previousCamera, temporalInfo;
    Float4 gameTextureInfo;             // EnvironmentGameTextures.h: snow bound, droplets bound, snow tile
    Float4 reflectionInfo;              // EnvironmentReflectionProbes.h: mode, highest mip, probe count, tone curve
    Float4 reflectionIndex[4];          // the probes' record numbers, smallest box first
    // The map's lamps wet ground shows (EnvironmentPuddleLampMath.h): kPuddleLampRows rows each, x of
    // the info vector is how many. Match mapLamps/mapLampInfo in the shader.
    Float4 mapLamps[kPuddleLamps * kPuddleLampRows];
    Float4 mapLampInfo;
    // Sand and tumbleweeds; match sandInfo/tumbleweeds in the shader (TUMBLEWEED_MAX = kTumbleweedMax).
    Float4 sandInfo;
    Float4 tumbleweeds[kTumbleweedMax];
    Float4 cloudSkyLight;
};
static_assert(kBodyBones == 16, "actorBones is COATING_ACTORS*16 in the shader");
static_assert(kPuddleLamps * kPuddleLampRows == 32, "mapLamps is float4[32] in the shader");
struct ObjectConstants {
    Matrix model, normal;
    Float4 color, materialParams, materialCoat, materialTextures;
};
static_assert(sizeof(Constants) % 16 == 0 && sizeof(ObjectConstants) % 16 == 0, "D3D constant alignment");
ID3D11ShaderResourceView *g_smokeView = nullptr; // render thread only; consumed by the next Render
unsigned g_smokeWidth = 0, g_smokeHeight = 0;
bool g_smokeDebug = false;
bool g_shadowCascadeDebug = false, g_footDebug = false;
int g_rainExposureDebug = 0;
struct GpuMesh {
    std::shared_ptr<const Mesh> source;
    ComPtr<ID3D11Buffer> buffer;
};
struct DynamicGpuMesh {
    ComPtr<ID3D11Buffer> buffer;
    size_t capacity = 0;
};
struct GpuMaterialImage {
    std::shared_ptr<const MaterialImage> source;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
};
using MaterialImageKey=std::pair<const MaterialImage*,bool>;
struct Resources {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> screenVS, meshVS, weatherVS, stormVS, splashVS, footSplashVS, exactWalkVS;
    ComPtr<ID3D11PixelShader> atmosphereDebugPS[4], atmosphereBasePS[4], atmosphereBasePixelPS,
        atmosphereSnowPS[4], atmosphereSnowPixelPS, atmosphereWetPS[4], atmosphereWetPixelPS;
    ComPtr<ID3D11PixelShader> tumbleweedMeshPS[4], meshDryPS[4], meshWetPS[4], meshSnowPS[4], meshWetOverlayPS[4];
    ComPtr<ID3D11PixelShader> weatherPS[4], stormPS[4], splashPS[4], veilPS[4];
    ComPtr<ID3D11PixelShader> blitPS[2], blitPixelPS, gradePS[2];
    ComPtr<ID3D11PixelShader> volumeGeometryPS[4], skyVolumeCopyPS, volumeGroundFogPS, volumeGustPS[4],
        volumeGustFroxelPS, volumeHeightFogPS, alyxVolumeHeightFogPS, volumeCloudsPS;
    // Ray tracing's surface buffers as they were before the snow (RenderSnowSurfaces blends over these).
    ComPtr<ID3D11PixelShader> snowSurfacePS;
    ComPtr<ID3D11Texture2D> snowBase[SnowSurfaceTargets::kCount];
    ComPtr<ID3D11ShaderResourceView> snowBaseSrv[SnowSurfaceTargets::kCount];
    ComPtr<ID3D11PixelShader> volumeBlurPS, volumeTemporalPS, compositeFastPS[4], compositeFastPixelPS;
    ComPtr<ID3D11PixelShader> atmosphereEdgePS, exactListV2PS[4];
    ComPtr<ID3D11ComputeShader> weatherPrepassCS[4], splashCompactPrepassCS[2], footSplashPrepassCS, tumbleweedLightCS[4], gustFroxelCS[4], rainMapCS;
    ComPtr<ID3D11Buffer> weatherPrepassBuf, splashPrepassBuf, footSplashPrepassBuf, tumbleweedLightBuf, weatherIndirectArgs, splashIndirectArgs;
    ComPtr<ID3D11ShaderResourceView> weatherPrepassSrv, splashPrepassSrv, footSplashPrepassSrv, tumbleweedLightSrv;
    ComPtr<ID3D11UnorderedAccessView> weatherPrepassUav, splashPrepassUav, footSplashPrepassUav, tumbleweedLightUav;
    UINT weatherPrepassCap = 0;
    ComPtr<ID3D11Buffer> weatherQuadIndices;
    // The shared exact fog walks (ExactListPS in the shaders): which pixels need which walk, the
    // list, its length, and the walks themselves.
    ComPtr<ID3D11Texture2D> exactIndex, exactWalks;
    ComPtr<ID3D11ShaderResourceView> exactIndexSrv, exactWalksSrv, exactEntriesSrv, exactCountSrv;
    ComPtr<ID3D11RenderTargetView> exactIndexRtv, exactWalksRtv;
    ComPtr<ID3D11Buffer> exactEntries, exactCount;
    ComPtr<ID3D11UnorderedAccessView> exactEntriesUav;
    ComPtr<ID3D11Texture2D> atmosphereEdges;
    ComPtr<ID3D11ShaderResourceView> atmosphereEdgesSrv;
    ComPtr<ID3D11RenderTargetView> atmosphereEdgesRtv;
    ComPtr<ID3D11Texture2D> volume, volumeBlur, skyVolume, skyVolumeBlur;
    ComPtr<ID3D11ShaderResourceView> volumeSrv, volumeBlurSrv, skyVolumeSrv, skyVolumeBlurSrv;
    ComPtr<ID3D11RenderTargetView> volumeRtv, volumeBlurRtv, skyVolumeRtv, skyVolumeBlurRtv;
    ComPtr<ID3D11Texture2D> volumeGeometry;
    ComPtr<ID3D11ShaderResourceView> volumeGeometrySrv;
    ComPtr<ID3D11RenderTargetView> volumeGeometryRtv;
    UINT volumeWidth = 0, volumeHeight = 0;
    // The volume's temporal blend (VolumeTemporalPS), live view only: two slots taking turns, one
    // written this present and the other holding the last present's blend and distances. A present
    // can render the environment twice (the HDR pass and the display pass): the second render reads
    // the same history with the same jitter, so both come out the same.
    ComPtr<ID3D11Texture2D> volumeHistory[2], volumeHistoryGeometry[2];
    ComPtr<ID3D11ShaderResourceView> volumeHistorySrv[2], volumeHistoryGeometrySrv[2];
    ComPtr<ID3D11RenderTargetView> volumeHistoryRtv[2];
    int historySlot = 0;          // the slot this present writes; the other is the history
    bool historyValid = false;    // the other slot holds a frame that can be blended in
    Matrix historyVp{};           // ...seen through this view, from this camera, at this time
    Vec3 historyCamera{};
    ULONGLONG historyTick = 0;
    uint64_t present = 0, slotPresent = ~0ull; // presents counted (EndEnvironmentPresent); the one the slot is for
    bool slotWritten = false;
    Matrix slotVp{};
    Vec3 slotCamera{};
    ULONGLONG slotTick = 0;
    uint32_t temporalFrame = 0;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11Buffer> constants, objectConstants;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depth[2], depthEqual, noDepth;
    ComPtr<ID3D11BlendState> opaque, alpha, underBlend;
    ComPtr<ID3D11Texture2D> sceneDepth, propDepth, color, working, sourceColor;
    ComPtr<ID3D11RenderTargetView> workingRtv, colorRtv;
    ComPtr<ID3D11ShaderResourceView> workingSrv;
    ComPtr<ID3D11Resource> displayResource;
    ComPtr<ID3D11RenderTargetView> displayRtv;
    D3D11_RENDER_TARGET_VIEW_DESC displayDesc{};
    ComPtr<ID3D11ShaderResourceView> sceneSrv, propSrv, colorSrv, sourceColorSrv;
    ComPtr<ID3D11DepthStencilView> propDsv;
    D3D11_TEXTURE2D_DESC sourceDesc{}, workingDesc{}, colorDesc{}, propDepthDesc{}, sourceColorDesc{};
    DXGI_FORMAT workingFormat = DXGI_FORMAT_UNKNOWN, colorFormat = DXGI_FORMAT_UNKNOWN, sourceColorFormat = DXGI_FORMAT_UNKNOWN;
    unsigned nonVolumeFrames = 0, nonPingPongFrames = 0;
    std::map<const Mesh *, GpuMesh> meshes;
    std::map<int, DynamicGpuMesh> dynamicMeshes;
    std::map<MaterialImageKey,GpuMaterialImage> materialImages;
    ComPtr<ID3D11SamplerState> materialSampler, shelterCmpSampler, coverLinearSampler;
    ComPtr<ID3D11Query> timingStart, timingEnd, timingDisjoint, timingWeather[3], timingStages[2];
    bool timingPending = false, timingWeatherUsed = false;
    unsigned timingFrame = 0;
    Float4 timingSettings;
    bool ready = false;
} g, gHdr;
struct ResourceScope {
    bool hdr;
    explicit ResourceScope(bool useHdr) : hdr(useHdr) {
        if (hdr)
            std::swap(g, gHdr);
    }
    ~ResourceScope() {
        if (hdr)
            std::swap(g, gHdr);
    }
};
bool UploadMaterialImage(ID3D11DeviceContext *ctx,const std::shared_ptr<const MaterialImage>& image,bool srgb){
    if(!image)return true;MaterialImageKey key{image.get(),srgb};if(g.materialImages.count(key))return true;
    if(!ValidMaterialImage(*image))return false;
    GpuMaterialImage gpu;gpu.source=image;D3D11_TEXTURE2D_DESC d{};d.Width=image->width;d.Height=image->height;
    d.ArraySize=1;d.SampleDesc.Count=1;d.Format=srgb?DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:DXGI_FORMAT_R8G8B8A8_UNORM;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;d.MiscFlags=D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if(FAILED(g.device->CreateTexture2D(&d,nullptr,&gpu.texture))||FAILED(g.device->CreateShaderResourceView(gpu.texture.Get(),nullptr,&gpu.view)))return false;
    ctx->UpdateSubresource(gpu.texture.Get(),0,nullptr,image->rgba.data(),image->width*4,0);ctx->GenerateMips(gpu.view.Get());
    MvmDebugLog_LinefAlways("environment.material","uploaded=1 width=%u height=%u srgb=%d",image->width,image->height,int(srgb));
    g.materialImages.emplace(key,std::move(gpu));return true;
}
bool CompileBytecode(const char *entry, const char *profile, int ms, ComPtr<ID3DBlob> &code, int colorMs = 0) {
    D3D_SHADER_MACRO macros[] = {
        {"DEPTH_MS", ms ? "1" : "0"}, {"COLOR_MS", colorMs ? "1" : "0"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> errors;
    const auto& source=EnvironmentShaderProgramSource(entry);
    bool cacheHit=false,bundledHit=false;
    const ULONGLONG started = GetTickCount64();
    MvmDebugLog_LinefAlways("environment.shader", "begin entry=%s depthMs=%d colorMs=%d", entry, ms, colorMs);
    HRESULT hr = CompileEnvironmentShader(source.data(), source.size(), "EnvironmentShaders", macros, entry, profile,
                         EnvironmentShaderFlags, &code, &errors, &cacheHit,nullptr,&bundledHit);
    MvmDebugLog_LinefAlways("environment.shader", "end entry=%s depthMs=%d colorMs=%d ms=%llu hr=%08x cached=%d bundled=%d", entry, ms, colorMs, GetTickCount64()-started, unsigned(hr), int(cacheHit),int(bundledHit));
    if (FAILED(hr)) {
        MvmDebugLog_LinefAlways("environment.shader", "entry=%s hr=%08x error=%s", entry, unsigned(hr),
                                errors ? static_cast<const char *>(errors->GetBufferPointer()) : "");
        SetRenderStatus(hr == E_NOINTERFACE ? "Windows shader compiler unavailable"
                                            : "Environment shader compilation failed; see mvm_debug");
        return false;
    }
    return true;
}
// The worker owns bytecode only. D3D resources and the scene remain on the render thread.
// Keep successful bytecode in memory as well as the disk cache, so read-only caches cannot
// force the render thread to compile again, and resizing never recompiles these shaders.
struct PreparedShader {
    std::string entry, profile;
    int ms = 0, colorMs = 0;
    ComPtr<ID3DBlob> code;
};
std::vector<PreparedShader> preparedShaders;
std::future<std::vector<PreparedShader>> pendingShaders;
bool devicePending = false;
bool shaderPreparationFailed = false;
std::atomic<bool> rendererReady{false};
std::vector<PreparedShader> PrepareShaders() {
    const ULONGLONG started=GetTickCount64();
    const auto requests=EnvironmentShaderRequests();

    // D3DCompile is thread-safe. Four bounded workers cut a cold preparation from minutes to the
    // duration of the slowest handful of variants without letting all jobs starve the game.
    std::vector<PreparedShader> result(requests.size());
    std::atomic<size_t> next{0},completed{0};
    const unsigned workers=(std::min)(4u,(std::max)(1u,std::thread::hardware_concurrency()));
    std::vector<std::future<void>> jobs;
    for(unsigned worker=0;worker<workers;++worker)jobs.push_back(std::async(std::launch::async,[&]{
        for(;;){
            size_t i=next.fetch_add(1);if(i>=requests.size())break;
            const auto request=requests[i];PreparedShader shader{request.entry,request.profile,request.ms,request.cm};
            if(!CompileBytecode(request.entry,request.profile,request.ms,shader.code,request.cm)) {
                if (!request.optional) throw std::runtime_error("Environment shader preparation failed");
                shader.code.Reset();
            }
            result[i]=std::move(shader);
            size_t done=completed.fetch_add(1)+1;
            std::string status="Preparing environment shaders ("+std::to_string(done)+"/"+std::to_string(requests.size())+")";
            SetRenderStatus(status.c_str());
        }
    }));
    for(auto &job:jobs)job.get();
    MvmDebugLog_LinefAlways("environment.shader", "batch ready count=%zu workers=%u ms=%llu",
                            result.size(),workers,GetTickCount64()-started);
    return result;
}
bool Compile(const char *entry, const char *profile, int ms, ComPtr<ID3DBlob> &code, int colorMs = 0) {
    for (const auto &shader : preparedShaders)
        if (shader.entry == entry && shader.profile == profile && shader.ms == ms && shader.colorMs == colorMs) {
            code = shader.code;
            return bool(code);
        }
    // Standalone synchronous initialization has no prepared set. Runtime initialization does:
    // an incomplete set must fail visibly instead of running D3DCompile on the render thread.
    if (!preparedShaders.empty()) {
        SetRenderStatus("Environment shader missing from prepared set; see mvm_debug");
        MvmDebugLog_LinefAlways("environment.shader",
            "missing prepared entry=%s depthMs=%d colorMs=%d; render-thread compile blocked",
            entry, ms, colorMs);
        return false;
    }
    return CompileBytecode(entry, profile, ms, code, colorMs);
}
bool CompileOptional(const char *entry, const char *profile, int ms, ComPtr<ID3DBlob> &code, int colorMs = 0) {
    for (const auto &shader : preparedShaders)
        if (shader.entry == entry && shader.profile == profile && shader.ms == ms && shader.colorMs == colorMs) {
            code = shader.code;
            return bool(code);
        }
    if (!preparedShaders.empty()) return false;
    return CompileBytecode(entry, profile, ms, code, colorMs);
}
bool Buffer(UINT size, UINT bind, ComPtr<ID3D11Buffer> &out, const void *data = nullptr) {
    D3D11_BUFFER_DESC d{};
    d.ByteWidth = size;
    d.Usage = data ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
    d.BindFlags = bind;
    D3D11_SUBRESOURCE_DATA initial{};
    initial.pSysMem = data;
    return SUCCEEDED(g.device->CreateBuffer(&d, data ? &initial : nullptr, &out));
}
void ReleaseSourceColorFallback() {
    g.sourceColor.Reset();
    g.sourceColorSrv.Reset();
    g.sourceColorDesc = {};
    g.sourceColorFormat = DXGI_FORMAT_UNKNOWN;
}
bool EnsureSourceColorFallback(const D3D11_TEXTURE2D_DESC &target, DXGI_FORMAT format) {
    if (g.sourceColor && g.sourceColorSrv && g.sourceColorDesc.Width == target.Width &&
        g.sourceColorDesc.Height == target.Height && g.sourceColorDesc.SampleDesc.Count == target.SampleDesc.Count &&
        g.sourceColorFormat == format)
        return true;
    ReleaseSourceColorFallback();
    auto raw = target;
    raw.Usage = D3D11_USAGE_DEFAULT;
    raw.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    raw.CPUAccessFlags = 0;
    raw.MiscFlags = 0;
    raw.Format = format;
    if (FAILED(g.device->CreateTexture2D(&raw, nullptr, &g.sourceColor)) ||
        FAILED(g.device->CreateShaderResourceView(g.sourceColor.Get(), nullptr, &g.sourceColorSrv))) {
        ReleaseSourceColorFallback();
        return false;
    }
    g.sourceColorDesc = target;
    g.sourceColorFormat = format;
    return true;
}
DXGI_FORMAT InternalColorFormat(DXGI_FORMAT format, bool needLinearFloat) {
    // 4-pass Atmosphere writes un-graded linear highlights (>1.0 when lift < 1 or SurfaceLight > 1)
    // plus snowLaid in SV_Target.a between Base/Snow/Wet passes. Promoting g.working/g.color to
    // R16G16B16A16_FLOAT preserves full linear HDR range and FP16 snowLaid precision on SDR frames.
    if (needLinearFloat &&
        format != DXGI_FORMAT_R16G16B16A16_FLOAT &&
        format != DXGI_FORMAT_R32G32B32A32_FLOAT)
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    switch (format) {
    case DXGI_FORMAT_B8G8R8X8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case DXGI_FORMAT_R11G11B10_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return format;
    }
}
void ReleaseWorkingTarget() {
    g.working.Reset();
    g.workingRtv.Reset();
    g.workingSrv.Reset();
    g.workingDesc = {};
    g.workingFormat = DXGI_FORMAT_UNKNOWN;
}
bool EnsureWorkingTarget(const D3D11_TEXTURE2D_DESC &target, DXGI_FORMAT format) {
    if (g.working && g.workingRtv && g.workingSrv && g.workingDesc.Width == target.Width &&
        g.workingDesc.Height == target.Height && g.workingDesc.SampleDesc.Count == target.SampleDesc.Count &&
        g.workingFormat == format)
        return true;
    ReleaseWorkingTarget();
    auto d = target;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.CPUAccessFlags = 0;
    d.MiscFlags = 0;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc = target.SampleDesc;
    if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.working)) ||
        FAILED(g.device->CreateRenderTargetView(g.working.Get(), nullptr, &g.workingRtv)) ||
        FAILED(g.device->CreateShaderResourceView(g.working.Get(), nullptr, &g.workingSrv))) {
        ReleaseWorkingTarget();
        return false;
    }
    g.workingDesc = target;
    g.workingFormat = format;
    return true;
}
void ReleaseColorTarget() {
    g.color.Reset();
    g.colorSrv.Reset();
    g.colorRtv.Reset();
    g.colorDesc = {};
    g.colorFormat = DXGI_FORMAT_UNKNOWN;
}
bool EnsureColorTarget(const D3D11_TEXTURE2D_DESC &target, DXGI_FORMAT format) {
    if (g.color && g.colorSrv && g.colorRtv && g.colorDesc.Width == target.Width &&
        g.colorDesc.Height == target.Height && g.colorDesc.SampleDesc.Count == target.SampleDesc.Count &&
        g.colorFormat == format)
        return true;
    ReleaseColorTarget();
    auto d = target;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.CPUAccessFlags = 0;
    d.MiscFlags = 0;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = format;
    d.SampleDesc = target.SampleDesc;
    if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.color)) ||
        FAILED(g.device->CreateShaderResourceView(g.color.Get(), nullptr, &g.colorSrv)) ||
        FAILED(g.device->CreateRenderTargetView(g.color.Get(), nullptr, &g.colorRtv))) {
        ReleaseColorTarget();
        return false;
    }
    g.colorDesc = target;
    g.colorFormat = format;
    return true;
}
void ReleasePropDepthTarget() {
    g.propDepth.Reset();
    g.propDsv.Reset();
    g.propSrv.Reset();
    g.propDepthDesc = {};
}
bool EnsurePropDepthTarget(const D3D11_TEXTURE2D_DESC &target) {
    if (g.propDepth && g.propDsv && g.propSrv && g.propDepthDesc.Width == target.Width &&
        g.propDepthDesc.Height == target.Height && g.propDepthDesc.SampleDesc.Count == target.SampleDesc.Count)
        return true;
    ReleasePropDepthTarget();
    auto d = target;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags = 0;
    d.MiscFlags = 0;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.SampleDesc = target.SampleDesc;
    D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
    ds.Format = DXGI_FORMAT_D32_FLOAT;
    ds.ViewDimension =
        target.SampleDesc.Count > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC sr{};
    sr.Format = DXGI_FORMAT_R32_FLOAT;
    sr.ViewDimension =
        target.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    sr.Texture2D.MipLevels = 1;
    if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.propDepth)) ||
        FAILED(g.device->CreateDepthStencilView(g.propDepth.Get(), &ds, &g.propDsv)) ||
        FAILED(g.device->CreateShaderResourceView(g.propDepth.Get(), &sr, &g.propSrv))) {
        ReleasePropDepthTarget();
        return false;
    }
    g.propDepthDesc = target;
    return true;
}
void ReleaseAtmosphereEdges() {
    g.atmosphereEdges.Reset();
    g.atmosphereEdgesSrv.Reset();
    g.atmosphereEdgesRtv.Reset();
}
bool CreateStructuredRwBuffer(UINT count, UINT stride, ComPtr<ID3D11Buffer> &buf,
                              ComPtr<ID3D11ShaderResourceView> &srv, ComPtr<ID3D11UnorderedAccessView> &uav,
                              bool counter = false) {
    buf.Reset(); srv.Reset(); uav.Reset();
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = count * stride;
    bd.StructureByteStride = stride;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_UNKNOWN;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sv.Buffer.NumElements = count;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uv{};
    uv.Format = DXGI_FORMAT_UNKNOWN;
    uv.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uv.Buffer.NumElements = count;
    if (counter) uv.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_COUNTER;
    if (FAILED(g.device->CreateBuffer(&bd, nullptr, &buf)) ||
        FAILED(g.device->CreateShaderResourceView(buf.Get(), &sv, &srv)) ||
        FAILED(g.device->CreateUnorderedAccessView(buf.Get(), &uv, &uav))) {
        buf.Reset(); srv.Reset(); uav.Reset();
        return false;
    }
    return true;
}
bool CreateIndirectArgsBuffer(const UINT *init, UINT count, ComPtr<ID3D11Buffer> &out) {
    out.Reset();
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = count * sizeof(UINT);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    D3D11_SUBRESOURCE_DATA sd{};
    sd.pSysMem = init;
    return SUCCEEDED(g.device->CreateBuffer(&bd, &sd, &out));
}
void ReleaseWeatherPrepass() {
    g.weatherPrepassBuf.Reset(); g.weatherPrepassSrv.Reset(); g.weatherPrepassUav.Reset();
    g.weatherIndirectArgs.Reset();
    g.weatherPrepassCap = 0;
}
bool EnsureWeatherPrepass(UINT instances) {
    if (instances == 0) return false;
    if (!g.weatherIndirectArgs) {
        const UINT init[5] = {6u, 0u, 0u, 0u, 0u};
        if (!CreateIndirectArgsBuffer(init, 5u, g.weatherIndirectArgs)) return false;
    }
    if (g.weatherPrepassBuf && g.weatherPrepassSrv && g.weatherPrepassUav && g.weatherPrepassCap >= instances)
        return true;
    const UINT cap = (std::max)(instances, 4096u);
    if (!CreateStructuredRwBuffer(cap, 80u, g.weatherPrepassBuf, g.weatherPrepassSrv, g.weatherPrepassUav, true)) {
        g.weatherPrepassCap = 0;
        return false;
    }
    g.weatherPrepassCap = cap;
    return true;
}
void ReleaseSplashPrepass() {
    g.splashPrepassBuf.Reset(); g.splashPrepassSrv.Reset(); g.splashPrepassUav.Reset();
    g.splashIndirectArgs.Reset();
}
bool EnsureSplashPrepass() {
    if (g.splashPrepassBuf && g.splashPrepassSrv && g.splashPrepassUav) return true;
    return CreateStructuredRwBuffer(kSplashBands * kSplashGrid * kSplashGrid, 32u,
                                    g.splashPrepassBuf, g.splashPrepassSrv, g.splashPrepassUav, true);
}
bool EnsureSplashIndirectArgs() {
    if (g.splashIndirectArgs) return true;
    const UINT init[4] = {6u * kSplashParts, 0u, 0u, 0u};
    return CreateIndirectArgsBuffer(init, 4u, g.splashIndirectArgs);
}
void ReleaseFootSplashPrepass() {
    g.footSplashPrepassBuf.Reset(); g.footSplashPrepassSrv.Reset(); g.footSplashPrepassUav.Reset();
}
bool EnsureFootSplashPrepass() {
    if (g.footSplashPrepassBuf && g.footSplashPrepassSrv && g.footSplashPrepassUav) return true;
    return CreateStructuredRwBuffer(kFootSteps, 4u,
                                    g.footSplashPrepassBuf, g.footSplashPrepassSrv, g.footSplashPrepassUav);
}
void ReleaseTumbleweedLightBuf() {
    g.tumbleweedLightBuf.Reset(); g.tumbleweedLightSrv.Reset(); g.tumbleweedLightUav.Reset();
}
bool EnsureTumbleweedLightBuf() {
    if (g.tumbleweedLightBuf && g.tumbleweedLightSrv && g.tumbleweedLightUav) return true;
    return CreateStructuredRwBuffer(kTumbleweedMax, 16u,
                                    g.tumbleweedLightBuf, g.tumbleweedLightSrv, g.tumbleweedLightUav);
}
void ReleasePrepassBuffers() {
    ReleaseWeatherPrepass();
    ReleaseSplashPrepass();
    ReleaseFootSplashPrepass();
    ReleaseTumbleweedLightBuf();
}
bool AtmosphereEdgeTarget(UINT width,UINT height) {
    if(g.atmosphereEdges){
        D3D11_TEXTURE2D_DESC current{};g.atmosphereEdges->GetDesc(&current);
        if(current.Width==width&&current.Height==height)return true;
    }
    g.atmosphereEdges.Reset();g.atmosphereEdgesSrv.Reset();g.atmosphereEdgesRtv.Reset();
    D3D11_TEXTURE2D_DESC d{};d.Width=width;d.Height=height;d.MipLevels=d.ArraySize=1;
    d.Format=DXGI_FORMAT_R8_UINT;d.SampleDesc.Count=1;
    d.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    if(FAILED(g.device->CreateTexture2D(&d,nullptr,&g.atmosphereEdges))||
       FAILED(g.device->CreateShaderResourceView(g.atmosphereEdges.Get(),nullptr,&g.atmosphereEdgesSrv))||
       FAILED(g.device->CreateRenderTargetView(g.atmosphereEdges.Get(),nullptr,&g.atmosphereEdgesRtv))){
        g.atmosphereEdges.Reset();g.atmosphereEdgesSrv.Reset();g.atmosphereEdgesRtv.Reset();
        return false;
    }
    const char name[]="SourceMVM atmosphere MSAA edges";
    g.atmosphereEdges->SetPrivateData(WKPDID_D3DDebugObjectName,sizeof(name)-1,name);
    return true;
}
// Must match kExactWalkWidth/kExactWalkRows in the shaders.
constexpr UINT kExactWalkWidth = 1024, kExactWalkRows = 256;
void ReleaseExactWalks() {
    g.exactIndex.Reset();g.exactIndexSrv.Reset();g.exactIndexRtv.Reset();
    g.exactWalks.Reset();g.exactWalksSrv.Reset();g.exactWalksRtv.Reset();
    g.exactEntries.Reset();g.exactEntriesSrv.Reset();g.exactEntriesUav.Reset();
    g.exactCount.Reset();g.exactCountSrv.Reset();
}
// The shared exact walks' storage, kept at the frame's size. False leaves the composite walking
// each sample itself, as it did before.
bool ExactWalkTargets(UINT width,UINT height) {
    if(g.exactIndex&&g.exactWalks&&g.exactEntriesUav&&g.exactCountSrv){
        D3D11_TEXTURE2D_DESC current{};g.exactIndex->GetDesc(&current);
        if(current.Width==width&&current.Height==height)return true;
    }
    ReleaseExactWalks();
    D3D11_TEXTURE2D_DESC d{};d.Width=width;d.Height=height;d.MipLevels=d.ArraySize=1;
    d.Format=DXGI_FORMAT_R32G32B32A32_UINT;d.SampleDesc.Count=1;
    d.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
    D3D11_TEXTURE2D_DESC w=d;w.Width=kExactWalkWidth;w.Height=kExactWalkRows;w.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
    D3D11_BUFFER_DESC e{};e.ByteWidth=kExactWalkWidth*kExactWalkRows*16;e.StructureByteStride=16;
    e.BindFlags=D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE;e.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.Format=DXGI_FORMAT_UNKNOWN;u.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;
    u.Buffer.NumElements=kExactWalkWidth*kExactWalkRows;u.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_COUNTER;
    D3D11_BUFFER_DESC c{};c.ByteWidth=16;c.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC cv{};cv.Format=DXGI_FORMAT_R32_UINT;cv.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;cv.Buffer.NumElements=4;
    if(FAILED(g.device->CreateTexture2D(&d,nullptr,&g.exactIndex))||
       FAILED(g.device->CreateShaderResourceView(g.exactIndex.Get(),nullptr,&g.exactIndexSrv))||
       FAILED(g.device->CreateRenderTargetView(g.exactIndex.Get(),nullptr,&g.exactIndexRtv))||
       FAILED(g.device->CreateTexture2D(&w,nullptr,&g.exactWalks))||
       FAILED(g.device->CreateShaderResourceView(g.exactWalks.Get(),nullptr,&g.exactWalksSrv))||
       FAILED(g.device->CreateRenderTargetView(g.exactWalks.Get(),nullptr,&g.exactWalksRtv))||
       FAILED(g.device->CreateBuffer(&e,nullptr,&g.exactEntries))||
       FAILED(g.device->CreateShaderResourceView(g.exactEntries.Get(),nullptr,&g.exactEntriesSrv))||
       FAILED(g.device->CreateUnorderedAccessView(g.exactEntries.Get(),&u,&g.exactEntriesUav))||
       FAILED(g.device->CreateBuffer(&c,nullptr,&g.exactCount))||
       FAILED(g.device->CreateShaderResourceView(g.exactCount.Get(),&cv,&g.exactCountSrv))){
        ReleaseExactWalks();
        return false;
    }
    return true;
}
void ReleaseVolumeTargets() {
    g.historyValid = false;
    g.slotWritten = false;
    for (int k = 0; k < 2; ++k) {
        g.volumeHistory[k].Reset();g.volumeHistorySrv[k].Reset();g.volumeHistoryRtv[k].Reset();
        g.volumeHistoryGeometry[k].Reset();g.volumeHistoryGeometrySrv[k].Reset();
    }
    g.volume.Reset();
    g.volumeSrv.Reset();
    g.volumeRtv.Reset();
    g.volumeBlur.Reset();
    g.volumeBlurSrv.Reset();
    g.volumeBlurRtv.Reset();
    g.skyVolume.Reset();g.skyVolumeSrv.Reset();g.skyVolumeRtv.Reset();
    g.skyVolumeBlur.Reset();g.skyVolumeBlurSrv.Reset();g.skyVolumeBlurRtv.Reset();
    g.volumeGeometry.Reset();g.volumeGeometrySrv.Reset();g.volumeGeometryRtv.Reset();
    g.volumeWidth = g.volumeHeight = 0;
    ReleaseExactWalks();
}
bool VolumeTarget(UINT width, UINT height) {
    if (g.volume && g.volumeBlur && g.skyVolume && g.skyVolumeBlur && g.volumeGeometry && g.volumeHistory[0] &&
        g.volumeWidth == width && g.volumeHeight == height)
        return true;
    ReleaseVolumeTargets();
    D3D11_TEXTURE2D_DESC d{};
    d.Width = width;
    d.Height = height;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc = {1, 0};
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.volume)) ||
        FAILED(g.device->CreateShaderResourceView(g.volume.Get(), nullptr, &g.volumeSrv)) ||
        FAILED(g.device->CreateRenderTargetView(g.volume.Get(), nullptr, &g.volumeRtv)) ||
        FAILED(g.device->CreateTexture2D(&d, nullptr, &g.volumeBlur)) ||
        FAILED(g.device->CreateShaderResourceView(g.volumeBlur.Get(), nullptr, &g.volumeBlurSrv)) ||
        FAILED(g.device->CreateRenderTargetView(g.volumeBlur.Get(), nullptr, &g.volumeBlurRtv)) ||
        FAILED(g.device->CreateTexture2D(&d, nullptr, &g.skyVolume)) ||
        FAILED(g.device->CreateShaderResourceView(g.skyVolume.Get(), nullptr, &g.skyVolumeSrv)) ||
        FAILED(g.device->CreateRenderTargetView(g.skyVolume.Get(), nullptr, &g.skyVolumeRtv)) ||
        FAILED(g.device->CreateTexture2D(&d, nullptr, &g.skyVolumeBlur)) ||
        FAILED(g.device->CreateShaderResourceView(g.skyVolumeBlur.Get(), nullptr, &g.skyVolumeBlurSrv)) ||
        FAILED(g.device->CreateRenderTargetView(g.skyVolumeBlur.Get(), nullptr, &g.skyVolumeBlurRtv)))
        return false;
    for (int k = 0; k < 2; ++k)
        if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.volumeHistory[k])) ||
            FAILED(g.device->CreateShaderResourceView(g.volumeHistory[k].Get(), nullptr, &g.volumeHistorySrv[k])) ||
            FAILED(g.device->CreateRenderTargetView(g.volumeHistory[k].Get(), nullptr, &g.volumeHistoryRtv[k])))
            return false;
    // One nearest-depth classification/unprojection per coarse texel, reused by
    // the 25-tap blur and all full-resolution MSAA composite samples.
    d.Format=DXGI_FORMAT_R32G32_FLOAT;
    if(FAILED(g.device->CreateTexture2D(&d,nullptr,&g.volumeGeometry))||
       FAILED(g.device->CreateShaderResourceView(g.volumeGeometry.Get(),nullptr,&g.volumeGeometrySrv))||
       FAILED(g.device->CreateRenderTargetView(g.volumeGeometry.Get(),nullptr,&g.volumeGeometryRtv)))return false;
    for(int k=0;k<2;++k)
        if(FAILED(g.device->CreateTexture2D(&d,nullptr,&g.volumeHistoryGeometry[k]))||
           FAILED(g.device->CreateShaderResourceView(g.volumeHistoryGeometry[k].Get(),nullptr,&g.volumeHistoryGeometrySrv[k])))return false;
    g.volumeWidth = width;
    g.volumeHeight = height;
    return true;
}
bool DepthSrvFormat(DXGI_FORMAT format, DXGI_FORMAT &texFormat, DXGI_FORMAT &srvFormat) {
    switch (format) {
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_TYPELESS:
        texFormat = DXGI_FORMAT_R32_TYPELESS;
        srvFormat = DXGI_FORMAT_R32_FLOAT;
        return true;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
        texFormat = DXGI_FORMAT_R24G8_TYPELESS;
        srvFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        return true;
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_TYPELESS:
        texFormat = DXGI_FORMAT_R16_TYPELESS;
        srvFormat = DXGI_FORMAT_R16_UNORM;
        return true;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32G8X24_TYPELESS:
        texFormat = DXGI_FORMAT_R32G8X24_TYPELESS;
        srvFormat = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        return true;
    default:
        return false;
    }
}
// A view of one of the game's own surfaces in the format our copy of it is read with, or null
// when the surface cannot be sampled. Made for one frame and released with it: nothing here keeps
// a game surface alive, and nothing is remembered by its address.
ComPtr<ID3D11ShaderResourceView> DirectSourceView(ID3D11Texture2D *texture, const D3D11_TEXTURE2D_DESC &d,
                                                  DXGI_FORMAT viewFormat) {
    ComPtr<ID3D11ShaderResourceView> view;
    if (viewFormat == DXGI_FORMAT_UNKNOWN || !(d.BindFlags & D3D11_BIND_SHADER_RESOURCE) || d.MipLevels != 1) return view;
    D3D11_SHADER_RESOURCE_VIEW_DESC sr{};
    sr.Format = viewFormat;
    sr.ViewDimension = d.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    sr.Texture2D.MipLevels = 1;
    if (FAILED(g.device->CreateShaderResourceView(texture, &sr, &view))) view.Reset();
    return view;
}
void ReleaseSceneDepthFallback() {
    g.sceneDepth.Reset();
    g.sceneSrv.Reset();
    g.sourceDesc = {};
}
bool EnsureSceneDepthFallback(const D3D11_TEXTURE2D_DESC &source) {
    if (g.sceneDepth && g.sceneSrv && g.sourceDesc.Width == source.Width && g.sourceDesc.Height == source.Height &&
        g.sourceDesc.Format == source.Format && g.sourceDesc.SampleDesc.Count == source.SampleDesc.Count)
        return true;
    ReleaseSceneDepthFallback();
    DXGI_FORMAT texFormat = DXGI_FORMAT_UNKNOWN, srvFormat = DXGI_FORMAT_UNKNOWN;
    if (!DepthSrvFormat(source.Format, texFormat, srvFormat)) return false;
    auto d = source;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags = 0;
    d.MiscFlags = 0;
    d.Format = texFormat;
    D3D11_SHADER_RESOURCE_VIEW_DESC sr{};
    sr.Format = srvFormat;
    sr.ViewDimension =
        d.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    sr.Texture2D.MipLevels = 1;
    if (FAILED(g.device->CreateTexture2D(&d, nullptr, &g.sceneDepth)) ||
        FAILED(g.device->CreateShaderResourceView(g.sceneDepth.Get(), &sr, &g.sceneSrv))) {
        ReleaseSceneDepthFallback();
        return false;
    }
    g.sourceDesc = source;
    return true;
}
} // namespace
void EndDevice() {
    ResetViewmodel();
    ResetNativeMaterial();
    rendererReady.store(false, std::memory_order_release);
    devicePending = false;
    EndShadowMaps();
    EndAmbientOcclusion();
    EndSunVisibility();
    Relight::EndLightEditor();
    EndGi();
    EndGroundFog();
    EndWindFluid();
    EndWeatherMaps();
    ReleaseGameTextures();
    ReleaseTumbleweeds();
    ReflectionProbes_Release();
    EndFootprints();
    g = Resources{};
    gHdr = Resources{};
    SetRenderStatus("Renderer device released");
}
// Device setup has dozens of steps, and any of them failing leaves the Environment off. Say which one.
bool SetupFailed(int line, HRESULT hr) {
    if (SUCCEEDED(hr)) return false;
    char text[96];
    snprintf(text, sizeof(text), "Renderer setup failed: EnvironmentRender.cpp line %d, hr=0x%08lx", line, (unsigned long)hr);
    SetRenderStatus(text);
    MvmDebugLog_LinefAlways("environment.shader", "%s", text);
    return true;
}
void BeginDevice(ID3D11Device *device, bool background) {
    if (device && g.device.Get() == device && (g.ready || devicePending))
        return; // swapchain size changed, not the D3D device

    EndDevice();
    if (!device)
        return;
    g.device = device;
    if (background && preparedShaders.empty()) {
        if (shaderPreparationFailed)
            return;
        devicePending = true;
        if (!pendingShaders.valid())
            pendingShaders = std::async(std::launch::async, PrepareShaders);
        SetRenderStatus("Preparing environment shaders in background...");
        return;
    }
    const ULONGLONG initializeStarted=GetTickCount64();
    Filmmaker::Render::ScopedOwnShaderCreation ownShaders;
    BeginShadowMaps(device);
    BeginAmbientOcclusion(device);
    BeginSunVisibility(device);
    BeginGi(device);
    BeginGroundFog(device);
    BeginWindFluid(device);
    if (SetupFailed(__LINE__, device->CreateDeferredContext(0, &g.context))) {
        SetRenderStatus("Could not create environment render context");
        return;
    }
    // WeatherVS, SplashVS and FootSplashVS each map IDs 0/3 and 2/4 to identical corners.
    // Keep the same two triangles and share the repeated vertex shader results per instance.
    constexpr uint16_t weatherQuadIndices[] = {0, 1, 2, 0, 2, 5};
    Buffer(sizeof(weatherQuadIndices), D3D11_BIND_INDEX_BUFFER, g.weatherQuadIndices, weatherQuadIndices);
    ComPtr<ID3DBlob> code;
    if (!Compile("ScreenVS", "vs_5_0", 0, code) ||
        SetupFailed(__LINE__, device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                          &g.screenVS)))
        return;
    for (int cm = 0; cm < 2; ++cm) {
        code.Reset();
        if (!Compile("BlitPS", "ps_5_0", 0, code, cm) ||
            SetupFailed(__LINE__, device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                             &g.blitPS[cm])))
            return;
    }
    code.Reset();
    if (!Compile("WeatherVS", "vs_5_0", 0, code) ||
        SetupFailed(__LINE__, device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                          &g.weatherVS)))
        return;
    code.Reset();
    if (!Compile("StormVS", "vs_5_0", 0, code) ||
        SetupFailed(__LINE__, device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&g.stormVS)))return;
    code.Reset();
    if (!Compile("SplashVS", "vs_5_0", 0, code) ||
        SetupFailed(__LINE__, device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.splashVS)))
        return;
    code.Reset();
    if (!Compile("FootSplashVS", "vs_5_0", 0, code) ||
        SetupFailed(__LINE__, device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.footSplashVS)))
        return;
    code.Reset();
    if (!Compile("ExactWalkVS", "vs_5_0", 0, code) ||
        SetupFailed(__LINE__, device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.exactWalkVS)))
        return;
    code.Reset();
    if (!Compile("MeshVS", "vs_5_0", 0, code) ||
        SetupFailed(__LINE__, 
            device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.meshVS)))
        return;
    D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,24,D3D11_INPUT_PER_VERTEX_DATA,0}};
    if (SetupFailed(__LINE__, 
            device->CreateInputLayout(layout, 3, code->GetBufferPointer(), code->GetBufferSize(), &g.layout)))
        return;
    constexpr std::pair<int, int> kReachableMsaa[] = {{0, 0}, {1, 0}, {1, 1}};
    for (const auto [ms, cm] : kReachableMsaa) {
        const int slot = ms + cm * 2;
        ComPtr<ID3D11PixelShader> *outputs[] = {
            &g.atmosphereDebugPS[slot], &g.atmosphereBasePS[slot], &g.atmosphereSnowPS[slot], &g.atmosphereWetPS[slot],
            &g.tumbleweedMeshPS[slot], &g.meshDryPS[slot], &g.meshWetPS[slot], &g.meshSnowPS[slot], &g.meshWetOverlayPS[slot],
            &g.weatherPS[slot], &g.volumeGeometryPS[slot], &g.volumeGustPS[slot], &g.exactListV2PS[slot],
            &g.compositeFastPS[slot], &g.stormPS[slot], &g.splashPS[slot], &g.veilPS[slot]};
        static_assert(sizeof(outputs) / sizeof(outputs[0]) == EnvironmentMultiVariantPixelCount,
                      "Every multi-variant environment pixel shader needs an output");
        for (size_t k = 0; k < EnvironmentMultiVariantPixelCount; ++k) {
            code.Reset();
            if (!Compile(EnvironmentMultiVariantPixelEntries[k], "ps_5_0", ms, code, cm) ||
                SetupFailed(__LINE__, device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                 outputs[k]->GetAddressOf())))
                return;
        }
    }
    auto createRequiredPs = [&](const char *entry, int ms, int cm, ComPtr<ID3D11PixelShader> &out) -> bool {
        code.Reset();
        return Compile(entry, "ps_5_0", ms, code, cm) &&
               !SetupFailed(__LINE__, device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &out));
    };
    if (!createRequiredPs("AtmosphereBasePixelPS", 1, 1, g.atmosphereBasePixelPS) ||
        !createRequiredPs("AtmosphereSnowPixelPS", 1, 1, g.atmosphereSnowPixelPS) ||
        !createRequiredPs("AtmosphereWetPixelPS", 1, 1, g.atmosphereWetPixelPS) ||
        !createRequiredPs("CompositeFastPixelPS", 1, 1, g.compositeFastPixelPS) ||
        !createRequiredPs("SkyVolumeCopyPS", 0, 0, g.skyVolumeCopyPS) ||
        !createRequiredPs("VolumeGroundFogPS", 0, 0, g.volumeGroundFogPS) ||
        !createRequiredPs("VolumeGustFroxelPS", 0, 0, g.volumeGustFroxelPS) ||
        !createRequiredPs("VolumeHeightFogPS", 0, 0, g.volumeHeightFogPS) ||
        !createRequiredPs("AlyxVolumeHeightFogPS", 0, 0, g.alyxVolumeHeightFogPS) ||
        !createRequiredPs("VolumeCloudsPS", 0, 0, g.volumeCloudsPS) ||
        !createRequiredPs("VolumeBlurPS", 0, 0, g.volumeBlurPS) ||
        !createRequiredPs("VolumeTemporalPS", 0, 0, g.volumeTemporalPS) ||
        !createRequiredPs("SnowSurfacePS", 0, 0, g.snowSurfacePS))
        return;
    code.Reset();
    if(!Compile("AtmosphereEdgePS","ps_5_0",1,code,1)||
       SetupFailed(__LINE__, device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&g.atmosphereEdgePS)))return;
    for (const auto [ms, cm] : kReachableMsaa) {
        const int slot = ms + cm * 2;
        code.Reset();
        if (!Compile("WeatherPrepassCS", "cs_5_0", ms, code, cm) ||
            SetupFailed(__LINE__, device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.weatherPrepassCS[slot])))
            return;
        code.Reset();
        if (!Compile("TumbleweedLightCS", "cs_5_0", ms, code, cm) ||
            SetupFailed(__LINE__, device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.tumbleweedLightCS[slot])))
            return;
    }
    for (int sms = 0; sms < 2; ++sms) {
        code.Reset();
        if (!Compile("SplashCompactPrepassCS", "cs_5_0", sms, code, 0) ||
            SetupFailed(__LINE__, device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.splashCompactPrepassCS[sms])))
            return;
    }
    code.Reset();
    if (CompileOptional("BlitPixelPS", "ps_5_0", 0, code, 1))
        device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.blitPixelPS);
    for (int cm = 0; cm < 2; ++cm) {
        code.Reset();
        if (CompileOptional("GradePS", "ps_5_0", 0, code, cm))
            device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.gradePS[cm]);
    }
    for (const auto [ms, cm] : kReachableMsaa) {
        const int slot = ms + cm * 2;
        code.Reset();
        if (CompileOptional("GustFroxelCS", "cs_5_0", ms, code, cm))
            device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.gustFroxelCS[slot]);
    }
    code.Reset();
    if (CompileOptional("RainMapCS", "cs_5_0", 0, code, 0))
        device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.rainMapCS);
    code.Reset();
    if (CompileOptional("FootSplashPrepassCS", "cs_5_0", 0, code, 0))
        device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g.footSplashPrepassCS);
    if (!Buffer(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER, g.constants) ||
        !Buffer(sizeof(ObjectConstants), D3D11_BIND_CONSTANT_BUFFER, g.objectConstants))
        return;
    D3D11_SAMPLER_DESC materialSampler{};materialSampler.Filter=D3D11_FILTER_ANISOTROPIC;
    materialSampler.AddressU=materialSampler.AddressV=materialSampler.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;
    materialSampler.MaxAnisotropy=8;materialSampler.MaxLOD=D3D11_FLOAT32_MAX;
    if(SetupFailed(__LINE__, device->CreateSamplerState(&materialSampler,&g.materialSampler)))return;
    D3D11_SAMPLER_DESC shelterCmp{};
    shelterCmp.Filter=D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    shelterCmp.AddressU=shelterCmp.AddressV=shelterCmp.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    shelterCmp.ComparisonFunc=D3D11_COMPARISON_LESS_EQUAL;shelterCmp.MaxLOD=D3D11_FLOAT32_MAX;
    if(SetupFailed(__LINE__, device->CreateSamplerState(&shelterCmp,&g.shelterCmpSampler)))return;
    D3D11_SAMPLER_DESC coverLin{};
    coverLin.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    coverLin.AddressU=coverLin.AddressV=coverLin.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    coverLin.MaxLOD=D3D11_FLOAT32_MAX;
    if(SetupFailed(__LINE__, device->CreateSamplerState(&coverLin,&g.coverLinearSampler)))return;
    D3D11_RASTERIZER_DESC r{};
    r.FillMode = D3D11_FILL_SOLID;
    r.CullMode = D3D11_CULL_NONE;
    r.DepthClipEnable = TRUE;
    r.MultisampleEnable = TRUE;
    if (SetupFailed(__LINE__, device->CreateRasterizerState(&r, &g.raster)))
        return;
    D3D11_DEPTH_STENCIL_DESC d{};
    d.DepthEnable = TRUE;
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    d.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (SetupFailed(__LINE__, device->CreateDepthStencilState(&d, &g.depth[0])))
        return;
    d.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
    if (SetupFailed(__LINE__, device->CreateDepthStencilState(&d, &g.depth[1])))
        return;
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = D3D11_COMPARISON_EQUAL;
    if (SetupFailed(__LINE__, device->CreateDepthStencilState(&d, &g.depthEqual)))
        return;
    d.DepthEnable = FALSE;
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (SetupFailed(__LINE__, device->CreateDepthStencilState(&d, &g.noDepth)))
        return;
    D3D11_BLEND_DESC b{};
    b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (SetupFailed(__LINE__, device->CreateBlendState(&b, &g.opaque)))
        return;
    b.RenderTarget[0].BlendEnable = TRUE;
    b.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    b.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    if (SetupFailed(__LINE__, device->CreateBlendState(&b, &g.alpha)))
        return;
    D3D11_BLEND_DESC ub{};
    ub.RenderTarget[0].BlendEnable = TRUE;
    ub.RenderTarget[0].SrcBlend = D3D11_BLEND_DEST_ALPHA;
    ub.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    ub.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    ub.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    ub.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_SRC_ALPHA;
    ub.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    ub.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (SetupFailed(__LINE__, device->CreateBlendState(&ub, &g.underBlend)))
        return;
    g.ready = true;
    rendererReady.store(true, std::memory_order_release);
    gHdr = g; // share immutable shaders/states; HDR and display allocate independent frame surfaces.
    // Release compiled bytecode blobs once D3D11 shader objects exist; disk/bundle cache serves reloads.
    preparedShaders.clear();
    preparedShaders.shrink_to_fit();
    SetRenderStatus("Ready");
    MvmDebugLog_LinefAlways("environment.shader", "device ready ms=%llu",GetTickCount64()-initializeStarted);
}
bool RendererReady() { return rendererReady.load(std::memory_order_acquire); }
bool PumpDevicePreparation() {
    if (devicePending && pendingShaders.valid() &&
        pendingShaders.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        devicePending = false;
        try {
            preparedShaders = pendingShaders.get();
            // Own a reference across EndDevice inside BeginDevice.
            auto device = g.device;
            BeginDevice(device.Get());
        } catch (const std::exception &e) {
            shaderPreparationFailed = true;
            SetRenderStatus("Environment shader preparation failed; see mvm_debug");
            MvmDebugLog_LinefAlways("environment.shader", "background preparation failed: %s", e.what());
        }
    }
    return g.ready;
}
void SetSmokeDebugView(bool on) { g_smokeDebug = on; }
bool SmokeDebugView() { return g_smokeDebug; }
void SetShadowCascadeView(bool on) { g_shadowCascadeDebug = on; }
bool ShadowCascadeView() { return g_shadowCascadeDebug; }
void SetRainExposureView(int view) { g_rainExposureDebug = view; }
int RainExposureView() { return g_rainExposureDebug; }
void SetFootView(bool on) { g_footDebug = on; }
bool FootView() { return g_footDebug; }
void SetSmokeAbsorbance(ID3D11ShaderResourceView *view, unsigned width, unsigned height) {
    const bool usable = view && width && height;
    g_smokeView = usable ? view : nullptr;
    g_smokeWidth = usable ? width : 0;
    g_smokeHeight = usable ? height : 0;
}
void EndEnvironmentPresent() { ++g.present; ReflectionProbes_EndPresent(); }
bool Render(ID3D11DeviceContext *immediate, ID3D11RenderTargetView *target, ID3D11DepthStencilView *depth,
            const Frame &input, float depthMin, float depthMax, ID3D11Texture2D *nativeHdrSource) {
    // "Off" has to mean off. The GI volumes, AO, shadow atlases and screen-sized targets stay
    // allocated after the last pass is switched off, and only a map change used to free them:
    // users reported the whole PC lagging after turning Environment on and off again (2026-10-13).
    // After kIdleReleaseFrames inactive frames, release everything through the device-loss path
    // (EndDevice). Switching back on rebuilds it the same way a new device does (BeginDevice).
    constexpr unsigned kIdleReleaseFrames = 300;
    static unsigned s_idleFrames = 0;
    static ComPtr<ID3D11Device> s_idleReleasedDevice;
    if (!input.active) {
        // Nothing is drawn, so nothing asks for off-screen reflections: without this the last wet
        // frame's request kept CS2's probes read back and the tone curve measured while it was off,
        // and the release below kept it (ReflectionProbes_Release preserves the request).
        ReflectionProbes_Want(false);
        if (++s_idleFrames == kIdleReleaseFrames && (g.ready || devicePending) && g.device) {
            s_idleReleasedDevice = g.device;
            EndDevice();
            SetRenderStatus("Off (resources released)");
            MvmDebugLog_LinefAlways("environment.idle", "released renderer resources after %u inactive frames", kIdleReleaseFrames);
        }
        g.materialImages.clear();gHdr.materialImages.clear();
        g.meshes.clear();gHdr.meshes.clear();
        g.dynamicMeshes.clear();gHdr.dynamicMeshes.clear();
        EndFootprints();
        return false;
    }
    RenderPrivateTextureScope privateTextures;
    Frame lightingFrame;
    if(input.nativeLightingPass){
        lightingFrame=input;Climate neutral;
        for(int i=0;i<ClimateCount;++i)if(std::strcmp(ClimateSpecs()[i].page,"lighting")==0)neutral.values[i]=input.scene.climate.values[i];
        for(auto field:{CL_enabled,CL_sunAzimuth,CL_sunElevation,CL_sunPower,CL_shadowRange})neutral[field]=input.scene.climate[field];
        lightingFrame.scene.climate=neutral;lightingFrame.scene.exposure=1;lightingFrame.scene.tint={1,1,1};lightingFrame.scene.weather.type=0;
    }
    if(input.proof.enabled||input.relight.enabled){
        if(!input.nativeLightingPass)lightingFrame=input;
        lightingFrame.scene.climate[CL_relighting]=0;
    }
    const Frame& baseFrame=(input.nativeLightingPass||input.proof.enabled||input.relight.enabled)?lightingFrame:input;
    Frame stormFrame;
    const auto storm = EvaluateStorm(baseFrame.scene.climate, baseFrame.time);
    bool stormLighting = false;
    if (storm.flash > 0.f && baseFrame.scene.climate[CL_storm] > .5f && baseFrame.scene.climate[CL_enabled] > .5f) {
        stormFrame = baseFrame;
        stormLighting = AddStormLight(stormFrame, storm);
    }
    const Frame &f = stormLighting ? stormFrame : baseFrame;
    if (MvmDebugLog_Active()) {
        static uint32_t lastEvent = ~0u;
        static int lastLit = -1;
        int lit = storm.flash > 0 ? (stormLighting ? 2 : 1) : 0;
        if (lastEvent != storm.event || lastLit != lit) {
            MvmDebugLog_Linef("environment.storm", "time=%.4f event=%u age=%.4f flash=%.3f source=(%.1f %.1f %.1f) shadowedEmitter=%d geometry=%d",
                input.time, storm.event, storm.age, storm.flash, storm.source.x, storm.source.y, storm.source.z, int(stormLighting), int(bool(input.occlusion)));
            lastEvent = storm.event; lastLit = lit;
        }
    }
    s_idleFrames = 0;
    if (s_idleReleasedDevice) {
        auto device = std::move(s_idleReleasedDevice);
        // A device change while released already began the new device: never rebuild on the old one.
        if (!g.device && !devicePending) {
            MvmDebugLog_LinefAlways("environment.idle", "rebuilding renderer resources (switched back on)");
            BeginDevice(device.Get(), true);
        }
    }
    PumpHardwareRayProbe(g.device.Get(),f);
    if (!PumpDevicePreparation())
        return false;
    ResourceScope resourceScope(f.hdr);
    if (!g.ready || !immediate || !target) {
        SetRenderStatus("Renderer unavailable");
        return false;
    }
    if (!depth) {
        SetRenderStatus("Waiting for world depth");
        return false;
    }
    if (!std::isfinite(depthMin) || !std::isfinite(depthMax) || depthMin < 0 || depthMax > 1 ||
        depthMin >= depthMax) {
        SetRenderStatus("Waiting for valid world depth range");
        return false;
    }
    ComPtr<ID3D11Resource> targetResource, depthResource;
    target->GetResource(&targetResource);
    depth->GetResource(&depthResource);
    ComPtr<ID3D11Texture2D> targetTexture, depthTexture;
    if (FAILED(targetResource.As(&targetTexture)) || FAILED(depthResource.As(&depthTexture))) {
        SetRenderStatus("Unsupported render resources");
        return false;
    }
    D3D11_TEXTURE2D_DESC td{}, dd{};
    ProbeViewmodel(immediate,depthTexture.Get(),f.camera.x,f.camera.y,f.camera.z);
    targetTexture->GetDesc(&td);
    depthTexture->GetDesc(&dd);
    D3D11_RENDER_TARGET_VIEW_DESC rt{};
    target->GetDesc(&rt);
    // The native LDR surface already contains display-encoded pixels. Weapon
    // passes can leave either its UNORM or sRGB view bound; that binding must not
    // choose the transfer applied to our newly generated sky/cloud radiance.
    // Decode the scene and encode the final composition through consistent sRGB
    // views of typeless display surfaces. HDR and explicitly typed targets keep
    // their native interpretation.
    DXGI_FORMAT displayFormat = rt.Format;
    if (!f.hdr) {
        if (td.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS &&
            (rt.Format == DXGI_FORMAT_R8G8B8A8_UNORM || rt.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))
            displayFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        else if (td.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS &&
                 (rt.Format == DXGI_FORMAT_B8G8R8A8_UNORM || rt.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB))
            displayFormat = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        else if (td.Format == DXGI_FORMAT_B8G8R8X8_TYPELESS &&
                 (rt.Format == DXGI_FORMAT_B8G8R8X8_UNORM || rt.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB))
            displayFormat = DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
    }
    ID3D11RenderTargetView *displayTarget = target;
    if (displayFormat != rt.Format) {
        auto displayDesc = rt;
        displayDesc.Format = displayFormat;
        if (!g.displayRtv || g.displayResource.Get() != targetResource.Get() ||
            std::memcmp(&g.displayDesc, &displayDesc, sizeof(displayDesc)) != 0) {
            ComPtr<ID3D11RenderTargetView> displayView;
            if (FAILED(g.device->CreateRenderTargetView(targetTexture.Get(), &displayDesc, &displayView))) {
                SetRenderStatus("Could not create display color view");
                return false;
            }
            g.displayRtv = displayView;
            g.displayResource = targetResource;
            g.displayDesc = displayDesc;
        }
        displayTarget = g.displayRtv.Get();
    }
    static bool described = false;
    if (!described && MvmDebugLog_Active()) {
        described = true;
        MvmDebugLog_LinefAlways(
            "environment.surfaces",
            "target=%p %ux%u format=%d samples=%u array=%u depth=%p %ux%u format=%d samples=%u array=%u",
            target, td.Width, td.Height, int(td.Format), td.SampleDesc.Count, td.ArraySize, depth, dd.Width,
            dd.Height, int(dd.Format), dd.SampleDesc.Count, dd.ArraySize);
    }
    if (td.ArraySize != 1 || dd.ArraySize != 1) {
        SetRenderStatus("Array scene surfaces are unsupported");
        return false;
    }
    Constants c{};
    c.vp = f.hasWorldToClip ? f.worldToClip : ViewProjection(f.camera, f.angles, f.projection);
    if (!Inverse(c.vp, c.inverse)) {
        SetRenderStatus("Waiting for valid camera projection");
        return false;
    }
    bool reversed = Transform(f.projection, {0, 0, -10000000}).z < .5f;
    const auto climate = EffectiveClimate(f.scene.climate);
    // What a gust blows along the ground is a layer of the fog volume (GustVolumeMarch).
    const auto &weatherNow = f.scene.weather;
    const bool sandWeather = weatherNow.type == 7 && weatherNow.count > 0;
    const bool sandLies = climate[CL_sand] > 0 && climate[CL_sand] > climate[CL_snow];
    // Blown sand runs along the ground under the Sand weather, and off lying sand under Clear.
    const bool sandGust = sandWeather || (weatherNow.type == 0 && sandLies);
    const bool windPrecip = (weatherNow.type >= 1 && weatherNow.type <= 3 && weatherNow.count > 0) || sandWeather;
    const bool gustVolume = climate[CL_gusts] > 0 && (windPrecip || sandGust);
    const bool volumes = climate[CL_clouds] > 0 || climate[CL_fogDensity] > 0 || climate[CL_groundFog] > 0 || gustVolume;
    const int quality = f.exporting ? 2 : 1;
    // Live preview marches the clouds/fog at quarter resolution; renders keep half.
    const UINT divider = f.exporting ? 1 : 4;
    // Step rolling tumbleweeds on demo time and include their bundled GLB mesh/textures in the GPU cache.
    const TumbleweedFrame tumbleweedFrame = !f.nativeLightingPass ? PrepareTumbleweeds(f, climate, c.vp) : TumbleweedFrame{};
    bool hasProps = false;
    bool hasLights = false;
    for (const auto &o : f.scene.objects) {
        if (!o.enabled) continue;
        if (o.IsLight()) hasLights = true;
        else if (!f.nativeLightingPass && o.mesh && o.cameraVisible) hasProps = true;
    }
    const bool hasTumbleweeds = !f.nativeLightingPass && tumbleweedFrame.mesh && !tumbleweedFrame.items.empty();
    const bool needPropDepth = hasProps || hasTumbleweeds;
    const bool needMarks = climate[CL_snow] > 0.f || climate[CL_sand] > 0.f;
    const bool needSteps = needMarks || climate[CL_wet] > 0.f || climate[CL_puddles] > 0.f ||
                           (weatherNow.type >= 1 && weatherNow.type <= 2 && weatherNow.count > 0) || g_footDebug;
    c.climate.fill(0.f);
    for (int i = 0; i < kShaderClimateCount; ++i)
        c.climate[i] = climate.values[i];
    c.climateClock = {float(std::fmod(f.time, 100000.0)),
                      float(std::fmod(f.time * climate[CL_windSpeed], 10000000.0)), 0, 0};
    const int cm = td.SampleDesc.Count > 1 ? 1 : 0;
    const bool lookOnly = !f.nativeLightingPass && !f.nativeLightingApplied && !f.proof.enabled && !f.relight.enabled &&
                          !volumes && climate[CL_sky] <= 0.f && climate[CL_snow] <= 0.f && climate[CL_sand] <= 0.f &&
                          climate[CL_wet] <= 0.f && climate[CL_puddles] <= 0.f && climate[CL_relight] <= 0.f &&
                          climate[CL_sunRelight] <= 0.f && !(climate[CL_worldGi] >= .5f && climate[CL_bounce] > 0.f) &&
                          !hasLights && !needPropDepth && weatherNow.type == 0 && storm.flash <= 0.f && !needSteps &&
                          !g_smokeDebug && !g_shadowCascadeDebug && !g_rainExposureDebug && !g_footDebug &&
                          !GroundFogOverlay() && !WindFluidOverlay() && g.gradePS[cm];
    if (lookOnly) {
        ReflectionProbes_Want(false);
        EndFootprints();
        ReleaseWorkingTarget();
        ReleasePropDepthTarget();
        ReleaseSceneDepthFallback();
        ReleaseAtmosphereEdges();
        ReleasePrepassBuffers();
        if (++g.nonVolumeFrames >= 60) {
            ReleaseVolumeTargets();
            g.nonVolumeFrames = 60;
        }
        if (++g.nonPingPongFrames >= 60) {
            ReleaseColorTarget();
            g.nonPingPongFrames = 60;
        }
        g.meshes.clear();
        g.dynamicMeshes.clear();
        g.materialImages.clear();
        if (!EnsureSourceColorFallback(td, displayFormat)) {
            SetRenderStatus("Could not allocate scene/depth surfaces");
            return false;
        }
        auto ctx = g.context.Get();
        ctx->ClearState();
        PrepareGroundFog(ctx, f, climate, false);
        PrepareWindFluid(ctx, f, climate, false);
        ctx->ClearState();
        const DepthExtent worldDepth = UsedDepthExtent(dd.Width, dd.Height, g_worldViewport);
        c.dimensions = {float(td.Width), float(td.Height), worldDepth.width, worldDepth.height};
        c.tint = Pack(f.scene.tint, f.scene.exposure);
        c.relightSky.w = f.nativeCompressedHdr ? 1.f : 0.f;
        ctx->CopyResource(g.sourceColor.Get(), targetTexture.Get());
        ctx->UpdateSubresource(g.constants.Get(), 0, nullptr, &c, 0, 0);
        ID3D11Buffer *cb = g.constants.Get();
        ctx->PSSetConstantBuffers(0, 1, &cb);
        D3D11_VIEWPORT viewport{0, 0, float(td.Width), float(td.Height), 0, 1};
        ctx->RSSetViewports(1, &viewport);
        ctx->RSSetState(g.raster.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        float blend[] = {0, 0, 0, 0};
        ctx->OMSetBlendState(g.opaque.Get(), blend, 0xffffffff);
        ctx->OMSetDepthStencilState(g.noDepth.Get(), 0);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(g.screenVS.Get(), nullptr, 0);
        ctx->PSSetShader(g.gradePS[cm].Get(), nullptr, 0);
        ID3D11ShaderResourceView *srcSrv = g.sourceColorSrv.Get();
        ctx->PSSetShaderResources(3, 1, &srcSrv);
        ctx->OMSetRenderTargets(1, &displayTarget, nullptr);
        {GPU_PASS_SCOPE(ctx, "composite: grade fast-path"); ctx->Draw(3, 0);}
        ctx->ClearState();
        ComPtr<ID3D11CommandList> commands;
        if (FAILED(ctx->FinishCommandList(FALSE, &commands))) {
            SetRenderStatus("Could not submit environment frame");
            return false;
        }
        {GPU_PASS_SCOPE(immediate, "environment composite (total)");
         immediate->ExecuteCommandList(commands.Get(), TRUE);}
        SetRenderStatus("Rendering", true);
        if (Relight::LightEditorActive() && target) {
            ComPtr<ID3D11Resource> resource; target->GetResource(&resource); ComPtr<ID3D11Texture2D> texture;
            if (resource && SUCCEEDED(resource.As(&texture))) {
                D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
                Relight::DrawLightMarkers(immediate, target, input.worldToClip.data(), input.camera, float(desc.Width), float(desc.Height));
            }
        }
        return true;
    }
    const bool earlyAtmoDebug = g_shadowCascadeDebug || g_rainExposureDebug > 0 || (f.relight.enabled && f.relight.view > 0);
    const int twCountEarly = (std::min)(int(tumbleweedFrame.items.size()), kTumbleweedMax);
    const bool earlyAtmoSnow = !earlyAtmoDebug && ((std::max)(climate[CL_snow], climate[CL_sand]) > 0.f || twCountEarly > 0);
    const bool earlyAtmoWet = !earlyAtmoDebug && (climate[CL_wet] > 0.f || climate[CL_puddles] > 0.f ||
                                                  (weatherNow.type == 1 && weatherNow.count > 0) ||
                                                  (climate[CL_snow] > 0.f && climate[CL_snow] >= climate[CL_sand]));
    const bool needAtmoPingPong = earlyAtmoSnow || earlyAtmoWet;
    const bool needMeshPingPong = hasProps && ((std::max)(climate[CL_snow], climate[CL_sand]) > 0.f) &&
                                  (climate[CL_wet] > 0.f || climate[CL_puddles] > 0.f ||
                                   (climate[CL_snow] > 0.f && climate[CL_snow] >= climate[CL_sand]));
    const DXGI_FORMAT internalColorFormat = InternalColorFormat(displayFormat, needAtmoPingPong || needMeshPingPong);
    if (!EnsureWorkingTarget(td, internalColorFormat)) {
        SetRenderStatus("Could not allocate scene/depth surfaces");
        return false;
    }
    const bool needPingPong = volumes || needAtmoPingPong || needMeshPingPong;
    if (needPingPong) {
        g.nonPingPongFrames = 0;
        if (!EnsureColorTarget(td, internalColorFormat)) {
            SetRenderStatus("Could not allocate volumetric surface");
            return false;
        }
    } else if (++g.nonPingPongFrames >= 60) {
        ReleaseColorTarget();
        g.nonPingPongFrames = 60;
    }
    if (volumes) {
        g.nonVolumeFrames = 0;
        if (!VolumeTarget((td.Width + divider - 1) / divider, (td.Height + divider - 1) / divider)) {
            SetRenderStatus("Could not allocate volumetric surface");
            return false;
        }
    } else if (++g.nonVolumeFrames >= 60) {
        ReleaseVolumeTargets();
        g.nonVolumeFrames = 60;
    }
    if (needPropDepth) {
        if (!EnsurePropDepthTarget(td)) {
            SetRenderStatus("Could not allocate prop depth surface");
            return false;
        }
    } else {
        ReleasePropDepthTarget();
    }
    if (weatherNow.type == 3 || weatherNow.type == 7) {
        // Give airborne ash and blown sand a little more opacity at typical settings. The slider
        // still covers the full range from no particles to the existing maximum.
        float &opacity = c.climate[CL_particleOpacity];
        opacity += .4f * opacity * (1.f - opacity);
    }
    c.stormSource = Pack(storm.source, storm.flash);
    for (int i = 0; i < kStormPointCount; ++i) {
        c.stormPoints[i] = Pack(storm.points[i], storm.width[i]);
        c.stormLinks[i] = {float(storm.parent[i]), storm.gain[i], 0, 0};
    }
    c.volumeDimensions = {float(g.volumeWidth), float(g.volumeHeight),
                          float(ClimateSteps(climate, f.exporting)), f.hdr ? 1.f : 0.f};
    // The live view blends the volume over frames (VolumeTemporalPS); a render marches every frame
    // whole. Last frame's volume is kept only across a short, steady step of the camera.
    const bool temporal = volumes && !f.exporting;
    if (temporal && g.slotPresent != g.present) {
        // The first live render of this present: the slot the last one wrote becomes the history.
        if (g.slotWritten) {
            g.historyValid = true;
            g.historyVp = g.slotVp;
            g.historyCamera = g.slotCamera;
            g.historyTick = g.slotTick;
            g.historySlot = 1 - g.historySlot;
        }
        g.slotPresent = g.present;
        g.slotWritten = false;
        ++g.temporalFrame;
    }
    {
        const Vec3 moved = f.camera - g.historyCamera;
        const bool usable = temporal && g.historyValid && GetTickCount64() - g.historyTick < 500 && Dot(moved, moved) < 150.f * 150.f;
        c.previousVp = g.historyVp;
        c.previousCamera = Pack(g.historyCamera);
        c.temporalInfo = {usable ? 1.f : 0.f, temporal ? float(std::fmod(g.temporalFrame * 0.6180339887, 1.0)) : 0.f, .12f, 0};
    }
    // Resolve all GPU meshes before recording any commands. Failure leaves the original image.
    std::set<MaterialImageKey> usedImages;
    for(const auto &o:f.scene.objects)if(o.enabled&&!o.IsLight()&&o.cameraVisible&&o.material.enabled){
        auto images=std::array<std::shared_ptr<const MaterialImage>,3>{o.material.albedoImage,o.material.normalImage,o.material.roughnessImage};
        for(int i=0;i<3;++i)if(images[i]){usedImages.insert({images[i].get(),i==0});if(!UploadMaterialImage(immediate,images[i],i==0)){SetRenderStatus("Could not upload material texture");return false;}}
    }
    // A GLB's own materials (one per part), used while no material is set on the object.
    for(const auto &o:f.scene.objects)if(o.enabled&&!o.IsLight()&&o.cameraVisible&&!o.material.enabled&&o.mesh)
        for(const auto &part:o.mesh->parts){
            auto images=std::array<std::shared_ptr<const MaterialImage>,3>{part.albedo,part.normal,part.roughnessMap};
            for(int i=0;i<3;++i)if(images[i]){usedImages.insert({images[i].get(),i==0});if(!UploadMaterialImage(immediate,images[i],i==0)){SetRenderStatus("Could not upload mesh texture");return false;}}
        }
    if(tumbleweedFrame.mesh)
        for(const auto &part:tumbleweedFrame.mesh->parts){
            auto images=std::array<std::shared_ptr<const MaterialImage>,3>{part.albedo,part.normal,part.roughnessMap};
            for(int i=0;i<3;++i)if(images[i]){usedImages.insert({images[i].get(),i==0});if(!UploadMaterialImage(immediate,images[i],i==0)){SetRenderStatus("Could not upload tumbleweed texture");return false;}}
        }
    for(auto it=g.materialImages.begin();it!=g.materialImages.end();)if(!usedImages.count(it->first))it=g.materialImages.erase(it);else ++it;
    std::set<const Mesh *> used;
    std::set<int> usedDynamic;
    auto ensureGpuMesh = [&](const std::shared_ptr<const Mesh> &source) -> bool {
        if (!source || source->vertices.empty()) return true;
        used.insert(source.get());
        if (g.meshes.count(source.get())) return true;
        GpuMesh mesh;
        mesh.source = source;
        if (!Buffer(UINT(source->vertices.size() * sizeof(Vertex)), D3D11_BIND_VERTEX_BUFFER, mesh.buffer,
                    source->vertices.data()))
            return false;
        g.meshes.emplace(source.get(), std::move(mesh));
        return true;
    };
    auto ensureDynamicMesh = [&](int id, const std::shared_ptr<const Mesh> &source) -> bool {
        if (!source || source->vertices.empty()) return true;
        usedDynamic.insert(id);
        const size_t bytes = source->vertices.size() * sizeof(Vertex);
        auto &dm = g.dynamicMeshes[id];
        if (dm.buffer && dm.capacity >= bytes) return true;
        dm.buffer.Reset();
        dm.capacity = 0;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = UINT(bytes);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(g.device->CreateBuffer(&bd, nullptr, &dm.buffer))) return false;
        dm.capacity = bytes;
        return true;
    };
    for (auto &o : f.scene.objects)
        if (o.enabled && !o.IsLight() && o.mesh) {
            const bool ok = (o.mesh->rig && !o.clip.empty()) ? ensureDynamicMesh(o.id, o.mesh) : ensureGpuMesh(o.mesh);
            if (!ok) {
                SetRenderStatus("Could not upload prop mesh");
                return false;
            }
        }
    if (tumbleweedFrame.mesh && !ensureGpuMesh(tumbleweedFrame.mesh)) {
        SetRenderStatus("Could not upload tumbleweed mesh");
        return false;
    }
    for (auto it = g.meshes.begin(); it != g.meshes.end();) {
        if (!used.count(it->first))
            it = g.meshes.erase(it);
        else
            ++it;
    }
    for (auto it = g.dynamicMeshes.begin(); it != g.dynamicMeshes.end();) {
        if (!usedDynamic.count(it->first))
            it = g.dynamicMeshes.erase(it);
        else
            ++it;
    }
    {
        const int twCount = (std::min)(int(tumbleweedFrame.items.size()), kTumbleweedMax);
        const float twShadow = climate[CL_contactShadows] > 0 ? 1.f : .45f;
        c.sandInfo = {sandGust && climate[CL_gusts] > 0 ? 1.f : 0.f, sandWeather ? 1.f : 0.f, float(twCount), twShadow};
        for (int i = 0; i < twCount; ++i)
            c.tumbleweeds[i] = Pack(tumbleweedFrame.items[size_t(i)].position, tumbleweedFrame.items[size_t(i)].radius);
    }
    c.camera = Pack(f.camera, reversed ? 1.f : 0.f);
    // Below 100% render scale the world depth fills only the top left of its texture.
    const DepthExtent worldDepth = UsedDepthExtent(dd.Width, dd.Height, g_worldViewport);
    c.dimensions = {float(td.Width), float(td.Height), worldDepth.width, worldDepth.height};
    c.depthRange = {depthMin, depthMax, climate[CL_alyxFog], NativeAlyxFogActive() ? 1.f : 0.f};
    c.fog = Pack(f.scene.fogColor, climate[CL_fogDensity]);
    c.tint = Pack(f.scene.tint, f.scene.exposure);
    // Publish the coating actors. Empty is the normal case (nobody on screen, or no coating on)
    // and leaves nothing excluded.
    {
        const int maxActors = int(sizeof(c.coatingActors) / sizeof(c.coatingActors[0]));
        int n = 0;
        unsigned airborne = 0; // pawns off the ground: their boots are not in the snow (ActorGround)
        int bodies = 0;
        for (const auto &a : f.actors) {
            if (n >= maxActors) break;
            if (a.hasFeet && !a.grounded) airborne |= 1u << n;
            for (int k = 0; k < kBodyBones; ++k) {
                const bool has = a.hasBody && a.body.has[k];
                c.actorBones[n * kBodyBones + k] = has ? Pack(a.body.bone[k], 1) : Float4{};
            }
            bodies += a.hasBody ? 1 : 0;
            c.coatingActors[n++] = {a.origin.x, a.origin.y, a.origin.z, a.radius};
        }
        for (int i = n; i < maxActors; ++i) c.coatingActors[i] = {0, 0, 0, 0};
        // The dead keep what CS2 draws too: their bodies' bones follow the living ones' in actorBones,
        // so the coatings leave corpses alone (BonesClaim). A ragdoll is not in the player mask, and the
        // snow lay over the bodies (reported 2026-11-17).
        int sets = n;
        for (const auto &body : f.fallen) {
            if (sets >= maxActors) break;
            for (int k = 0; k < kBodyBones; ++k)
                c.actorBones[sets * kBodyBones + k] = body.bones.has[k] ? Pack(body.bones.bone[k], 1) : Float4{};
            ++sets;
            ++bodies;
        }
        for (int i = sets; i < maxActors; ++i)
            for (int k = 0; k < kBodyBones; ++k) c.actorBones[i * kBodyBones + k] = {};
        // w: how many bodies' bones are in actorBones (living first, then the dead).
        c.coatingActorCount = {float(n), 0, float(airborne), bodies ? float(sets) : 0.f};
        if (MvmDebugLog_Active() && n > 0) {
            static ULONGLONG last = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - last > 3000) {
                last = now;
                MvmDebugLog_LinefAlways("environment.actors.bodies", "actors=%d withBones=%d", n, bodies);
            }
        }
    }
    // Set by the caller before every Render (the HDR grab renders twice per frame). The command
    // list below holds its own reference to the view.
    ID3D11ShaderResourceView *smokeView = g_smokeView;
    // yz: the part of it CS2 drew into, the same share as of the depth (below 100% render scale, the top left).
    c.smokeInfo = {smokeView ? 1.f : 0.f, std::floor(g_smokeWidth * worldDepth.width / dd.Width + .5f),
                   std::floor(g_smokeHeight * worldDepth.height / dd.Height + .5f), g_smokeDebug ? 1.f : 0.f};
    {
        int n = 0;
        for (const auto &s : f.smokes) {
            if (n >= Frame::kMaxSmokes) break;
            c.smokeVolumes[n++] = {s.center.x, s.center.y, s.center.z, s.radius};
        }
        for (int i = n; i < Frame::kMaxSmokes; ++i) c.smokeVolumes[i] = {0, 0, 0, 0};
        c.smokeVolumeCount = {float(n), 0, 0, 0};
    }
    const auto &w = f.scene.weather;
    // Sand weather (type 7) draws its airborne grains through ash's world-anchored dust path (type 3)
    // with sandInfo.y = 1, keeping the exact same lattice, roof cover and gust streaking.
    const int shaderWeatherType = w.type == 7 ? 3 : w.type;
    Vec3 center = w.follow ? f.camera : w.center;
    c.weatherCenter = Pack(center, w.radius);
    c.weatherParams = {w.height, w.size, float(shaderWeatherType), float(w.seed)};
    c.weatherOffset = {Wrap(f.time * w.windX, w.radius * 2), Wrap(f.time * w.windY, w.radius * 2),
                       Wrap(f.time * w.speed * (shaderWeatherType >= 4 ? 1 : -1), w.height),
                       float(std::fmod(f.time, 628.3185307))};
    // Rain count controls lattice occupancy, including fractional final-drop coverage.
    // Rain count is lattice occupancy out of 3000; snow, ash and sand use the same lattice with their own scale.
    const float occupancyScale = (shaderWeatherType == 2 || shaderWeatherType == 3) ? 6000.f : 3000.f;
    c.weatherColor = {w.color.x, w.color.y, w.color.z, std::clamp(float(w.count) / occupancyScale, 0.f, 1.f)};
    c.weatherVelocity = {w.windX, w.windY, w.speed * (shaderWeatherType >= 4 ? 1.f : -1.f), w.follow ? 1.f : 0.f};
    // Map collision bounds only: the visual caster bounds also enclose the 3D skybox miniature.
    const auto precipitation = PrecipitationLattice(w.radius, c.weatherColor.w, bool(f.occlusion), f.occlusion ? f.occlusion->low : Vec3{},
                                                    f.occlusion ? f.occlusion->high : Vec3{}, w.height);
    // The veil's optical density is the particles' own: particles (one per cell) per unit volume
    // times the coverage each adds. Opacity is applied in the shader, where the particles apply it too.
    const bool precipitating = shaderWeatherType >= 1 && shaderWeatherType <= 3 && w.count > 0;
    const float veilDensity = precipitating
        ? PrecipitationCrossSection(shaderWeatherType, w.size, climate[CL_streak]) /
              (precipitation.cell * precipitation.cell * precipitation.cell)
        : 0.f;
    c.weatherLattice = {precipitation.cell, float(precipitation.across), float(precipitation.layers), veilDensity};
    // Unmapped, the veil stops at about ten weather radii; mapped, at the map's own edge.
    c.weatherReach = {precipitation.reach, precipitation.reachUp, precipitation.mapped ? 16000.f : (std::max)(w.radius, 64.f) * 10, 0};
    c.weatherRegionLow = Pack(precipitation.low, precipitation.mapped ? 1.f : 0.f);
    c.weatherRegionHigh = Pack(precipitation.high, 0);
    Vec3 forward, right, up;
    CameraBasis(f.angles, forward, right, up);
    if (f.hasWorldToClip) {
        auto inverseView = Multiply(c.inverse, f.projection);
        right = Normalize(Transform(inverseView, {1, 0, 0}) - f.camera);
        up = Normalize(Transform(inverseView, {0, 1, 0}) - f.camera);
    }
    c.right = Pack(right);
    c.up = Pack(up);
    c.lighting.y = f.scene.ambient;
    int lightCount = 0;
    for (auto &o : f.scene.objects)
        if (o.enabled && o.IsLight() && lightCount < 16) {
            c.lightPosition[lightCount] = Pack(o.position, o.range);
            c.lightColor[lightCount] = Pack(o.color, o.intensity * StudioCue(o.studio, f.time));
            Vec3 dir, r, u;
            CameraBasis(o.angles, dir, r, u);
            c.lightDirection[lightCount] = Pack(dir, o.kind != "point" ? std::cos(Radians(o.cone * .5f)) : -1);
            c.lightRight[lightCount]=Pack(r,o.studio.width); c.lightUp[lightCount]=Pack(u,o.studio.height);
            c.lightStudio[lightCount]={o.kind=="area"?1.f:0.f,float(o.studio.pattern),float(o.studio.profile),o.studio.patternScale};
            c.lightPatternTime[lightCount].x=float(std::fmod(f.time*o.studio.rate+o.studio.phase,6283.185307));
            ++lightCount;
        }
    c.lighting.x = float(lightCount);
    // THE MAP'S LAMPS IN WET GROUND: only while there is wet ground to show them. Map light power
    // scales them while the Environment lights the map; CS2 draws them at their authored brightness
    // otherwise.
    {
        const bool wetGround = climate[CL_wet] > 0 || climate[CL_puddles] > 0 || climate[CL_snow] > 0;
        const bool volFog = climate[CL_fogDensity] > 0 || climate[CL_groundFog] > 0;
        const bool relitBulbs = f.relight.enabled && !f.relight.reference && f.relight.localLights;
        const auto lamps = (wetGround || volFog || relitBulbs) ? PuddleLamps(f.relight, f.camera)
                                     : PuddleLampTable{};
        for (unsigned i = 0; i < lamps.count * kPuddleLampRows; ++i)
            c.mapLamps[i] = {lamps.rows[i][0], lamps.rows[i][1], lamps.rows[i][2], lamps.rows[i][3]};
        c.mapLampInfo = {float(lamps.count), 0, 0, 0};
        if (MvmDebugLog_Active()) {
            static ULONGLONG last = 0;
            const auto now = GetTickCount64();
            if (now - last >= 3000) {
                last = now;
                const auto& r = lamps.rows;
                MvmDebugLog_LinefAlways("environment.puddleLamps",
                    "wet=%d native=%d power=%.2f lights=%zu count=%u first=(%.0f %.0f %.0f) kind=%.0f radiance=%.3f soft=%.1f",
                    int(wetGround), int(f.relight.enabled), f.relight.enabled ? f.relight.intensity : 1.f, f.relight.lights.size(),
                    lamps.count, r[0][0], r[0][1], r[0][2], r[1][3], r[1][0] + r[1][1] + r[1][2], r[0][3]);
            }
        }
    }
    if (g.timingPending) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
        UINT64 start = 0, end = 0;
        if (immediate->GetData(g.timingDisjoint.Get(), &disjoint, sizeof(disjoint),
                               D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
            immediate->GetData(g.timingStart.Get(), &start, sizeof(start), D3D11_ASYNC_GETDATA_DONOTFLUSH) ==
                S_OK &&
            immediate->GetData(g.timingEnd.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) ==
                S_OK) {
            // Stage marks: after shadow/GI preparation, after the full-screen surface pass; and for
            // precipitation, before the particles, after them, after the veil.
            UINT64 stages[2]{}, marks[3]{};
            bool staged = g.timingWeatherUsed, passes = true;
            for (int k = 0; passes && k < 2; ++k)
                passes = immediate->GetData(g.timingStages[k].Get(), &stages[k], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            for (int k = 0; staged && k < 3; ++k)
                staged = immediate->GetData(g.timingWeather[k].Get(), &marks[k], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            auto ms = [&](UINT64 a, UINT64 b) { return b >= a ? double(b - a) * 1000 / disjoint.Frequency : -1.0; };
            if (!disjoint.Disjoint && disjoint.Frequency && end >= start)
                MvmDebugLog_Linef("environment.gpu",
                                  "ms=%.3f shadowsGi=%.3f surfaces=%.3f particles=%.3f veil=%.3f worldGi=%.0f bounce=%.2f reflections=%.2f hdr=%.0f",
                                  ms(start, end), passes ? ms(start, stages[0]) : 0.0, passes ? ms(stages[0], stages[1]) : 0.0,
                                  staged ? ms(marks[0], marks[1]) : 0.0, staged ? ms(marks[1], marks[2]) : 0.0,
                                  g.timingSettings.x, g.timingSettings.y, g.timingSettings.z, g.timingSettings.w);
            g.timingPending = false;
        }
    }
    bool measure = MvmDebugLog_Active() && !g.timingPending && ((++g.timingFrame % 30) == 1);
    if (measure && !g.timingDisjoint) {
        D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(g.device->CreateQuery(&q, &g.timingStart)) ||
            FAILED(g.device->CreateQuery(&q, &g.timingEnd)))
            measure = false;
        for (auto &mark : g.timingWeather)
            if (FAILED(g.device->CreateQuery(&q, &mark)))
                measure = false;
        for (auto &mark : g.timingStages)
            if (FAILED(g.device->CreateQuery(&q, &mark)))
                measure = false;
        q.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        if (FAILED(g.device->CreateQuery(&q, &g.timingDisjoint)))
            measure = false;
    }
    measure = measure && g.timingStart && g.timingEnd && g.timingDisjoint && g.timingStages[0] && g.timingStages[1] &&
              g.timingWeather[0] && g.timingWeather[1] && g.timingWeather[2];
    auto ctx = g.context.Get();
    ctx->ClearState();
    if (measure) {
        ctx->Begin(g.timingDisjoint.Get());
        ctx->End(g.timingStart.Get());
    }
    // The native pass/depth identity, not distance from the camera, identifies
    // first-person receivers. Prepare their environment-only shadow layer.
    {GPU_PASS_SCOPE(ctx, "composite: shadow maps");
     PrepareShadowMaps(ctx, f, BindViewmodel(ctx,depthTexture.Get()));}
    ctx->ClearState();
    // Which pixels are a person: every coating (snow, sand, wet film, rain impacts) stays off them.
    const bool coating = climate[CL_snow] > 0 || climate[CL_sand] > 0 || climate[CL_wet] > 0 || climate[CL_puddles] > 0 ||
                         (w.type == 1 && w.count > 0) ||
                         (climate[CL_playerFill] > 1 && f.scene.climate[CL_relighting] > 0); // the fill light finds players by the same mask
    bool playerMask = false;
    if (coating) {GPU_PASS_SCOPE(ctx, "composite: player mask");
     playerMask = PreparePlayerMask(ctx, c.vp, td.Width, td.Height, reversed);}
    c.coatingActorCount.y = playerMask ? 1.f : 0.f;
    // Footprints: followed whenever snow, sand, wet ground, rain or footview is on; the 2048x2048
    // mark image is allocated only when snow or sand actually lies (needMarks).
    ID3D11ShaderResourceView* footprints=nullptr;
    ID3D11ShaderResourceView* footOccupancy=nullptr;
    int footStepCount=0;
    c.footInfo={0,0,0,0};
    for(auto& step:c.footSteps)step={0,0,0,-1e9f};
    for(auto& foot:c.footLive)foot={0,0,0,-1e9f};
    if(needSteps){
        ComPtr<ID3D11Device> footDevice;ctx->GetDevice(&footDevice);
        const auto marks=PrepareFootprints(footDevice.Get(),ctx,f,c.climateClock.x,needMarks||f.snowSurfacesLit);
        footprints=marks.view;footOccupancy=marks.occupancyView;footStepCount=marks.stepCount;
        c.footInfo={marks.view?1.f:0.f,g_footDebug?1.f:0.f,(marks.stepCount>0||g_footDebug)?1.f:0.f,marks.occupancyView?1.f:0.f};
        for(int i=0;i<marks.stepCount&&i<32;++i)c.footSteps[i]={marks.steps[i][0],marks.steps[i][1],marks.steps[i][2],marks.steps[i][3]};
        for(int i=0;i<32;++i){float *row=&c.footImpact[i/4].x;row[i%4]=marks.impact[i];}
        if(g_footDebug){for(int i=0;i<marks.feetCount&&i<24;++i)c.footLive[i]={marks.feet[i][0],marks.feet[i][1],marks.feet[i][2],marks.feet[i][3]};}
    } else if(!f.snowSurfacesLit) {
        EndFootprints();
    }
    ctx->ClearState();
    {GPU_PASS_SCOPE(ctx, "composite: world GI");PrepareGi(ctx, f);}
    ctx->ClearState();
    // Ground fog: step the fluid players push (once per demo time) and publish where to read it.
    {
        // The floor map also carries the map's water grid (BuildWaterGrid). Under our lighting the engine
        // draws its water unlit and the composite shades it (WaterSurfaceShade), so a map with water
        // wants the floor map whenever our lighting is on, in clear weather too.
        const bool mapWater = f.occlusion && f.occlusion->visual && !f.occlusion->visual->water.empty();
        const bool ourLighting = climate[CL_relight] > 0.f || f.nativeLightingApplied;
        const auto ground = PrepareGroundFog(ctx, f, climate,
                                             gustVolume || climate[CL_sand] > 0.f || climate[CL_snow] > 0.f || (mapWater && ourLighting));
        c.groundFogWindow = {ground.windowX, ground.windowY, ground.fluid ? 1.f / ground.windowWidth : 0.f,
                             ground.fluid ? 1.f / ground.windowHeight : 0.f};
        c.groundFogFloor = {ground.floorX, ground.floorY, ground.floorCell, ground.floorMap ? 1.f : 0.f};
        c.groundFogFloorSize = {ground.floorWidth, ground.floorHeight, ground.driftX, ground.driftY};
        ctx->ClearState();
        // Wind gusts: step the air the weather (or lying sand under Clear) is blown by and publish where to read it.
        const auto wind = PrepareWindFluid(ctx, f, climate, windPrecip || sandGust);
        c.windFluidWindow = {wind.originX, wind.originY, wind.perUnitX, wind.perUnitY};
        ctx->ClearState();
    }
    // Precompute frame-constant sky ambient for fogs and clouds once on CPU (replaces per-pixel SkyScatter marches).
    {
        Vec3 fogAmb = FogAmbientFromMapSky(f.relight.skyColor, !f.relight.map.empty());
        const float elevT = std::clamp(climate[CL_sunElevation] / 30.f, 0.f, 1.f);
        Vec3 cloudSky = Vec3{.10f, .14f, .22f} * (1.f - elevT) + Vec3{.32f, .39f, .5f} * elevT;
        if (volumes && climate[CL_sky] > 0.f) {
            auto cpuSkyColor = [&](Vec3 ray) {
                Vec3 col = ClimateSkyRadiance(climate, ray, 8, 4);
                if (storm.flash > 0.f) {
                    const Vec3 fd = Normalize(storm.source - f.camera + Vec3{0, 0, 1e-4f});
                    const float gain = storm.flash * .16f * std::pow(std::clamp(Dot(ray, fd) * .5f + .5f, 0.f, 1.f), 6.f);
                    col = col + Vec3{.55f * gain, .7f * gain, 1.f * gain};
                }
                return Vec3{(std::max)(col.x, 0.f), (std::max)(col.y, 0.f), (std::max)(col.z, 0.f)};
            };
            const Vec3 zenith = cpuSkyColor({0, 0, 1});
            auto skyAvg = [&](Vec3 sunDir) {
                const float lenXY = std::hypot(sunDir.x, sunDir.y);
                const Vec3 away = lenXY > 1e-3f ? Normalize({-sunDir.x / lenXY, -sunDir.y / lenXY, .2f}) : Normalize({1.f, 0.f, .2f});
                return (zenith + cpuSkyColor(away)) * .5f;
            };
            const Vec3 trueSun = ClimateTrueSunDirection(climate);
            cloudSky = skyAvg(trueSun);
            const Vec3 fogSky = ClimateMoonKey(climate) ? skyAvg(ClimateMoonDirection(climate)) : cloudSky;
            const float wSky = std::clamp(climate[CL_sky], 0.f, 1.f);
            fogAmb = fogAmb * (1.f - wSky) + (fogSky * .9f) * wSky;
        }
        c.fogAmbient = Pack(fogAmb, 0.f);
        c.cloudSkyLight = Pack(cloudSky, 0.f);
    }
    // Particles have no depth: what they did to the frame and where they are says how much fog is in
    // front of them. w: the mask is bound.
    // The ground coatings need it as well: they are painted over the frame and must leave effects be.
    if (climate[CL_fogDensity] > 0 || climate[CL_groundFog] > 0 || climate[CL_snow] > 0 || climate[CL_sand] > 0 || climate[CL_wet] > 0 || climate[CL_puddles] > 0 || gustVolume) {
        c.fogAmbient.w = PrepareFogFrontMask(ctx, td.Width, td.Height, worldDepth.width / dd.Width, worldDepth.height / dd.Height, volumes) ? 1.f : 0.f;
        const int anchors = (std::min)(int(f.fogEffects.size()), kFogEffectAnchors);
        for (int i = 0; i < anchors; ++i) {
            const auto &a = f.fogEffects[i];
            c.effectAnchors[i] = {a.position.x, a.position.y, a.position.z, a.radius};
        }
        c.effectAnchorCount = {float(anchors), 0, 0, 0};
    }
    if (measure) ctx->End(g.timingStages[0].Get());
    BindShadowMaps(ctx);
    {
        ID3D11SamplerState *coverSamplers[] = {g.shelterCmpSampler.Get(), g.coverLinearSampler.Get()};
        ctx->PSSetSamplers(11, 2, coverSamplers);
        ctx->VSSetSamplers(11, 2, coverSamplers);
    }
    BindGi(ctx);
    BindPlayerMask(ctx);
    {
        // CS2's own snow/water-bead textures and the bundled CC0 sand maps (EnvironmentGameTextures.h):
        // x ground texture bound, y droplets bound, z tile size (u), w 1 when sand.
        const bool rainy = f.scene.weather.type == 1 && f.scene.weather.count > 0;
        const auto game = BindGameTextures(g.device.Get(), ctx, !sandLies && climate[CL_snow] > 0, sandLies,
                                           (climate[CL_wet] > 0 || climate[CL_puddles] > 0 || rainy) && climate[CL_rainTexture] > .001f,
                                           int(std::lround(climate[CL_sandStyle])));
        c.gameTextureInfo = {(game.sand || game.snow) ? 1.f : 0.f, game.droplets ? climate[CL_rainTexture] : 0.f,
                             game.sand ? kSandTile : kGameSnowTile, game.sand ? 1.f : 0.f};
        // What wet ground mirrors off screen (EnvironmentReflectionProbes.h): asked for while a wet film
        // is drawn, so the next frame catches CS2's probes and measures the tone curve for it.
        // Water under our lighting mirrors them too.
        const bool waterShaded = f.occlusion && f.occlusion->visual && !f.occlusion->visual->water.empty() &&
                                 (climate[CL_relight] > 0.f || f.nativeLightingApplied);
        const bool wetFilm = climate[CL_wet] > 0 || climate[CL_puddles] > 0 || rainy || waterShaded;
        ReflectionProbes_Want(wetFilm);
        const float eye[3]{f.camera.x, f.camera.y, f.camera.z};
        const auto probes = ReflectionProbes_Bind(ctx, eye, f.relight.enabled);
        c.reflectionInfo = {probes.info[0], probes.info[1], probes.info[2], probes.info[3]};
        for (int i = 0; i < 4; ++i)
            c.reflectionIndex[i] = {probes.index[i * 4], probes.index[i * 4 + 1], probes.index[i * 4 + 2], probes.index[i * 4 + 3]};
    }
    {ID3D11ShaderResourceView* marks=footprints;ctx->PSSetShaderResources(41,1,&marks);
     ID3D11ShaderResourceView* occ=footOccupancy;ctx->PSSetShaderResources(61,1,&occ);
     // The marks wrap around the window, and are read smoothed (footSampler).
     auto wrap=g.materialSampler.Get();ctx->PSSetSamplers(7,1,&wrap);}
    // The frame and its depth as the game left them. Every pass below draws into our own targets
    // and the game's colour is written only by the final blit, after these views are unbound, so
    // surfaces that can be sampled are read in place; the others are copied as before.
    DXGI_FORMAT depthTexFmt = DXGI_FORMAT_UNKNOWN, depthSrvFmt = DXGI_FORMAT_UNKNOWN;
    if (!DepthSrvFormat(dd.Format, depthTexFmt, depthSrvFmt)) {
        SetRenderStatus("Unsupported scene depth format");
        return false;
    }
    ComPtr<ID3D11ShaderResourceView> directDepth, directColor;
    if (SourceDirectRead.load(std::memory_order_relaxed)) {
        directDepth = DirectSourceView(depthTexture.Get(), dd, depthSrvFmt);
        directColor = DirectSourceView(targetTexture.Get(), td, displayFormat);
    }
    if (directDepth) ReleaseSceneDepthFallback();
    else if (!EnsureSceneDepthFallback(dd)) {
        SetRenderStatus("Could not allocate scene/depth surfaces");
        return false;
    }
    if (directColor) ReleaseSourceColorFallback();
    else if (!EnsureSourceColorFallback(td, displayFormat)) {
        SetRenderStatus("Could not allocate scene/depth surfaces");
        return false;
    }
    ID3D11ShaderResourceView *const sceneView = directDepth ? directDepth.Get() : g.sceneSrv.Get();
    ID3D11ShaderResourceView *const sourceView = directColor ? directColor.Get() : g.sourceColorSrv.Get();
    {GPU_PASS_SCOPE(ctx, "composite: source copies");
     if (!directDepth) ctx->CopyResource(g.sceneDepth.Get(), depthTexture.Get());
     if (!directColor) ctx->CopyResource(g.sourceColor.Get(), targetTexture.Get());}
    if (MvmDebugLog_Active()) {
        static ULONGLONG last = 0;
        const auto now = GetTickCount64();
        if (now - last >= 3000) {
            last = now;
            MvmDebugLog_LinefAlways("environment.sources", "depthDirect=%d colorDirect=%d depthBind=0x%x colorBind=0x%x",
                                    int(!!directDepth), int(!!directColor), dd.BindFlags, td.BindFlags);
        }
    }
    c.viewmodelInfo.x=BindViewmodel(ctx,depthTexture.Get())?1.f:0.f;
    c.viewmodelInfo.z=f.nativeLightingApplied?1.f:0.f;
    c.viewmodelInfo.w=(f.proof.enabled||f.relight.enabled)&&f.hdr?1.f:0.f;
    c.viewmodelInfo.y=!f.nativeLightingApplied&&BindNativeMaterial(ctx,targetTexture.Get(),depthTexture.Get(),f,nativeHdrSource)?1.f:0.f;
    c.relightDebug.x=float(f.relight.enabled?f.relight.view:0);
    c.relightDebug.y=float(BindRelightRecords(ctx));
    c.relightDebug.z=f.relight.enabled&&!f.relight.reference?f.relight.ceiling:0.f;
    c.relightDebug.w=float(RelightClusterMode());
    // What the composite has of the relighting this frame (lamp glow, water glints read these).
    if(MvmDebugLog_Active()){static ULONGLONG last=0;const auto now=GetTickCount64();
        if(now-last>=3000){last=now;MvmDebugLog_LinefAlways("environment.composite.relight",
            "records=%.0f clusters=%.0f nativeApplied=%.0f nativeMaterial=%.0f ownedHdr=%.0f",
            c.relightDebug.y,c.relightDebug.w,c.viewmodelInfo.z,c.viewmodelInfo.y,c.viewmodelInfo.w);}}
    // The 3D skybox is a miniature standing outside the map, so only a directional source
    // reaches it meaningfully. Hand the owned sun and sky over for it.
    if(f.relight.enabled){
        const auto direction=Relight::SunDirection(f.relight.sunAngles);
        const auto radiance=Relight::SunRadiance(f.relight);
        const auto sky=Relight::SkyAmbient(f.relight,f.relight.indirect);
        c.relightSun={direction.x,direction.y,direction.z,f.relight.reference?1.f:0.f};
        c.relightSunColor={radiance.x,radiance.y,radiance.z,0};
        c.relightSky={sky.x,sky.y,sky.z,f.nativeCompressedHdr?1.f:0.f};
    }else{c.relightSun={};c.relightSunColor={};c.relightSky={};}
    c.relightSky.w=f.nativeCompressedHdr?1.f:0.f;
    c.relightSunColor.w=f.nativeSkyApplied?1.f:0.f;
    c.shadowDebug={g_shadowCascadeDebug?1.f:0.f,float(g_rainExposureDebug),0,0};
    // The fog and cloud composite shades interior pixels once (CompositePixelPS) while every sample
    // of such a pixel still holds one colour: nothing drawn per sample since the atmosphere pass.
    // Placed props are; rain, snow, their veil and the splashes are not, since they are drawn after
    // the fog composite (drawWeather). Ruling out weather here as well, left over from when they were
    // drawn before it, made the composite shade every sample of every pixel whenever it rained or
    // snowed: 4x MSAA at 1080p put the fog composite at 22 ms instead of 5.6 (Dust 2, 2026-11-19).
    bool volumeSplit=false;
    ID3D11RenderTargetView *workingTarget = g.workingRtv.Get();
    // The texture that holds the frame so far. The fog composite moves it to the other texture.
    ID3D11ShaderResourceView *frameView = g.workingSrv.Get();
    if (needPropDepth) ctx->ClearDepthStencilView(g.propDsv.Get(), D3D11_CLEAR_DEPTH, reversed ? 0.f : 1.f, 0);
    c.lighting.w = needPropDepth ? 1.f : 0.f;
    c.lighting.z=td.SampleDesc.Count>1&&dd.SampleDesc.Count>1&&AtmosphereEdgeTarget(td.Width,td.Height)?1.f:0.f;
    if(c.lighting.z==0) ReleaseAtmosphereEdges();
    if(volumes&&c.lighting.z>.5f&&VolumeCompositeSplit.load(std::memory_order_relaxed)){
        volumeSplit=!needPropDepth;
    }
    const int ms = dd.SampleDesc.Count > 1 ? 1 : 0;
    const int variant = ms + cm * 2;
    if (variant == 2 && !g.atmosphereBasePS[2]) {
        Filmmaker::Render::ScopedOwnShaderCreation ownShaders;
        ComPtr<ID3D11PixelShader> *rarePs[] = {
            &g.atmosphereDebugPS[2], &g.atmosphereBasePS[2], &g.atmosphereSnowPS[2], &g.atmosphereWetPS[2],
            &g.tumbleweedMeshPS[2], &g.meshDryPS[2], &g.meshWetPS[2], &g.meshSnowPS[2], &g.meshWetOverlayPS[2],
            &g.weatherPS[2], &g.volumeGeometryPS[2], &g.volumeGustPS[2], &g.exactListV2PS[2],
            &g.compositeFastPS[2], &g.stormPS[2], &g.splashPS[2], &g.veilPS[2]};
        static_assert(sizeof(rarePs) / sizeof(rarePs[0]) == EnvironmentMultiVariantPixelCount,
                      "Every multi-variant environment pixel shader needs a lazy (0,1) fallback");
        for (size_t k = 0; k < EnvironmentMultiVariantPixelCount; ++k) {
            ComPtr<ID3DBlob> code;
            if (CompileBytecode(EnvironmentMultiVariantPixelEntries[k], "ps_5_0", 0, code, 1))
                g.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, rarePs[k]->GetAddressOf());
        }
        ComPtr<ID3DBlob> csCode;
        if (CompileBytecode("WeatherPrepassCS", "cs_5_0", 0, csCode, 1))
            g.device->CreateComputeShader(csCode->GetBufferPointer(), csCode->GetBufferSize(), nullptr, &g.weatherPrepassCS[2]);
        csCode.Reset();
        if (CompileBytecode("GustFroxelCS", "cs_5_0", 0, csCode, 1))
            g.device->CreateComputeShader(csCode->GetBufferPointer(), csCode->GetBufferSize(), nullptr, &g.gustFroxelCS[2]);
        csCode.Reset();
        if (CompileBytecode("TumbleweedLightCS", "cs_5_0", 0, csCode, 1))
            g.device->CreateComputeShader(csCode->GetBufferPointer(), csCode->GetBufferSize(), nullptr, &g.tumbleweedLightCS[2]);
        if (!g.atmosphereBasePS[2] || !g.atmosphereDebugPS[2] || !g.atmosphereSnowPS[2] || !g.atmosphereWetPS[2]) return false;
    }
    const bool footSplashDraw = !g_footDebug && footStepCount > 0 &&
        (climate[CL_puddles] > 0 || climate[CL_wet] > 0 || climate[CL_snow] >= .25f || climate[CL_sand] >= .25f);
    const bool needFootSplashDraw = g_footDebug || footSplashDraw;
    const UINT weatherInstances = (w.type && w.count) ? (precipitating ? precipitation.Instances() : UINT(w.count)) : 0u;
    const bool useWeatherPrepass = weatherInstances > 0 && g.weatherPrepassCS[variant] && EnsureWeatherPrepass(weatherInstances);
    if (weatherInstances == 0) ReleaseWeatherPrepass();
    const bool wantSplash = w.type == 1 && w.count > 0;
    const bool useSplashCompact = wantSplash && g.splashCompactPrepassCS[ms] && EnsureSplashPrepass() && EnsureSplashIndirectArgs();
    if (!wantSplash) ReleaseSplashPrepass();
    const bool useFootSplashPrepass = needFootSplashDraw && g.footSplashPrepassCS && EnsureFootSplashPrepass();
    if (!needSteps) ReleaseFootSplashPrepass();
    const bool useTumbleweedLight = hasTumbleweeds && g.meshes.count(tumbleweedFrame.mesh.get()) &&
                                    g.tumbleweedLightCS[variant] && EnsureTumbleweedLightBuf();
    if (!hasTumbleweeds) ReleaseTumbleweedLightBuf();
    const unsigned prepassFlags = (useWeatherPrepass ? 1u : 0u) |
                                  (useFootSplashPrepass ? 4u : 0u) | (useTumbleweedLight ? 8u : 0u) |
                                  (useSplashCompact ? 16u : 0u);
    c.weatherRegionHigh.w = float(weatherInstances);
    c.weatherReach.w = float(prepassFlags);
    const bool blitSplit = c.lighting.z > .5f && g.blitPixelPS && !needPropDepth && !(w.type && w.count) &&
                           !needFootSplashDraw && storm.flash <= 0.f && climate[CL_chromatic] <= 0.f &&
                           (!volumes || volumeSplit);
    c.shadowDebug.z=volumeSplit?1.f:0.f;
    c.shadowDebug.w=blitSplit?1.f:0.f;
    ctx->UpdateSubresource(g.constants.Get(), 0, nullptr, &c, 0, 0);
    const bool rainMaps = shaderWeatherType == 1 && w.count > 0 &&
                          DrawRainMaps(ctx, g.rainMapCS.Get(), g.constants.Get(), c.climateClock.x, c.weatherParams.w);
    BindWeatherMaps(ctx, false, rainMaps);
    ID3D11Buffer *buffers[] = {g.constants.Get(), g.objectConstants.Get()};
    ctx->VSSetConstantBuffers(0, 2, buffers);
    ctx->PSSetConstantBuffers(0, 2, buffers);
    D3D11_VIEWPORT viewport{0, 0, float(td.Width), float(td.Height), 0, 1};
    ctx->RSSetViewports(1, &viewport);
    ctx->RSSetState(g.raster.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    float blend[] = {0, 0, 0, 0};
    ctx->OMSetBlendState(g.opaque.Get(), blend, 0xffffffff);
    ID3D11ShaderResourceView *srvs[] = {nullptr, sceneView, nullptr, sourceView};
    ctx->PSSetShaderResources(0, 4, srvs);
    // Bound once: later passes only rebind slots 0-4 and 10-12, and ClearState releases it.
    ctx->PSSetShaderResources(14, 1, &smokeView);
    ctx->OMSetRenderTargets(1, &workingTarget, nullptr);
    ctx->OMSetDepthStencilState(g.noDepth.Get(), 0);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(g.screenVS.Get(), nullptr, 0);
    // The sample-frequency shader used to repeat this identical eight-depth test for every
    // covered sample. A single-sample R8 mask preserves its exact decision for both passes.
    std::optional<GpuProfile::Scope> atmosphereScope;
    {static const unsigned pass=GpuProfile::PassId("composite: atmosphere surfaces");atmosphereScope.emplace(ctx,pass);}
    if(c.lighting.z>.5f){
        auto edgeTarget=g.atmosphereEdgesRtv.Get();ctx->OMSetRenderTargets(1,&edgeTarget,nullptr);
        ctx->PSSetShader(g.atmosphereEdgePS.Get(),nullptr,0);ctx->Draw(3,0);
        ctx->OMSetRenderTargets(1,&workingTarget,nullptr);
        auto edges=g.atmosphereEdgesSrv.Get();ctx->PSSetShaderResources(34,1,&edges);
    }
    if(measure)MvmDebugLog_Linef("environment.msaa.edges",
        "cached=%d target=%ux%u depth=%ux%u samples=%u/%u native=%.0f receiver=%.0f material=%.0f relight=%.2f sun=%.2f worldGi=%.0f bounce=%.2f coating=%.2f/%.2f/%.2f rain=%.0f/%.2f debug=%.0f/%.0f/%.0f",
        int(c.lighting.z>.5f),td.Width,td.Height,dd.Width,dd.Height,td.SampleDesc.Count,dd.SampleDesc.Count,
        c.viewmodelInfo.z,c.viewmodelInfo.w,c.viewmodelInfo.y,climate[CL_relight],climate[CL_sunRelight],
        climate[CL_worldGi],climate[CL_bounce],climate[CL_snow],climate[CL_wet],climate[CL_puddles],
        c.weatherParams.z,c.weatherColor.w,c.shadowDebug.x,c.shadowDebug.y,c.relightDebug.x);
    BindGroundFog(ctx); // t39: what transparent effects did to the frame, for the coatings
    BindWindFluid(ctx); // t42/s8: the gusts rough up wet ground and scour snow (ApplyCoatings)
    // 4-Pass Zero-Loss Atmosphere with strict ping-pong RTV/SRV (zero SRV/RTV aliasing).
    ID3D11RenderTargetView *pingRtv[2] = {g.workingRtv.Get(), g.colorRtv.Get()};
    ID3D11ShaderResourceView *pingSrv[2] = {g.workingSrv.Get(), g.colorSrv.Get()};
    int curSlot = 0;
    const bool atmoDebug = c.shadowDebug.y > 0.f || c.shadowDebug.x > 0.f || c.relightDebug.x > 0.f;
    const bool needAtmoSnow = !atmoDebug && ((std::max)(climate[CL_snow], climate[CL_sand]) > 0.f || c.sandInfo.z > .5f);
    const bool needAtmoWet = !atmoDebug && (climate[CL_wet] > 0.f || climate[CL_puddles] > 0.f ||
                                            (shaderWeatherType == 1 && c.weatherColor.w > 0.f) ||
                                            (climate[CL_snow] > 0.f && climate[CL_snow] >= climate[CL_sand]));
    if (atmoDebug) {
        ctx->PSSetShader(g.atmosphereDebugPS[variant].Get(), nullptr, 0);
        ctx->Draw(3, 0);
    } else {
        // MSAA: interior pixels are shaded once (pixel rate), then only edge pixels per sample.
        if (c.lighting.z > .5f) {
            ctx->PSSetShader(g.atmosphereBasePixelPS.Get(), nullptr, 0);
            ctx->Draw(3, 0);
        }
        ctx->PSSetShader(g.atmosphereBasePS[variant].Get(), nullptr, 0);
        ctx->Draw(3, 0);
        if (needAtmoSnow) {
            const int nextSlot = 1 - curSlot;
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->PSSetShaderResources(0, 1, &pingSrv[curSlot]);
            ctx->OMSetRenderTargets(1, &pingRtv[nextSlot], nullptr);
            if (c.lighting.z > .5f) {
                ctx->PSSetShader(g.atmosphereSnowPixelPS.Get(), nullptr, 0);
                ctx->Draw(3, 0);
            }
            ctx->PSSetShader(g.atmosphereSnowPS[variant].Get(), nullptr, 0);
            ctx->Draw(3, 0);
            curSlot = nextSlot;
        }
        if (needAtmoWet) {
            const int nextSlot = 1 - curSlot;
            ID3D11ShaderResourceView *noT0 = nullptr;
            ctx->PSSetShaderResources(0, 1, &noT0);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->PSSetShaderResources(0, 1, &pingSrv[curSlot]);
            ctx->OMSetRenderTargets(1, &pingRtv[nextSlot], nullptr);
            if (c.lighting.z > .5f) {
                ctx->PSSetShader(g.atmosphereWetPixelPS.Get(), nullptr, 0);
                ctx->Draw(3, 0);
            }
            ctx->PSSetShader(g.atmosphereWetPS[variant].Get(), nullptr, 0);
            ctx->Draw(3, 0);
            curSlot = nextSlot;
        }
        ID3D11ShaderResourceView *noT0 = nullptr;
        ctx->PSSetShaderResources(0, 1, &noT0);
    }
    workingTarget = pingRtv[curSlot];
    frameView = pingSrv[curSlot];
    atmosphereScope.reset();
    if (measure) ctx->End(g.timingStages[1].Get());
    UINT stride = sizeof(Vertex), offset = 0;
    if (needPropDepth) {
    ctx->OMSetRenderTargets(1, &workingTarget, g.propDsv.Get());
    ctx->OMSetDepthStencilState(g.depth[reversed ? 1 : 0].Get(), 0);
    ctx->IASetInputLayout(g.layout.Get());
    ctx->VSSetShader(g.meshVS.Get(), nullptr, 0);
    auto materialSampler=g.materialSampler.Get();ctx->PSSetSamplers(4,1,&materialSampler);
    const bool meshHasSnow = (std::max)(climate[CL_snow], climate[CL_sand]) > 0.f;
    const bool meshHasWet = climate[CL_wet] > 0.f || climate[CL_puddles] > 0.f ||
                            (climate[CL_snow] > 0.f && climate[CL_snow] >= climate[CL_sand]);
    ID3D11PixelShader *propMeshPS =
        meshHasSnow ? g.meshSnowPS[variant].Get() :
        meshHasWet  ? g.meshWetPS[variant].Get() :
                      g.meshDryPS[variant].Get();
    ctx->PSSetShader(propMeshPS, nullptr, 0);
    std::optional<GpuProfile::Scope> propScope;
    {static const unsigned pass=GpuProfile::PassId("composite: props");propScope.emplace(ctx,pass);}
    auto drawAllProps = [&](bool uploadDynamic) -> bool {
        bool drew = false;
        for (auto &o : f.scene.objects)
            if (!f.nativeLightingPass && o.enabled && !o.IsLight() && o.mesh && o.cameraVisible) {
                ObjectConstants oc{};
                oc.model = ModelMatrix(o.position, o.angles, o.scale);
                Matrix inverse{};
                if (!Inverse(oc.model, inverse))
                    continue;
                for (int i = 0; i < 4; ++i)
                    for (int j = 0; j < 4; ++j)
                        oc.normal[i * 4 + j] = inverse[j * 4 + i];
                oc.color = Pack(o.color, 1);
                const auto &m=o.material;oc.materialParams={m.roughness,m.metallic,m.emission,m.enabled?1.f:0.f};
                oc.materialCoat={m.coat,m.coatRoughness,m.anisotropy,m.normalStrength};
                oc.materialTextures={m.albedoImage?1.f:0.f,m.normalImage?1.f:0.f,m.roughnessImage?1.f:0.f,m.uvScale};
                auto images=std::array<std::shared_ptr<const MaterialImage>,3>{m.albedoImage,m.normalImage,m.roughnessImage};
                ID3D11ShaderResourceView* textures[3]{};
                for(int i=0;i<3;++i)if(m.enabled&&images[i])textures[i]=g.materialImages.at({images[i].get(),i==0}).view.Get();
                ctx->PSSetShaderResources(10,3,textures);
                ID3D11Buffer *buffer = nullptr;
                if (o.mesh->rig && !o.clip.empty()) {
                    auto &dm = g.dynamicMeshes[o.id];
                    buffer = dm.buffer.Get();
                    if (!buffer || o.mesh->vertices.empty()) continue;
                    if (uploadDynamic) {
                        D3D11_MAPPED_SUBRESOURCE mapped{};
                        if (FAILED(ctx->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) continue;
                        std::memcpy(mapped.pData, o.mesh->vertices.data(), o.mesh->vertices.size() * sizeof(Vertex));
                        ctx->Unmap(buffer, 0);
                    }
                } else {
                    buffer = g.meshes[o.mesh.get()].buffer.Get();
                }
                ctx->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
                if(!m.enabled&&!o.mesh->parts.empty()){
                    // A GLB: each part with the material its file gave it (textures, colour, roughness,
                    // metal), tinted by the object's colour. A material set on the object overrides all.
                    for(const auto &part:o.mesh->parts){
                        if(!part.count||part.first+part.count>o.mesh->vertices.size())continue;
                        oc.color=Pack({part.color.x*o.color.x/.65f,part.color.y*o.color.y/.65f,part.color.z*o.color.z/.65f},1);
                        oc.materialParams={part.roughness,part.metallic,0,1};
                        oc.materialCoat={0,.12f,0,1};
                        oc.materialTextures={part.albedo?1.f:0.f,part.normal?1.f:0.f,part.roughnessMap?1.f:0.f,1};
                        auto partImages=std::array<std::shared_ptr<const MaterialImage>,3>{part.albedo,part.normal,part.roughnessMap};
                        ID3D11ShaderResourceView* partTextures[3]{};
                        for(int i=0;i<3;++i)if(partImages[i])partTextures[i]=g.materialImages.at({partImages[i].get(),i==0}).view.Get();
                        ctx->PSSetShaderResources(10,3,partTextures);
                        ctx->UpdateSubresource(g.objectConstants.Get(), 0, nullptr, &oc, 0, 0);
                        ctx->Draw(part.count, part.first);
                        drew = true;
                    }
                    continue;
                }
                ctx->UpdateSubresource(g.objectConstants.Get(), 0, nullptr, &oc, 0, 0);
                ctx->Draw(UINT(o.mesh->vertices.size()), 0);
                drew = true;
            }
        return drew;
    };
    const bool drewAnyProp = drawAllProps(true);
    // 2-Pass Snow+Wet prop rendering: Pass 1 (MeshSnowPS) wrote un-graded linear RGB + snowLaid in .a
    // and populated propDsv. Copy non-prop background to the other ping-pong target, bind Pass 1 on t0,
    // and run MeshWetOverlayPS with DepthFunc=EQUAL, DepthWriteMask=ZERO to apply Wet + Grade + smoke.
    if (meshHasSnow && meshHasWet && drewAnyProp) {
        ID3D11Texture2D *pingTex[2] = {g.working.Get(), g.color.Get()};
        const int nextSlot = 1 - curSlot;
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->CopyResource(pingTex[nextSlot], pingTex[curSlot]);
        ctx->PSSetShaderResources(0, 1, &pingSrv[curSlot]);
        ctx->OMSetRenderTargets(1, &pingRtv[nextSlot], g.propDsv.Get());
        ctx->OMSetDepthStencilState(g.depthEqual.Get(), 0);
        ctx->PSSetShader(g.meshWetOverlayPS[variant].Get(), nullptr, 0);
        drawAllProps(false);
        ID3D11ShaderResourceView *noT0 = nullptr;
        ctx->PSSetShaderResources(0, 1, &noT0);
        curSlot = nextSlot;
        workingTarget = pingRtv[curSlot];
        frameView = pingSrv[curSlot];
        ctx->OMSetDepthStencilState(g.depth[reversed ? 1 : 0].Get(), 0);
    }
    // Rolling tumbleweeds: drawn into the same prop depth buffer before fog/drift volumes so distant
    // tumbleweeds sit naturally inside height fog and blown-sand drifts. objectColor.a = 0 keeps
    // static floor coatings off their twigs and enables shaded-alley ambient darkening.
    if (!f.nativeLightingPass && tumbleweedFrame.mesh && !tumbleweedFrame.items.empty() &&
        g.meshes.count(tumbleweedFrame.mesh.get())) {
        if (useTumbleweedLight) {
            GPU_PASS_SCOPE(ctx, "composite: tumbleweed light");
            ID3D11Buffer *psCbs[9]{};
            ctx->PSGetConstantBuffers(0, 9, psCbs);
            ctx->CSSetConstantBuffers(0, 9, psCbs);
            for (auto *cb : psCbs) if (cb) cb->Release();
            ID3D11ShaderResourceView *psSrvs[58]{};
            ctx->PSGetShaderResources(0, 58, psSrvs);
            ctx->CSSetShaderResources(0, 58, psSrvs);
            for (auto *sv : psSrvs) if (sv) sv->Release();
            ID3D11SamplerState *psSamps[13]{};
            ctx->PSGetSamplers(0, 13, psSamps);
            ctx->CSSetSamplers(0, 13, psSamps);
            for (auto *sm : psSamps) if (sm) sm->Release();
            ID3D11UnorderedAccessView *uav = g.tumbleweedLightUav.Get();
            ctx->CSSetUnorderedAccessViews(5, 1, &uav, nullptr);
            ctx->CSSetShader(g.tumbleweedLightCS[variant].Get(), nullptr, 0);
            ctx->Dispatch(1, 1, 1);
            ID3D11UnorderedAccessView *noUav = nullptr;
            ctx->CSSetUnorderedAccessViews(5, 1, &noUav, nullptr);
            ID3D11ShaderResourceView *noCsSrvs[58]{};
            ctx->CSSetShaderResources(0, 58, noCsSrvs);
            ctx->CSSetShader(nullptr, nullptr, 0);
            ID3D11ShaderResourceView *twLightSrv = g.tumbleweedLightSrv.Get();
            ctx->PSSetShaderResources(65, 1, &twLightSrv);
        }
        const auto &twMesh = *tumbleweedFrame.mesh;
        auto buffer = g.meshes[tumbleweedFrame.mesh.get()].buffer.Get();
        ctx->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
        ctx->PSSetShader(g.tumbleweedMeshPS[variant].Get(), nullptr, 0);
        const float twGain = 1.f; // lit by the map's own light in the shader (ShadeMaterial, brush)
        for (int twIndex = 0; twIndex < int(tumbleweedFrame.items.size()); ++twIndex) {
            const auto &tw = tumbleweedFrame.items[size_t(twIndex)];
            const float twAlpha = (useTumbleweedLight && twIndex < kTumbleweedMax) ? -float(twIndex + 1) : 0.f;
            ObjectConstants oc{};
            oc.model = tw.model;
            Matrix inverse{};
            if (!Inverse(oc.model, inverse)) continue;
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j)
                    oc.normal[i * 4 + j] = inverse[j * 4 + i];
            if (!twMesh.parts.empty()) {
                for (const auto &part : twMesh.parts) {
                    if (!part.count || part.first + part.count > twMesh.vertices.size()) continue;
                    oc.color = {part.color.x * twGain, part.color.y * twGain, part.color.z * twGain, twAlpha};
                    oc.materialParams = {part.roughness, part.metallic, 0, 1};
                    oc.materialCoat = {0, .12f, 0, 1};
                    oc.materialTextures = {part.albedo ? 1.f : 0.f, part.normal ? 1.f : 0.f, part.roughnessMap ? 1.f : 0.f, 1};
                    auto partImages = std::array<std::shared_ptr<const MaterialImage>, 3>{part.albedo, part.normal, part.roughnessMap};
                    ID3D11ShaderResourceView *partTextures[3]{};
                    for (int i = 0; i < 3; ++i)
                        if (partImages[i]) partTextures[i] = g.materialImages.at({partImages[i].get(), i == 0}).view.Get();
                    ctx->PSSetShaderResources(10, 3, partTextures);
                    ctx->UpdateSubresource(g.objectConstants.Get(), 0, nullptr, &oc, 0, 0);
                    ctx->Draw(part.count, part.first);
                }
            } else {
                oc.color = {.72f * twGain, .60f * twGain, .42f * twGain, twAlpha};
                oc.materialParams = {.92f, 0, 0, 1};
                oc.materialCoat = {0, .12f, 0, 1};
                oc.materialTextures = {0, 0, 0, 1};
                ID3D11ShaderResourceView *noTextures[3]{};
                ctx->PSSetShaderResources(10, 3, noTextures);
                ctx->UpdateSubresource(g.objectConstants.Get(), 0, nullptr, &oc, 0, 0);
                ctx->Draw(UINT(twMesh.vertices.size()), 0);
            }
        }
        if (useTumbleweedLight) {
            ID3D11ShaderResourceView *noTwSrv = nullptr;
            ctx->PSSetShaderResources(65, 1, &noTwSrv);
        }
    }
    propScope.reset();
    }
    ctx->OMSetRenderTargets(1, &workingTarget, nullptr);
    ctx->OMSetDepthStencilState(g.noDepth.Get(), 0);
    ctx->IASetInputLayout(nullptr);
    ID3D11Buffer *noBuffer = nullptr;
    ctx->IASetVertexBuffers(0, 1, &noBuffer, &stride, &offset);
    srvs[2] = g.propSrv.Get();
    ctx->PSSetShaderResources(0, 4, srvs);
    // RAIN, SNOW AND ASH, THEIR VEIL AND THE SPLASHES are drawn after the fog volumes when there are
    // any, so they stand in front of the fog: drawn before it, the fog was laid over them measured to
    // the surface behind (they have no depth), and the composite's split of each edge pixel into sky
    // and surface read their streaks as sky and drew a rim round every roof and cable (reported
    // 2026-11-18, once picking a weather started its fog). The particles take their own fog.
    auto bindComputeLikePixels = [&]() {
        ID3D11Buffer *psCbs[9]{};
        ctx->PSGetConstantBuffers(0, 9, psCbs);
        ctx->CSSetConstantBuffers(0, 9, psCbs);
        for (auto *cb : psCbs) if (cb) cb->Release();
        ID3D11ShaderResourceView *psSrvs[58]{};
        ctx->PSGetShaderResources(0, 58, psSrvs);
        ctx->CSSetShaderResources(0, 58, psSrvs);
        for (auto *sv : psSrvs) if (sv) sv->Release();
        ID3D11SamplerState *psSamps[13]{};
        ctx->PSGetSamplers(0, 13, psSamps);
        ctx->CSSetSamplers(0, 13, psSamps);
        for (auto *sm : psSamps) if (sm) sm->Release();
    };
    auto unbindCompute = [&]() {
        ID3D11ShaderResourceView *none[58]{};
        ctx->CSSetShaderResources(0, 58, none);
    };
    // THE GUSTS, WALKED ONCE for the fog volume's exact pixels, the rain sheets and every particle to read.
    if (climate[CL_gusts] > 0.f && c.windFluidWindow.z > 0.f && (c.sandInfo.x > .5f || precipitating) && g.gustFroxelCS[variant]) {
        BindGroundFog(ctx);
        BindWindFluid(ctx);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        bindComputeLikePixels();
        const bool grid = DrawGustGrid(ctx, g.gustFroxelCS[variant].Get());
        unbindCompute();
        BindWeatherMaps(ctx, grid, rainMaps);
        ctx->OMSetRenderTargets(1, &workingTarget, nullptr);
    }
    auto drawWeather = [&]() {
        auto drawQuads = [&](UINT instances) {
            if (g.weatherQuadIndices) {
                ctx->IASetIndexBuffer(g.weatherQuadIndices.Get(), DXGI_FORMAT_R16_UINT, 0);
                ctx->DrawIndexedInstanced(6, instances, 0, 0, 0);
            } else {
                ctx->DrawInstanced(6, instances, 0, 0);
            }
        };
        ctx->PSSetShaderResources(0, 4, srvs);
        BindGroundFog(ctx);
        BindWindFluid(ctx); // t42/s8, for prepass CS, particles and veil
        if (useWeatherPrepass || useSplashCompact || useFootSplashPrepass) {
            GPU_PASS_SCOPE(ctx, "composite: weather prepass");
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            bindComputeLikePixels();
            if (useWeatherPrepass) {
                ID3D11UnorderedAccessView *uav = g.weatherPrepassUav.Get();
                const UINT zero = 0;
                ctx->CSSetUnorderedAccessViews(2, 1, &uav, &zero);
                ctx->CSSetShader(g.weatherPrepassCS[variant].Get(), nullptr, 0);
                ctx->Dispatch((weatherInstances + 63u) / 64u, 1, 1);
            }
            if (useSplashCompact) {
                ID3D11UnorderedAccessView *uav = g.splashPrepassUav.Get();
                const UINT zero = 0;
                ctx->CSSetUnorderedAccessViews(3, 1, &uav, &zero);
                ctx->CSSetShader(g.splashCompactPrepassCS[ms].Get(), nullptr, 0);
                ctx->Dispatch((kSplashBands * kSplashGrid * kSplashGrid + 63u) / 64u, 1, 1);
            }
            if (useFootSplashPrepass) {
                ID3D11UnorderedAccessView *uav = g.footSplashPrepassUav.Get();
                ctx->CSSetUnorderedAccessViews(4, 1, &uav, nullptr);
                ctx->CSSetShader(g.footSplashPrepassCS.Get(), nullptr, 0);
                ctx->Dispatch(1, 1, 1);
            }
            ID3D11UnorderedAccessView *noUavs[3]{};
            ctx->CSSetUnorderedAccessViews(2, 3, noUavs, nullptr);
            unbindCompute();
            ctx->CSSetShader(nullptr, nullptr, 0);
            if (useWeatherPrepass)
                ctx->CopyStructureCount(g.weatherIndirectArgs.Get(), 4, g.weatherPrepassUav.Get());
            if (useSplashCompact)
                ctx->CopyStructureCount(g.splashIndirectArgs.Get(), 4, g.splashPrepassUav.Get());
        }
        ctx->OMSetRenderTargets(1, &workingTarget, nullptr);
        ctx->RSSetViewports(1, &viewport);
        ctx->OMSetDepthStencilState(g.noDepth.Get(), 0);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const bool markWeather = measure && precipitating;
        if (measure) g.timingWeatherUsed = markWeather;
        if (w.type && w.count) {
            GPU_PASS_SCOPE(ctx, "composite: precipitation");
            ctx->OMSetBlendState(g.alpha.Get(), blend, 0xffffffff);
            if (markWeather) ctx->End(g.timingWeather[0].Get());
            if (useWeatherPrepass) {
                ID3D11ShaderResourceView *preSrv = g.weatherPrepassSrv.Get();
                ctx->VSSetShaderResources(62, 1, &preSrv);
                ctx->VSSetShader(g.weatherVS.Get(), nullptr, 0);
                ctx->PSSetShader(g.weatherPS[variant].Get(), nullptr, 0);
                if (g.weatherQuadIndices) {
                    ctx->IASetIndexBuffer(g.weatherQuadIndices.Get(), DXGI_FORMAT_R16_UINT, 0);
                    ctx->DrawIndexedInstancedIndirect(g.weatherIndirectArgs.Get(), 0);
                } else {
                    ctx->DrawInstancedIndirect(g.weatherIndirectArgs.Get(), 0);
                }
                ID3D11ShaderResourceView *noPre = nullptr;
                ctx->VSSetShaderResources(62, 1, &noPre);
            }
            if (markWeather) ctx->End(g.timingWeather[1].Get());
            // The same density past the particle window, integrated per pixel along the view ray.
            if (precipitating) {
                ctx->VSSetShader(g.screenVS.Get(), nullptr, 0);
                ctx->PSSetShader(g.veilPS[variant].Get(), nullptr, 0);
                ctx->Draw(3, 0);
            }
            if (markWeather) ctx->End(g.timingWeather[2].Get());
            // Ground splashes: rain only. SplashVS consumes prepass-compacted cells on t63.
            if (w.type == 1 && useSplashCompact) {
                ID3D11ShaderResourceView *preSrv = g.splashPrepassSrv.Get();
                ctx->VSSetShaderResources(63, 1, &preSrv);
                ctx->VSSetShader(g.splashVS.Get(), nullptr, 0);
                ctx->PSSetShader(g.splashPS[variant].Get(), nullptr, 0);
                ctx->DrawInstancedIndirect(g.splashIndirectArgs.Get(), 0);
                ID3D11ShaderResourceView *noPre = nullptr;
                ctx->VSSetShaderResources(63, 1, &noPre);
            }
        }
        // A foot that comes down in standing water throws up a splash (the pixel stage keeps only the
        // steps that landed in a pool).
        if (g_footDebug) {
            // The foot view: the instances after the splashes' are its markers (FootSplashVS), so one
            // draw covers both (an instance id does not count from a start offset).
            GPU_PASS_SCOPE(ctx, "composite: foot view");
            ctx->OMSetBlendState(g.alpha.Get(), blend, 0xffffffff);
            if (useFootSplashPrepass) {
                ID3D11ShaderResourceView *preSrv = g.footSplashPrepassSrv.Get();
                ctx->VSSetShaderResources(64, 1, &preSrv);
            }
            ctx->VSSetShader(g.footSplashVS.Get(), nullptr, 0);
            ctx->PSSetShader(g.splashPS[variant].Get(), nullptr, 0);
            drawQuads(UINT(kFootSteps) * kFootSplashParts + UINT(kFootLive + kFootSteps));
            if (useFootSplashPrepass) {
                ID3D11ShaderResourceView *noPre = nullptr;
                ctx->VSSetShaderResources(64, 1, &noPre);
            }
        } else if (footSplashDraw) {
            // In snow or sand the same sprites are a puff of powder or dry sand (SplashPS).
            GPU_PASS_SCOPE(ctx, "composite: foot splashes");
            ctx->OMSetBlendState(g.alpha.Get(), blend, 0xffffffff);
            if (useFootSplashPrepass) {
                ID3D11ShaderResourceView *preSrv = g.footSplashPrepassSrv.Get();
                ctx->VSSetShaderResources(64, 1, &preSrv);
            }
            ctx->VSSetShader(g.footSplashVS.Get(), nullptr, 0);
            ctx->PSSetShader(g.splashPS[variant].Get(), nullptr, 0);
            drawQuads(UINT(footStepCount) * kFootSplashParts);
            if (useFootSplashPrepass) {
                ID3D11ShaderResourceView *noPre = nullptr;
                ctx->VSSetShaderResources(64, 1, &noPre);
            }
        }
    };
    if (!volumes) drawWeather();
    if (volumes) {
        std::optional<GpuProfile::Scope> fogVolumesScope;
        {static const unsigned pass = GpuProfile::PassId("composite: fog volumes"); fogVolumesScope.emplace(ctx, pass);}
        const bool useAlyxFog = climate[CL_alyxFog] > 0.5f && climate[CL_fogDensity] > 0.f;
        const bool activeGust = gustVolume && c.windFluidWindow.z > 0.f;
        const bool gustUsesFroxel = !(c.sandInfo.x > .5f) && shaderWeatherType == 1 && c.weatherColor.w > 0.f;
        const float clearVolume[4] = {0.f, 0.f, 0.f, 1.f};
        auto drawVolumeLayers = [&](int mode, UINT vertexCount) {
            ctx->OMSetBlendState(g.underBlend.Get(), blend, 0xffffffff);
            if (climate[CL_groundFog] > 0.f) {
                ctx->PSSetShader(g.volumeGroundFogPS.Get(), nullptr, 0);
                ctx->Draw(vertexCount, 0);
            }
            if (activeGust) {
                ID3D11PixelShader *gustPs = (mode >= 2 || gustUsesFroxel)
                    ? g.volumeGustFroxelPS.Get()
                    : g.volumeGustPS[variant].Get();
                ctx->PSSetShader(gustPs, nullptr, 0);
                ctx->Draw(vertexCount, 0);
            }
            if (climate[CL_fogDensity] > 0.f) {
                ctx->PSSetShader((useAlyxFog ? g.alyxVolumeHeightFogPS : g.volumeHeightFogPS).Get(), nullptr, 0);
                ctx->Draw(vertexCount, 0);
            }
            if (climate[CL_clouds] > 0.f) {
                ctx->PSSetShader(g.volumeCloudsPS.Get(), nullptr, 0);
                ctx->Draw(vertexCount, 0);
            }
            ctx->OMSetBlendState(g.opaque.Get(), blend, 0xffffffff);
        };
        // t35/t36/s6 stay bound through the march, blur and composite, and the wind with its noise
        // for what gusts blow along the floor (t42/t49).
        BindGroundFog(ctx);
        BindWindFluid(ctx);
        ctx->OMSetBlendState(g.opaque.Get(), blend, 0xffffffff);
        ctx->VSSetShader(g.screenVS.Get(), nullptr, 0);
        ID3D11ShaderResourceView *noVolume = nullptr;
        ctx->PSSetShaderResources(4, 1, &noVolume);
        ctx->PSSetShaderResources(32, 1, &noVolume);
        ctx->PSSetShaderResources(33, 1, &noVolume);
        D3D11_VIEWPORT volumeViewport{0, 0, float(g.volumeWidth), float(g.volumeHeight), 0, 1};
        ctx->RSSetViewports(1, &volumeViewport);
        ID3D11RenderTargetView *geomTarget = g.volumeGeometryRtv.Get();
        ctx->OMSetRenderTargets(1, &geomTarget, nullptr);
        ctx->PSSetShader(g.volumeGeometryPS[variant].Get(), nullptr, 0);
        {GPU_PASS_SCOPE(ctx, "fog volumes: geometry"); ctx->Draw(3, 0);}
        ID3D11RenderTargetView *volTarget = g.volumeRtv.Get();
        ctx->OMSetRenderTargets(1, &volTarget, nullptr);
        auto geometry = g.volumeGeometrySrv.Get();
        ctx->PSSetShaderResources(33, 1, &geometry);
        ctx->ClearRenderTargetView(volTarget, clearVolume);
        {GPU_PASS_SCOPE(ctx, "fog volumes: march"); drawVolumeLayers(0, 3);}
        ID3D11ShaderResourceView *marched = g.volumeSrv.Get();
        if (temporal) {
            // Blend this frame's march into the last frames' (VolumeTemporalPS); the sky pass, the blur
            // and the composite then read the blend.
            GPU_PASS_SCOPE(ctx, "fog volumes: temporal blend");
            const int out = g.historySlot;
            ID3D11RenderTargetView *historyTarget = g.volumeHistoryRtv[out].Get();
            ctx->OMSetRenderTargets(1, &historyTarget, nullptr);
            ID3D11ShaderResourceView *history[] = {g.volumeHistorySrv[1 - out].Get(), g.volumeHistoryGeometrySrv[1 - out].Get()};
            ctx->PSSetShaderResources(43, 2, history);
            ctx->PSSetShaderResources(33, 1, &geometry);
            ctx->PSSetShaderResources(4, 1, &marched);
            ctx->PSSetShader(g.volumeTemporalPS.Get(), nullptr, 0);
            ctx->Draw(3, 0);
            ID3D11ShaderResourceView *noHistory[2] = {};
            ctx->PSSetShaderResources(43, 2, noHistory);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopyResource(g.volumeHistoryGeometry[out].Get(), g.volumeGeometry.Get());
            marched = g.volumeHistorySrv[out].Get();
            g.slotWritten = true;
            g.slotVp = c.vp;
            g.slotCamera = f.camera;
            g.slotTick = GetTickCount64();
        }
        std::optional<GpuProfile::Scope> filterScope;
        {static const unsigned pass=GpuProfile::PassId("fog volumes: sky march and blur");filterScope.emplace(ctx,pass);}
        ID3D11RenderTargetView *skyVolumeTarget=g.skyVolumeRtv.Get();
        ctx->OMSetRenderTargets(1,&skyVolumeTarget,nullptr);
        ctx->PSSetShaderResources(33,1,&geometry);
        ctx->PSSetShaderResources(4,1,&marched);
        ctx->PSSetShader(g.skyVolumeCopyPS.Get(),nullptr,0);
        ctx->Draw(3,0);
        if (cm != 0) {
            c.temporalInfo.w = 1.f;
            ctx->UpdateSubresource(g.constants.Get(), 0, nullptr, &c, 0, 0);
            drawVolumeLayers(1, 3);
        }
        // Depth-aware blur of the jittered march, still at volume resolution: the per-texel jitter
        // that hides step banding otherwise shows as grain in the light shafts.
        ID3D11RenderTargetView *blurTargets[] = {g.volumeBlurRtv.Get(),g.skyVolumeBlurRtv.Get()};
        ctx->OMSetRenderTargets(2, blurTargets, nullptr);
        ctx->PSSetShaderResources(4, 1, &marched);
        ID3D11ShaderResourceView *skyMarched=g.skyVolumeSrv.Get();
        ctx->PSSetShaderResources(32,1,&skyMarched);
        ctx->PSSetShader(g.volumeBlurPS.Get(), nullptr, 0);
        ctx->Draw(3, 0);
        filterScope.reset();
        ID3D11ShaderResourceView *composite[] = {frameView, sceneView, g.propSrv.Get(),
                                                 sourceView, g.volumeBlurSrv.Get()};
        ID3D11ShaderResourceView *skyComposite=g.skyVolumeBlurSrv.Get();
        // Always run ExactListV2PS + split-layer ExactWalk under volumes so CompositeFast* needs no
        // inline VolumeAt fallback (even when divider == 1 && cm == 0 with smoke or EdgeSkyShare).
        ID3D11ShaderResourceView *noExact[4]{};
        ctx->PSSetShaderResources(53,4,noExact);
        if (ExactWalkTargets(td.Width, td.Height)) {
            static const unsigned pass=GpuProfile::PassId("fog volumes: exact walks");GpuProfile::Scope exactScope(ctx,pass);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->PSSetShaderResources(0, 5, composite);
            ctx->PSSetShaderResources(32,1,&skyComposite);
            const float zero[4]{};ctx->ClearRenderTargetView(g.exactIndexRtv.Get(),zero);
            ID3D11RenderTargetView *listTarget=g.exactIndexRtv.Get();ID3D11UnorderedAccessView *list=g.exactEntriesUav.Get();
            const UINT emptyList=0;
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&listTarget,nullptr,1,1,&list,&emptyList);
            ctx->RSSetViewports(1, &viewport);
            ctx->PSSetShader(g.exactListV2PS[variant].Get(), nullptr, 0);
            ctx->Draw(3, 0);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopyStructureCount(g.exactCount.Get(),0,g.exactEntriesUav.Get());
            ID3D11RenderTargetView *walkTarget=g.exactWalksRtv.Get();
            ctx->ClearRenderTargetView(walkTarget, clearVolume);
            ctx->OMSetRenderTargets(1,&walkTarget,nullptr);
            D3D11_VIEWPORT walkViewport{0,0,float(kExactWalkWidth),float(kExactWalkRows),0,1};
            ctx->RSSetViewports(1,&walkViewport);
            ID3D11ShaderResourceView *walkInputs[2]{g.exactCountSrv.Get(),g.exactEntriesSrv.Get()};
            ctx->VSSetShaderResources(55,1,walkInputs);
            ctx->PSSetShaderResources(55,2,walkInputs);
            c.temporalInfo.w = 2.f;
            ctx->UpdateSubresource(g.constants.Get(), 0, nullptr, &c, 0, 0);
            ctx->VSSetShader(g.exactWalkVS.Get(), nullptr, 0);
            drawVolumeLayers(2, 6);
            ctx->VSSetShader(g.screenVS.Get(), nullptr, 0);
            ID3D11ShaderResourceView *noInputs[2]{};
            ctx->VSSetShaderResources(55,1,noInputs);
            ctx->PSSetShaderResources(55,2,noInputs);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ID3D11ShaderResourceView *walked[2]{g.exactIndexSrv.Get(),g.exactWalksSrv.Get()};
            ctx->PSSetShaderResources(53,2,walked);
        }
        {
            GPU_PASS_SCOPE(ctx, "fog volumes: composite");
            // Ping-pong into the other color target (1 - curSlot) so t0 and RTV never alias.
            const int compOutSlot = 1 - curSlot;
            composite[0] = pingSrv[curSlot];
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            workingTarget = pingRtv[compOutSlot];
            ctx->OMSetRenderTargets(1, &workingTarget, nullptr);
            ctx->RSSetViewports(1, &viewport);
            ctx->PSSetShaderResources(0, 5, composite);
            ctx->PSSetShaderResources(32,1,&skyComposite);
            if(volumeSplit){ctx->PSSetShader(g.compositeFastPixelPS.Get(), nullptr, 0);ctx->Draw(3, 0);}
            ctx->PSSetShader(g.compositeFastPS[variant].Get(), nullptr, 0);
            ctx->Draw(3, 0);
            ID3D11ShaderResourceView *noT0 = nullptr;
            ctx->PSSetShaderResources(0, 1, &noT0);
            ctx->PSSetShaderResources(53,4,noExact);
            curSlot = compOutSlot;
            frameView = pingSrv[curSlot];
        }
        fogVolumesScope.reset();
        drawWeather();
    }
    if(storm.flash>0){
        GPU_PASS_SCOPE(ctx, "composite: storm");
        ctx->OMSetRenderTargets(1,&workingTarget,nullptr);
        ctx->OMSetBlendState(g.alpha.Get(),blend,0xffffffff);
        ctx->VSSetShader(g.stormVS.Get(),nullptr,0);
        ctx->PSSetShader(g.stormPS[variant].Get(),nullptr,0);
        ctx->DrawInstanced(6,kStormPointCount-1,0,0);
    }
    // Keep the original sample coverage through every pass, including final composition.
    ID3D11ShaderResourceView *none[9] = {};
    ctx->PSSetShaderResources(0, 9, none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    std::optional<GpuProfile::Scope> blitScope;
    {static const unsigned pass=GpuProfile::PassId("composite: final copy");blitScope.emplace(ctx,pass);}
    ctx->OMSetRenderTargets(1, &displayTarget, nullptr);
    ctx->OMSetBlendState(g.opaque.Get(), blend, 0xffffffff);
    ctx->VSSetShader(g.screenVS.Get(), nullptr, 0);
    ID3D11ShaderResourceView *finalColor = frameView;
    ctx->PSSetShaderResources(0, 1, &finalColor);
    if (blitSplit) {
        ctx->PSSetShader(g.blitPixelPS.Get(), nullptr, 0);
        ctx->Draw(3, 0);
    }
    ctx->PSSetShader(g.blitPS[cm].Get(), nullptr, 0);
    ctx->Draw(3, 0);
    blitScope.reset();
    // A test view of the live fluid, on the display pass only: never in an EXR.
    if (!f.hdr) DrawGroundFogOverlay(ctx, displayTarget, td.Width, td.Height);
    if (!f.hdr) DrawWindFluidOverlay(ctx, displayTarget, td.Width, td.Height);
    ctx->ClearState();
    if (measure) {
        ctx->End(g.timingEnd.Get());
        ctx->End(g.timingDisjoint.Get());
    }
    ComPtr<ID3D11CommandList> commands;
    if (FAILED(ctx->FinishCommandList(FALSE, &commands))) {
        SetRenderStatus("Could not submit environment frame");
        return false;
    }
    {GPU_PASS_SCOPE(immediate, "environment composite (total)");
     immediate->ExecuteCommandList(commands.Get(), TRUE);}
    DumpGroundFogIfRequested(immediate);
    if (measure) {
        g.timingPending = true;
        g.timingSettings = {climate[CL_worldGi], climate[CL_bounce], climate[CL_sceneReflections],
                            f.hdr ? 1.f : 0.f};
    }
    // ADVISORY, not a blocker. Precipitation now draws without a shelter map (see
    // WorldPrecipitationVisible) -- preparing the map only adds roofs stopping the flakes, so the
    // wording says what is missing rather than reading as "nothing will work until you do this".
    bool missingShelter=f.scene.weather.shelter&&((f.scene.weather.type>=1&&f.scene.weather.type<=3)||f.scene.weather.type==7)&&!f.occlusion;
    SetRenderStatus(climate[CL_storm] > .5f && !stormLighting ? "Rendering lightning (surface light needs map geometry and free light/shadow slots)" : missingShelter?"Rendering (precipitation falls through roofs until the map is prepared)":"Rendering", true);
    static unsigned probe = 0;
    if (MvmDebugLog_Active() && (++probe % 60) == 1) {
        MvmDebugLog_Linef(
            "environment.frame",
            "target=%p depth=%p targetSize=%ux%u depthSize=%ux%u samples=%u nativeViewFormat=%u displayFormat=%u hdr=%d nativeLightingApplied=%d nativeSkyApplied=%d reversed=%d time=%.5f props=%zu "
            "lights=%d weather=%d count=%d shelter=%d geometry=%d camera=(%.2f %.2f %.2f) proj=(%.4f %.4f %.6f %.6f) "
            "depthRange=(%.6f %.6f) samplePreserving=1 climate sky=%.2f clouds=%.2f volume=%.2f snow=%.2f sand=%.2f tumbleweeds=%.0f "
            "wet=%.2f puddles=%.2f coatingNormals=filtered coatingShading=mapInherited "
            "worldGi=%.2f bounce=%.2f reflections=%.2f quality=%d",
            target, depth, td.Width, td.Height, dd.Width, dd.Height, dd.SampleDesc.Count,
            unsigned(rt.Format), unsigned(displayFormat), int(f.hdr), int(f.nativeLightingApplied), int(f.nativeSkyApplied), reversed, f.time,
            used.size() + usedDynamic.size(), lightCount, w.type, w.count, int(w.shelter), int(bool(f.occlusion)), f.camera.x, f.camera.y, f.camera.z, f.projection[0],
            f.projection[5], f.projection[10], f.projection[11], depthMin, depthMax, climate[CL_sky],
            climate[CL_clouds], climate[CL_fogDensity], climate[CL_snow], climate[CL_sand], climate[CL_tumbleweeds], climate[CL_wet], climate[CL_puddles],
            climate[CL_worldGi], climate[CL_bounce], climate[CL_sceneReflections], quality);
        if (precipitating)
            MvmDebugLog_Linef("environment.precipitation",
                              "type=%d count=%d occupancy=%.3f cell=%.1f cells=%ux%ux%u instances=%u reach=%.0f/%.0f "
                              "veilDensity=%.3e veilTo=%.0f mapped=%d region=(%.0f %.0f %.0f)-(%.0f %.0f %.0f) shelterReady=%d",
                              w.type, w.count, c.weatherColor.w, precipitation.cell, precipitation.across, precipitation.across,
                              precipitation.layers, precipitation.Instances(), precipitation.reach, precipitation.reachUp,
                              c.weatherLattice.w, c.weatherReach.z, int(precipitation.mapped), precipitation.low.x,
                              precipitation.low.y, precipitation.low.z, precipitation.high.x, precipitation.high.y,
                              precipitation.high.z, int(bool(f.occlusion)));
        for(const auto &o:f.scene.objects) if(o.enabled && o.IsLight())
            MvmDebugLog_Linef("environment.studio","id=%d kind=%s width=%.2f height=%.2f radius=%.2f pattern=%d profile=%d cue=%d input=%.3f evaluated=%.3f time=%.5f shadows=%d",
                o.id,o.kind.c_str(),o.studio.width,o.studio.height,o.studio.sourceRadius,o.studio.pattern,o.studio.profile,o.studio.cue,o.intensity,o.intensity*StudioCue(o.studio,f.time),f.time,int(o.shadows));
    }
    // Light editor markers go over the finished world (Lighting > Edit lights).
    if (Relight::LightEditorActive() && target) {
        ComPtr<ID3D11Resource> resource;target->GetResource(&resource);ComPtr<ID3D11Texture2D> texture;
        if (resource && SUCCEEDED(resource.As(&texture))) {
            D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);
            Relight::DrawLightMarkers(immediate, target, input.worldToClip.data(), input.camera, float(desc.Width), float(desc.Height));
        }
    }
    return true;
}
bool RenderSnowSurfaces(ID3D11DeviceContext *immediate, const Frame &input, const SnowSurfaceTargets &surfaces) {
    const auto wanted = EffectiveClimate(input.scene.climate);
    const float snow = wanted[CL_snow], sand = wanted[CL_sand];
    if (!input.active || (snow <= 0.f && sand <= 0.f)) {
        for (int i = 0; i < SnowSurfaceTargets::kCount; ++i) {
            g.snowBaseSrv[i].Reset();
            g.snowBase[i].Reset();
        }
        return false;
    }
    if (!immediate || !surfaces.meta || !surfaces.depth) return false;
    for (int i = 0; i < SnowSurfaceTargets::kCount; ++i)
        if (!surfaces.rtv[i] || !surfaces.srv[i]) return false;
    // Render() gives its resources back while the Environment is off; snow turned on brings them back.
    if (!g.device && !devicePending) {
        ComPtr<ID3D11Device> device;
        immediate->GetDevice(&device);
        BeginDevice(device.Get(), true);
    }
    if (!PumpDevicePreparation()) return false;
    RenderPrivateTextureScope privateTextures;
    // Only what lies on the ground. Rays do the lighting, and the overlay after them the falling weather.
    Frame f = input;
    f.scene.objects.clear();
    f.relight = {};
    f.proof = {};
    f.scene.weather.count = 0;
    for (ClimateField field : {CL_sky, CL_clouds, CL_fogDensity, CL_groundFog, CL_wet, CL_puddles, CL_relight, CL_relighting,
                               CL_sunRelight, CL_contactShadows, CL_worldGi, CL_bounce, CL_sceneReflections, CL_storm,
                               CL_gusts, CL_tumbleweeds})
        f.scene.climate[field] = 0;
    const auto climate = EffectiveClimate(f.scene.climate);
    Constants c{};
    c.vp = f.hasWorldToClip ? f.worldToClip : ViewProjection(f.camera, f.angles, f.projection);
    if (!Inverse(c.vp, c.inverse)) return false;
    D3D11_TEXTURE2D_DESC size{};
    for (int i = 0; i < SnowSurfaceTargets::kCount; ++i) {
        ComPtr<ID3D11Resource> resource;
        ComPtr<ID3D11Texture2D> texture;
        surfaces.srv[i]->GetResource(&resource);
        if (FAILED(resource.As(&texture))) return false;
        texture->GetDesc(&size);
        D3D11_TEXTURE2D_DESC have{};
        if (g.snowBase[i]) g.snowBase[i]->GetDesc(&have);
        if (have.Width != size.Width || have.Height != size.Height || have.Format != size.Format) {
            g.snowBaseSrv[i].Reset();
            g.snowBase[i].Reset();
            size.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            size.MiscFlags = 0;
            D3D11_SHADER_RESOURCE_VIEW_DESC view{};
            surfaces.srv[i]->GetDesc(&view);
            if (FAILED(g.device->CreateTexture2D(&size, nullptr, &g.snowBase[i])) ||
                FAILED(g.device->CreateShaderResourceView(g.snowBase[i].Get(), &view, &g.snowBaseSrv[i]))) {
                g.snowBase[i].Reset();
                return false;
            }
        }
    }
    const bool reversed = Transform(f.projection, {0, 0, -10000000}).z < .5f;
    const bool sandLies = sand > snow;
    for (int i = 0; i < kShaderClimateCount; ++i) c.climate[i] = climate.values[i];
    c.climateClock = {float(std::fmod(f.time, 100000.0)), float(std::fmod(f.time * climate[CL_windSpeed], 10000000.0)), 0, 0};
    c.camera = Pack(f.camera, reversed ? 1.f : 0.f);
    c.dimensions = {float(size.Width), float(size.Height), float(size.Width), float(size.Height)};
    c.depthRange = {surfaces.depthMin, surfaces.depthMax, 0, 0};
    c.tint = {1, 1, 1, 1};
    {
        int count = 0;
        unsigned airborne = 0; // off the ground: their boots are not in the snow (ActorGround)
        for (const auto &actor : f.actors) {
            if (count >= Frame::kMaxActors) break;
            if (actor.hasFeet && !actor.grounded) airborne |= 1u << count;
            c.coatingActors[count++] = Pack(actor.origin, actor.radius);
        }
        c.coatingActorCount = {float(count), 0, float(airborne), 0};
    }
    auto ctx = g.context.Get();
    ctx->ClearState();
    PrepareShadowMaps(ctx, f, false); // the sky map and the cover volume: where snow can fall and drift
    ctx->ClearState();
    const auto marks = PrepareFootprints(g.device.Get(), ctx, f, c.climateClock.x, true);
    c.footInfo = {marks.view ? 1.f : 0.f, 0, 0, marks.occupancyView ? 1.f : 0.f};
    ctx->ClearState();
    const auto ground = PrepareGroundFog(ctx, f, climate, true); // the walkable floors
    c.groundFogFloor = {ground.floorX, ground.floorY, ground.floorCell, ground.floorMap ? 1.f : 0.f};
    c.groundFogFloorSize = {ground.floorWidth, ground.floorHeight, 0, 0};
    ctx->ClearState();
    BindShadowMaps(ctx);
    BindGroundFog(ctx);
    const auto textures = BindGameTextures(g.device.Get(), ctx, !sandLies, sandLies, false, int(std::lround(climate[CL_sandStyle])));
    c.gameTextureInfo = {(textures.sand || textures.snow) ? 1.f : 0.f, 0, textures.sand ? kSandTile : kGameSnowTile,
                         textures.sand ? 1.f : 0.f};
    for (int i = 0; i < SnowSurfaceTargets::kCount; ++i) {
        ComPtr<ID3D11Resource> source;
        surfaces.srv[i]->GetResource(&source);
        ctx->CopyResource(g.snowBase[i].Get(), source.Get());
    }
    ctx->UpdateSubresource(g.constants.Get(), 0, nullptr, &c, 0, 0);
    ID3D11Buffer *constants = g.constants.Get();
    ctx->PSSetConstantBuffers(0, 1, &constants);
    ID3D11SamplerState *coverSamplers[] = {g.shelterCmpSampler.Get(), g.coverLinearSampler.Get()};
    ctx->PSSetSamplers(11, 2, coverSamplers);
    ID3D11SamplerState *wrap = g.materialSampler.Get();
    ctx->PSSetSamplers(7, 1, &wrap);
    ID3D11ShaderResourceView *footprints = marks.view, *occupancy = marks.occupancyView;
    ctx->PSSetShaderResources(1, 1, &surfaces.depth);
    ctx->PSSetShaderResources(41, 1, &footprints);
    ctx->PSSetShaderResources(61, 1, &occupancy);
    ID3D11ShaderResourceView *base[] = {g.snowBaseSrv[0].Get(), g.snowBaseSrv[1].Get(), g.snowBaseSrv[2].Get(),
                                        g.snowBaseSrv[3].Get(), surfaces.meta};
    ctx->PSSetShaderResources(70, 5, base);
    D3D11_VIEWPORT viewport{0, 0, float(size.Width), float(size.Height), 0, 1};
    ctx->RSSetViewports(1, &viewport);
    ctx->RSSetState(g.raster.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const float blend[4]{};
    ctx->OMSetBlendState(g.opaque.Get(), blend, 0xffffffff);
    ctx->OMSetDepthStencilState(g.noDepth.Get(), 0);
    ctx->OMSetRenderTargets(SnowSurfaceTargets::kCount, surfaces.rtv, nullptr);
    ctx->VSSetShader(g.screenVS.Get(), nullptr, 0);
    ctx->PSSetShader(g.snowSurfacePS.Get(), nullptr, 0);
    {GPU_PASS_SCOPE(ctx, "ray tracing: lying snow and sand"); ctx->Draw(3, 0);}
    ctx->ClearState();
    ComPtr<ID3D11CommandList> commands;
    if (FAILED(ctx->FinishCommandList(FALSE, &commands))) return false;
    immediate->ExecuteCommandList(commands.Get(), TRUE);
    if (MvmDebugLog_Active()) {
        static ULONGLONG last = 0;
        const auto now = GetTickCount64();
        if (now - last >= 3000) {
            last = now;
            MvmDebugLog_LinefAlways("environment.snowSurfaces",
                                    "snow=%.2f sand=%.2f size=%ux%u depthRange=(%.4f %.4f) floorMap=%d footprints=%d texture=%d actors=%.0f geometry=%d",
                                    snow, sand, size.Width, size.Height, surfaces.depthMin, surfaces.depthMax, int(ground.floorMap),
                                    int(bool(marks.view)), int(c.gameTextureInfo.x), c.coatingActorCount.x, int(bool(f.occlusion)));
        }
    }
    return true;
}
} // namespace Filmmaker::Environment
