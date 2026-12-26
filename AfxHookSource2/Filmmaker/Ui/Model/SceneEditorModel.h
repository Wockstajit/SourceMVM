#pragma once

// Config › Scene: the Scene Editor's actor tracks (recorded takes and placed actors), their animation
// cues, the selection, the playback state, the gizmo over the game picture and the animation catalog.
// Filled by Host/ModelSceneEditor.cpp in the game and by UiMockupNative/standins/SceneEditorStandin.cpp
// in the mockup.
//
// The fields follow the state the Panorama editor read (SceneEditor::BuildStateJson), so the native
// section and the old one see the same feature state. Placed props are not repeated here: the section
// reads them from SceneObjectsModel (props, selectedProp, results, placing, propGizmo), which is the
// same Props state.
//
// Screen points (Pt) are fractions of the whole game picture (0..1 across and down), the way the
// backend projects them; the overlay maps them onto Shell::GameRect().
//
// Engine-free.

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct SceneEditorModel {
	struct Pt {
		float x = 0.0f, y = 0.0f;
		bool visible = false;
	};

	// An animation cue on a track: a clip from the catalog played from startTick (ticks after the
	// track's own start).
	struct Cue {
		int startTick = 0;
		int durationTicks = 8;
		std::string clip;               // the catalog id ("hla_combat_idle")
		std::string display;            // its display name
		float speed = 1.0f;             // 0.1 .. 3
		bool loop = false;
		bool upper = false;             // upper body only
		float blendIn = 0.0f, blendOut = 0.0f; // seconds, 0 .. 2
		float duration = 0.0f;          // seconds, 0 the clip's own length
	};

	struct Track {
		std::string name;
		int team = 3;                   // 2 T, 3 CT
		bool enabled = true;
		bool holdFire = false;
		bool placedActor = false;       // placed with an animation, not recorded
		int delayTicks = 0;             // starts this many ticks into the scene
		int durationTicks = 0;
		float offsetPos[3] = { 0, 0, 0 };
		float offsetYaw = 0.0f;
		Pt startScreen;                 // the name badge, above the actor at the playhead
		Pt scrubScreen;                 // the dot on the actor at the playhead
		std::vector<Cue> cues;
	};

	// The selected track's move arrows and yaw ring.
	struct Gizmo {
		bool valid = false;
		Pt origin;
		Pt axes[3];                     // x, y, z tips
		std::vector<Pt> yawRing;
	};

	// The selected track's curve (the timeline's Graph view).
	struct Graph {
		bool valid = false;
		int startTick = 0, endTick = 0;
		float minVal = 0.0f, maxVal = 1.0f;
		struct Sample { int tick = 0; float value = 0.0f; };
		std::vector<Sample> samples;
	};

	// One clip of the animation catalog (`mirv_filmmaker sceneeditor catalog` loads it).
	struct Clip {
		std::string id, name;
		int category = 0;               // ActorAnim::Category
		float duration = 0.0f;          // seconds
		bool loopable = false;
	};

	enum class Sel { None, Track, Prop };
	enum class Channel { HeightZ = 0, Speed, Yaw, AnimWeight };

	bool available = false;             // a private match is running (the editor works only there)
	bool enabled = false;               // the editor is on
	bool cursor = true;                 // the pointer is the editor's (false: flying with G)
	bool flyCam = false;
	bool playing = false, recording = false, loop = false;
	bool streamRecording = false;
	std::string phase;                  // the takes' phase word
	std::string status;                 // the editor's last message
	float tickRate = 64.0f;
	int playheadTick = 0;
	int lengthTicks = 64;
	bool rotate = false;                // the gizmo turns (false: it moves)
	// The gizmo's third mode: pulling the selected take's walk aside.
	bool pathMode = false;
	bool pathEditable = false;          // the selected track is a recorded walk
	int pathBends = 0;                  // points pulled aside
	bool pathSelected = false;          //   ... one of them is selected
	float pathFastest = 0.0f;           // units a second where the changed walk is fastest
	std::vector<Pt> pathLine;           // the walk on screen
	struct PathMark { Pt at; bool selected = false; };
	std::vector<PathMark> pathMarks;    // its pulled points
	// Faster than anyone runs: the bot cuts the corner and falls behind there.
	static constexpr float kFastestRun = 250.0f;
	bool PathTooFast() const { return pathBends > 0 && pathFastest > kFastestRun * 1.04f; }
	bool graphView = false;             // the timeline shows the curve
	Channel channel = Channel::HeightZ;
	Sel selKind = Sel::None;
	int selTrack = -1;
	int selProp = 0;
	bool dragging = false;              // a gizmo drag runs in the backend
	bool dragTurn = false;              //   ... on the yaw ring
	std::vector<Track> tracks;
	bool sceneSaved = false;            // this map has a saved scene file
	bool takesUnsaved = false;          // the takes changed since the last Save or Load
	Gizmo trackGizmo;
	Graph graph;
	std::vector<Clip> catalog;          // empty until asked for

	const Track* SelectedTrack() const {
		if (selKind != Sel::Track || selTrack < 0 || selTrack >= (int)tracks.size()) return nullptr;
		return &tracks[(size_t)selTrack];
	}
};

} // namespace Ui
} // namespace Filmmaker
