# Python

Every Python script in the repository lives here, in one folder per purpose. This includes the
Python tests. Do not add `.py` files anywhere else. Scripts that drive a launched game or the
launcher stay PowerShell or Node in `Automation/`; this folder holds the Python side.

| Group | What it holds |
| --- | --- |
| `lib/` | Shared helpers: the Steam and Deadlock install resolvers (`steam_paths.py`, `deadlock_paths.py`) and the map-cache container reader (`mvm_cache.py`). Reuse these instead of writing a new path guess. |
| `tests/` | Python tests, one `<name>-tests.py` per area (Blender take, FX pack, Deadlock, debug log archive, and so on). |
| `verify/` | Offline checks and measurement harnesses: camera clearance (`camera-clear.py`), map-data parity, signature checks for CS2 and Deadlock, lighting and GPU profiling, render pass sync, an estimate of where the eye goes in a UI capture (`ui-attention.py`), renderer noise in a still burst (`measure-temporal-noise.py`). |
| `fx/` | The particle FX pipeline's Python steps: donor extraction, post-processing, layering, validation, VPK packing. The PowerShell driver stays in `FX/tools/` ([FX/README.md](../FX/README.md)). |
| `blender/` | The Blender take importer (`blender_take.py` and its `blender_take_*.py` modules) and the map reference library builder. Shipped with the launcher. |
| `cinematics/` | Offline shot planning against map collision (`shotplan.py`, `gpu_mesh.py`), and shooting the plan in a running CS2: stills, takes and matched Before/After pairs (`film.py`). |
| `cosmetics/` | Cosmetics catalog and skin generators, the weapon skin database, and mesh and moment scanners. |
| `deadlock/` | Deadlock helpers: hero bone extraction, shader embedding, FPS from logs. |
| `research/` | Reverse-engineering and probe analysis scripts (signature scanning, shader and shadow research, ragdoll and follow-camera probe analysers). Not part of any build. |
| `netcon/` | The local MCP bridge for a running replay (`source-mvm-mcp.py`) and its `requirements-mcp.txt`. |
| `tools/` | Maintainer utilities: credits and README generators, Discord report reader, debug log archiver, logo and menu artwork builders, symbol reports, image diff. |

## Running

Run scripts from the repository root.

```batch
py -3 Python/verify/camera-clear.py de_mirage -1969 -443 -104 --nearest
```

Run a test by file name. Each test is standalone.

```batch
py -3 Python/tests/<name>-tests.py
```

The Blender tests run inside Blender instead, for example
`blender -b --factory-startup -Y --python-exit-code 1 --python Python/tests/blender-take-tests.py`
([Blender take](../Docs/features/blender-take.md)).

## Rules

- Scripts sit exactly two levels under the repository root (`Python/<group>/<file>.py`), because they
  find the root with `Path(__file__).resolve().parents[2]`. Do not nest a script deeper or move it
  between levels without changing that line.
- Put anything two groups need in `lib/` and import it from there.
- `blender/third_party/` is vendored. Its files are byte-for-byte copies of an MIT-licensed project,
  and `blender_map_library.py` checks each one against a pinned SHA-256 before use. Do not edit them.
- `blender/` is shipped with the launcher, so keep it self-contained: its modules import each other
  as siblings and nothing from the other groups.
