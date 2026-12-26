# Ragdoll Physics

Gravity, friction, body count and collision for death ragdolls.

- Module: `AfxHookSource2/Filmmaker/Movie/RagdollPhysics.{cpp,h}`
- UI: CONFIG → **RAGDOLLS** → PHYSICS card
- Command: `mirv_filmmaker ragdoll physics ...`
- Status: **DONE**, user-tested in-game

---

## 1. Convars, not schema writes

Every control is a CS2 convar. Nothing here writes entity memory, which makes this the second most
update-resilient feature in the World/Effects set, after night mode. Only a convar **rename** can
break it, and it breaks loudly.

| Key | Convar | Default | Range | UI label |
|---|---|---|---|---|
| `gravity` | `ragdoll_gravity_scale` | 1.0 | −2 … 4 | Gravity |
| `friction` | `ragdoll_friction_scale` | 0.6 | 0 … 4 | Friction |
| `limit` | `cl_ragdoll_limit` | 20 | −1 … 64 | Max bodies |
| `collide` | `cl_player_ragdolls_collide` | 0 | 0 / 1 | Bodies collide |
| `minage` | `ragdoll_lru_min_age` | 10 | 0 … 300 | Keep for |

Negative gravity is allowed on purpose. This is a filmmaking tool, and floating bodies are a shot
people ask for. `cl_ragdoll_limit -1` means unlimited.

Extras: `mirv_filmmaker ragdoll physics reset` restores every default, and `cleanup` issues
`ragdoll_cleanup_all` to clear bodies already on the ground.

## 2. Why the reference thread's approach was not used

The reference thread **hooks the convar getter** so the game reads a
different value than the one stored, specifically to avoid VAC noticing a changed convar.

This tool is for offline demo and movie work only, so the feature just sets the convar. The AOB scan
that thread needs adds cost and gives no benefit here. An AOB is exactly the kind of pattern that
breaks on every CS2 update. Skipping it is why this feature needs no update triage.

## 3. Low frame rates

- Module: `AfxHookSource2/Filmmaker/Movie/LowFpsSim.{cpp,h}`, math and tests in `LowFpsSimMath.h`
- Command: `mirv_filmmaker lowfps [on|off|status]`, default **on**. `mirv_filmmaker health` has its line.
- Status: built and unit-tested. **Not verified in game yet.**

CS2's client physics steps 1/64 s per simulate (`cl_phys_assume_fixed_tick_interval`, default on), and
the engine simulates the client once per rendered frame, however many 64 Hz ticks the frame covers.
Below 64 fps the ticks in between are never simulated, so ragdolls and physics props run at
fps / 64 of real speed: 75 % at 48 fps, 50 % at 32, 37.5 % at 24.

The engine has its own switch, `engine_allow_multiple_simulates_per_frame` (default off). The module
holds it on during demo playback and in matches this PC hosts. It gives the engine its value back during
a render or recording, while `host_framerate` is set, during a seek or timeline drag, and in
fast-forward. CS2 clamps a frame to 0.1 s, so a frame simulates at most 7 ticks at normal speed. Below
10 fps that clamp still slows the whole game, demo included.

A render without the switch keeps the engine's behavior: one physics step per captured frame. A capture
below 64 frames per second (blur samples included) therefore still has slow ragdolls.

Death Animations writes a velocity once per frame, so it aims that velocity across the steps the next
frame will run (`LowFpsSim_StepsPerFrame`, exactly 1 at 64 fps and above).

With `mvm_debug` running, `lowfps.sim` logs one line per second. `speed` is physics time over demo time
(1 = right), worked out from the ticks. `measuredSpeed` is the same from a count of CS2's own physics
steps, and proves the switch works. `perWall` is simulated seconds per wall second.

## 4. Known gaps

- **The RAGDOLLS tab will not switch by console command** (Panorama tab hydration). Clicking it
  works. Open bug, deferred.
- `m_flGravityScale` per-entity is resolved by `WorldSchema` and reported by `world health`, but is
  **not** currently written. The convar covers every case tested so far. The field is kept
  resolved so a future per-ragdoll override does not need new plumbing.
- Not verified inside a render job, only in live playback.

## Related

- [`README.md`](README.md): master status
- [`update-resilience.md`](update-resilience.md): CS2 update recovery
