#pragma once
#include "EnvironmentShaderCompiler.h"
#include "EnvironmentShaderReachMath.h"
#include "EnvironmentClimateMath.h"
#include "EnvironmentCoatingMath.h"
#include "EnvironmentFootprintMath.h"
#include "EnvironmentStormMath.h"
#include "EnvironmentTumbleweedMath.h"
#include "EnvironmentWeatherMath.h"
#include "EnvironmentShaders.h"
#include "../RtLighting/RtLightingAbi.h"

namespace Filmmaker::Environment {
struct EnvironmentShaderRequest {const char *entry,*profile;int ms,cm;bool optional=false;}; // optional: the renderer has a way round it
inline constexpr UINT EnvironmentShaderFlags=D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3;
inline const std::string& EnvironmentShaderSource(){
    static const std::string source=ClimateShaderDefines()+"#define STORM_POINTS "+std::to_string(kStormPointCount)+
        "\n#define RAIN_MOTION_BLUR "+std::to_string(kRainMotionBlur)+"\n#define RAIN_BRIGHTNESS "+std::to_string(kRainBrightness)+
        "\n#define SNOW_BRIGHTNESS "+std::to_string(kSnowBrightness)+"\n#define SNOW_MAX_LIFT "+std::to_string(kSnowMaxLift)+
        "\n#define RAIN_MAX_OPACITY "+std::to_string(kRainMaxOpacity)+"\n#define RAIN_SHAPE_GAIN "+std::to_string(kRainShapeGain)+
        "\n#define FOOT_SIZE "+std::to_string(kFootSize)+"\n#define FOOT_TEXEL "+std::to_string(kFootTexel)+"\n#define FOOT_LAYER "+std::to_string(kFootLayer)+"\n#define FOOT_STEPS "+std::to_string(kFootSteps)+"\n#define FOOT_LIVE "+std::to_string(kFootLive)+"\n#define FOOT_DOWN "+std::to_string(kFootDown)+"\n#define SNOW_DEPTH "+std::to_string(kSnowDepth)+"\n#define SAND_DEPTH "+std::to_string(kSandDepth)+"\n#define SNOW_TOP "+std::to_string(kSnowDepth*kSnowReliefMost)+"\n#define SNOW_RELIEF_MOST "+std::to_string(kSnowReliefMost)+"\n#define TUMBLEWEED_MAX "+std::to_string(kTumbleweedMax)+
        "\n#define GUST_FROXELS_X "+std::to_string(kGustFroxelsX)+"\n#define GUST_FROXELS_Y "+std::to_string(kGustFroxelsY)+"\n#define GUST_FROXELS_Z "+std::to_string(kGustFroxelsZ)+
        "\n#define SURFACE_CLASS_WATER "+std::to_string(RtLighting::RT_MAT_CLASS_WATER)+"u\n#define SURFACE_FLAG_VIEWMODEL "+std::to_string(RtLighting::RT_GBUF_FLAG_VIEWMODEL)+
        "u\n#define SURFACE_FLAG_ACTOR "+std::to_string(RtLighting::RT_GBUF_FLAG_DYNAMIC_ACTOR)+"u\n#define SURFACE_FLAG_SKINNED "+std::to_string(RtLighting::RT_GBUF_FLAG_SKINNED)+"u"
        "\n#define RAIN_MAP_SIZE "+std::to_string(kRainMapSize)+"\n#define RAIN_CELLS "+std::to_string(kRainCells)+
        "\n#define FOOT_SPLASH_PARTS "+std::to_string(kFootSplashParts)+
        "\n#define SPLASH_GRID "+std::to_string(kSplashGrid)+
        "\n#define SPLASH_PARTS "+std::to_string(kSplashParts)+"\n#define SPLASH_NEAR "+std::to_string(int(kSplashNear))+
        "\n#define SPLASH_FAR "+std::to_string(int(kSplashFar))+"\n"+kShader;
    return source;
}
// Pixel shader variant categories:
// - Standard pixel shaders bundle the 3 reachable CS2 DX11 MSAA combinations: (0,0), (1,0), (1,1).
//   (0,1) (1x depth + MSAA color) cannot occur in CS2 DX11; runtime keeps a lazy fallback if ever requested.
// - Per-pixel MSAA interior shaders (*PixelPS) are only ever bound at (1,1) (COLOR_MS=1 && DEPTH_MS=1).
// - Single-variant pixel shaders read only Texture2D/Buffer intermediates (neither DEPTH_MS nor COLOR_MS).
inline constexpr const char* EnvironmentMultiVariantPixelEntries[] = {
    "AtmosphereDebugPS", "AtmosphereBasePS", "AtmosphereSnowPS", "AtmosphereWetPS",
    "TumbleweedMeshPS", "MeshDryPS", "MeshWetPS", "MeshSnowPS", "MeshWetOverlayPS",
    "WeatherPS", "VolumeGeometryPS", "VolumeGustPS", "ExactListV2PS", "CompositeFastPS",
    "StormPS", "SplashPS", "WeatherVeilPS"};
inline constexpr size_t EnvironmentMultiVariantPixelCount =
    sizeof(EnvironmentMultiVariantPixelEntries) / sizeof(EnvironmentMultiVariantPixelEntries[0]);
inline constexpr const char* EnvironmentPixelRateMsaaEntries[] = {
    "AtmosphereBasePixelPS", "AtmosphereSnowPixelPS", "AtmosphereWetPixelPS", "CompositeFastPixelPS"};
inline constexpr const char* EnvironmentSingleVariantPixelEntries[] = {
    "SkyVolumeCopyPS", "VolumeGroundFogPS", "VolumeGustFroxelPS",
    "VolumeHeightFogPS", "AlyxVolumeHeightFogPS", "VolumeCloudsPS",
    "VolumeBlurPS", "VolumeTemporalPS", "SnowSurfacePS"};
// Bitmask (bit ms*2 + cm) of bundled MSAA variants required for an entry; shared with tests.
inline unsigned EnvironmentExpectedPixelVariantMask(const char* entry) {
    const std::string_view name(entry);
    for (const char* e : EnvironmentMultiVariantPixelEntries)
        if (name == e) return (1u << 0) | (1u << 2) | (1u << 3); // ms*2+cm: (0,0)=0, (1,0)=2, (1,1)=3
    for (const char* e : EnvironmentPixelRateMsaaEntries)
        if (name == e) return 1u << 3; // (1,1)=3
    for (const char* e : EnvironmentSingleVariantPixelEntries)
        if (name == e) return 1u << 0; // (0,0)=0
    return 0u;
}
inline std::vector<const char*> EnvironmentAllPixelEntries() {
    std::vector<const char*> entries;
    for (const char* e : EnvironmentMultiVariantPixelEntries) entries.push_back(e);
    for (const char* e : EnvironmentPixelRateMsaaEntries) entries.push_back(e);
    for (const char* e : EnvironmentSingleVariantPixelEntries) entries.push_back(e);
    return entries;
}
// The build-time bundle and runtime fallback must prepare exactly the same programs.
inline std::vector<EnvironmentShaderRequest> EnvironmentShaderRequests(){
    std::vector<EnvironmentShaderRequest> requests{{"ScreenVS","vs_5_0",0,0},
        {"AtmosphereEdgePS","ps_5_0",1,1}};
    for(int cm=0;cm<2;++cm)requests.push_back({"BlitPS","ps_5_0",0,cm});
    for(const char* entry:{"StormVS","MeshVS","WeatherVS","SplashVS","FootSplashVS","ExactWalkVS"})
        requests.push_back({entry,"vs_5_0",0,0});
    constexpr std::pair<int,int> kReachableMsaa[] = {{0,0},{1,0},{1,1}};
    for(const auto [ms, cm] : kReachableMsaa)
        for(const char* entry : EnvironmentMultiVariantPixelEntries)
            requests.push_back({entry,"ps_5_0",ms,cm});
    for(const char* entry : EnvironmentPixelRateMsaaEntries)
        requests.push_back({entry,"ps_5_0",1,1});
    for(const char* entry : EnvironmentSingleVariantPixelEntries)
        requests.push_back({entry,"ps_5_0",0,0});
    // Prepass compute shaders are required (WeatherVS/SplashVS/TumbleweedMeshPS consume them directly).
    for(const auto [ms, cm] : kReachableMsaa)
        for(const char* entry:{"WeatherPrepassCS","TumbleweedLightCS"})requests.push_back({entry,"cs_5_0",ms,cm});
    for(int ms=0;ms<2;++ms)requests.push_back({"SplashCompactPrepassCS","cs_5_0",ms,0});
    // Speed-ups the renderer can do without. They were left out of the bundle once, and every player
    // compiled them on the first launch after an update.
    requests.push_back({"BlitPixelPS","ps_5_0",0,1,true});
    for(int cm=0;cm<2;++cm)requests.push_back({"GradePS","ps_5_0",0,cm,true});
    for(const auto [ms, cm] : kReachableMsaa)
        requests.push_back({"GustFroxelCS","cs_5_0",ms,cm,true});
    for(const char* entry:{"FootSplashPrepassCS","RainMapCS"})requests.push_back({entry,"cs_5_0",0,0,true});
    return requests;
}
// The text one program compiles from and is keyed on: what its entry point reaches in the source
// (EnvironmentShaderReachMath.h). An edit to the fog march then rebuilds the programs that march,
// not all of them. The build-time bundle and the runtime fallback both compile through here, so
// their keys agree. Should the source ever be laid out in a way the reach parser does not
// understand, every program compiles the whole source, as before.
inline const std::string& EnvironmentShaderProgramSource(const char* entry){
    static const auto programs=[]{
        const auto& source=EnvironmentShaderSource();
        const auto parsed=ParseShaderReach(source);
        std::unordered_map<std::string,std::string> texts;
        for(const auto& request:EnvironmentShaderRequests())
            if(!texts.count(request.entry))
                if(auto text=ShaderReachText(parsed,request.entry);!text.empty())texts.emplace(request.entry,std::move(text));
        return texts;
    }();
    const auto found=programs.find(entry);
    return found!=programs.end()?found->second:EnvironmentShaderSource();
}
}
