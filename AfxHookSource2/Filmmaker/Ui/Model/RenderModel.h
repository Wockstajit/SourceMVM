#pragma once

// Render: what the render workspace reads (range, camera source, passes, output, encoder, ReShade, the
// job's progress, the queue and the earlier takes, the kill feed and the per-player matte). Filled by
// Host/ModelRender.cpp in the game from the same feature state Render_BuildStateJson() publishes, and by
// UiMockupNative/standins/RenderStandin.cpp in the mockup.
//
// Tokens and numbers are the console's own (a format is "mp4", a pass type "beauty", an encoder 0/1/2),
// so the section sends exactly what the feature prints. Copy that comes from C++ (a format note, a
// validation sentence, a phase word) stays as the feature wrote it.
//
// Engine-free.

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct RenderModel {
	// The render queue holds this many shots (RenderQueue.cpp kMaxShots).
	static constexpr int kQueueMax = 6;
	// The kill feed lists this many players (the Panorama page had ten name fields).
	static constexpr int kKillFeedRows = 10;

	// ---- the job
	bool jobActive = false;
	int sessionState = 0;              // RenderSessionState: 11 Completed, 12 Failed
	int fatalCount = 0;                // problems that stop a start
	int warnCount = 0;
	std::string firstFatal;            // the first problem, in the feature's words
	int framesExact = 0;               // what the job will write (RenderRange::FrameCount); 0 unknown

	// ---- range
	int rangeMode = 0;                 // 0 Full demo, 1 Round, 2 Camera path, 3 Segment, 4 Custom In/Out
	int startTick = 0;                 // the stored span
	int endTickExclusive = 0;
	bool resOk = false;                // the mode resolves to a usable span right now
	int resStart = 0;                  // ... and this is the span (the Out tick is exclusive)
	int resEnd = 0;
	int demoStart = -1;                // the demo's first and last tick; -1 unknown
	int demoEnd = -1;
	int rememberedRange = -1;          // the mode last chosen (`settings ui render.range`); -1 none

	// ---- camera
	int cameraSource = 0;              // 0 current, 1 POV, 2 third person, 3 free, 4 camera path, 5 follow
	int extension = 0;                 // path shorter than the range: 0 fail, 1 hold first, 2 hold last, 3 clamp
	struct Avail {
		int pathKeys = 0;
		int pathSel = -1;
		bool followReady = false;      // a follow camera is placed
		bool spectating = false;       // a player is being watched right now
	} avail;

	// ---- output
	struct Output {
		enum class FolderStatus : unsigned char {
			Empty = 0,
			Ok,
			MissingDir,
			MissingRoot,
			InvalidSyntax,
		};
		std::string folder;            // UTF-8; empty: none chosen
		FolderStatus folderStatus = FolderStatus::Empty;
		std::string folderDetail;      // host validation note when invalid/missing
		bool folderPending = false;    // the folder dialog is open
		std::string project = "mvm_render";
		std::string format = "mp4";    // mp4 avi gif exr tga bmp png tiff
		std::string formatName = "MP4 (H.264)";
		std::string formatNote;        // one sentence of truth about the format
		bool formatOk = true;          // a job can be written in it
		int fps = 60;
		int captureFps = 60;           // what the recorder samples at
		int encoder = 2;               // 0 CPU, 1 GPU, 2 Auto
		int speed = 0;                 // 0 Best, 1 Balanced, 2 Fastest
		int crf = 14;
		int bitrateKbps = 0;           // > 0: bitrate mode
		int nvenc = 2;                 // 0 not probed, 1 probing, 2 available, 3 unavailable
		std::string nvencNote;
		int reshade = 0;               // 0 none, 1 loaded without our add-on, 2 in the render
		int sceneW = 0, sceneH = 0;    // the frame the recorder gets
		int monitorW = 0, monitorH = 0;
		int windowW = 1920, windowH = 1080; // the game window
	} out;

	// ---- passes
	struct Pass {
		std::string type;              // beauty depth normal key matte
		std::string elements;          // all worldplayers world players player gun
		std::string stream;            // "beauty_all": the folder name
	};
	struct Passes {
		int hud = 0;                   // 0 none, 1 in-game, 2 full
		bool cameraData = true;        // the After Effects camera
		float aeScale = 1.0f;
		bool aeOrigin = true;
		bool killFeed = false;         // No HUD keeps the kill feed
		bool blood = true;
		bool keySky = false;
		int key[3] = { 0, 255, 0 };    // background colour, 0-255
		float depthNear = 8.0f;
		float depthFar = 4096.0f;
		std::string previewType = "beauty";     // the pass shown live in the camera view
		std::string previewElements = "all";    // beauty + all is the normal scene
		std::vector<Pass> list;        // the passes the job renders, in the order the feature keeps them
		int rendersPerFrame = 0;

		bool Has(const char* type, const char* elements) const {
			for (const Pass& p : list)
				if (p.type == type && p.elements == elements) return true;
			return false;
		}
		bool PreviewIsScene() const { return previewType == "beauty" && previewElements == "all"; }
	} pass;

	// ---- the running job
	struct Progress {
		int curTick = 0;
		int framesDone = 0;
		int framesTotal = 0;
		int percent = 0;
		int passes = 0;
		int rendersPerFrame = 0;
		int physicalDone = 0;
		int physicalTotal = 0;
		std::string phase;
		std::string lastError;
		std::string takeDir;           // the take folder of the current or last job
	} prog;

	// ---- the chime when a job ends
	bool soundOn = true;
	int soundVolume = 60;              // 0-100

	// ---- the queue
	struct QueueItem {
		std::string camera;            // current pov thirdperson free path follow
		std::string player;            // the watched player of a POV shot
		int keys = 0;                  // camera keys of a path shot
		int start = 0;
		int end = 0;                   // exclusive
		int fps = 60;
		std::string format;
		int passes = 0;
		std::string status;            // queued rendering completed failed canceled skipped
		std::string note;
	};
	bool queueRunning = false;
	std::vector<QueueItem> queue;

	// ---- earlier renders of this demo, newest first
	struct Take {
		std::string name;              // take subfolder name inside out.folder
		std::string when;              // 2026-10-24T11:17:16
		std::string status;
		std::string camera;
		int start = 0;
		int end = 0;                   // exclusive
		int fps = 60;
		int frames = 0;
		std::string format;
		int passes = 0;
	};
	std::vector<Take> takes;

	// ---- the kill feed
	struct KillFeedPlayer {
		std::string name;              // the real name
		std::string shown;             // what the feed shows instead; empty: their own
	};
	bool killFeedOnlyWatched = false;
	std::string killFeedWatched;       // who is watched
	std::vector<KillFeedPlayer> killFeedPlayers;

	// ---- the per-player matte
	struct MattePlayer {
		int controller = -1;
		int team = 0;                  // 2 T, 3 CT
		bool alive = true;
		std::string name;
	};
	int matteController = -1;          // the picked player; -1 none
	std::string matteName;
	bool matteHighlight = false;
	float matteDim = 0.0f;             // 0..1
	float matteDesat = 0.0f;
	float matteOutline = 0.0f;
	std::vector<MattePlayer> mattePlayers;

	bool MattePicked() const { return matteController >= 0 && !matteName.empty(); }

	// ---- in-game Blender export
	struct Blender {
		int mode = 2;                   // 0 Current map, 1 Selected map area, 2 Demo sequence
		int mapScope = 0;               // Demo: 0 shot, 1 selected area, 2 full map
		int engine = 0;                 // 0 Cycles, 1 EEVEE
		int resPreset = 0;              // 0 Game, 1 960x540, 2 640x360, 3 1280x720, 4 1920x1080
		int fps = 64;
		int lighting = 0;               // 0 Baked + Probes, 1 Authored lights, 2 Basic
		int quality = 1;                // 0 Preview (1024px), 1 Balanced (2048px), 2 Full (4096px)
		bool packTextures = true;
		bool matchComparison = false;
		float areaCenter[3] = { 0.0f, 0.0f, 0.0f };
		bool areaCenterSet = false;
		float areaRadius = 24.0f;
		bool areaPreview = false;
		bool running = false;
		int percent = 0;
		std::string phase;
		std::string lastError;
		std::string lastOutput;
		std::string mapName;
		std::string cacheDir;
		bool toolsReady = false;
		std::string toolsNote;
	} blender;

	// Host-provided 1-click Explorer reveal for files and folders (nullptr in engine-free mockup).
	void (*openPath)(const char* utf8Path) = nullptr;
};

} // namespace Ui
} // namespace Filmmaker
