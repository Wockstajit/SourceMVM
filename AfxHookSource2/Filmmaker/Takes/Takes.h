#pragma once

// BOT TAKES: record yourself in a private match, then have real bots perform it, over and over,
// while you shoot them and record the demo. See Docs/features/bot-takes.md.

#include "TakesMath.h"

#include <sstream>
#include <string>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker::Takes {

// `mirv_filmmaker takes ...`
void RunCommand(int argc, advancedfx::ICommandArgs *args, const char *cmd);
// Main thread, once per frame. Nothing runs here unless takes are in use.
void RunMainThreadFrame();
// Late main-thread frame (after AnimGraph2): poses local preview, multi-actor performers, picker preview, and demo companions.
void RunMainThreadLateFrame(bool panelOpen);
// Last main-thread hook of the pass: poses again, because the engine's own pose sometimes lands after the late frame.
void RunMainThreadPostFrame(bool panelOpen);
// Flushes any debounced settings write immediately (called on shutdown).
void FlushSettings();
// `,"takes":{...}` for the panel.
void AppendStateJson(std::ostringstream &out);
// True while something is being recorded, for the on-screen indicator.
bool Recording();
// What the line at the top of the screen says (the native UI words it, Ui/Huds/TakesLineHud.cpp).
// Kind None while nothing is happening or a demo plays. Main thread.
struct HudStatus {
	enum class Kind { None, Recording, Playing, DemoRecording, AddingBots, GettingReady, Dead, DeadPlays };
	Kind kind = Kind::None;
	int elapsedSec = 0; // Recording, Playing, DemoRecording
	int lengthSec = 0;  // Playing, DemoRecording; -1 runs until it is stopped
};
HudStatus GetHudStatus();
// A match this PC hosts is running: what bots need, whether or not anything was set up in it.
bool PrivateMatch();
// You are flying around it with the game's own noclip. Main thread.
bool PlayerInNoclip();
// ... and you are in it: you picked a side or chose to watch, so CS2's team choice and its team
// line-up shot are behind you. Stays true until another map loads. Main thread.
bool JoinedMatch();
// F6 records, F7 plays, in a private match. True when the key was claimed. Any thread.
bool HandleKey(unsigned vkey, bool down);
// Called for each WM_KEYDOWN before HandleKey: whether Windows says the key was already down (bit 30
// of lParam). A held key then acts once, with no state that a missed release could leave behind.
void NoteKeyRepeat(bool repeat);

// Scene Editor integration API (thread-safe via Takes mutex).
bool Available();
// The map's scene file (Save and Load): whether there is one, and whether the takes changed since.
struct SceneFileState {
	bool saved = false;
	bool unsaved = false;
};
SceneFileState GetSceneFileState();
// Monotonic revision bumped whenever scene tracks/objects/cues/offsets/bends change. Lock-free.
uint64_t SceneRevision();
bool SnapshotScene(Scene &outScene, int &outSceneTick, bool &outPlaying, bool &outRecording, bool &outLoop, std::string &outPhase);
// Where the picture shows this take's bot now, which is not where the take has it while the bot catches up,
// follows someone or was left where a pass ended. False without a living bot. Main thread.
bool ShownBotPosition(int trackIdx, float out[3]);
bool SetTrackOffset(int trackIdx, const float offsetPos[3], float offsetYaw, bool save = true);
bool ResetTrackOffset(int trackIdx);
// Pulls the walk aside at one of the take's own ticks, by a world offset from where it was recorded (with
// the take's own move and turn). A pulled point this close is moved instead of adding another.
constexpr int32_t kBendMergeTicks = 20;
int BendTrack(int trackIdx, int32_t tick, const float worldOffset[3], bool save = true); // the point's index, -1 none
bool SetTrackBends(int trackIdx, const std::vector<PathBend> &bends);
// The walks should be drawn in the world: the user wants them and no demo is being recorded.
bool ShowPaths();
bool SetTrackDelayTicks(int trackIdx, int32_t delayTicks);
bool SetTrackEnabled(int trackIdx, bool enabled);
bool SetTrackTeam(int trackIdx, uint8_t team);
bool SetTrackHoldFire(int trackIdx, bool holdFire);
bool DeleteTrack(int trackIdx);
bool AddOrUpdateTrackCue(int trackIdx, int cueIdx, const ActorAnim::Cue &cue);
bool RemoveTrackCue(int trackIdx, int cueIdx);
void SetScrubPreview(bool active, int sceneTick);
void Play();
void Stop();
void SetLoop(bool loop);
void RecordForSceneEditor(const char *name = "");
bool PlaceActorForSceneEditor(const char *clipId, const float *optPos = nullptr, float optYaw = 0.f);
bool EnsureMapSceneAndBotsReady();

} // namespace Filmmaker::Takes
