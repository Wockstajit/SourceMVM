#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace advancedfx { class ICommandArgs; }
namespace Filmmaker::SceneKeys { struct TrackData; struct ChannelSpec; struct Value; class SceneKeyframeTrack; }

namespace Filmmaker {

void SceneKeys_RunFrame();
void SceneKeys_Flush();
void SceneKeys_Reassert();
void SceneKeys_ApplyCaptureTick(double tick);
void SceneKeys_AppendTimelineState(std::ostringstream& out);
bool SceneKeys_KeySpan(double& lo, double& hi);
void SceneKeys_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);
// `withCatalog` = false leaves out "catalog" (the property list, ~35 KB, which only changes with
// the language or the map's options): the Camera Editor sends that separately and only on change.
std::string SceneKeys_StateJson(bool withCatalog = true);
std::string SceneKeys_CatalogJson();
std::string SceneKeys_MarkerStateJson();
std::string SceneKeys_ChannelsJson();
int SceneKeys_Revision();
// What the native timeline reads (Ui/Host/ModelSceneKeys.cpp): the selected key ids, when the next undo
// and redo step was made (EditOrderMath.h, 0 none), whether keys were copied, the scene objects that
// have rows, the named values of a property that has them (value, English label), and what a value cell
// shows at `tick`: the key's value there, else the resolved one.
const std::set<int>& SceneKeys_Selected();
uint64_t SceneKeys_UndoStamp();
uint64_t SceneKeys_RedoStamp();
bool SceneKeys_CanPaste();
// 0 saved, 1 a save is due, 2 the last one failed; error is the last edit's or load's, "" none.
int SceneKeys_SaveState(std::string& error);
std::vector<int> SceneKeys_TimelineObjects();
std::vector<std::pair<std::string, std::string>> SceneKeys_Options(const SceneKeys::ChannelSpec& spec);
void SceneKeys_EditableValues(const std::vector<const SceneKeys::ChannelSpec*>& specs, double tick, std::vector<SceneKeys::Value>& out);
// How many properties are switched on, and how many scene keys exist.
int SceneKeys_ArmedCount();
int SceneKeys_KeyCount();

// Scene object rigs (SceneRig.cpp) keep their pose keys and attachments in this track.
const SceneKeys::TrackData& SceneKeys_Data();
// The tick the keys were applied at this frame (the capture tick while rendering).
double SceneKeys_AppliedTick();
// One edit of the track: an undo step (unless a gesture is open), Smooth handles re-solved,
// saved with the demo's project.
void SceneKeys_Edit(const std::function<void(SceneKeys::SceneKeyframeTrack&)>& edit);
// A drag that makes many edits as one undo step; EndGesture(false) abandons them.
void SceneKeys_BeginGesture();
void SceneKeys_EndGesture(bool keep);

} // namespace Filmmaker
