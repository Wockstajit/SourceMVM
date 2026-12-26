#pragma once

// PER-PLAYER DEATH ANIMATIONS, 3D preview: plays a death clip on the Config picker's player-model
// preview (a MapPlayerPreviewPanel, so the real agent of the selected player) instead of a stick
// figure.
//
// How: the preview pawn is an ordinary client pawn (class csgo_previewplayer). Its PARENT-LOCAL
// bone transforms live behind CModelState+0x18 (and a copy at +0x48); the engine builds the world
// bones it draws from them AFTER the late main-thread pump (measured 2026-09-25: a late write to the
// world array at +0x80 never reached the screen, the same write to +0x18 moved the rendered body).
// So every late frame this samples the clip, drives the fifteen ragdoll bones, carries every other
// bone along with its nearest driven ancestor (DeathAnimationsMath::FollowDriven), converts back to
// parent-local and writes the pose.
//
// Bone names come from the pawn's CModel (char* table at +0x168, int16 parents at +0x180) -- neither
// is in the schema, so both are validated before use and the preview simply does nothing if a CS2
// update moves them (`deathanim view` says why).

namespace Filmmaker {

// The clip on the UI's player-model stage (Ui/Host/ModelStage.h), or null/"" / "off" to stop. Restarts the
// clip from frame 0.
void DeathAnimPreview_Set(const char* clip);

// A new panel spawns a new (or recycled) pawn: drop the idle poses captured from the old ones. Not done
// when only the clip changes, because a paused demo leaves the last clip's pose on the pawn.
void DeathAnimPreview_ForgetPawns();

// Holds the preview still `seconds` into its clip; below 0 it plays.
void DeathAnimPreview_SetHold(double seconds);

// Turns the previewed body about the spot it stands on, radians.
void DeathAnimPreview_SetTurn(float radians);

// Seconds into the clip, and how many preview pawns are being posed (0 while none is found).
double DeathAnimPreview_Seconds();
int DeathAnimPreview_Pawns();

// Late main-thread pump (after the client's FRAME_RENDER_PASS handler; see Filmmaker.h).
// `configOpen` false stops the preview: it only exists inside the Config panel's picker, and a
// preview left running would keep posing the Customize modal's character later.
void DeathAnimPreview_RunLateFrame(bool configOpen);

// One-line status for `mirv_filmmaker deathanim view`.
void DeathAnimPreview_PrintStatus();

} // namespace Filmmaker
