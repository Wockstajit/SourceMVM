# Preventative Performance Optimization Standards

Engineering standards and review gates for SOURCE:MVM (`AfxHookSource2`, shared native libraries,
Rust FFI, and `SourceMovieMakerLauncher`). These rules exist so new features and bug fixes do not
reintroduce idle overhead, VRAM/RAM leaks, main-thread or render-thread stalls, or UI/export
regressions while keeping visual fidelity, animation precision, and export determinism intact.

Read alongside [CLAUDE.md](../../CLAUDE.md) (threading model, FX precaching, and build rules),
[Performance audit report](performance-audit-report.md) (measured before/after evidence and
trade-off register), [GPU pass profile](../effects/gpu-pass-profile.md), [whole-map relighting
performance](../effects/whole-map-relighting-performance.md), and [native UI
architecture](../ui/native-ui.md).

---

## 1. Zero Idle Cost Rule

Any feature that is disabled, closed, or unused in the current session must cost near-zero CPU,
GPU, RAM, and VRAM.

### 1.1 Fast-Path Early-Out at Every Hook Entry Point
- Gate every subsystem wired into `Filmmaker::RunFrame()`, `Filmmaker::RunMainThreadFrame()`,
  `Filmmaker::RunMainThreadLateFrame()` ([Filmmaker.h](../../AfxHookSource2/Filmmaker/Filmmaker.h)),
  [RenderSystemDX11Hooks.cpp](../../AfxHookSource2/RenderSystemDX11Hooks.cpp), and
  [SceneSystem.cpp](../../AfxHookSource2/SceneSystem.cpp) with a single relaxed atomic (`std::atomic<bool>`
  or bitmask) **before** taking mutexes, entering `__try` SEH blocks, walking entities, formatting
  strings, calling Win32 APIs, or touching D3D11 contexts.
- Combine multiple disabled-by-default render/draw hooks into one relaxed atomic mask
  (e.g., `g_SceneDrawActiveMask`, `g_DrawHookActiveMask`, `g_ContextTransferTrackMask`) so per-draw
  and `Map`/`Copy`/`UpdateSubresource` detours execute one predictable branch when idle.
- Never run diagnostic/profiling hooks (`GpuProfile`, `PanoramaPerf`, `MvmDebugLog`, `HookCost`,
  `LensSunLocator`) past their atomic active check when disarmed.

### 1.2 Demand-Driven Allocation & Granular Separation of Outputs
- Allocate heavy CPU buffers, spatial grids, lookup tables, and GPU render targets lazily on first
  active use—never eagerly at `DllMain`, `BeginDevice`, or map load when the owning feature is off.
- Split cheap and expensive outputs of the same subsystem so enabling a lightweight consumer never
  forces an unrelated heavy simulation. For example,
  [EnvironmentFootprints.cpp](../../AfxHookSource2/Filmmaker/Environment/EnvironmentFootprints.cpp)
  separates lightweight water-splash step events (`needSteps`) from the 2048×2048 snow/sand
  granular heightfield (`needMarks = CL_snow > 0 || CL_sand > 0`), keeping RAM and VRAM at 0 B
  during rain/fog/sky-only sessions.
- Never spawn recording-only worker pools or background shader compilers inside `DllMain` (Windows
  loader lock). Create worker pools on first active use and cap thread counts sensibly.

### 1.3 Clean Disable, Level-Unload, Disconnect & Bounded Shutdown Hygiene
- Every subsystem that retains per-map or per-demo RAM/VRAM (entity handle caches, `OcclusionMesh`
  `shared_ptr` holders, decal/preview textures, heatmap paths, scrub frames, post-FX RTs) must wire
  cleanup into **all four** lifecycle transitions:
  1. Feature disabled (immediate release or bounded idle eviction, e.g., 120–300 inactive frames).
  2. Map change (`LevelInitPreEntity`).
  3. Sustained demo unload / disconnect to main menu (`OnWorldUnloaded`).
  4. Device teardown (`EndDevice`) and process exit (`Shutdown`).
- Never leave a `shared_ptr<const OcclusionMesh>` or COM pointer pinned across an early return
  when a feature disables or a map unloads.
- Keep `Filmmaker::DoInit()` thread-pure: never run main-thread configuration loaders or engine
  state setters from the render thread (`RunFrame`).
- Keep process shutdown (`new_CCS2_Client_Shutdown` / `Filmmaker::Shutdown`) strictly bounded
  (`<= 500 ms` total budget): flush async durable writers, terminate spawned helper Job Objects,
  and never call unbounded `.join()` on background threads during `quit`.

---

## 2. Event-Driven Updates & Intelligent Caching

Replace unconditional per-frame polling, linear full-world scans, and monolithic rebuilds with
event-driven registries, monotonic revision counters, and granular dirty tracking.

### 2.1 Use `ClientEntitySystem` Typed Registries Instead of `0..highest` Scans
- Do not write new `for (int i = 0; i <= GetHighestEntityIndex(); ++i)` or `0x4000..0x8000`
  brute-force entity loops on hot paths.
- Consume the main-thread event-driven buckets maintained by `OnAddEntity` / `OnRemoveEntity` in
  [ClientEntitySystem.h](../../AfxHookSource2/ClientEntitySystem.h):
  - `AfxEntityRegistry_PlayerPawns()`, `AfxEntityRegistry_PlayerControllers()`
  - `AfxEntityRegistry_Weapons()`, `AfxEntityRegistry_Projectiles()`
  - `AfxEntityRegistry_Ragdolls()`, `AfxEntityRegistry_HudModels()`, `AfxEntityRegistry_HighEntities()`
  - Always validate entries with `AfxResolveTrackedEntity(entry)` before dereferencing, and check
    `AfxEntityRegistry_Ready()` when a fallback is needed.
- Use `AfxGetSpectatedPawnIndex()` / `AfxGetSpectatedUserId()` (memoized per frame) rather than
  rescanning pawns or controllers, and guard calls behind an active-consumer check.

### 2.2 Share Dispatch-Scoped GameEvent Parsing
- Inside `CGameEventManager` subscribers ([GameEvents.h](../../AfxHookSource2/GameEvents.h)),
  check the subsystem's atomic active mask **before** reading fields or parsing event data.
- Never call `SaveKV3AsJSON` + `JsonParse` independently per subscriber; use
  `AfxGameEvent_GetJsonString(event)` or `AfxGameEvent_GetParsedJson(event)` so all subscribers
  share one conversion per dispatch.

### 2.3 Monotonic Revision Gates & Lock-Free Hot Snapshots
- Gate UI/config consumers (`Keybinds`, `Localization`, ImGui models) on
  `FilmmakerSettings_UiRevision()` and `FilmmakerSettings_PictureRevision()`
  ([FilmmakerSettingsStore.h](../../AfxHookSource2/Filmmaker/Config/FilmmakerSettingsStore.h))
  instead of polling strings or serializing JSON every frame.
- For render-worker reads of transient scene overrides, use
  [WorldTransient.h](../../AfxHookSource2/Filmmaker/World/WorldTransient.h) (`Number()`, `Has()`,
  `CloudsVisibleOverride()`), which uses an acquire/release empty-fast-path and seqlock-protected
  flat table with zero locks, zero `shared_ptr` refcount traffic, and zero heap allocations.
- Never serialize C++ state to JSON only to immediately re-parse it in the same process (`Ui::Model`
  fillers, `SceneKeys`, `EnvironmentScene` validation). Expose direct C++ views/structs or cache
  serialized strings behind a generation counter.

### 2.4 Asynchronous Durable Persistence & Debounced Writes
- Never call synchronous `WriteFileAtomic(..., durable = true)`
  ([AtomicFile.h](../../AfxHookSource2/Filmmaker/Platform/AtomicFile.h))—which invokes
  `FlushFileBuffers` and `MOVEFILE_WRITE_THROUGH`—on CS2's main or render thread, and **never**
  hold a mutex shared with the render thread across any disk I/O.
- Route preference, organizer, project, and autosave writes through
  [AsyncDurableWriter.h](../../AfxHookSource2/Filmmaker/Platform/AsyncDurableWriter.h)
  (`AsyncDurableWriter_Enqueue` / `AsyncDurableWriter_EnqueueCustom`), which preserves full
  power-fail durability while coalescing repeated writes to the same path off-thread and draining
  via `AsyncDurableWriter_Flush` / `AsyncDurableWriter_Shutdown` on exit.
- Debounce user edits during active slider/keyframe/prop drags (~500 ms + `!gesture` gate) and
  flush on demo switch or shutdown.

### 2.5 Granular Parameter Updates & Static/Paused Frame Short-Circuiting
- Dragging one slider (light color/intensity, fog density, DoF aperture, keyframe handle) must
  update only the affected constant buffer, light slot, or track segment—never wipe unrelated
  static shadow atlases, trigger full 48-frame GI rebuilds, re-bin invariant spatial structures, or
  emit `ExecuteClientCmd` storms.
- When demo playback is paused and camera, time, pose, and parameter revisions are unchanged,
  short-circuit redundant shadow copies, pyramid rebuilds, view-gate invalidations, AO/SunVis
  passes, spline evaluations, and entity-loadout snapshots.
- Cache `Cvar_s*` handles once; never call `FindConVar` or `FindCommand` per entity or per frame.

---

## 3. DX11 / GPU & VRAM Discipline

### 3.1 Share Transient Post-Pass Targets via `PostPassShared`
- All `BeforeUi` post-process passes execute sequentially on the DX11 render thread and do not
  write scene depth. Do **not** allocate private per-pass full-resolution depth or single-sample
  color copies when [PostPassShared.h](../../AfxHookSource2/Filmmaker/Render/PostPassShared.h)
  suffices:
  - Call `PostPassShared::AcquireDepthCopy(...)` to share one per-frame depth copy across passes.
  - Call `PostPassShared::AcquireColorCopy(...)` / `AcquireColorCopyFromTexture(...)` to reuse the
    shared single-sample color scratch (or mipmapped tier when `needMips = true`).
  - Call `PostPassShared::InvalidateSceneColor()` immediately after any pass mutates the bound
    scene color target or borrowed scratch copy.
  - Call `PostPassShared::GetCommonStates(...)` and `PostPassShared::SharedDeferredContext(...)`
    rather than duplicating fullscreen-triangle VS/states/deferred contexts per pass.
  - `PostPassShared` automatically evicts transient RTs after 120 consecutive idle frames and on
    `OnResize()` / `EndDevice()`.
- Keep `New_CreateRenderTargetView` split cleanly between actual device replacement
  (`deviceChanged`) and swapchain resize (`backbufferChangedOnly`): on resize, release/recreate
  only size-dependent targets, never shaders, states, or disk `.acs` caches.
- Never hard-pin engine-owned `ID3D11Texture2D` render targets across resizes or map loads; use a
  weak `SetPrivateDataInterface` destruction sentinel when tracking engine textures.

### 3.2 Mandatory DX11 Safety Guardrails
1. **Swapchain Backbuffer RTV Safety (Guardrail #1):** Never cache an `ID3D11RenderTargetView` (or
   owning `ID3D11Texture2D` ref) to the swapchain backbuffer across frames in
   [UiRenderDx11.cpp](../../AfxHookSource2/Filmmaker/Ui/Host/UiRenderDx11.cpp) or any hook unless
   `IDXGISwapChain::ResizeBuffers` is hooked to release that reference before forwarding. Holding a
   backbuffer ref across an unhooked `ResizeBuffers` breaks every window resize
   (`DXGI_ERROR_INVALID_CALL`).
2. **Render-Thread-Only GPU Teardown (Guardrail #5):** Never release or reset D3D11 device
   contexts, shaders, queries, or render targets directly from main, UI, engine, or shutdown
   threads (`OnLevelChanged`, `SetEnabled(false)`, `Shutdown`). Set an atomic release/teardown flag
   (`memory_order_release`) and drain it on the render thread (`memory_order_acquire`), or join
   only CPU compiler threads off-thread. Keep staging `Map(D3D11_MAP_READ)` strictly on the
   immediate context.
3. **NVIDIA DXBC `.xyzx` Safety & Hardware Validation (Guardrail #6):** Any DXBC edit to derived
   native-material or irradiance shaders
   ([RelightIrradianceMath.h](../../AfxHookSource2/Filmmaker/Relight/RelightIrradianceMath.h))
   must preserve `.xyzx` (`InputXyz = 0x24`, never `.xyzw`) to avoid NVIDIA driver compiler
   crashes, and must pass `RelightIrradianceTests` and `ValidateNativeVariants --hardware`.
4. **D3D11 API Hygiene:** Verify `OMSetRenderTargets` vs `OMGetRenderTargets` (never leak COM refs
   with a getter typo), verify exact equality (both directions of `LessThan`) when reusing sized
   intermediates, grow dynamic GPU buffers with high-water-mark capacity instead of exact-count
   recreation (preventing 2×/frame gunfire/viewmodel thrash), and evict 1-entry cached SRVs
   immediately on source pointer change or idle.
5. **Preserve Sticky State & Draw Runs:** Keep `RenderPixelStateLayer`
   ([RenderPixelStateLayer.h](../../AfxHookSource2/Filmmaker/Render/RenderPixelStateLayer.h))
   holds intact across contiguous lit draws, batch contiguous shadow cells with `DrawShadowRuns`
   ([EnvironmentShadowSpatialMath.h](../../AfxHookSource2/Filmmaker/Environment/EnvironmentShadowSpatialMath.h)),
   and avoid flushing `org_DrawCurrentPrimitives` per primitive on unchanged `Draw` policies.

### 3.3 Shader & Per-Pixel Efficiency (Zero Visual Loss)
- **Zero frame-constant work inside pixel shaders:** Never run frame-constant reductions (e.g.,
  256-tap bright-area integrals, 64–256-step ambient sky scatter, camera-shake FBM, or lens-flare
  occlusion checks) per pixel or per MSAA sample. Precompute on CPU into constant buffers or run a
  single `1×1` pre-pass.
- **Avoid unnecessary MSAA sample-frequency shading:** Do not declare `SV_SampleIndex` in
  composite passes when D3D11 Dual-Source Blending (`ONE` / `SRC1_COLOR` on `UNORM`/`UNORM_SRGB`)
  or an edge-mask split (`BlitPixelPS` vs `BlitEdgePS`) produces mathematically identical results
  at 1× pixel frequency while eliminating MSAA copy targets.
- **Guard expensive branches & compile with `/O3`:** Gate feature-specific texture fetches (snow
  deposit/melt, weapon-tile DOF masks, OBB decal normals, zero-weight flare sub-passes) behind
  uniform/tile branches, compile runtime HLSL with `D3DCOMPILE_OPTIMIZATION_LEVEL3`, and free
  intermediate `ID3DBlob` bytecode once D3D11 shader objects are created.
- **Single shared `D3DReflect`:** Never call `D3DReflect` multiple times on the same newly created
  engine vertex/pixel shader; reflect at most once behind a fast pre-filter and pass the reflection
  interface to observers.
- **Avoid per-draw `Map(READ)` / `Flush()`:** Never issue blocking `ID3D11DeviceContext::Flush()`
  or single-buffered synchronous staging `Map(D3D11_MAP_READ)` on live playback, DXR, or recording
  frames. Use multi-frame staging rings (`D3D11_MAP_FLAG_DO_NOT_WAIT` for live readbacks; 3–6 slot
  rings + background worker threads for EXR/video capture).

### 3.4 Non-Blocking Export & Determinism Contract
- Decouple GPU staging readbacks, SIMD pixel packing, and FFmpeg/EXR disk I/O with bounded ring
  buffers and worker threads; never busy-spin (`while (counter > 0) {}`) or call `.join()` on the
  render thread during take finalization.
- Size FFmpeg STDIN pipes to hold at least a full uncompressed frame (16–32 MiB), trim recording
  buffer pools on `OnRecordEnd`, and release all capture/compositor RTs once recording stops.
- Preview-only amortizations (such as interactive scrub prewarm throttling) must preserve full
  deterministic quality whenever `input.exporting` or `AfxStreams_IsRecording()` is active
  ([filmmaker_render_fps.md](../features/filmmaker_render_fps.md)).

---

## 4. UI, Input, Panorama & Launcher Hygiene

### 4.1 Sub-Millisecond `WndProc` & Input Path
- Never acquire the Windows PEB loader lock (`GetModuleHandleW`, `GetModuleHandleExW`,
  `GetProcAddress`), perform disk I/O (`ReShade.ini`), call uncached `LoadCursorW`, or take
  contended main-thread mutexes inside `WndProc` or high-rate `WM_MOUSEMOVE` / `WM_SETCURSOR` /
  `WM_KEYUP` hooks ([UiInputGate.cpp](../../AfxHookSource2/UiInputGate.cpp)).
- Cache module/cursor handles once (or update via `LdrRegisterDllNotification` + main-thread poll)
  so input gating reduces to relaxed atomic loads.
- Coalesce high-frequency mouse-move events (1–8 kHz mice) and window-resize events; use
  `GetTickCount64()` millisecond timers instead of frame counters for resize cooldowns so behavior
  stays consistent at both 24 FPS and 300+ FPS.
- Respect shared-header compatibility when modifying `AfxHookSource2/Filmmaker/Window/` or shared
  Lens headers compiled by both CS2 and Counter-Strike: Source (`AfxHookSource`).

### 4.2 Dear ImGui Native UI Discipline
- Follow the engine-free UI boundary in [native-ui.md](../ui/native-ui.md): keep `Filmmaker/Ui/`
  layout and rendering decoupled from engine pointers so `UiMockupNative` continues compiling.
- When the editor overlay and all lightweight HUD overlays are closed (or hidden during recording),
  [NativeUiHost.cpp](../../AfxHookSource2/Filmmaker/Ui/Host/NativeUiHost.cpp) must skip model
  filling, font loading, `ImGui::NewFrame()`, `ImGui::Render()`, and snapshot building, and must
  still release backdrop blur RTs immediately on close.
- Never round-robin fill inactive inspector tabs in the background; fill only the active tab and
  visible HUDs behind revision/dirty guards.
- Use `ImGuiListClipper` (or explicit Y-range culling before text wrapping / thumbnail requests) on
  every scrollable list (cosmetics, demos, skyboxes, props, timeline lanes, node pickers).
- Free CPU-side RGBA buffers immediately after GPU texture upload (font atlas via `ClearTexData()`,
  econ thumbnails after `MakeTexture`), and release preview/shot textures on resize and close.
- Coalesce duplicate console commands per frame in `RunActions()`, avoid redundant re-enable
  commands on slider drags, and never perform synchronous filesystem/PE scans (e.g.,
  `GetFileVersionInfoW`) on the main thread during UI rendering.

### 4.3 Panorama UI Discipline
- Because CS2 keeps `MainMenuPanel` alive behind gameplay as the pause menu, gate every main-menu
  C++ pump (`Localization`, `VideoSettingsResolution`, `CommunityHud`, `PlayMenuHud`,
  `FilmmakerMenu`) and every Panorama `$.Schedule` timer so zero V8 scripts, DOM tree walks
  (`FindChildById` / `FindChildTraverse`), or forced style/layout writes run while in-demo with the
  pause menu closed.
- Lazy-build optional overlays (`EasterEggOverlayHud`, `OnboardingHud`) only when active and tear
  down cleanly on close; never wake audio/helper threads on tight fixed `Sleep(2)` loops when idle.
- Use `RunScriptCached` + attribute checks instead of re-compiling multi-KB JS scripts periodically,
  and keep localized resources compressed (or loaded on demand) rather than mapping megabytes of
  uncompressed JSON into the DLL image.

### 4.4 Electron Launcher Hygiene
- While CS2 is running ([main.cjs](../../SourceMovieMakerLauncher/electron/main.cjs)), avoid
  renderer IPC polling loops (`setInterval` -> push a single exit event from the main process),
  avoid spawning `tasklist.exe` / `powershell.exe` on timers (track launched PIDs with
  `process.kill(pid, 0)`), and unmount decorative `<video>` / GPU filter layers and eager `<audio>`
  elements until the launcher window is actively focused pre-launch.
- Keep recursive filesystem scans (ReShade/logs/caches) and WMI GPU queries asynchronous and
  restricted to the settings tab or explicit user action rather than blocking app boot or `GO`.

---

## 5. Memory, Rust/FFI, Build & Packaging Hygiene

### 5.1 Memory & Data-Structure Hygiene
- **Memory-map large read-only asset archives:** Large read-only binary packs such as
  `actor_animations.mvmanim` ([ActorAnimations.cpp](../../AfxHookSource2/Filmmaker/Takes/ActorAnimations.cpp))
  and `ragdoll_animations.mvmanim` ([DeathAnimations.cpp](../../AfxHookSource2/Filmmaker/Movie/DeathAnimations.cpp))
  must be loaded via read-only `CreateFileMappingW` + `MapViewOfFile` (demand-paged by the OS and
  unmapped on leave/disable) rather than copied wholly into heap `std::vector`s at startup.
- **No per-draw or per-frame heap churn:** Avoid `std::string`, `std::ostringstream`, `std::map`,
  `std::vector`, and `std::function` allocations inside per-draw, per-entity, or per-frame loops;
  reuse scratch vectors, flat arrays, `std::string_view`, and integer/handle indices.
- **Avoid raw-pointer cache ABA bugs:** Never key permanent maps on raw COM/engine pointers
  (`ID3D11VertexShader*`, `CModel*`, `CEntityInstance*`) without clearing on `EndDevice` /
  `LevelInitPreEntity` or attaching lifetime-bound `SetPrivateData` / `CBaseHandle` validation.
- **Prevent false sharing:** Isolate high-frequency cross-thread atomics (`RawMouse`, render/main
  pump counters) with `alignas(64)` and avoid `seq_cst` where `relaxed` or `acquire`/`release`
  suffices.
- **Avoid C++ objects with destructors inside `__try`:** Hoist `std::vector`/iterator access
  outside `__try` blocks (iterate via raw `.data()` + `.size()`) so Debug (`/MDd`) builds never
  fail with `C2712`.

### 5.2 Rust FFI & Embedded JS (`Lib/afx_hook_source2`)
- Short-circuit `AfxHookSource2Rs_Engine_RunJobQueue()` in C++ via an atomic pending flag when no
  scripts or jobs are active ([lib.rs](../../Lib/afx_hook_source2/src/lib.rs)), and never pump the
  job queue on every `FrameStageNotify` sub-stage when empty.
- Implement `Drop` (not only `boa_engine::Finalize`) for native wrappers holding heap/context
  ownership, free all FFI-allocated paired pointers (e.g., `campath::Iterator` `ptr_end`), and
  clear every job queue including `finalization_registry_jobs`.
- Never hide live `JsFunction`/`JsObject` roots behind `#[unsafe_ignore_trace]`; implement proper
  GC `Trace` traversal.
- **Zero `.unwrap()` panics across `extern "C"`:** Convert non-UTF-8 engine strings with
  `to_string_lossy()` and return error values instead of aborting `cs2.exe`.
- Copy C strings owned by Rust `CString` into C++ `std::string` before returning across FFI, and
  expose repeated entity/stream methods on a shared prototype `Class` rather than attaching dozens
  of per-instance `NativeFunction` own-properties.

### 5.3 Build, Compiler & Packaging Discipline
- Keep MSVC Release targets in [AfxHookSource2/CMakeLists.txt](../../AfxHookSource2/CMakeLists.txt)
  compiled with `/O2 /Ob2 /Gy /Gw /Zc:inline` alongside `/OPT:REF /OPT:ICF` (and keep `/Zi` +
  `/DEBUG` for crash symbolization; PDBs add zero runtime overhead and are stripped from shipped
  payloads).
- Delay-load optional heavy DLLs (`/DELAYLOAD:OpenEXR-3_3.dll`, `d3d12.dll`, `gdiplus.dll`,
  `Cabinet.dll`, `WINHTTP.dll`, `COMDLG32.dll`) so they never load into `cs2.exe` until invoked;
  verify none are touched inside `DllMain`.
- Stage only manifest-referenced artifacts: prune orphan `.cso` shaders in
  [prepare-environment-shaders.cpp](../../Automation/tools/prepare-environment-shaders.cpp), omit
  unused tools (such as `ffprobe.exe`), strip Go helper binaries with `-ldflags="-s -w"`, and keep
  MapData extractor format changes governed by `kExtractorVersion` +
  [compare-map-data.py](../../Python/verify/compare-map-data.py)
  ([map-data-extraction.md](../effects/map-data-extraction.md)).

---

## 6. Profiling & Mandatory PR Performance Checklist

### 6.1 Standard Verification Commands
Measure before and after on the same demo, tick, pose, resolution, and clean machine state (no
debug logging during timing runs; alternate A/B rounds and report spread):

| What to Measure | Command / Tool |
| --- | --- |
| Whole-frame pacing, draw-hook CPU, RAM & DXGI VRAM | `mirv_filmmaker health resetTiming` -> run window -> `mirv_filmmaker health` |
| Main-thread subsystem breakdown, param-update & seek latency | `mvm_debug perf on` -> exercise -> `mvm_debug perf` (or `PanoramaPerf_DumpNow` at low FPS) -> `mvm_debug perf off` ([PanoramaPerfProbe.h](../../AfxHookSource2/Filmmaker/Panorama/PanoramaPerfProbe.h)) |
| Per-pass GPU timings & sampled native+patched draws | `mirv_filmmaker gpuprofile on` -> `mirv_filmmaker gpuprofile` ([GpuPassProfiler.h](../../AfxHookSource2/Filmmaker/Debug/GpuPassProfiler.h), [gpu-pass-profile.md](../effects/gpu-pass-profile.md)) |
| Render-thread / busiest-thread C++ hotspots | `SampleThreadStacks.exe (Get-Process cs2).Id 5 <pdb_dir> AfxHookSource2 "<funcs>"` ([sample-thread-stacks.cpp](../../Automation/tools/sample-thread-stacks.cpp)) |
| Lighting / relighting A/B switch parity | `python Python/verify/profile-lighting-switches.py` & `python Python/verify/profile-gpu-costs.py` ([profile-lighting-switches.py](../../Python/verify/profile-lighting-switches.py), [profile-gpu-costs.py](../../Python/verify/profile-gpu-costs.py)) |
| Native, JS, Python & documentation checks | `ctest --test-dir build/x64-source2-release -C Release --output-on-failure`, `node --test Automation/tests/documentation-integrity-tests.mjs` ([documentation-integrity-tests.mjs](../../Automation/tests/documentation-integrity-tests.mjs)) |

> **Interpreting Capped Frame Rates:** CS2 enforces a 64 FPS (`15.625 ms`) in-demo minimum floor
> even when `fps_max 24` is set (while honoring `fps_max_ui 24` in menus). Present-to-present
> intervals (`RenderFrameTiming`) and whole-frame GPU deltas (`GpuPassProfiler` `frameMeanMs`)
> include frame-cap wait time. Always judge efficiency changes using direct active-work metrics
> (`main.total`/`main.late`/`main.post`, `RenderHookCost`, `GpuPassProfiler` timed passes,
> `SampleThreadStacks` shares, RAM/VRAM, and param/seek/export latencies) alongside 1% low FPS and
> P95/P99 tails.

### 6.2 Visual Fidelity & Trade-Off Gate
- Zero-trade-off optimizations (exact math, dead-work elimination, caching, pooling, async I/O,
  idle gating) are the default bar.
- Any optimization that alters visual appearance, lighting convergence, physics/animation
  precision, cache format (`kExtractorVersion`), or export codec/compression defaults must be
  flagged as an explicit `[TRADE-OFF]` and approved (or exposed as an opt-in preset) before merge.
- Preserve all transient `mirv_relight` A/B switches documented in
  [whole-map-relighting-performance.md](../effects/whole-map-relighting-performance.md).

### 6.3 10-Point PR Performance Checklist
Before marking any runtime, UI, rendering, or packaging PR ready for review, verify:

1. **Idle Cost = ~0:** Disabled/closed paths early-out via relaxed atomics before locks, SEH, entity scans, Win32 syscalls, D3D11 calls, or V8 `RunScript`.
2. **VRAM Lifecycle Clean:** Transient post-pass depth/color copies use `PostPassShared`; all feature RTs/buffers/queries release on disable, resize, disconnect, and `EndDevice`.
3. **Zero Hot-Path Locks/Allocs:** Per-draw, `WndProc`, and animation-worker hooks perform zero heap allocations, zero loader locks, and zero contended global mutexes.
4. **No Sync GPU or Disk Stalls:** Zero blocking `Flush()` / `Map(READ)` on live paths; zero main/render-thread `FlushFileBuffers` (`AsyncDurableWriter` used for durable saves).
5. **Event-Driven & Revision-Gated:** Uses `ClientEntitySystem` registries, `AfxGameEvent_GetParsedJson`, and revision/dirty counters instead of polling scans or JSON round-trips.
6. **Shader & Export Discipline:** No frame-constant loops in pixel shaders; `/O3` enabled; `.xyzx` preserved on DXBC edits; full deterministic quality preserved during recording.
7. **UI/Launcher Clean:** Closed ImGui skips frame builds; lists use `ImGuiListClipper`; hidden Panorama timers stop in-demo; launcher idles cleanly while CS2 runs.
8. **Threading Guardrails Intact:** Respects render vs main vs late-frame split (`CLAUDE.md`); no off-render-thread D3D11 teardown; no unhooked backbuffer RTV caching; bounded shutdown (`<= 500 ms`).
9. **Tests & Link Integrity Green:** Relevant `ctest`, JS (`documentation-integrity-tests.mjs`), and Python suites pass; no absolute local paths or generated artifacts tracked.
10. **Honest Evidence Reported:** Build, automated test, live CS2 benchmark, and visual parity results are reported separately with real numbers (never extrapolated).
