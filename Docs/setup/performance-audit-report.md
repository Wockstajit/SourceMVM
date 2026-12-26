# SOURCE:MVM Performance Audit Report (Before vs After)

Comprehensive zero-trade-off performance optimization audit, implementation summary, and verified
live before/after benchmark report for SOURCE:MVM (`AfxHookSource2`, shared native libraries, Rust
FFI, Go demo helpers, and `SourceMovieMakerLauncher`).

For the enforceable engineering rules established from this audit, see
[Preventative Performance Optimization Standards](performance-optimization-standards.md). For
broader multi-batch tracking across sessions, see [Repository Audit Roadmap](audit-roadmap.md).

---

## 1. Executive Summary & Testing Methodology

All **22 zero-trade-off implementation batches** across 4 execution waves were audited, verified by
dedicated domain verifiers, compiled, tested across every automated suite, and benchmarked live in
CS2 with **zero visual, precision, or export-determinism trade-offs**. Every potential visual,
cache-format, behavioral, or first-use warm-up trade-off (`TO-01`..`TO-27`) was strictly
segregated into Section 5 for explicit owner approval.

### Headline Measured Wins
- **#1 Live Bottleneck Eliminated (`Environment::PrepareFootprints`):** Dropped from **45.2%** of
  the render thread in Environment/Rain/Fog/Sky (`c2`) and **27%** in Heavy (`d`) down to **0.0%**
  in `SampleThreadStacks`. Render-thread `envCpu` fell **86×** on `c2` (`11.19 -> 0.13 ms`,
  `-98.8%`) and **69×** on `d` (`7.59 -> 0.11 ms`).
- **Frame Rate, 1% Lows & Zero Stutters:** `c2` jumped from **37.84 -> 63.77 FPS** (`+68.5%`,
  1% low **22.53 -> 52.21 FPS** [`2.32×`], frames >33 ms **127/424 -> 0/605**); Heavy (`d`) jumped
  from **33.26 -> 51.56 FPS** (`+55.0%`, 1% low **17.98 -> 39.45 FPS** [`2.19×`], frames >33 ms
  **150/387 -> 0/489**).
- **RAM & VRAM Reductions:** Private RAM fell by **1,055–1,157 MiB** across Menu (`-14.8%`), Demo
  Idle (`-12.9%`), and Heavy (`-9.7%`). Dedicated VRAM fell **-888 MiB** (`-24.2%`) on `c2` (hook
  VRAM `1,311 -> 411 MB`) and **-185 MiB** on `d`, with clean post-disable reclamation (`c1` frees
  `-1,088 MiB` PDH immediately plus `-130 MiB` DXGI after 300 idle frames; `c2` hook returns to
  `0 MB`; `c7` ImGui close returns to `5 MB`).
- **GPU & CPU Work:** Timed hook GPU passes fell **-22.1%** on `c1` (`4.67 -> 3.64 ms`), **-43.8%**
  on `c2` (`7.19 -> 4.04 ms`), and **-32.8%** on `d` (`12.58 -> 8.46 ms`; whole GPU frame
  `35.96 -> 17.77 ms`, `-50.6%`). Draw-detour CPU fell **-58.9%** on `c1` (`6.01 -> 2.47 ms`) and
  **-61.9%** warm idle (`0.21 -> 0.08 ms`). Main-thread `ourTotal`/`ourPeak` fell **-70.8%** idle
  (`0.96/2.08 -> 0.28/0.63 ms`) and **-78.3%** peak on Heavy (`7.94 -> 1.72 ms`), dropping render
  thread saturation on Heavy from **97% -> 44%** of one core.
- **Responsiveness & Export:** Parameter scrubbing p95 RTT fell **-59%** on `c1`, **-81.9%** on
  `c2` `fogDensity` (`39.28 -> 7.12 ms`, scrub FPS `24.2 -> 63.9`, `0/90` >33 ms), and **-78.5%**
  avg on `d` (`18.64 -> 4.01 ms`), with **0 frames >33 ms across all 5 scrub tests**. Demo seeking
  improved **-21.8% to -30.4%** across all 4 directions, short 2 s 540p NVENC export sped up
  **-23.8%** idle (`5.33 -> 4.06 s`) and **-21.6%** heavy (`7.86 -> 6.16 s`), and warm launch time
  fell **-59.4%** (`22.12 -> 8.97 s`).
- **Build, Imports & Footprint:** Direct DLL imports dropped **36 -> 30** with **6 verified
  `/DELAYLOAD:` DLLs** (preventing 10 optional DLLs including the 5-DLL OpenEXR family from loading
  at CS2 boot), staged `environment-shaders/` dropped **-201.60 MB (-87.3%)**, Go helpers dropped
  **-19.80 MB (-30.3%)**, and total `build/source2-release` dropped from **1.17 GB -> 990.79 MB**
  (`-207+ MB` staged; `-307+ MB` on shipped installer bundles omitting unused `ffprobe.exe`).

### Test Environment & Methodology

| Parameter | Configuration |
| --- | --- |
| **Hardware & OS** | AMD Ryzen 7 9800X3D (8C/16T), NVIDIA GeForce RTX 5070 (12,227 MiB VRAM, Driver `32.0.16.2114`, D3D11), 32 GiB RAM, Windows 11 Build 26300 |
| **Game & Demo** | CS2 Build `10955` (DX11); `de_mirage` isolated demo (`338.38 MiB`, `154,474` ticks, 10 real players); live anchor tick `148500`, paused `148600`, export range `148500..148628` (2.0 s = 48 frames @ 24 fps) |
| **Mandatory Constraints** | **960×540 (540p) windowed**, **`fps_max 24`**, **`fps_max_ui 24`**, **`engine_no_focus_sleep 0`**, lowest safe memory `cs2_video.txt` (`cpu_level=0`, `gpu_mem_level=0`, `gpu_level=0`, `shaderquality=0`, `msaa_samples=0`, `videocfg_*_detail=0`, `mat_vsync=0`); all user configs restored byte-for-byte (`SHA-256` verified); clean netcon `quit` only (zero force-kills) |
| **Telemetry Sources** | `mirv_filmmaker health` (`RenderFrameTiming`, `RenderHookCost`, DXGI VRAM, hook-owned VRAM), `mirv_filmmaker gpuprofile` ([gpu-pass-profile.md](../effects/gpu-pass-profile.md)), `mvm_debug perf` ([PanoramaPerfProbe.h](../../AfxHookSource2/Filmmaker/Panorama/PanoramaPerfProbe.h)), `SampleThreadStacks.exe` ([sample-thread-stacks.cpp](../../Automation/tools/sample-thread-stacks.cpp)), Windows PDH process RAM/VRAM/GPU/CPU counters |

> **Engine Cap Note (`fps_max 24`):** CS2 honors `fps_max_ui = 24` in menus, but enforces an
> internal **64 FPS (`15.625 ms`) minimum floor** for non-zero `fps_max` during in-demo playback.
> Because present-to-present frame intervals and whole-frame GPU deltas include cap wait time when
> work finishes under `15.625 ms`, all comparisons below pair **direct active-work cost** (CPU
> hook/env/main ms, `GpuPassProfiler` timed passes, `SampleThreadStacks` shares, RAM/VRAM,
> scrub/seek/export latencies) alongside **Avg FPS, 1% Low FPS, and P95/P99/Max tails**.

---

## 2. Complete Before vs After Benchmark Tables (All 10 Metrics)

### 2A. Executive Scorecard — All 10 User Metrics

| # | Metric | Key Scenario | Phase 1 Baseline | Wave 4 After | Delta |
|---:|---|---|---:|---:|---:|
| 1 | **RAM (Private)** | Menu (`b0`) / Demo Idle (`b` warm) / Heavy (`d`) | `7,440` / `8,985` / `10,853` MiB | **`6,341` / `7,828` / `9,799` MiB** | **`-1,099` / `-1,157` / `-1,055` MiB (-9.7% to -14.8%)** |
| 2 | **VRAM (Dedicated & Reclaim)** | Env (`c2`) / Heavy (`d`) / Post-disable DXGI (`c2`) | `3,672` / `3,912` MiB / retained | **`2,783` / `3,727` MiB / `1,089` MiB DXGI** | **`-888` MiB (-24.2%) on `c2`; `-185` MiB on `d`; `-900` MB hook VRAM on `c2`** |
| 3 | **CPU Work (Env / DrawHook / Main / Render)** | `c2` Env CPU / `c1` DrawHook / `b` Main / `d` Render Thread | `11.19` ms / `6.01` ms / `0.96` ms / `97%` 1-core | **`0.13` ms / `2.47` ms / `0.28` ms / `44%` 1-core** | **`-98.8%` (`86×`) / `-58.9%` / `-70.8%` / `-53 pp`** |
| 4 | **GPU Frame & Hook Passes** | `c1` / `c2` / `d` Timed Hook Passes (`d` GPU Frame) | `4.67` / `7.19` / `12.58` ms (`d` frame `35.96` ms) | **`3.64` / `4.04` / `8.46` ms (`d` frame `17.77` ms)** | **`-22.1%` / `-43.8%` / `-32.8%` (`d` GPU frame `-50.6%`)** |
| 5 | **Avg FPS & 1% Low FPS** | `c2` Env / `d` Heavy Utilized | `37.84` (`22.53` 1%) / `33.26` (`17.98` 1%) FPS | **`63.77` (`52.21` 1%) / `51.56` (`39.45` 1%) FPS** | **`+68.5%` (`2.32×` 1% low) / `+55.0%` (`2.19×` 1% low)** |
| 6 | **Input Latency (Echo / Cam RTT)** | Idle (`b`) / Heavy (`d` cam readback avg) | `11.91` / `28.36` ms (`d` `25.95` ms) | **`11.89` / `28.23` ms (`d` `24.05` ms)** | **Parity at 64 FPS cap; `-7.3%` cam RTT under Heavy (`d`)** |
| 7 | **Parameter Update / Scrub Speed** | `c2` `fogDensity` / `d` `fogDensity` / `c7` UI scrub | `p95 39.28` ms (`24.2` FPS) / `18.64` ms / `p99 43.5` ms | **`p95 7.12` ms (`63.9` FPS) / `4.01` ms / `p99 16.5` ms** | **`-81.9%` / `-78.5%` RTT; `0` frames >33 ms across all 5 scrubs** |
| 8 | **Demo Seeking Speed** | Short Fwd / Short Back / Long Back / Long Fwd | `518.9` / `1,283.3` / `424.7` / `1,349.4` ms | **`405.9` / `908.1` / `295.6` / `1,018.1` ms** | **`-21.8%` / `-29.2%` / `-30.4%` / `-24.6%`** |
| 9 | **Short 2 s Export (48f 540p NVENC)** | Idle (`c8`) / Heavy (`d`) | `5.33 s` (`9.00` fps) / `7.86 s` (`6.11` fps) | **`4.06 s` (`11.81` fps) / `6.16 s` (`7.79` fps)** | **`-23.8%` (`+31.2%` fps) / `-21.6%` (`+27.5%` fps)** |
| 10 | **Launch / Resize / Clean Quit** | Warm Launch / Resize `DX-05` / Clean `quit` | `22.12 s` launch / unmeasured / clean quit | **`8.97 s` warm (`20.0 s` cold) / `16.01 ms` (`0` breaks) / `1.94 s` OS (`1.0–2.0 ms` DLL)** | **`-59.4%` warm launch; smooth resize; `1 ms` DLL shutdown** |

### 2B. Scenario-by-Scenario Frame Timing, FPS & 1% Lows (960×540, Live Tick `148500`)

*Vanilla CS2 `(a)` reference (no DLL, lowest-memory 540p): Live Working Set `1,360 MiB`, Private RAM
`6,773 MiB`, Dedicated VRAM `2,320 MiB`; paused `62.11 FPS` (`16.10 ms` mean, `16.39 ms` p95, `60.7%`
1-core CPU, `8.20%` GPU 3D). Live Vanilla `showfps` had a cold shader/round-cut hitch cluster (`p50 = 15.87 ms`).*

| Scenario | Avg FPS (Before → After) | 1% Low FPS (Before → After) | Mean ms (B → A) | p95 ms (B → A) | p99 ms (B → A) | Max ms (B → A) | >33 ms Frames (B → A) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `(b)` MVM Idle — Warm (Run 2) | 63.87 → **63.82** | 50.00 → **54.75** | 15.66 → **15.67** | 17.96 → **16.46** | 20.00 → **18.27** | 32.8 → **25.0** | 0/736 → **0/605** |
| `(b)` MVM Idle — Cold (Run 1)* | 63.87 → **63.58** | 50.00 → **51.87** | 15.66 → **15.73** | 17.96 → **17.36** | 20.00 → **19.28** | 32.8 → **59.5** | 0/736 → **2/689** |
| `(c1)` Lighting / Relight | 61.56 → **63.86** | 42.97 → **55.44** | 16.24 → **15.66** | 19.63 → **16.43** | 23.27 → **18.04** | 28.2 → **20.4** | 0/658 → **0/597** |
| `(c2)` Environment / Fog / Sky / Rain | 37.84 → **63.77** | 22.53 → **52.21** | 26.43 → **15.68** | 42.15 → **16.76** | 44.39 → **19.16** | 59.7 → **32.0** | 127/424 → **0/605** |
| `(c3)` Lens / DOF / Flare | 63.94 → **63.81** | 51.93 → **57.83** | 15.64 → **15.67** | 17.57 → **16.46** | 19.26 → **17.29** | 22.6 → **21.0** | 0/691 → **0/598** |
| `(c4)` Camera / Campath / Timeline | 63.54 → **63.88** | 50.22 → **58.83** | 15.74 → **15.65** | 17.78 → **16.38** | 19.91 → **17.00** | 94.3 → **21.8** | 1/719 → **0/601** |
| `(c5)` Cosmetics | 63.96 → **63.89** | 52.13 → **59.39** | 15.63 → **15.65** | 17.65 → **16.39** | 19.18 → **16.84** | 24.6 → **20.7** | 0/686 → **0/600** |
| `(c6)` Ragdolls / Physics | 63.51 → **63.62** | 50.18 → **57.65** | 15.75 → **15.72** | 17.81 → **16.50** | 19.93 → **17.35** | 97.5 → **58.1** | 1/689 → **1/597** |
| `(c7)` ImGui Studio Open | 63.93 → **63.82** | 49.40 → **57.93** | 15.64 → **15.67** | 17.91 → **16.35** | 20.24 → **17.26** | 25.9 → **59.4** | 0/670 → **1/598** |
| `(d)` Heavily Utilized (All + UI) | 33.26 → **51.56** | 17.98 → **39.45** | 30.06 → **19.39** | 47.78 → **22.28** | 55.60 → **25.35** | 218.0 → **31.7** | 150/387 → **0/489** |

*\*Run 1 executed immediately after rebuilding modified Environment/Relight HLSL shaders while background `DerivationWorker` rebuilt the invalidated shader cache (see Section 4.2); Warm Run 2 reflects steady-state launches.*

### 2C. GPU, Hook CPU, Main-Thread CPU, RAM, VRAM & Process CPU by Scenario

| Scenario | GPU Frame ms (B → A) | Hook GPU Passes ms (B → A) | DrawHook CPU ms (B → A) | Env CPU ms (B → A) | Main `ourTotal`/`ourPeak` ms (B → A) | Private RAM MiB (B → A) | Ded VRAM MiB (B → A) | Hook VRAM MB (B → A) | CPU 1-Core % (B → A) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `(b0)` Main Menu Idle | — | 0.00 → **0.00** | — | — | — | 7,440 → **6,341** (-1,099) | 1,803 → **1,796** | — | — |
| `(b)` MVM Idle — Warm (Run 2) | 15.63 → **15.67** | 0.00 → **0.00** | 0.21 → **0.08** | 0.01 → **0.00** | 0.96/2.08 → **0.28/0.63** | 8,985 → **7,828** (-1,157) | 2,301 → **2,291** | 0 → **2** | 101% → **80%** |
| `(b)` Paused Demo Idle | 15.65 → — | 0.00 → **0.00** | 0.34 → — | 0.01 → — | — | 8,893 → **7,878** (-1,015) | 2,314 → **2,318** | — | 142% → — |
| `(c1)` Lighting / Relight | 15.60 → **15.66** | 4.67 → **3.64** | 6.01 → **2.47** | 0.12 → **0.10** | 1.00/1.81 → **0.31/0.69** | 10,106 → **9,219** | 3,467 → **3,517** | 1,140 → **1,131** | 239% → **113%** |
| `(c2)` Env / Fog / Sky / Rain | 34.15 → **15.66** | 7.19 → **4.04** | 2.97 → **0.36** | 11.19 → **0.13** | 1.01/2.22 → **0.30/0.84** | 10,398 → **8,608** | 3,672 → **2,783** | 1,311 → **411** | 217% → **299%** |
| `(c3)` Lens / DOF / Flare | 15.65 → **15.68** | 1.61 → **1.65** | 0.75 → **0.19** | 2.31 → **0.06** | 0.93/2.56 → **0.28/0.78** | 8,835 → **8,134** | 2,406 → **2,389** | 33 → **21** | 149% → **121%** |
| `(c4)` Camera / Campath / TL | 15.63 → **15.67** | 0.00 → **0.00** | 0.50 → **0.17** | 0.45 → **0.02** | 0.84/2.39 → **0.28/0.71** | 8,924 → **8,184** | 2,411 → **2,364** | 36 → **2** | 272% → **61%** |
| `(c5)` Cosmetics | 15.64 → **15.67** | 0.00 → **0.00** | 0.41 → **0.15** | 0.06 → **0.00** | 1.05/2.11 → **0.30/0.66** | 8,914 → **8,125** | 2,425 → **2,367** | 36 → **2** | 197% → **91%** |
| `(c6)` Ragdolls / Physics | 15.63 → **15.67** | 0.00 → **0.00** | 0.40 → **0.17** | 0.02 → **0.00** | 0.92/2.36 → **0.26/0.66** | 8,939 → **8,100** | 2,412 → **2,350** | 36 → **2** | 164% → **116%** |
| `(c7)` ImGui Studio Open | 15.63 → **15.64** | 0.01 → **0.01** | 0.38 → **0.16** | 0.05 → **0.02** | 1.30/4.69 → **0.59/0.91** | 8,997 → **8,132** | 2,433 → **2,368** | 42 → **7** | 113% → **104%** |
| `(d)` Heavily Utilized (All + UI) | 35.96 → **17.77** | 12.58 → **8.46** | 5.39 → **4.52** | 7.59 → **0.11** | 1.41/7.94 → **0.68/1.72** | 10,853 → **9,799** (-1,055) | 3,912 → **3,727** | 1,405 → **1,356** | 249% → **226%** |

### 2D. GPU Pass Breakdown (`mirv_filmmaker gpuprofile`, Key Passes Before vs After)

| Scenario / Pass | Before Mean (ms) | After Mean (ms) | Delta | Before p95 (ms) | After p95 (ms) |
|---|---:|---:|---:|---:|---:|
| **`(c1)` Timed Hook Passes Total** | **4.67** | **3.64** | **-1.03 ms (-22.1%)** | — | — |
| `  gi (probe pass, total)` | 2.405 | **1.963** | -0.442 ms (-18.4%) | 3.476 | 2.194 |
| `  shadows (map pass, total)` | 1.576 | **1.207** | -0.369 ms (-23.4%) | 2.609 | 1.369 |
| `    shadows: lamp face refresh` | 0.482 | **0.135** | -0.347 ms (-72.0%) | 1.424 | 0.141 |
| `    shadows: lamp refresh draws` | 0.224 | **0.008** | -0.216 ms (-96.4%) | 1.053 | 0.011 |
| `    shadows: sun cascades` | 0.513 | **0.405** | -0.108 ms (-21.1%) | 0.816 | 0.544 |
| `    shadows: 3D skybox sun` | 0.036 | **0.000** | -0.036 ms (-100.0%) | 0.040 | 0.000 |
| `  lights: rebase + clusters` | 0.326 | **0.131** | -0.195 ms (-59.8%) | 0.566 | 0.151 |
| `  gi: inject` / `gi: reflection capture` | 0.221 / 0.181 | **0.157 / 0.143** | -29.0% / -21.0% | 0.238 / 0.317 | 0.161 / 0.145 |
| **`(c2)` Timed Hook Passes Total** | **7.19** | **4.04** | **-3.15 ms (-43.8%)** | — | — |
| `  composite: fog volumes` | 3.447 | **1.859** | -1.588 ms (-46.1%) | 4.993 | 3.307 |
| `    fog volumes: composite` | 2.603 | **1.225** | -1.378 ms (-52.9%) | 3.857 | 2.471 |
| `  composite: atmosphere surfaces` | 1.943 | **1.635** | -0.308 ms (-15.9%) | 2.156 | 1.782 |
| `  composite: precipitation` (+ `weather prepass`) | 0.642 | **0.307** (+0.368) | -52.2% draw | 1.103 | 0.471 |
| `  composite: wind fluid` | 0.594 | **0.288** | -0.306 ms (-51.5%) | 0.926 | 0.422 |
| `  composite: final copy` | 0.168 | **0.006** | -0.162 ms (-96.4%) | 0.391 | 0.004 |
| `  composite: foot splashes` | 0.020 | **0.002** | -0.018 ms (-90.0%) | 0.082 | 0.009 |
| **`(c3)` `lens: depth of field, flare`** | **1.610** | **1.650** | +0.040 ms (+2.5%, Dual-Source Blend clean @ 540p 1× MSAA) | 2.001 | **1.797** |
| **`(d)` Heavy Timed Hook Passes Total** | **12.58** | **8.46** | **-4.12 ms (-32.8%)** | — | — |
| `  environment composite (total)` | 6.401 | **3.886** | -2.515 ms (-39.3%) | 9.188 | 4.383 |
| `    composite: fog volumes` | 2.929 | **1.673** | -1.256 ms (-42.9%) | 5.140 | 2.098 |
| `    composite: atmosphere surfaces` | 2.012 | **1.681** | -0.331 ms (-16.5%) | 2.191 | 1.788 |
| `  gi (probe pass, total)` | 2.276 | **1.970** | -0.306 ms (-13.4%) | 3.451 | 2.289 |
| `  lens: depth of field, flare` | 1.965 | **1.677** | -0.288 ms (-14.7%) | 2.702 | 1.825 |
| `  shadows (map pass, total)` | 1.578 | **0.781** | -0.797 ms (-50.5%) | 2.236 | 0.963 |
| `    shadows: sun cascades` | 0.526 | **0.024** | -0.502 ms (-95.4%) | 0.837 | 0.205 |
| `  lights: rebase + clusters` | 0.291 | **0.138** | -0.153 ms (-52.6%) | 0.575 | 0.168 |
| `  viewport scaler` | 0.053 | **0.007** | -0.046 ms (-86.8%) | 0.241 | 0.011 |

### 2E. CPU Stack Sampling (`SampleThreadStacks`) & Main-Thread Breakdown (`mvm_debug perf`)

| Scenario | Before Render-Thread Profile | After Render-Thread Profile | Key Main-Thread Scope Deltas (`avg/peak ms`) |
|---|---|---|---|
| `(b)` Idle (Warm) | `4.4%` leaf / `>7%` incl. `AfxHookSource2` (`New_Map` 5.9%, `SmokeAppearance` 1.3%, `PixelStateLayer` 1.2%) | **30% of 1 core**, `90.8%` idle wait, **`0.8% AfxHookSource2`** | `ourTotal 0.96 -> 0.28 ms` (`-70.8%`), `ourPeak 2.08 -> 0.63 ms`, `speedbar 0.20 -> 0.01 ms`, `demobar 0.24 -> 0.11 ms`, `hudpatch 0.30 -> 0.12 ms` |
| `(c1)` Relight | `239%` proc CPU, `drawHook 6.01 ms` | **38% of 1 core**, **`1.6% AfxHookSource2`**, `drawHook 2.47 ms` (`-58.9%`) | `ourTotal 1.00 -> 0.31 ms`, `ourPeak 1.81 -> 0.69 ms` |
| `(c2)` Env/Fog/Rain | **95% of 1 core: `45.2% PrepareFootprints`** (`StepGranular` 19.4%, `Stamp` 19.4%, `sinf` 2.5%) | **53% of 1 core**, **`2.6% AfxHookSource2`**, **`PrepareFootprints = 0.0%`** | `ourTotal 1.01 -> 0.30 ms`, `ourPeak 2.22 -> 0.84 ms` |
| `(c5)` Cosmetics | `197%` proc CPU | `91%` proc CPU | `cosmetics 0.08/0.55 -> 0.01/0.02 ms` (**8× avg, 27× peak**) |
| `(c7)` ImGui Studio | `113%` proc CPU | `104%` proc CPU | `ourPeak 4.69 -> 0.91 ms` (`-80.6%`), `hudpatch 0.68/1.69 -> 0.31/0.58 ms`, `customize 0.05/0.67 -> 0.01/0.04 ms` |
| `(d)` Heavy (All+UI) | **97% of 1 core: `~27% PrepareFootprints`**, `5.39 ms drawHook`, `6.88 ms envCpu` | **44% of 1 core** (`24.9% AfxHookSource2`: `FinalizeOwnedConstants 4.3%`, `BindOwnedInputs 2.0%`; **`PrepareFootprints = 0.0%`**) | `ourPeak 7.94 -> 1.72 ms` (`-78.3%`), `hudpatch 0.70/1.41 -> 0.37/0.66 ms` |

### 2F. Parameter Scrubbing, Input Latency, Demo Seeking, Export & Post-Disable VRAM

#### Parameter Scrubbing (20–30 Rapid Updates @ ~25 Hz)
| Scrub Target | Cmd RTT Avg / p95 ms (B → A) | Scrub FPS (B → A) | Scrub 1% Low FPS (B → A) | Scrub p99 ms (B → A) | >33 ms Frames (B → A) |
|---|---:|---:|---:|---:|---:|
| `(c1)` `mirv_relight intensity` (30×) | 11.98 / 17.34 → **7.00 / 7.08** | 55.65 → **63.87** | 34.51 → **59.55** | 28.98 → **16.79** | 0/86 → **0/90** |
| `(c2)` `environment climate fogDensity` (30×) | 14.94 / 39.28 → **6.96 / 7.12** | 24.23 → **63.91** | 18.56 → **60.39** | 53.88 → **16.56** | 41/41 → **0/90** |
| `(c3)` `lens dof.focus` (30×) | 6.90 / 7.24 → **7.00 / 7.02** | 63.90 → **63.87** | 40.37 → **48.11** | 24.77 → **20.79** | 0/90 → **0/90** |
| `(c7)` ImGui Open + Param Scrub (30×) | 7.11 / 11.78 → **6.85 / 6.82** | 62.89 → **64.02** | 22.98 → **60.50** | 43.51 → **16.53** | 1/89 → **0/90** |
| `(d)` Heavy `fogDensity` (20×) | 18.64 / 27.37 → **4.01 / 4.03** | 32.95 → **46.03** | 19.80 → **37.38** | 50.50 → **26.75** | 11/39 → **0/40** |

#### Input RTT, Demo Seeking & Short 2.0 s Export (48 Frames @ 24 fps, 540p NVENC MP4)
| Operation | Vanilla `(a)` Ref | Phase 1 Before | Wave 4 After | Delta (B → A) |
|---|---:|---:|---:|---:|
| Input `echo` RTT Avg / p95 (`b` Idle) | 3.41 / 13.42 ms | 11.91 / 12.77 ms | **11.89 / 13.03 ms** | Parity at 64 FPS cap |
| Camera Readback RTT Avg (`b` / `c7` / `d`) | 15.73 ms (`spec_next`) | 28.36 / 28.25 / 25.95 ms | **28.23 / 28.25 / 24.05 ms** | Parity / **-7.3%** on Heavy (`d`) |
| Seek: Short Forward (+1,000 ticks) | 1,671.5 ms | 518.9 ms | **405.9 ms** | **-113.0 ms (-21.8%)** |
| Seek: Short Backward (-1,000 ticks) | 2,174.9 ms | 1,283.3 ms | **908.1 ms** | **-375.2 ms (-29.2%)** |
| Seek: Long Backward (-128,500 ticks) | 585.5 ms | 424.7 ms | **295.6 ms** | **-129.1 ms (-30.4%)** |
| Seek: Long Forward (+128,500 ticks) | 2,886.6 ms | 1,349.4 ms | **1,018.1 ms** | **-331.3 ms (-24.6%)** |
| Export `(c8)` Idle (48/48f) | N/A | 5.33 s (9.00 fps; 9,190 MiB RAM) | **4.06 s (11.81 fps; 8,299 MiB RAM)** | **-1.27 s (-23.8% / +31.2% fps)** |
| Export `(d)` Heavy (48/48f) | N/A | 7.86 s (6.11 fps; 10,825 MiB RAM) | **6.16 s (7.79 fps; 9,985 MiB RAM)** | **-1.70 s (-21.6% / +27.5% fps)** |

#### Post-Disable VRAM Reclamation Checkpoints (Wave 4)
| Checkpoint | Active Peak VRAM | Post-Disable PDH Ded | Post-Disable DXGI VRAM | Post-Disable Priv RAM | Hook-Owned VRAM |
|---|---:|---:|---:|---:|---|
| After `c1` disable (immediate) | 3,517 MiB | **2,429.1 MiB** (-1,088) | **1,321.4 MiB** | 7,967 MiB (-1,252) | `1 MB in 19` |
| After `c1` disable (+300 idle frames) | 3,517 MiB | **2,427.4 MiB** | **1,191.6 MiB** (-130) | 8,097 MiB | `1 MB in 19` |
| After `c2` disable (Env/Fog/Sky/Rain) | 2,783 MiB | **2,365.7 MiB** (-417) | **1,088.7 MiB** | 8,038 MiB | **`0 MB in 12`** |
| After `c3` disable (Lens DOF + Flare) | 2,389 MiB | **2,363.3 MiB** | **1,135.4 MiB** | 8,114 MiB | **`0 MB in 14`** |
| After `c7` ImGui Studio close | 2,368 MiB | **2,365.8 MiB** | **1,162.5 MiB** | 8,162 MiB | **`5 MB in 20`** (`0 MB` UI backdrop) |

*Residual PDH delta over idle dropped to `+55–67 MiB` vs Phase 1's `+105–132 MiB`, and hook-owned VRAM dropped from `33–45 MB` down to `0–5 MB`.*

### 2G. Build, PE Delay-Load Imports & Staged Footprint

| Artifact / Metric | Phase 1 Baseline | Wave 4 Final | Delta |
|---|---:|---:|---:|
| Native CTest (`x64-source2-release`, Release) | 60/60 PASS (10.57 s) | **60/60 PASS (3.08 s)** | **3.4× faster** |
| `AfxHookSource2.dll` Direct Import DLLs | **36** | **30** | **-6 direct (-10 total incl. 4 OpenEXR transitives)** |
| `AfxHookSource2.dll` `/DELAYLOAD:` DLLs | **0** | **6 VERIFIED** | `OpenEXR-3_3`, `d3d12`, `gdiplus`, `Cabinet`, `COMDLG32`, `WINHTTP` |
| `AfxHookSource2.dll` Raw Size (`.text` / `.rsrc`) | 26.19 MB (11.98 / 7.75) | **26.70 MB (12.44 / 7.75)** | +0.51 MB (net after `/Gy /Gw /Zc:inline` + new shared pools/probes) |
| `environment-shaders/` (`build` & staged) | 1,225 `.cso` (**230.90 MB**) | **118 `.cso` (29.30 MB)** | **-1,107 orphans (-201.60 MB / -87.3%)** |
| 5 Go Helpers Total (`-ldflags "-s -w"`) | **65.43 MB** | **45.63 MB** | **-19.80 MB (-30.3%)** |
| Total `build/source2-release` Staged Tree | **1.17 GB (~1,198 MB)** | **990.79 MB** | **-207+ MB staged** (+ **-100.35 MB** on shipped installers omitting `ffprobe.exe`) |

---

## 3. Root Causes & Zero-Trade-Off Fixes Implemented (All 22 Batches)

All fixes below were executed in strictly disjoint batches across 4 waves with verifier sign-off
and zero visual/precision compromises:

1. **#1 Live Smoking Gun — `Environment::PrepareFootprints` & Rain Snow Shader (`B9`):**
   - Split `needMarks = CL_snow > 0 || CL_sand > 0` from lightweight `needSteps` (`wet || puddles || debug`) in [EnvironmentFootprints.cpp](../../AfxHookSource2/Filmmaker/Environment/EnvironmentFootprints.cpp), [EnvironmentFootprintMath.h](../../AfxHookSource2/Filmmaker/Environment/EnvironmentFootprintMath.h), and `EnvironmentRender.cpp`. Rain/fog/sky sessions no longer allocate the 42.67 MiB `2048×2048` mipmapped texture or 40 MiB CPU image, no longer run `Stamp`/`StepGranular`/`GenerateMips`, and gate the dead snow/16-Gather `SnowMelted` shader block on `GroundDeposit() > 0` (preserving prop-foot `kFootRing` rain shelter).
   - For active Snow/Sand: added `kTileNeedsSlump` tile sleep/wake state, zero-decay sweep skip, stationary-foot skip, single-pass swept capsule `Sweep`, 257-entry bit-exact `sin²` LUT, integer `FootRough`/`FootGrainNoise`, flat `EntitySlot` vectors, and single-mip texture (`-10.67 MiB` VRAM) paired with a 16 KiB `128×128 R8` occupancy mask.
2. **DX11 Core Detours, Resize Split, `PostPassShared` RT Pool & VRAM Leaks (`B1`):**
   - Wired and extended [PostPassShared.h](../../AfxHookSource2/Filmmaker/Render/PostPassShared.h) into [AfxHookSource2/CMakeLists.txt](../../AfxHookSource2/CMakeLists.txt) and `BeforeUi` passes (eliminating up to 7 duplicate full-res depth copies, 9 color copies, and redundant deferred-context round-trips, with 120-frame idle eviction).
   - Split `New_CreateRenderTargetView` in [RenderSystemDX11Hooks.cpp](../../AfxHookSource2/RenderSystemDX11Hooks.cpp) into `deviceChanged` vs `backbufferChangedOnly` (eliminating 14-subsystem teardown/rebuilds on every window resize); gated `Map`/`Copy`/`UpdateSubresource` and 6 `New_Draw*` detours on `g_bInOwnDraw` + relaxed atomic masks; removed `MvmDebugLog_Active()` from `OptionalNativeMaterialScopes`; fixed the `MaybeCaptureSmokeDepth` `OMGetRenderTargets` COM leak bug and `CAfxCapture::AquireIntermediate` shrink bug; freed `AfxViewportScaler` ScrubCache on close/unload/`EndDevice`; made `RenderTargetProbe` lock-free on hot paths and fixed `RenderCommands` thread-ID race.
3. **Core Engine Hooks, Event-Driven Entity Registry, Centralized `GameEvents` & Lifecycle (`B2`):**
   - Added event-driven typed entity buckets (`AfxEntityRegistry_*`) and per-frame spectated-pawn memoization in [ClientEntitySystem.h](../../AfxHookSource2/ClientEntitySystem.h); centralized dispatch-scoped KV3->JSON caching (`AfxGameEvent_GetParsedJson`) in [GameEvents.h](../../AfxHookSource2/GameEvents.h).
   - Eliminated process-wide Windows loader locks in `New_GetProcAddress_Inline`, moved `g_pThreadPool` (up to 31 threads) out of `DllMain`, moved `FrameStageNotify` cursor syscalls to `FRAME_RENDER_PASS`, deduplicated `RunMainThreadPostFrame`, split `Filmmaker::DoInit()` so config loaders never run on the render thread, added sustained `OnWorldUnloaded()` cleanup, and wired bounded `Filmmaker::Shutdown()` (`1.0–2.0 ms` DLL time).
4. **`SceneSystem` Fast-Path, `BeforeUi` Batching & `WorldTransient` (`B3`):**
   - Replaced MSVC spinlocked `atomic_load<shared_ptr>` in [WorldTransient.h](../../AfxHookSource2/Filmmaker/World/WorldTransient.h) with an empty-fast-path seqlock flat table; added relaxed atomic `g_SceneDrawActiveMask` fast-exit in [SceneSystem.cpp](../../AfxHookSource2/SceneSystem.cpp) (eliminating per-batch heap `std::string` and 6 KB `greenSaved[256] = {}` memsets when idle); split `BeforeUi` `Xhair=Hide` from `new_DrawSceneData` so exports stop flushing primitives on every draw; fixed `skipChroma`, `org_SoftwareCommandList_Commit` Detour race, `ResolveMaterial` refcount leak, `cachedMaterials` race, `MirvColors`, and `ViewModel`.
5. **Telemetry, Async Durable Writer, `ConsoleCapture`, Community & Platform (`B4a`):**
   - Added [AsyncDurableWriter.h](../../AfxHookSource2/Filmmaker/Platform/AsyncDurableWriter.h) (moving `FlushFileBuffers` + `MOVEFILE_WRITE_THROUGH` off CS2's main/render threads while keeping 100% power-fail durability) and `FilmmakerSettings_UiRevision()` ([FilmmakerSettingsStore.h](../../AfxHookSource2/Filmmaker/Config/FilmmakerSettingsStore.h)).
   - Added zero-idle-cost `PanoramaPerfProbe` scopes (`main.late`, `main.post`, `ourP95`, param/seek latency rings) and `health` RAM/VRAM/1%-low output; eliminated `CrashReport` 240-frame dir scans and 1200-frame main-thread `TH32CS_SNAPMODULE`; optimized `ConsoleCapture`, `CConsolePrinter` lock ordering, `CommunityHud` in-demo gating, `SnappyDecode`, `PngWrite`, and `JsonBuilder`.
6. **HLAE Commands, `MirvFix` & Rust/BoaJS FFI (`B4b`, `B4c`):**
   - Added idle early-outs and cached `Cvar_s*` in `MirvCommands` glow hooks, lock-free passthrough `Plat_FloatTime()` in `MirvFix`, `unordered_map` dispatch in `FilmmakerCommand`, `GetTickCount64()` throttling in `WrpConsole`, and CV-based `NetconServer`/`DeadlockNetcon`.
   - Fixed Rust/BoaJS `BoxedContext` `Drop` leak, `campath::Iterator` `ptr_end` leak, `finalization_registry_jobs` clearing, `ConsoleRs` raw `CString` UAF, `CVarRs` 16-bit `UInt32` truncation, GC `Trace` holes, `.unwrap()` FFI abort hazards, `MirvEntityRef` `Class` prototypes, and C++ empty-job-queue short-circuiting ([lib.rs](../../Lib/afx_hook_source2/src/lib.rs)).
7. **MapData, World, Relight, Lighting Core & Environment/Atmosphere (`B5`, `B6`, `B7`, `B8`, `B9`):**
   - **MapData (`B5`):** Single-pass SHA-256 + parallel 4 MiB XPRESS-Huffman decode (`-70–85%` warm load), runtime interning of 225–240 MiB duplicate cutout alpha masks (zero `kExtractorVersion` change), `ReadMapNav()` direct manifest VPK slice read, compact `Kv3`/flat-arena `Vpk`, selective mip-0 BC `AverageColor`, and fixed multi-thread `MapEntities::TokenTable()` race.
   - **World/Decals/Warp/ContactShadows (`B6`):** Gated `SmokeAppearance::NoteMap/Copy/Update` and `WorldModulation` inverted `&&` traps; fixed `CustomShadowAtlas`, `WorldWarp`, `WorldDecals`, `AutoExposure`, `SkyGpuRotation`, and `ContactShadowPass` VRAM/COM leaks, double `cos`/`sin`, N× decal full-res copies, pre-OBB `SurfaceNormal`, and sync video seeks; replaced `NightMode` per-frame `ExecuteClientCmd` with direct `ICvar` write; removed disabled periodic entity scans.
   - **Relight (`B7`):** Fixed uncalled `Relight::EndLightmap()` leak (up to 356 MiB VRAM + 100 MiB RAM), `RelightNativeCluster` device pin, and disable-path `EndProbes()`; optimized `InjectSurface` (`ndotl <= 0` early-out + front/back fusion), `WorldQuery` (preserving NVIDIA `.xyzx`!), `BinGiLights` cone hull, `InjectCS` occupied-voxel compaction, `RelightProbeGi` slider decoupling (stopping 48-frame GI rebuild storms on display sliders), `LiteGrid` 26.5M trig LUT, and `StainedGlass` cookie caching.
   - **Lighting Core & DXR (`B8`):** Fixed gunfire/molotov 2×/frame 8-buffer + 16 MiB fallback thrash with grow-only capacity; fixed 6 paused-frame shadow/pyramid/view-gate/AO/SunVis cache-busters; per-slot static lamp invalidation; shared `D3DReflect`, lazy MSAA/PS variants, on-demand particle CBs; event-driven `VfxLighting`; DXR multi-frame ring buffer, `HEAP_TYPE_DEFAULT` deduplicated cutouts, and `groupshared` bilateral filter.
   - **Atmosphere/Wind/Fog/`AltEnvironment` (`B9`):** Non-blocking `EnvironmentScene` autosave via `AsyncDurableWriter`, in-memory `ValidateScene`, CPU-precomputed `fogAmbient`/`cloudSkyLight`, frustum-culled `WeatherPrepassCS`/`SplashPrepassCS`, Look-only `GradePS`, MSAA `BlitPixelPS`/`BlitEdgePS`, amortized live `WindFluid` prewarm (exact 40 steps on export), O(W·H) `WindObstacles`, demand-allocated MSAA RTs, and `AltEnvironment` `-51.8 MiB` `view.layers` / demo-close cleanup / non-blocking futures.
8. **Post-FX (`B10`) & Recording/Export (`B11`):**
   - **Post-FX (`B10`):** Replaced per-pixel/per-MSAA-sample 256-tap `BrightArea()` in `LensFx` with 1×1 `BrightAreaPS` + exact D3D11 Dual-Source Blending (`CompositeDualPS`), selective DOF/Flare RT split & aliasing, and weapon-tile mask skipping; fixed `EffectNodes` `HistorySlot` VRAM leak, 1×1 `LensFlareVisPS`, CPU `aux0..3`, immutable `CompiledPlan`, and joinable compiler thread; non-blocking `EventFx` precache & rewind-safe dedup; `Heatmap` `uint16_t` `BuildGridHalf()` & persistent worker.
   - **Export (`B11`):** Weak `RenderHdrCapture` RT sentinel + 3–4 slot async EXR staging ring & background writer; eliminated `ImageTransformer` 100% CPU busy-spin & scalar `RgbaToBgr`; non-blocking `CAfxCapture::ShutDown` finalizer; 16–32 MiB FFmpeg pipe; tiled `SmoothNormal` (6–12× faster, bit-identical) & compositor MSAA resolve/SRV caching; async `RenderBlender` discovery & background `scene.jsonl` writing; `RenderPlayerMatte` idle gating.
9. **Playback, Camera/Timeline, Physics/Actors & Cosmetics (`B12`, `B13`, `B14`, `B15`):**
   - **Demo/Playback (`B12`):** Debounced seek blips in `DemoScan`/`ModelDemo`, fixed `PlayingDemoPath` `IsDemoPaused()` & 1 s disk churn, coalesced arrow skips, cached 64 KB `.dem` scrub headers, debounced `DemoProjectStore` `index.json`, fixed `DemoLibrary` `game\` crawl & O(N²) `BuildJson`, fixed `DemoCsgoPort` leaks/cancel/streaming Go output, and fixed `DemoEndHold`/`DemoTimescale` resets.
   - **Camera/Timeline (`B13`):** Fixed +104 B D3D11 mapped VB overrun in `CampathDrawer`, batched line draws & O(1) `tx==1/3` Bezier identity; eliminated 2k–6k allocs/frame in `SceneKeys::Baselines()`; fixed `slew3` static race & `delete[]` UB; debounced `CameraPath`/`CamPathShake` saves; gated `FollowCamera` O(N) bomb scan & idle `CameraShake`/`ViewFx`.
   - **Physics/Actors (`B14`):** Read-only `MapViewOfFile` memory-mapping for `actor_animations.mvmanim` (96.9 MB) & `ragdoll_animations.mvmanim` (16.4 MB); lock-free `g_activeTargetCount` fast-path in `New_CalcWorldSpaceBones`; lazy/async `Props` pattern scan & VPK load; eliminated 15× `SampleClip` thrash in `DeathAnimations`, 500× `QuatSlerp` `groundLift` in `SceneEditor`, 105× loader-lock `GetModuleHandleExA` in `RagdollBodies`, and duplicate `ActorAnim::RunLateFrame`.
   - **Cosmetics (`B15`):** Single-pass POD `CustomizeTarget` (preserving dead-player `lastSeen`), O(1) viewer-only `BowieOgViewmodel_RunLateFrame`, `AfxEntityRegistry_HudModels()` viewmodel lookup, `expectedPreArm` late-frame mesh fix (`COS-04`), and disabled early-outs in `DeathMsg` & `ReplaceName`.
10. **Input/Window (`B16`), Native ImGui (`B17`), Panorama (`B18`), Electron Launcher (`B19`) & Build/Packaging (`B20`):**
    - **Input/Window (`B16`):** Eliminated 2k–16k/s PEB loader locks in [UiInputGate.cpp](../../AfxHookSource2/UiInputGate.cpp), cached 6 OEM cursors, fixed `MirvInput.cpp:810`, precomputed `WindowSizeOverlay`/`WindowSnapMath` & cached GDI objects, switched resize cooldowns to `GetTickCount64()`, and revision-gated `Keybinds`.
    - **Native ImGui (`B17`):** Skipped closed-UI model fills & `ImGui::NewFrame/Render/Snapshot`, fixed `UiRenderDx11` `ReleaseBackdrop()` & `ModelStage` resize VRAM leaks, removed 11-section inactive round-robin, halved `PsBlur` taps & eliminated Studio double backdrop overdraw, deferred CJK/font atlas load & freed CPU RGBA copies (`ClearTexData()`, econ thumbs), added `ImGuiListClipper`/Y-culling, and coalesced slider commands (preserving `UiMockupNative` engine-free boundary and Guardrail #1 swapchain RTV safety).
    - **Panorama (`B18`):** Lazy-built `EasterEggOverlayHud`, tore down `OnboardingHud` on `off`, gated in-demo main-menu pumps & 85+ Hz `$.Schedule` timers, replaced Osu 500 Hz idle wakeups with unbounded CV wait & close unload, moved `WorkshopOrganizer` scan off-thread, and gated `Preview*` detours.
    - **Electron Launcher (`B19`):** Replaced 1 Hz renderer IPC polling with event push, replaced 5 s `tasklist.exe`/`powershell.exe` spawns with PID tracking, unmounted `linemap.webm` & `<audio>` when quiet/hidden, and gated/async'd `detectDlss()` & ReShade scans.
    - **Build/Packaging (`B20`):** Added `/Gy /Gw /Zc:inline`, verified 6 `/DELAYLOAD:` imports (+ `DelayLoadHook.cpp`), pruned 1,107 orphan `.cso` shaders (`-201.60 MB`), stripped 5 Go helpers (`-19.80 MB`) & fixed `build-source2.bat` `BlenderSmokeDemo.exe` wipe bug, disabled `OPENEXR_TEST_LIBRARIES`, and removed unused `ffprobe.exe` (`-100.35 MB`) from `stage-bundled-ffmpeg.ps1`.

---

## 4. Verification Matrix & Observed Caveats

Build, automated test, live CS2 benchmark, and visual parity results are reported separately per
[CLAUDE.md](../../CLAUDE.md):

### 4.1 Verification Summary

| Verification Gate | Result | Scope & Evidence |
|---|---|---|
| **Release Build & Install** | **PASS (0 errors, 0 `LNK4199`)** | `cmake --preset x64-source2-release`, `cmake --build --parallel`, both `x64-runtime` & `x64-source2` installs, `EnvironmentShaderBundle` (118/118 `.cso`s), 5 stripped Go helpers staged |
| **Native CTest Suite** | **60 / 60 PASS** | `3.08 s` total (3.4× faster than `10.57 s` baseline) |
| **JS Static Tests (`Automation/tests/*.mjs`)** | **18 / 18 PASS** | Up from 17/18 baseline; includes `documentation-integrity-tests.mjs`, `repo-policy-tests.mjs`, `localization-tests.mjs`, all 10 `launcher-*.mjs`, `source-ui-mockup-tests.mjs`, `ui-inspector-tabs-tests.mjs` |
| **Python Unit Tests (`Python/tests/*.py`)** | **9 / 9 PASS** | All 9 suites clean |
| **Go Unit Tests (`FilmmakerDemo*Go`)** | **4 / 4 PASS** | `go test ./...` clean across all 4 modules |
| **Launcher TypeScript (`check:renderer`)** | **PASS** | 0 TS errors (`0.60 s`) |
| **`MapDataTool` Parity (`compare-map-data.py`)** | **PASS (bit-exact)** | `de_mirage` extracted in `1.55 s` (`0.0000%` area/bucket/coverage/bounds/albedo/alpha diff); `de_inferno` extracted in `7.16 s` (`8.39M` render tris; skybox & cutout alpha/albedo/coverage `0.0000%` diff) |
| **`ValidateNativeVariants --cache` (RTX 5070)** | **PASS (0 crashes)** | 0 VS/PS/CS/GS hardware compile crashes (Guardrail #6 verified) |
| **Live CS2 Matrix (960×540, `fps_max 24`)** | **PASS (0 crashes / 0 hangs)** | Full `(b0, b, c1..c8, d)` matrix, 5 live parameter scrubs, 4-direction seeks, 2 s idle & heavy NVENC exports, post-disable VRAM checkpoints, `DX-05` resize (`16.01 ms` mean, `0` viewport breaks), clean `quit` (`1.0–2.0 ms` DLL / `1.94 s` OS), 0 new crash dumps, all 4 user configs restored byte-for-byte |
| **Live Visual Sanity Captures** | **6 / 6 PASS** | Direct inspection of 6 `PrintWindow` 960×540 captures (`c1` Relight, `c3` Dual-Source Blend Lens DOF+Flare, `c5` 3P Cosmetics `COS-04`, `c7` Studio ImGui, `c7` Config Blur, `d` Heavy Combined) — zero artifacts, corruption, or banding |

### 4.2 Observed Caveats & Non-Blocking Notes
1. **One-Time Post-Upgrade Cold Shader-Cache Rebuild Stall:** On the very first launch after
   rebuilding modified Environment/Relight HLSL shaders (Run 1), `environment on` froze CS2's render
   thread inside `PumpDevicePreparation() -> BeginDevice()` for **87.98 s** while DX11 cold-compiled
   92 Environment shaders synchronously in one frame, and `DerivationWorker` ran at `991%` CPU
   rebuilding 2,250 derived material shaders. On Run 2 (warm driver cache), launch-to-ready fell to
   **8.97 s**, idle CPU fell to **79.7%**, and `environment on` max render-phase age was **454 ms**.
   *Future polish:* time-slice `CreatePixelShader`/`CreateComputeShader` creation in `BeginDevice()`
   across frames (`<= 8 ms/frame` budget) so even cold post-upgrade launches stay interactive.
2. **Demand-Loaded MapData CLI Timing:** Because `MD-01` now loads warm MapData on demand, the first
   `environment on` loads `de_mirage` authored lights asynchronously in **516 ms** warm (`3.6 s`
   cold). Sending `mirv_relight on` in the exact same console batch before lights finish prints
   `Load this map's authored lights first` until lights settle (queuing the enable request on MapData
   completion is a clean follow-up).
3. **Wave 1 `health` Param/Seek Latency Ring Scope:** `PanoramaPerf_Param*Stats()` and
   `PanoramaPerf_SeekStats()` record ImGui UI actions (`NativeUiHost::RunActions()`) and timeline
   scrub UI (`DemoScrub::ScrubHost_Seek()`), not raw netcon console commands (`mirv_relight` /
   `demo_gototick`). `main.total`, `ourP95`, `frameP95`, DXGI VRAM, and scrub cache counters report
   continuously in `health` and `mvm_debug perf`.
4. **Clean `quit` Process Exit Time:** Source MVM's own `[shutdown]` path completes in **1.0–2.0 ms**
   (`64 ms` from `Host activate: Quitting`); the remaining `~1.88 s` of the `1,938.8 ms` total OS
   process exit is CS2's own `Source2Shutdown` / DX11 / Steam teardown.
5. **Demo Protocol Baseline Log:** Older CS2 demos replayed on newer CS2 builds can log a harmless
   `scrub keyframes failed: exit 1 (table instancebaseline)` message on load without affecting live
   playback or export.

---

## 5. Remaining Hotspots & Segregated `[TRADE-OFF]` Approval Queue

### 5.1 Remaining Top Hotspots in Heavy Combined Utilization (`d`)
- **GPU Passes (8.46 ms total @ 540p):** `gi (probe pass)` `1.97 ms`, `composite: fog volumes`
  `1.67 ms`, `composite: atmosphere surfaces` `1.68 ms`, `lens: depth of field, flare` `1.68 ms`,
  `shadows (map pass)` `0.78 ms`.
- **Render-Thread CPU (44% of 1 core):** `FinalizeOwnedConstants` `4.3%`, `BindOwnedInputs` `2.0%`,
  `ShadowFrustum::Intersects` `1.5%`, `NativeMaterialLiveScope` `1.3%`.

### 5.2 Complete Deduplicated `[TRADE-OFF]` Decision Menu (`TO-01`..`TO-27`)

**None of the 27 items below were implemented.** Each requires explicit owner sign-off (or an opt-in
toggle/preset) because it changes first-use warm-up timing, cache format, behavioral defaults, or
visual/export quality.

#### Group A — Lazy Startup & First-Use Warm-Up *(Zero Steady-State Visual Loss; Highest Idle Impact)*

| ID | Subsystem & Location | Proposed Change | Estimated Gain | UX / Behavioral Trade-Off |
|---|---|---|---|---|
| **TO-01** | `EnvironmentNativeMaterialDerive.cpp`, `SmokeAppearance.cpp` | Defer spawning `DerivationWorker` (~1,882–2,250 derived PS) & Smoke/AnimatedCaster compiles until Environment/Relight/Smoke is first enabled | **Eliminates 23–30+ s boot CPU (4 cores) & 200–600+ MiB idle RAM/VRAM** | Brief progressive pop-in on first enable in a session (on-screen prioritized first; steady-state look **100% identical**). |
| **TO-02** | `RenderSystemDX11Hooks.cpp` + 11 pass `BeginDevice`s | Lazy-init Post-FX & Environment shaders / deferred contexts on first enable instead of startup | Eliminates 11–18 boot compile threads, 6–7 unused deferred contexts & ~150+ MiB blobs | First enable shows existing `"Preparing shaders..."` asynchronously (~0.5–2 s, zero frame freeze). |
| **TO-03** | `EnvironmentScene.cpp`, `EnvironmentOcclusion.cpp` | Defer **first-time uncached VPK map extraction** (8–20 s) until a MapData consumer opens/enables | Zero extraction CPU/RAM when viewing demos without MapData features | First visit to an uncached map shows `"Preparing map data..."` upon enabling a feature rather than at demo load. |
| **TO-04** | `main.cpp`, `AfxHookSource2Rs.cpp` | Lazy-initialize Rust BoaJS runtime on first `mirv_script_exec` / `mirv_script_load` | 0 startup BoaJS VM/GC RAM & 0 idle FFI boundary crossings | One-time ~5–20 ms init delay on the first `mirv_script_*` command. |
| **TO-05** | `UiModelFill.cpp`, `Filmmaker.cpp`, `CosmeticKnifeSwap.cpp` | Scope `WarmSwapModels_*` to selected slot/team/visible page instead of blocking-precaching all 82 agents + 22 knives (104 `.vmdl`s) on Customize open | **~200–600+ MiB RAM/VRAM** & eliminates 104 blocking stalls | Trade-off against [CLAUDE.md](../../CLAUDE.md) precache rule: first click on an uncached agent/knife may hitch once (skin-only edits save 100%). |
| **TO-06** | `DemoLibrary.cpp`, `DemoScan.cpp`, `Filmmaker.cpp` | Pause/defer `DemoLibrary` Phase 2 `FilmmakerDemoInfo.exe` full parses while in-demo/recording (and optionally defer background `DemoScan`/`DemoKeyframes`) | Eliminates **750 MiB–3 GiB RAM** spike & 3-core contention during playback | Uncached demos populate full player/round rows when Demos browser opens or demo ends (Phase 1 metadata stays instant). |
| **TO-07** | `AltEnvironment.cpp` | Gate `AltEnvironment` preload on MAP card open instead of `config.look` | Eliminates multi-second VPK/Go/PNG burst when opening `CONFIG -> LOOK` | Adds 1–2 s load wait when first clicking the MAP card. |
| **TO-08** | `Takes.cpp` | Lazy `ActorAnim::Preload()` on Bots/Takes open, default `takes.alyxwalk = false`, and/or defer `tv_enable 1` until Takes Demo requested | Saves private-match preload & per-frame leg work + avoids GOTV slot | Changes private-match default Alyx legs / requires map reload before `takes demo`. |
| **TO-09** | `ScrubFrameCache`, Post-FX RTs, `UiEconImages.cpp`, `OsuLibrary.cpp` | Idle-timeout VRAM eviction (120–300 inactive frames on toggle-OFF) + Customize econ thumb eviction (`kKeep` 400->128 + close VPK) + Osu `g_sets` close eviction | Reclaims additional VRAM/RAM while editing with features toggled off | Re-enabling after >5 s off pays 1-frame RT realloc / 100–300 ms async reload. |
| **TO-10** | `WorldWarpRender.cpp` | Skip saving CS2 world VS DXBC bytecode (`TrackedVs::bytecode`) when `WorldWarp == Off` | Saves **20–100 MiB RAM** when WorldWarp unused | Enabling WorldWarp mid-map uses the 2D depth-mesh fallback until next map reload. |

#### Group B — Cache Format, Persistence, Command Dispatch & Diagnostics

| ID | Subsystem & Location | Proposed Change | Estimated Gain | UX / Behavioral Trade-Off |
|---|---|---|---|---|
| **TO-11** | `MapExtract.h`, `MapCasters.cpp`, `EnvironmentCasterMath.h`, `compare-map-data.py`, `map-data-extraction.md` | Upgrade MapData cache (`kExtractorVersion` `6 -> 7`): `MVMCAST8` on-disk interned alpha table + optional `MVMOCC02` embedded `.nav` | **-46.4% Inferno cache size (484.6 -> 259.6 MiB)**, ~50% less disk/SHA-256/decode time & zero VPK open for `.nav` | One-time per-map cache rebuild (`MVMCAST7` deleted per "replace, do not migrate"); **zero visual loss**, all 170 `compare-map-data.py` tolerances untouched. |
| **TO-12** | `CrashReport.cpp`, `MvmDebugLog.cpp` | Buffer `session.log` (16–64 KB, 250 ms flush + immediate flush on crash/exit); optionally batch `MvmDebugLog` `fflush` | Eliminates per-console-line kernel `WriteFile` stalls (1–10+ ms spikes) | Hard `TerminateProcess`/power loss could drop <=250 ms of `session.log` tail; batching `MvmDebugLog` requires updating [CLAUDE.md](../../CLAUDE.md). |
| **TO-13** | `NativeUiHost.cpp`, `Ui/Sections/` | Direct in-process DLL command dispatch in `NativeUiHost::RunActions()` + `CommitSlider` (on release) for **non-visual** sliders | Cuts slider/gizmo latency by 1–2 frames | Must preserve mixed engine/DLL command order; non-visual numeric sliders apply on mouse-up. |
| **TO-14** | `RenderSystemDX11Hooks.cpp`, `SystemUsage.cpp`, `HcTrackerFeed.cpp`, `SchemaSystem.cpp`, `PreviewAnimClock.cpp`, `Localization/lang/*.json` | Opt-in/256f `HookCost` QPC & 15–30 s `SystemUsage` PDH; pause `HcTrackerFeed` WinHTTP in-demo; gate `dumpEconSchemaToFile()` on `!g_cosmeticsOffsetsOk`; drop dead `PreviewAnimClock` / gate `PreviewRenderProbe` detours; zlib-compress & prune ~1,580 dead legacy i18n strings | Cuts QPC/PDH stalls, offline TLS polls, boot TEMP write, 2 detours & **-5.1 to -6.2 MB** DLL `.rsrc` | Coarser cold-crash GPU%/draw-hook history unless enabled; badge refreshes on menu open; legacy i18n tests updated. |

#### Group C — Behavioral / Engine Verification Confirmations

| ID | Subsystem & Location | Proposed Change | Estimated Gain | Verification / Behavioral Trade-Off |
|---|---|---|---|---|
| **TO-15** | `EnvironmentShadowMaps.h` | Re-enable `ShadowLitBounds = true` & `ShadowMovingActors = true` (previously reverted) | **0.3–1.0 ms/f GPU** on lamp-heavy maps | Must verify edge case that triggered prior revert; in-place animating actors refresh on 2–5 f rotation. |
| **TO-16** | `EnvironmentNativeRain.cpp` | Remove unconditional `!g_frostCvar` when `!active && !g_frostTouched` | Zero startup scan/detour when Environment is OFF | Confirm whether suppressing native CS2 outdoor frost while Environment is OFF was accidental. |
| **TO-17** | `WindowResize.cpp`, `UnfocusedRate.cpp` | Drop intermediate `+2px` `Sdl3_SyncWindow` in `ReassertThroughSdl` *(keep `UnfocusedRate` untouched)* | Halves drag-release 255 MB swapchain rebuilds (`2× -> 1×`) | Requires live CS2 black-patch check after resize drag. |
| **TO-18** | `GameEvents.cpp` | Dispatcher-level `FireEvent` vs `FireEventClientSide` deduplication | Halves all GameEvent dispatch overhead | Requires live `mvm_test` + demo check to confirm no single-side-only event is dropped. |

#### Group D — Recording & Export Speed / Format Options

| ID | Subsystem & Location | Proposed Change | Estimated Gain | Quality / Compatibility Trade-Off |
|---|---|---|---|---|
| **TO-19** | `RenderSessionDriver.cpp` | Default `waitOnPresent = false` (`r_wait_on_present`) for non-Blender takes with bounded `g_RenderCommands` queue back-pressure (`<= 2` queued frames) | **+10–27% faster renders** (aligns with [filmmaker_render_fps.md](../features/filmmaker_render_fps.md)) | Requires live frame-count verification under slow Presents; keeps lockstep for Blender takes. |
| **TO-20** | `RenderEncoding.cpp`, `RenderOutput.cpp`, `ExrWriter.cpp`, `RenderSystemDX11Hooks.cpp` | Optional MP4 `+faststart`, lossless PNG `-compression_level 1..2`, GIF windowed palette/cap, lossless EXR `ZIPS`/`PIZ` & optional companion LDR TGA, bilinear GPU NV12, `CAfxCapture` staging ring `3 -> 5–6` | **-50–90%** MP4 close time, **3–5×** faster PNG, prevents multi-GB GIF OOM, **2–3×** smaller EXR, fewer stalls | Browser progressive MP4 start waits for EOF; +10–25% PNG size; slight GIF cut palette variance; +16–24 MB temp RAM. |

#### Group E — Electron Launcher Background Footprint

| ID | Subsystem & Location | Proposed Change | Estimated Gain | UX Trade-Off |
|---|---|---|---|---|
| **TO-21** | `SourceMovieMakerLauncher/electron/main.cjs` | Opt-in / post-startup-watch "Minimize to tray (suspend UI)" or "Close launcher after CS2 starts" | Drops launcher from **200–400 MB RAM / 40–120 MB VRAM** to **35–55 MB / 0 VRAM** (tray) or **0 / 0** (close) | Changes taskbar/window visibility while CS2 runs. |
| **TO-22** | `SourceMovieMakerLauncher/electron/main.cjs` | Call `app.disableHardwareAcceleration()` | Eliminates **40–120 MB VRAM + Chromium GPU process (~50–150 MB RAM)** + D3D11 contention | Software rendering uses briefly higher CPU during pre-launch 4 s intro MP4 / focused `linemap.webm`. |

#### Group F — Visual / Shader / Physics / UI Quality Trade-Offs *(Strictly Opt-In or Approved)*

| ID | Subsystem & Location | Proposed Change | Estimated Gain | Visual / Precision Trade-Off |
|---|---|---|---|---|
| **TO-23** | `Filmmaker/Relight/*`, `EnvironmentLampShadows.cpp` | `WorldQuery` `27 -> 8` probes (+2–5 ms GPU); `staticVoxels` nav+margin clamp (-50–350 MiB VRAM); drag-only GI/Lite/sun cascade throttle (+2–6 ms drag); `64²`/throttled reflections, `cubeShadows=1` post-fix, `giscale 0.5`; skip raster sun under DXR (needs rework) | Major active Relight GPU & VRAM reductions | Subtle cage-boundary brightness shift; no out-of-bounds free-cam voxels; slower indirect convergence during active drag only; reflection/edge softness. |
| **TO-24** | `Environment*`, `WorldWarpRender.cpp`, `SmokeAppearance.cpp`, `WorldDecals.cpp` | Sky-View LUT, separable `VolumeBlurPS`, WindFluid Jacobi/grid tuning, throttled `ReflectionProbes`, half-res `WeatherVeil`, BC7 sand maps; `WorldWarp` `kCubeSize = 1024` (up to 8× less VRAM); `SmokeAppearance` `RGBA16F`/`WarpSide = 32` (-33–62 MiB); adaptive text decals | Multi-ms active GPU + hundreds of MiB VRAM | Minor atmospheric/rim/wall-hug/veil softness or negligible BC7 loss. |
| **TO-25** | `LensFx*`, `EffectNodesRender.cpp`, `RoundHeatmapRender.cpp`, `ScrubFrameCacheMath.h` | `LensFx` 512-bin Flare Halo LUT (~750× fewer taps), mip-stepped/1/4-res Flare spikes (4–8×), 1/2-res DOF gather (3.5–4×) or presets `192 -> 96` taps; `EffectNodes` separable/Kawase `BlurAt` (3–10×, reduces ring banding) & 1/2-res Thermal; `Heatmap` `ddx/ddy` normal; adaptive `ScrubFrameCache` cap on 4–8 GB GPUs | Massive active Post-FX GPU speedups & low-VRAM headroom | Slight bokeh/spike/halo softness; Gaussian vs disc blur shape; 2×2 edge quad on non-recorded heatmap; shorter backward scrub cache on 4–8 GB GPUs. |
| **TO-26** | `UiRenderDx11.cpp`, `CampathDrawer.h`, `Props.cpp`, `DeathAnimationsMath.h`, `ActorAnimationsMath.h` | Dual Kawase / 30 Hz ImGui backdrop blur (5–10× GPU); adaptive campath subdivision `< 1024`; 16–33 ms prop drag throttle; smaller `EnvironmentFit` probe budget; `nlerp` vs `QuatSlerp` | Faster UI glass, huge-path drags & death/bone math | Subtle blur kernel/lag; coarser drag wireframe; 16–33 ms prop cursor lag; slightly worse tight-wall clip fit; `< 0.1°` bone velocity delta. |

#### Group G — Build, Compiler & Packaging Trade-Offs

| ID | Subsystem & Location | Proposed Change | Estimated Gain | Compatibility Trade-Off |
|---|---|---|---|---|
| **TO-27** | `CMakeLists.txt`, `Cargo.toml`, `Shared/OpenExrOutput.cpp`, `build-bundle.ps1` | `/arch:AVX2` on Release C++ targets; Rust `opt-level = 3` (not recommended unless scripts prioritized); replace 5-DLL OpenEXR with minimal native float-Z EXR writer (-2.33 MB & -100 MB `_deps`); optional download for `osu/` (54.5 MB) / `actor_animations.mvmanim` (92.4 MB); drop Win7 UCRT forwarders (-2.37 MB) | Faster SIMD math/MapData + smaller repo/installer | Drops pre-2013 non-AVX2 CPUs; +1–2 MB DLL for Rust `opt-level = 3`; legacy depth EXR zip compression change; offline asset packaging change; assumes Win10/11 (CS2 requirement). |

#### Explicitly Rejected Proposals *(Do Not Implement)*
- **Reordering `FisheyePass` adjacent to `ReShadeScenePass` (`TO-R11`):** Alters visual composition order across `Heatmap`, `WorldWarp`, and `EffectNodes`.
- **Lower-mip opaque `AverageColor` & 1-bit cutout alpha (`T2-TO-18`):** Unnecessary given zero-trade-off selective mip-0 BC decode and lossless R8 alpha interning.
- **Caching swapchain backbuffer RTV in `UiRenderDx11.cpp` without hooking `IDXGISwapChain::ResizeBuffers`:** Breaks window resizing (`DXGI_ERROR_INVALID_CALL`).
