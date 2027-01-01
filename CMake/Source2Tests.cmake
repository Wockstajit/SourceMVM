# Core CS2 native tests: engine-free, fast (<0.1s each), and deterministic.
# Slow WARP/D3D11/fxc fixtures, easter-egg tests, and trivial formula checks are excluded.

# --- Core platform, safety, parsers & caches ---

add_executable(AfxDetourPointerTests ../Automation/tests/afx-detour-pointer-tests.cpp
    ../Shared/AfxDetours.cpp
    ../Deps/release/Detours/src/modules.cpp
    ../Deps/release/Detours/src/detours.cpp
    ../Deps/release/Detours/src/disasm.cpp
    ../Deps/release/Detours/src/disolarm.cpp
    ../Deps/release/Detours/src/disolarm64.cpp
    ../Deps/release/Detours/src/disolia64.cpp
    ../Deps/release/Detours/src/disolx64.cpp
    ../Deps/release/Detours/src/disolx86.cpp)
target_include_directories(AfxDetourPointerTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(AfxDetourPointerTests PRIVATE cxx_std_17)
add_test(NAME AfxDetourPointerTests COMMAND AfxDetourPointerTests)

add_executable(AtomicFileTests ../Automation/tests/atomic-file-tests.cpp)
target_compile_features(AtomicFileTests PRIVATE cxx_std_17)
add_test(NAME AtomicFileTests COMMAND AtomicFileTests)

add_executable(AsyncDurableWriterTests ../Automation/tests/async-durable-writer-tests.cpp)
target_compile_features(AsyncDurableWriterTests PRIVATE cxx_std_17)
add_test(NAME AsyncDurableWriterTests COMMAND AsyncDurableWriterTests)

add_executable(JsonParserTests
    ../Automation/tests/json-parser-tests.cpp
    Filmmaker/Platform/JsonParser.cpp
)
target_compile_features(JsonParserTests PRIVATE cxx_std_17)
add_test(NAME JsonParserTests COMMAND JsonParserTests)

add_executable(AgentWireTests
    ../Automation/tests/agent-wire-tests.cpp
    Filmmaker/Platform/AgentWire.h
)
target_compile_features(AgentWireTests PRIVATE cxx_std_17)
add_test(NAME AgentWireTests COMMAND AgentWireTests)

add_executable(DemoHelperProcessTests ../Automation/tests/demo-helper-process-tests.cpp)
target_compile_features(DemoHelperProcessTests PRIVATE cxx_std_17)
add_test(NAME DemoHelperProcessTests COMMAND DemoHelperProcessTests)

add_executable(DemoInfoCacheTests
    ../Automation/tests/demo-info-cache-tests.cpp
    Filmmaker/Demo/DemoInfoHelper.cpp
    Filmmaker/Platform/JsonParser.cpp
)
target_compile_features(DemoInfoCacheTests PRIVATE cxx_std_17)
add_test(NAME DemoInfoCacheTests COMMAND DemoInfoCacheTests)

add_executable(PlaybackLoopMathTests ../Automation/tests/playback-loop-math-tests.cpp)
target_compile_features(PlaybackLoopMathTests PRIVATE cxx_std_17)
add_test(NAME PlaybackLoopMathTests COMMAND PlaybackLoopMathTests)

add_executable(PovBlendMathTests ../Automation/tests/pov-blend-math-tests.cpp)
target_compile_features(PovBlendMathTests PRIVATE cxx_std_17)
add_test(NAME PovBlendMathTests COMMAND PovBlendMathTests)

add_executable(MapDataTests ../Automation/tests/map-data-tests.cpp)
target_link_libraries(MapDataTests PRIVATE MapData)
add_test(NAME MapDataTests COMMAND MapDataTests)

add_executable(MapSkinnedMathTests ../Automation/tests/map-skinned-math-tests.cpp)
target_compile_features(MapSkinnedMathTests PRIVATE cxx_std_17)
add_test(NAME MapSkinnedMathTests COMMAND MapSkinnedMathTests)

add_executable(EnvironmentShaderCacheTests ../Automation/tests/environment-shader-cache-tests.cpp)
target_compile_features(EnvironmentShaderCacheTests PRIVATE cxx_std_17)
add_test(NAME EnvironmentShaderCacheTests COMMAND EnvironmentShaderCacheTests)

add_executable(EnvironmentShaderReachMathTests ../Automation/tests/environment-shader-reach-math-tests.cpp)
target_compile_features(EnvironmentShaderReachMathTests PRIVATE cxx_std_17)
add_test(NAME EnvironmentShaderReachMathTests COMMAND EnvironmentShaderReachMathTests)

add_executable(EnvironmentCacheTests ../Automation/tests/environment-cache-tests.cpp)
target_compile_features(EnvironmentCacheTests PRIVATE cxx_std_17)
target_link_libraries(EnvironmentCacheTests PRIVATE bcrypt)
add_test(NAME EnvironmentCacheTests COMMAND EnvironmentCacheTests)

add_executable(EnvironmentPersistenceTests ../Automation/tests/environment-persistence-tests.cpp)
target_compile_features(EnvironmentPersistenceTests PRIVATE cxx_std_17)
add_test(NAME EnvironmentPersistenceTests COMMAND EnvironmentPersistenceTests)

add_executable(EnvironmentGltfMathTests
    ../Automation/tests/environment-gltf-math-tests.cpp
    Filmmaker/Platform/JsonParser.cpp
)
target_compile_features(EnvironmentGltfMathTests PRIVATE cxx_std_17)
add_test(NAME EnvironmentGltfMathTests COMMAND EnvironmentGltfMathTests)

add_executable(CrashReportMathTests
    ../Automation/tests/crash-report-math-tests.cpp
)
target_compile_features(CrashReportMathTests PRIVATE cxx_std_17)
add_test(NAME CrashReportMathTests COMMAND CrashReportMathTests)

# --- Demo, scrubbing & project pipeline ---

add_executable(DemoScannerTests
    ../Automation/tests/demo-scanner-tests.cpp
    Filmmaker/Demo/DemoScanner.cpp
    Filmmaker/Demo/DemoScanner.h
)
target_compile_features(DemoScannerTests PRIVATE cxx_std_17)
add_test(NAME DemoScannerTests COMMAND DemoScannerTests)

add_executable(DemoWorldSwapTests
    ../Automation/tests/demo-world-swap-tests.cpp
    Filmmaker/Demo/DemoWorldSwap.cpp
    Filmmaker/Demo/DemoWorldSwap.h
    Filmmaker/Platform/SnappyDecode.h
)
target_compile_features(DemoWorldSwapTests PRIVATE cxx_std_17)
add_test(NAME DemoWorldSwapTests COMMAND DemoWorldSwapTests)

add_executable(CsgoPortCheckTests
    ../Automation/tests/csgo-port-check-tests.cpp
    Filmmaker/Demo/CsgoPortCheck.h
    Filmmaker/Platform/ProtobufWire.cpp
    Filmmaker/Platform/ProtobufWire.h
    Filmmaker/Platform/SnappyDecode.h
)
target_compile_features(CsgoPortCheckTests PRIVATE cxx_std_17)
add_test(NAME CsgoPortCheckTests COMMAND CsgoPortCheckTests)

add_executable(DemoProjectPathTests
    ../Automation/tests/demo-project-path-tests.cpp
    Filmmaker/Demo/DemoProjectPath.cpp
    Filmmaker/Demo/DemoProjectPath.h
)
target_compile_features(DemoProjectPathTests PRIVATE cxx_std_17)
add_test(NAME DemoProjectPathTests COMMAND DemoProjectPathTests)

add_executable(DemoProjectStoreMathTests
    ../Automation/tests/demo-project-store-math-tests.cpp
)
target_compile_features(DemoProjectStoreMathTests PRIVATE cxx_std_17)
add_test(NAME DemoProjectStoreMathTests COMMAND DemoProjectStoreMathTests)

add_executable(DemoProjectFileMathTests
    ../Automation/tests/demo-project-file-math-tests.cpp
    Filmmaker/Demo/DemoProjectFileMath.h
    Filmmaker/Demo/DemoProjectStoreMath.h
)
target_compile_features(DemoProjectFileMathTests PRIVATE cxx_std_17)
add_test(NAME DemoProjectFileMathTests COMMAND DemoProjectFileMathTests)

add_executable(DemoScrubMathTests
    ../Automation/tests/demo-scrub-math-tests.cpp
)
target_compile_features(DemoScrubMathTests PRIVATE cxx_std_17)
add_test(NAME DemoScrubMathTests COMMAND DemoScrubMathTests)

add_executable(DemoClockMathTests
    ../Automation/tests/demo-clock-math-tests.cpp
    Filmmaker/Movie/DemoClockMath.h
)
target_compile_features(DemoClockMathTests PRIVATE cxx_std_17)
add_test(NAME DemoClockMathTests COMMAND DemoClockMathTests)

add_executable(ScrubFrameCacheMathTests
    ../Automation/tests/scrub-frame-cache-math-tests.cpp
    Filmmaker/Movie/ScrubFrameCacheMath.h
)
target_compile_features(ScrubFrameCacheMathTests PRIVATE cxx_std_17)
add_test(NAME ScrubFrameCacheMathTests COMMAND ScrubFrameCacheMathTests)

add_executable(DemoAimResamplerMathTests
    ../Automation/tests/demo-aim-resampler-math-tests.cpp
    Filmmaker/Movie/DemoAimResamplerMath.h
)
target_compile_features(DemoAimResamplerMathTests PRIVATE cxx_std_17)
add_test(NAME DemoAimResamplerMathTests COMMAND DemoAimResamplerMathTests)

# --- Render pipeline & export ---

add_executable(RenderRangeTests
    ../Automation/tests/render-range-tests.cpp
    Filmmaker/Render/RenderRange.cpp
    Filmmaker/Render/RenderRange.h
    Filmmaker/Render/RenderTypes.h
    Filmmaker/Render/RenderSession.cpp
    Filmmaker/Render/RenderSession.h
    Filmmaker/Render/RenderValidation.cpp
    Filmmaker/Render/RenderValidation.h
)
target_compile_features(RenderRangeTests PRIVATE cxx_std_17)
add_test(NAME RenderRangeTests COMMAND RenderRangeTests)

add_executable(RenderEncodingTests
    ../Automation/tests/render-encoding-tests.cpp
    Filmmaker/Render/RenderEncoding.cpp
)
target_compile_features(RenderEncodingTests PRIVATE cxx_std_17)
add_test(NAME RenderEncodingTests COMMAND RenderEncodingTests)

add_executable(RenderPassPlanTests
    ../Automation/tests/render-pass-plan-tests.cpp
)
target_compile_features(RenderPassPlanTests PRIVATE cxx_std_17)
add_test(NAME RenderPassPlanTests COMMAND RenderPassPlanTests)

add_executable(RenderTakeImportMathTests
    ../Automation/tests/render-take-import-math-tests.cpp
    Filmmaker/Platform/JsonParser.cpp
)
target_compile_features(RenderTakeImportMathTests PRIVATE cxx_std_17)
add_test(NAME RenderTakeImportMathTests COMMAND RenderTakeImportMathTests)

add_executable(RenderWriterFailureMathTests
    ../Automation/tests/render-writer-failure-math-tests.cpp
)
target_compile_features(RenderWriterFailureMathTests PRIVATE cxx_std_17)
add_test(NAME RenderWriterFailureMathTests COMMAND RenderWriterFailureMathTests)

add_executable(RenderCaptureMathTests
    ../Automation/tests/render-capture-math-tests.cpp
    Filmmaker/Render/RenderCaptureMath.h
)
target_compile_features(RenderCaptureMathTests PRIVATE cxx_std_17)
add_test(NAME RenderCaptureMathTests COMMAND RenderCaptureMathTests)

add_executable(RenderBlenderMathTests
    ../Automation/tests/render-blender-math-tests.cpp
    Filmmaker/Render/RenderBlenderMath.h
)
target_compile_features(RenderBlenderMathTests PRIVATE cxx_std_17)
add_test(NAME RenderBlenderMathTests COMMAND RenderBlenderMathTests)

add_executable(CameraExportMathTests
    ../Automation/tests/camera-export-math-tests.cpp
)
target_compile_features(CameraExportMathTests PRIVATE cxx_std_17)
add_test(NAME CameraExportMathTests COMMAND CameraExportMathTests)

add_executable(EconExtrasMathTests
    ../Automation/tests/econ-extras-math-tests.cpp
    Filmmaker/Cosmetics/EconExtrasMath.h
)
target_compile_features(EconExtrasMathTests PRIVATE cxx_std_17)
add_test(NAME EconExtrasMathTests COMMAND EconExtrasMathTests)

add_executable(TakesMathTests
    ../Automation/tests/takes-math-tests.cpp
    Filmmaker/Takes/TakesMath.h
)
target_compile_features(TakesMathTests PRIVATE cxx_std_17)
add_test(NAME TakesMathTests COMMAND TakesMathTests)

add_executable(FigureMathTests
    ../Automation/tests/figure-math-tests.cpp
    Filmmaker/Ui/UiFigureMath.h
)
target_compile_features(FigureMathTests PRIVATE cxx_std_17)
add_test(NAME FigureMathTests COMMAND FigureMathTests)

add_executable(WorldReadyMathTests
    ../Automation/tests/world-ready-math-tests.cpp
    Filmmaker/WorldReadyMath.h
)
target_compile_features(WorldReadyMathTests PRIVATE cxx_std_17)
add_test(NAME WorldReadyMathTests COMMAND WorldReadyMathTests)

# --- Camera, keyframes, graph & animation core ---

add_executable(FollowCameraMathTests
    ../Automation/tests/follow-camera-math-tests.cpp
    Filmmaker/Movie/FollowCameraMath.cpp
    Filmmaker/Movie/FollowCameraMath.h
)
target_compile_features(FollowCameraMathTests PRIVATE cxx_std_17)
add_test(NAME FollowCameraMathTests COMMAND FollowCameraMathTests)

add_executable(CubicMinKeysMathTests
    ../Automation/tests/cubic-min-keys-math-tests.cpp
    ../Shared/AfxMath.cpp
    ../Shared/AfxMath.h
)
# AfxMath.cpp includes "stdafx.h", which lives next to this list file.
target_include_directories(CubicMinKeysMathTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(CubicMinKeysMathTests PRIVATE cxx_std_17)
add_test(NAME CubicMinKeysMathTests COMMAND CubicMinKeysMathTests)

add_executable(GraphExpModelTests
    ../Automation/tests/graph-exp-model-tests.cpp
    Filmmaker/Movie/GraphExpModel.cpp
    Filmmaker/Movie/GraphExpModel.h
    Filmmaker/Movie/CamMarkers.cpp
    Filmmaker/Platform/JsonBuilder.cpp
    Filmmaker/Platform/JsonParser.cpp
)
target_compile_features(GraphExpModelTests PRIVATE cxx_std_17)
add_test(NAME GraphExpModelTests COMMAND GraphExpModelTests)

add_executable(GraphCurveMathTests
    ../Automation/tests/graph-curve-math-tests.cpp
    Filmmaker/Movie/GraphCurveMath.h
)
target_compile_features(GraphCurveMathTests PRIVATE cxx_std_17)
add_test(NAME GraphCurveMathTests COMMAND GraphCurveMathTests)

add_executable(SceneKeyframeTrackTests
    ../Automation/tests/scene-keyframe-track-tests.cpp
    Filmmaker/Movie/SceneKeyframeCatalog.cpp
    Filmmaker/Movie/FollowCameraMath.cpp
    Filmmaker/Environment/EnvironmentWorldDocument.cpp
    Filmmaker/Platform/JsonBuilder.cpp
    Filmmaker/Platform/JsonParser.cpp
)
target_compile_features(SceneKeyframeTrackTests PRIVATE cxx_std_17)
add_test(NAME SceneKeyframeTrackTests COMMAND SceneKeyframeTrackTests)

add_executable(SceneRigMathTests
    ../Automation/tests/scene-rig-math-tests.cpp
    Filmmaker/Movie/SceneRigMath.h
    Filmmaker/Movie/FollowCameraMath.cpp
    Filmmaker/Platform/JsonBuilder.cpp
    Filmmaker/Platform/JsonParser.cpp
)
target_compile_features(SceneRigMathTests PRIVATE cxx_std_17)
add_test(NAME SceneRigMathTests COMMAND SceneRigMathTests)

add_executable(CamPathTimingMathTests
    ../Automation/tests/campath-timing-math-tests.cpp
)
target_compile_features(CamPathTimingMathTests PRIVATE cxx_std_17)
add_test(NAME CamPathTimingMathTests COMMAND CamPathTimingMathTests)

add_executable(WeaponRecoilMathTests
    ../Automation/tests/weapon-recoil-math-tests.cpp
    Filmmaker/Movie/WeaponRecoilMath.h
)
target_compile_features(WeaponRecoilMathTests PRIVATE cxx_std_17)
add_test(NAME WeaponRecoilMathTests COMMAND WeaponRecoilMathTests)

add_executable(WeaponRecoilScopeTests
    ../Automation/tests/weapon-recoil-scope-tests.cpp
    Filmmaker/Movie/WeaponRecoilScope.h
)
target_compile_features(WeaponRecoilScopeTests PRIVATE cxx_std_17)
add_test(NAME WeaponRecoilScopeTests COMMAND WeaponRecoilScopeTests)

add_executable(WeaponBobMathTests
    ../Automation/tests/weapon-bob-math-tests.cpp
    Filmmaker/Movie/WeaponBobMath.h
)
target_compile_features(WeaponBobMathTests PRIVATE cxx_std_17)
add_test(NAME WeaponBobMathTests COMMAND WeaponBobMathTests)

add_executable(ActorAnimationsMathTests
    ../Automation/tests/actor-animations-math-tests.cpp
    Filmmaker/Takes/ActorAnimationsMath.h
)
target_compile_features(ActorAnimationsMathTests PRIVATE cxx_std_17)
add_test(NAME ActorAnimationsMathTests COMMAND ActorAnimationsMathTests)

add_executable(ActorLegsMathTests
    ../Automation/tests/actor-legs-math-tests.cpp
    Filmmaker/Takes/ActorLegsMath.h
)
target_compile_features(ActorLegsMathTests PRIVATE cxx_std_17)
add_test(NAME ActorLegsMathTests COMMAND ActorLegsMathTests)

add_executable(DeathAnimationsMathTests
    ../Automation/tests/death-animations-math-tests.cpp
    Filmmaker/Movie/DeathAnimationsMath.h
)
target_compile_features(DeathAnimationsMathTests PRIVATE cxx_std_17)
add_test(NAME DeathAnimationsMathTests COMMAND DeathAnimationsMathTests)

add_executable(LowFpsSimMathTests
    ../Automation/tests/low-fps-sim-math-tests.cpp
    Filmmaker/Movie/LowFpsSimMath.h
    Filmmaker/Movie/DeathAnimationsMath.h
    Filmmaker/Movie/RagdollWeaponMath.h
)
target_compile_features(LowFpsSimMathTests PRIVATE cxx_std_17)
add_test(NAME LowFpsSimMathTests COMMAND LowFpsSimMathTests)

# --- Relight, environment & lens pure CPU math ---

add_executable(EnvironmentMathTests
    ../Automation/tests/environment-math-tests.cpp
    Filmmaker/Environment/EnvironmentDocument.cpp
    Filmmaker/Environment/EnvironmentObj.cpp
    Filmmaker/Environment/EnvironmentWorldDocument.cpp
    Filmmaker/Platform/JsonParser.cpp
    Filmmaker/Platform/JsonBuilder.cpp
)
target_compile_features(EnvironmentMathTests PRIVATE cxx_std_17)
add_test(NAME EnvironmentMathTests COMMAND EnvironmentMathTests)

add_executable(RelightMathTests ../Automation/tests/relight-math-tests.cpp)
target_compile_features(RelightMathTests PRIVATE cxx_std_17)
add_test(NAME RelightMathTests COMMAND RelightMathTests)

add_executable(RelightClusterMathTests ../Automation/tests/relight-cluster-math-tests.cpp)
target_compile_features(RelightClusterMathTests PRIVATE cxx_std_17)
add_test(NAME RelightClusterMathTests COMMAND RelightClusterMathTests)

add_executable(RelightProbeMathTests ../Automation/tests/relight-probe-math-tests.cpp)
target_compile_features(RelightProbeMathTests PRIVATE cxx_std_17)
add_test(NAME RelightProbeMathTests COMMAND RelightProbeMathTests)

add_executable(RelightLiteGridMathTests ../Automation/tests/relight-lite-grid-math-tests.cpp)
target_compile_features(RelightLiteGridMathTests PRIVATE cxx_std_17)
add_test(NAME RelightLiteGridMathTests COMMAND RelightLiteGridMathTests)

add_executable(LensFxMathTests
    ../Automation/tests/lens-fx-math-tests.cpp
    Filmmaker/Lens/LensFxMath.h
    Filmmaker/Lens/LensFxShaders.h
)
target_compile_features(LensFxMathTests PRIVATE cxx_std_17)
add_test(NAME LensFxMathTests COMMAND LensFxMathTests)

add_executable(EffectNodesMathTests
    ../Automation/tests/effect-nodes-math-tests.cpp
    Filmmaker/EffectNodes/EffectNodesMath.h
)
target_compile_features(EffectNodesMathTests PRIVATE cxx_std_17)
add_test(NAME EffectNodesMathTests COMMAND EffectNodesMathTests)

add_executable(EnvironmentGroundFogMathTests
    ../Automation/tests/environment-ground-fog-math-tests.cpp
    Filmmaker/Environment/EnvironmentGroundFogMath.h
)
target_compile_features(EnvironmentGroundFogMathTests PRIVATE cxx_std_17)
add_test(NAME EnvironmentGroundFogMathTests COMMAND EnvironmentGroundFogMathTests)

add_executable(EnvironmentSunVisibilityMathTests
    ../Automation/tests/environment-sun-visibility-math-tests.cpp
)
target_compile_features(EnvironmentSunVisibilityMathTests PRIVATE cxx_std_17)
add_test(NAME EnvironmentSunVisibilityMathTests COMMAND EnvironmentSunVisibilityMathTests)

add_executable(CameraCutsMathTests
    ../Automation/tests/camera-cuts-math-tests.cpp
    Filmmaker/Movie/CameraCutsMath.h
)
target_compile_features(CameraCutsMathTests PRIVATE cxx_std_17)
add_test(NAME CameraCutsMathTests COMMAND CameraCutsMathTests)

add_executable(WorldDepthExtentMathTests ../Automation/tests/world-depth-extent-math-tests.cpp)
target_compile_features(WorldDepthExtentMathTests PRIVATE cxx_std_17)
add_test(NAME WorldDepthExtentMathTests COMMAND WorldDepthExtentMathTests)

add_executable(WorldWarpMathTests ../Automation/tests/world-warp-math-tests.cpp)
target_compile_features(WorldWarpMathTests PRIVATE cxx_std_17)
add_test(NAME WorldWarpMathTests COMMAND WorldWarpMathTests)
