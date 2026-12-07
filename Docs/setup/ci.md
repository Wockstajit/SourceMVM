# Continuous integration

[`.github/workflows/ci.yml`](../../.github/workflows/ci.yml) runs on all pull requests, including stacked PRs,
on pushes to `main` and `release/*`, on merge queue groups, nightly at 03:41 UTC, and on
manual runs from the Actions tab. Branch protection requires only `ci-gate`. The branch and pull
request policy is in [GitHub workflow and contribution policy](git-workflow.md). A green run does
not prove that an in-game feature works.

## Which jobs a change runs

The `changes` job decides the scope with
[`Automation/verify/ci-change-scope.mjs`](../../Automation/verify/ci-change-scope.mjs), after running
its tests ([`ci-change-scope-tests.mjs`](../../Automation/tests/ci-change-scope-tests.mjs)). The script
is the source of truth for the path rules. In short:

| Event | Mode | Jobs |
| --- | --- | --- |
| Pull request into a non-release branch | fast | The jobs whose inputs the pull request changed (`merge-base...head`) |
| Push to `main` | fast | The jobs whose inputs the push changed (`before..after`) |
| Merge queue group | fast | Every job |
| Nightly, manual, pull request into or push to `release/*` | full | Every job, with the shipping native build |

| Changed paths | Native scope | Other jobs |
| --- | --- | --- |
| `AfxHookSource2/Deadlock/`, `AfxHookSource2/Filmmaker/Deadlock/`, `Automation/tests/deadlock-*.cpp` only | `deadlock` | |
| Any other hook, shared, dependency, shader, Rust, Go helper, CMake or native test input | `all` | |
| `SourceMovieMakerLauncher/`, `Deps/release/injector`, `Automation/tests/launcher-*` | | `launcher-build` |
| `.github/workflows/ci.yml`, `ci-change-scope.mjs` | `all` | every job |
| Anything else (docs, website, FX tools, scripts, legacy HLAE trees) | `none` | |

`docs-integrity` and `security-license-scan` scan every tracked file, so every run includes them.
`source-tests` runs every `Automation/tests/*-tests.mjs` file on every run. They read the sources
and need no game, so a change anywhere is checked against all of them. The UI mockup fixture and
source-sync tests are skipped there because they need CS2 UI assets that are extracted locally and
not in git.
`changed-file-policy` runs on pull requests. The legacy HLAE build runs nightly in
[`legacy-native.yml`](../../.github/workflows/legacy-native.yml). When the changed files cannot be
listed (a new branch, a forced update, an unknown event), every job runs.

The `deadlock` scope builds `AfxHookSource2/Deadlock/all` and runs only the tests in that folder. It
is safe because no CS2 build file or non-Deadlock source refers to the Deadlock-only folders, which
`ci-change-scope-tests.mjs` checks. Any other native change builds and tests both games, because
`AfxHookDeadlock` compiles many CS2 sources itself.

## Native builds

**`native-build-windows`** (fast mode) builds the `x64-deadlock-ninja-release` preset with Ninja
from the Visual Studio x64 developer environment, at `--parallel 4` on the runner's 4 vCPUs. Ninja
lets [sccache](https://github.com/mozilla/sccache) (pinned version and SHA-256 in the workflow)
wrap `cl.exe`. The Visual Studio generator ignores compiler launchers, so the shipping presets
cannot use it. Three caches persist between runs:

- **Environment shader bundle.** `EnvironmentShaderBuilder` compiles 67 D3D programs and, on an
  empty cache, is the slowest step of the build. Each bundle entry stores its full compile key
  (the source its entry point reaches, macros, entry point, profile, flags, compiler DLL identity)
  and a bytecode checksum, so a shader edit recompiles only the programs that use it. The
  builder reuses an entry only on an exact key match with a valid checksum and recompiles the rest.
  The cache holds only the programs the manifest lists, keyed on the manifest's hash. The builder
  runs one compile per logical core (less two) at normal priority and starts the slow programs first,
  so a cold bundle takes about as long as its slowest program (the main surface shader, three to
  four minutes). Keep it at normal: at high priority the workers outrank every other program and the
  PC freezes until the bundle is done. `MVM_SHADER_WORKERS=<n>` sets another worker count and
  `MVM_SHADER_PRIORITY=below` (or `idle`) gives way further; at idle priority beside a running CS2 a
  bundle took 18 minutes. `MVM_SHADER_TIMES=1` prints what each program cost; `MVM_SHADER_DUMP=<file>` writes
  the whole program text for timing one entry with `fxc` by hand. The compiler expands every
  function call in place, so a large function called from two places in one program is compiled
  twice: keep `ApplyCoatings` to one call per entry point.
- **sccache.** Keyed by sccache on the preprocessed source, the compiler binary and its flags.
  Saved when the run wrote new entries, capped at 1 GB (a full build stores about 115 MB).
- **Cargo.** The registry and the Rust target folder, keyed on the Cargo manifests and lockfile.

GitHub scopes caches by branch. A pull request reads its own caches and those of `main`, and its
writes are visible only to later runs of the same pull request. Pushes to `main` refresh the shared
caches. Release lines and nightly runs use no compile cache.

**`native-full-validation`** (full mode) is the shipping configuration: the `x64-deadlock-release`
preset with the Visual Studio generator, `/MP`, MSBuild `--parallel 3`, and no compiler or shader
cache. It catches anything the fast path could hide, such as a Visual Studio-only project problem.

In fast mode the runner builds the shader bundle first with four workers, streams per-program
timings and saves the verified bundle before the remaining native build. Full validation starts on
a fresh runner with a three-hour job limit.

Both jobs build both hooks and run the full CTest suite (pure CPU, engine-free native tests).

### Debug information

Release hooks always carry full debug information and link a PDB with `/DEBUG`. The shipping
presets compile with `/Zi`, which shares one compiler PDB per target and cannot be cached. The
Ninja preset sets `AFX_MSVC_RELEASE_DEBUG_INFO=/Z7`, which stores the same information in each
object, and the linker writes the complete PDB from it. Loaded through dbghelp, `/Zi` and `/Z7`
builds of the same commit both match their DLLs and report line numbers, global symbols and type
information, with the same source files (2102 for `AfxHookSource2`) and the same function count
within five of about 21,900. `/Z7` keeps about 1.6% fewer type records, because the linker merges
only referenced types.

### Precompiled headers

Not used. Seventy-eight hook sources define `NOMINMAX` or `WIN32_LEAN_AND_MEAN` before their
includes and others rely on the full `windows.h`, so one forced-include header would change macro
behavior for one group or the other. sccache also cannot cache compiles that use a precompiled
header (`/Yu`).

## Concurrency and `ci-gate`

A newer push to the same pull request or branch cancels the run it replaces. Merge queue groups,
nightly runs and manual runs each have their own group and are never cancelled.

`ci-gate` runs even when jobs fail or the run is cancelled, so it never reports a skipped status,
which branch protection would treat as passing. It fails when any job failed or was cancelled, and
when a job the change needed (per the `changes` outputs) did not succeed.

## Running the CI build locally

From an x64 Visual Studio developer prompt:

```batch
cmake --preset x64-deadlock-ninja-release
cmake --build --preset x64-deadlock-ninja-release
ctest --test-dir build/x64-deadlock-ninja-release --output-on-failure
node --test Automation/tests/ci-change-scope-tests.mjs
```

Set `CMAKE_C_COMPILER_LAUNCHER` and `CMAKE_CXX_COMPILER_LAUNCHER` to `sccache` before the first
configure to use a local compiler cache.

## Caching & timeout notes

- `windows-2022` runners use `Ninja --parallel 4` with `sccache` and a cached environment shader bundle. With both caches warm, unchanged-source builds finish in ~7–8 minutes instead of ~28+ minutes cold (`main.cpp` always recompiles because it embeds `__DATE__`/`__TIME__`, and Cargo rebuilds the Rust crate due to checkout timestamps).
- A cold shader-bundle rebuild (e.g. after editing shared shader headers) can take over an hour, so the native job timeout is set to 180 minutes; cancelled jobs do not save the shader cache.
- Keep the shader bundle cache save and restore paths identical (covered by CI tests).
