// Console command surface for the camera path: "mirv_filmmaker camtl ...". The native UI's
// Camera workspace issues these (Ui/Sections); they also work from the console. Data ops go to
// CameraPath.
//
// Split out of FilmmakerCommand.cpp per the Cosmetics_RunCommand file-per-feature pattern
// (the RunCommand entry point is declared in Filmmaker.h).

#include "Filmmaker.h"
#include "Movie/GraphExpHost.h" // MirrorPathInterp: keep the graph's handles in step
#include "Movie/CameraPath.h"
#include "Movie/FollowCamera.h"
#include "Movie/MovieMode.h"

#include "../../Shared/AfxConsole.h"

#include <cstdlib>
#include <cstring>
#include <vector>

namespace Filmmaker {

namespace {

void PlayCameraTimeline(Filmmaker::CameraPath& cp) {
	Filmmaker::FollowCameraRef().StopPreview("camera path started");
	if (Filmmaker::CameraEditor_Active())
		cp.PlayFromEditor();
	else
		cp.PlayFromTimeline();
}

} // namespace

void CameraTimeline_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	using CP = Filmmaker::CameraPath;
	Filmmaker::CameraPath& cp = Filmmaker::CameraPathRef();

	if (argc < 3) {
		advancedfx::Message(
			"%s camtl scrub <tick> - tick-perfect scrub to <tick> (paused).\n"
			"%s camtl play - editor: seek to playhead and play; timeline: play from first marker.\n"
			"%s camtl playtest - seek to the current editor tick and play immediately.\n"
			"%s camtl playpath - play demo normally; Live dolly engages inside marker range.\n"
			"%s camtl pause - pause camera-path playback at the current tick.\n"
			"%s camtl stop - stop any lingering path playback and scrub.\n"
			"%s camtl addkey | delkey <i> | movekey <i> <tick>.\n"
			"%s camtl pausecapture [on|off|toggle] - adding a camera key pauses the demo (saved).\n"
			"%s camtl setval <i> <ch 0..6> <v> - 0=x 1=y 2=z 3=pitch 4=yaw 5=tilt 6=fov.\n"
			"%s camtl editbegin | editend | editcancel - the edits between them are one undo step.\n"
			"%s camtl copy <i> [i...] | copy more <i...> | paste <tick> - copy camera keys and put them down again.\n"
			"%s camtl undo - undo the last curve value/retime edit (Ctrl+Z).\n"
			"%s camtl ease <i> none|in|out|inout  |  speed <i> <0.2..1.0>.\n"
			"%s camtl interp linear|cubic|cycle.\n"
			"%s camtl clear - remove ALL keyframes.\n",
			cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd, cmd);
		return;
	}

	const char* a = args->ArgV(2);
	const char* a3 = (argc >= 4) ? args->ArgV(3) : "";
	const char* a4 = (argc >= 5) ? args->ArgV(4) : "";
	const char* a5 = (argc >= 6) ? args->ArgV(5) : "";

	if (0 == _stricmp(a, "scrub")) { // slider release: seek the world too
		if (argc < 4) { advancedfx::Warning("usage: %s camtl scrub <tick>\n", cmd); return; }
		cp.ScrubToTick(atof(a3), true);
	}
	else if (0 == _stricmp(a, "scrubpreview")) { // slider drag: glide the camera only (no seek)
		if (argc < 4) { advancedfx::Warning("usage: %s camtl scrubpreview <tick>\n", cmd); return; }
		cp.ScrubToTick(atof(a3), false);
	}
	else if (0 == _stricmp(a, "select")) {
		if (argc < 4) { advancedfx::Warning("usage: %s camtl select <i>\n", cmd); return; }
		cp.SelectForEditor(atoi(a3));
	}
	else if (0 == _stricmp(a, "selectdelta")) {
		cp.SelectEditorDelta((argc >= 4) ? atoi(a3) : 1);
	}
	else if (0 == _stricmp(a, "play")) PlayCameraTimeline(cp);
	else if (0 == _stricmp(a, "playtest")) {
		Filmmaker::FollowCameraRef().StopPreview("camera path started");
		cp.PlayFromEditor();
	}
	else if (0 == _stricmp(a, "playfrom")) { // a timeline click during playback: carry on from there
		if (argc < 4) { advancedfx::Warning("usage: %s camtl playfrom <tick>\n", cmd); return; }
		Filmmaker::FollowCameraRef().StopPreview("camera path started");
		cp.PlayFromEditor(atoi(a3));
	}
	else if (0 == _stricmp(a, "playtimeline")) {
		Filmmaker::FollowCameraRef().StopPreview("camera path started");
		cp.PlayFromTimeline();
	}
	else if (0 == _stricmp(a, "playpath")) {
		Filmmaker::FollowCameraRef().StopPreview("camera path started");
		cp.PlayPath();
	}
	else if (0 == _stricmp(a, "pause")) cp.PausePreview();
	else if (0 == _stricmp(a, "debug")) {
		bool on = (argc >= 4) ? (atoi(a3) != 0) : !cp.Debug();
		cp.SetDebug(on);
		advancedfx::Warning("%s camtl debug %d ([campath]/[setupview] instrumentation %s).\n",
			cmd, on ? 1 : 0, on ? "ON" : "OFF");
	}
	else if (0 == _stricmp(a, "stop")) { cp.StopPreview(); cp.StopScrub(); }
	else if (0 == _stricmp(a, "autopath")) { // the camera path layer's AUTO button
		const char* how = (argc >= 4) ? args->ArgV(3) : "toggle";
		const bool on = 0 == _stricmp(how, "on") || (0 != _stricmp(how, "off") && !Filmmaker::CameraPath_AutoPath());
		Filmmaker::CameraPath_SetAutoPath(on);
		advancedfx::Message("mirv_filmmaker: AUTO %s -- %s\n", on ? "on" : "off", on
			? "while the timeline plays, the view follows the camera path inside its keys."
			: "Space plays the demo; J plays the camera path.");
	}
	else if (0 == _stricmp(a, "pausecapture")) { // the CAMERA KEY row's "Pause on add" switch
		const char* how = (argc >= 4) ? args->ArgV(3) : "toggle";
		const bool cur = Filmmaker::CameraPath_PauseAfterCapture();
		bool on = cur;
		if (0 == _stricmp(how, "on") || 0 == _stricmp(how, "1") || 0 == _stricmp(how, "true")) on = true;
		else if (0 == _stricmp(how, "off") || 0 == _stricmp(how, "0") || 0 == _stricmp(how, "false")) on = false;
		else if (0 == _stricmp(how, "toggle")) on = !cur;
		else {
			advancedfx::Warning("usage: %s camtl pausecapture [on|off|toggle]\n", cmd);
			return;
		}
		Filmmaker::CameraPath_SetPauseAfterCapture(on);
		advancedfx::Message("mirv_filmmaker: pause after capture %s.\n", on
			? "on -- adding a camera key pauses the demo" : "off");
	}
	else if (0 == _stricmp(a, "addkey")) cp.PlaceMarker();
	else if (0 == _stricmp(a, "delkey")) {
		if (argc < 4) { advancedfx::Warning("usage: %s camtl delkey <i>\n", cmd); return; }
		cp.DeleteIndex(atoi(a3));
	}
	else if (0 == _stricmp(a, "movekey")) {
		if (argc < 5) { advancedfx::Warning("usage: %s camtl movekey <i> <tick>\n", cmd); return; }
		cp.MoveKey(atoi(a3), atoi(a4));
	}
	else if (0 == _stricmp(a, "setval")) {
		if (argc < 6) { advancedfx::Warning("usage: %s camtl setval <i> <ch> <v>\n", cmd); return; }
		cp.SetChannelValue(atoi(a3), atoi(a4), atof(a5));
	}
	else if (0 == _stricmp(a, "editbegin")) cp.BeginCurveValueEdit();
	else if (0 == _stricmp(a, "setvalpreview")) {
		if (argc < 6) { advancedfx::Warning("usage: %s camtl setvalpreview <i> <ch> <v>\n", cmd); return; }
		cp.PreviewChannelValue(atoi(a3), atoi(a4), atof(a5));
	}
	else if (0 == _stricmp(a, "editend")) cp.EndCurveValueEdit();
	else if (0 == _stricmp(a, "editcancel")) cp.CancelCurveValueEdit();
	else if (0 == _stricmp(a, "copy")) { // the timeline's Ctrl+C: the keys at these indices, or add more to them
		static std::vector<int> s_copy;
		const bool more = 0 == _stricmp(a3, "more"); // a console line holds 64 words
		if (!more) s_copy.clear();
		for (int i = more ? 4 : 3; i < argc; ++i) s_copy.push_back(atoi(args->ArgV(i)));
		cp.CopyMarkers(s_copy);
	}
	else if (0 == _stricmp(a, "paste")) {
		if (argc < 4) { advancedfx::Warning("usage: %s camtl paste <tick>\n", cmd); return; }
		cp.PasteMarkers(atoi(a3));
	}
	else if (0 == _stricmp(a, "undo")) cp.UndoCurveEdit();
	else if (0 == _stricmp(a, "redo")) cp.RedoCurveEdit();
	else if (0 == _stricmp(a, "ease")) {
		if (argc < 5) { advancedfx::Warning("usage: %s camtl ease <i> none|in|out|inout\n", cmd); return; }
		Filmmaker::Ease e = Filmmaker::Ease::None;
		if (0 == _stricmp(a4, "in")) e = Filmmaker::Ease::In;
		else if (0 == _stricmp(a4, "out")) e = Filmmaker::Ease::Out;
		else if (0 == _stricmp(a4, "inout")) e = Filmmaker::Ease::InOut;
		cp.SetEaseIndex(atoi(a3), e);
	}
	else if (0 == _stricmp(a, "speed")) {
		if (argc < 5) { advancedfx::Warning("usage: %s camtl speed <i> <0.2..1.0>\n", cmd); return; }
		cp.SetSpeedMulIndex(atoi(a3), (float)atof(a4));
	}
	else if (0 == _stricmp(a, "interp")) {
		if (0 == _stricmp(a3, "linear")) cp.SetInterp(CP::Interp::Linear);
		else if (0 == _stricmp(a3, "cubic") || 0 == _stricmp(a3, "smooth") || 0 == _stricmp(a3, "bezier"))
			cp.SetInterp(CP::Interp::Bezier);
		else cp.CycleInterp();
		// One interpolation, two views: reshape the graph's Bezier handles to the mode just set,
		// so flipping Linear/Smooth here and then opening the graph shows the same curve the
		// camera flies. (Safe no-op when the graph was never seeded.)
		Filmmaker::GraphExpHostRef().MirrorPathInterp(cp.GetInterp() == CP::Interp::Bezier);
	}
	else if (0 == _stricmp(a, "clear")) cp.DeleteAll(true); // remove all keyframes
	else advancedfx::Warning("%s camtl: unknown action '%s'\n", cmd, a);
}

} // namespace Filmmaker
