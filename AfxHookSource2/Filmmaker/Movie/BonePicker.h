#pragma once

// BONE PICKER: choose the bone an attached Follow Camera rides by pointing at the player.
//
// Opened from the Follow inspector's Mount row on a player target. The demo pauses and the view
// becomes an orbit camera around the player (FollowOrbit): drag to circle them, Distance to move in.
// Every bone of the player's model, and of the gun they hold, is projected onto the view for the
// panel's dots (Movie/FollowBones.h). The other players on screen get a name tag to switch to.
//
//   select   picks a bone of the player, from a dot or the body map
//   selectgun picks a bone of the gun the player holds ("gunbone:<name>" mounts)
//   player   moves the picker to another player, keeping the joint when their model has it
//   preview  shows the attached view: the camera snaps onto the bone with the framing the orbit
//            shows now, so what you see in the overview is what the attached camera holds
//   use      keeps that mount and closes, leaving the follow camera live
//   cancel   restores the follow camera exactly as it was, mount, framing and Live state
//
// Both ways out resume the demo if the picker paused it. Closing the Camera Editor, or the target
// going away, cancels.

#include <string>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

// `mirv_filmmaker follow picker ...`. Main thread.
void BonePicker_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);
// Main thread, once per frame from FollowCamera::RunFrame: cancels when the editor closes or the
// target goes away.
void BonePicker_RunFrame(bool cameraEditorActive);
// The panel's state, bones and their projected dots included while open. Main thread.
std::string BonePicker_StateJson();
bool BonePicker_IsOpen();
// View setup: while the overview shows, the orbit camera is the view.
bool BonePicker_ViewSetup(double& x, double& y, double& z, double& pitch, double& yaw, double& roll, double& fov);

} // namespace Filmmaker
