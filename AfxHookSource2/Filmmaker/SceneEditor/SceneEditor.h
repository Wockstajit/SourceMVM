#pragma once

// Standalone Scene Editor workspace for staging Takes, Actor Animations, and Scene Props
// with 3D world floor paths, spatial transform gizmos, multi-track timeline, and curve graph.

#include <string>
#include <vector>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker::SceneEditor {

// The editor's whole state for a UI, as plain values (Snapshot). Screen points are fractions of the
// game picture (0..1), projected with the last rendered camera; visible is false when behind it.
struct View {
	struct Pt { float x = 0.f, y = 0.f; bool visible = false; };
	struct Cue {
		int startTick = 0, durationTicks = 8;
		std::string clip, display;
		float speed = 1.f;
		bool loop = false, upper = false;
		float blendIn = 0.f, blendOut = 0.f, duration = 0.f;
	};
	struct Track {
		std::string name;
		int team = 3;
		bool enabled = true, holdFire = false, placedActor = false;
		int delayTicks = 0, durationTicks = 0;
		float offsetPos[3] = { 0.f, 0.f, 0.f };
		float offsetYaw = 0.f, startYaw = 0.f;
		bool hasAirborneArc = false;
		bool projected = false;            // a camera has rendered: the three points below are set
		Pt startScreen, scrubScreen, endScreen;
		std::vector<Cue> cues;
	};
	enum class Sel { None, Track, Prop };
	enum class Channel { HeightZ = 0, Speed, Yaw, AnimWeight };

	bool enabled = false, streamRecording = false, cursor = true, flyCam = false;
	bool playing = false, recording = false, loop = false;
	std::string phase, status;
	float tickRate = 64.f;
	int playheadTick = 0, lengthTicks = 1;
	bool scrubActive = true;
	bool rotate = false, graphView = false;
	Channel channel = Channel::HeightZ;
	Sel selKind = Sel::None;
	int selTrack = -1, selProp = 0;
	bool dragging = false, dragTurn = false;
	std::vector<Track> tracks;

	bool pathMode = false;                 // the gizmo reshapes the walk instead of moving the whole take
	bool pathEditable = false;             // the selected track is a recorded walk
	int pathBends = 0;                     // how many points of it were pulled aside
	float pathFastest = 0.f;               // units a second, where the pulled walk is fastest
	struct PathMark { Pt at; bool selected = false; };
	std::vector<Pt> pathLine;              // the walk on screen (Path mode)
	std::vector<PathMark> pathMarks;       // its pulled points

	bool gizmoValid = false;               // the selected track's arrows and yaw ring
	Pt gizmoOrigin, gizmoAxes[3];
	std::vector<Pt> gizmoYawRing;

	bool graphValid = false;               // the selected track's curve on the channel
	int graphStart = 0, graphEnd = 0;
	float graphMin = 0.f, graphMax = 1.f;
	struct Sample { int tick = 0; float value = 0.f; };
	std::vector<Sample> graphSamples;
};

// Main thread. Fills v with the editor's state (BuildStateJson serializes the same snapshot, plus the
// Props state).
void Snapshot(View& v);
// A UI asked for the animation catalog (`sceneeditor catalog`). Stays true once asked: reading it does
// not clear it (TakeCatalogRequested, the Panorama editor's one-shot, does).
bool CatalogRequested();

void RunCommand(int argc, advancedfx::ICommandArgs *args, const char *cmd);
// menuUp: the Config menu is open. The bots' walks show in the world then, and while flying, with or
// without the editor on.
void RunMainThreadFrame(bool menuUp);
void Shutdown();

bool Available();
bool Enabled();
void SetEnabled(bool enabled);
void Toggle();
// The way back from every other view in a private match: the editor and its free camera off, the view
// from behind off, the player's own eyes.
void BackToMyView();

bool WantsCursor();
void SetCursor(bool cursor);
void ToggleCursor();
bool FlyCam();
void SetFlyCam(bool fly);

void OnRecordingFinished(int newTrackIdx);

std::string BuildStateJson();
void CancelActiveEdit();
bool BusyEditing();
bool TakeCatalogRequested();

} // namespace Filmmaker::SceneEditor
