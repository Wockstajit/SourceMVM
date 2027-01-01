#pragma once

#include <sstream>
#include <string>
#include <vector>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

class JsonBuilder;

// PROPS: real CS2 models (trees, plants, props) placed into the scene as client-side entities,
// drawn, lit and shadowed by the engine itself -- they need no Environment pass. Placed props
// belong to the map and are saved per map; they respawn when that map loads and whenever a demo
// seek clears client entities. A placed EFFECT plays all the time, or only when a demo event
// happens or the playhead crosses a tick (`play`), and then for `playLife` seconds.
void Props_RunMainThreadFrame();
// CONFIG's Foliage wind (`props wind`), 0..200; 0 is off.
float Props_WindStrength();
void Props_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);
// `,"props":{...}` for the Config panel state: the catalog search page and the placed props.
void Props_AppendStateJson(std::ostringstream& out);
// The agent bridge (AgentCommand.cpp) reads the catalog without changing the editor's own search.
void Props_AgentSearch(JsonBuilder& out, const std::string& query, int limit, bool foliage);
void Props_AgentList(JsonBuilder& out, int offset, int limit);
// The agent's map preflight checked a sphere of `clearance` about `position`; the placement is kept
// only when the model's bounds fit inside it. With groundSnap the prop's bottom rests on the floor
// under `position`, and its horizontal radius and half-height must fit. Throws std::runtime_error.
int Props_AgentPlace(const std::string& map, const std::string& model, const float position[3],
                     const float angles[3], float scale, float clearance, int existingId,
                     bool groundSnap = false, float outPosition[3] = nullptr);
void Props_AgentRemove(const std::string& map, int id);
std::string Props_AgentUndo(const std::string& map);
// Placing or dragging in the view: Esc cancels it (any thread).
bool Props_EditorBusy();
// Drops an unfinished placement and puts a dragged prop back. Main thread.
void Props_StopEditing();
// The client is shutting down cleanly: recent prop spawns did not crash it, so the crash-loop
// guard must not hold this map's props back on the next load.
void Props_OnShutdown();

// ---- Effects for Event FX (EventFx.cpp). Main thread. ----
// Loads a particle system (the precache rule: an effect spawned at an event must not hitch).
bool Props_PrecacheEffect(const char* system);
// Creates a particle system at a world point through the game's particle manager; -1 on failure.
int Props_SpawnEffect(const char* system, const float position[3]);
void Props_DestroyEffect(int particle);
// Moves the free camera to look at a world point from a little back and above. Main thread.
void Props_LookAt(const float pos[3]);
// A demo event happened ("kill", "headshot", "flashbang", "hegrenade", "smoke", "molotov", "bomb",
// "marker"): placed effects set to play on it start again. Any thread; handled on the next frame.
void Props_FireTrigger(const char* token);
// The surface point under the crosshair (a point ahead of the camera when the map's collision is not
// ready); false with no map. Main thread.
bool Props_CrosshairPoint(float out[3]);

// Placed models marked solid. Takes/Takes.cpp gives each an invisible collider on the local server,
// so players and bots stand on what the client draws. Main thread.
struct SolidProp {
	int id = 0;
	std::string model;
	float pos[3] = {0, 0, 0};
	float ang[3] = {0, 0, 0};
	float scale = 1;
};
void Props_CollectSolid(std::vector<SolidProp>& out);
bool Props_AnySolid();
bool Props_SolidNew();

} // namespace Filmmaker
