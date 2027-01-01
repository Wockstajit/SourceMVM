#pragma once

// Runtime actor animation playback for CS2:
//  - Live local-player animation playback & third-person preview
//  - Independent multi-actor bot animation playback during Bot Takes passes
//  - 3D MapPlayerPreviewPanel preview inside the Animation Picker
//  - Synchronized demo-companion (.mvmanimseq) playback during GOTV demos

#include "ActorAnimationsMath.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Filmmaker::ActorAnim {

// Starts reading the animation pack (about 100 MB) on a worker thread, once. Called while a private
// match loads, so that its first use does not stop the game.
void Preload();

// The pack is in memory after this: waits for Preload, or reads it here. Not for a demo without takes,
// which has no use for it.
bool EnsureLoaded();
const Library &GetLibrary();

// Catalog JSON array: [[id, displayName, categoryIdx, durationSec, loopable, rootMotion], ...]
std::string CatalogJson();

// Live local-player animation playback (works in third-person preview and during recording).
bool PlayLocal(const Cue &cue);
void StopLocal();
// No match or demo is on screen: forget the player's clip, everyone's walk and the models that went with the map.
void LeaveMap();
bool LocalActive();
std::string LocalClip();

// Alyx walking (ActorLegsMath.h): whether characters that move get Half-Life: Alyx legs this frame. CS2
// keeps their upper body, so aiming, shooting and reloading stay its own. Fed every frame by Takes, which
// knows whether this is a private match, a recorded take or somebody's demo.
void SetLegs(bool on);
// One line per character: speed, direction, weight, planted feet.
std::string LegsStatus();

// Multi-actor performer tracks (live private match playback).
void ClearPerformers();
void SetPerformer(uint64_t steamId, int delayTicks, bool placedActor, const std::vector<Cue> &cues, int controllerSlot = -1);
void SetSceneElapsed(double elapsedSec, bool running);

// The clip on the UI's player-model stage (Ui/Host/ModelStage.h).
void SetPreview(const std::string &clipId, float speed, bool loop, float startTime, float duration);
void StopPreview();
// Holds the preview still `seconds` into its clip; below 0 it plays.
void SetPreviewHold(double seconds);
// Turns the previewed model about its own upright, radians.
void SetPreviewTurn(float radians);
// Seconds into the clip, and how many preview pawns are wearing the pose.
double PreviewSeconds();
int PreviewPawns();

// Demo companion sequence save/load (reproduces custom animations during GOTV demo playback).
bool SaveCompanionForDemo(const std::string &demoName, const CompanionSequence &seq);
bool LoadCompanionForDemo(const std::string &demoName);
void ClearCompanion();
bool CompanionLoaded();
std::string CompanionStatus();

// Late-frame skeleton pose pass: runs on main thread AFTER AnimGraph2 (Filmmaker::RunMainThreadLateFrame).
void RunLateFrame(bool panelOpen);
// Post-frame / post-view-setup pose re-assertion (Filmmaker::RunMainThreadPostFrame).
void RunPostFrame(bool panelOpen);

// How fast the local player really moves along the ground (inches per second), fed every frame by Takes.
// A full-body walk with a pace of its own (a patrol) runs at that speed over the clip's root speed, and
// DesiredLocalMaxSpeed holds the player to it; -1 leaves sv_maxspeed alone.
void SetLocalSpeed(float speed);
void SetLocalSpeedScale(float speed);
float LocalSpeedScale();
void SetLocalEquippedWeaponClass(uint8_t weaponClass);
bool SampleLocalRootVelocity(float outLocalVelXY[2]);
float DesiredLocalMaxSpeed();

// What hangs off the local pawn (weapons, holsters) and which bone each is nearest, for `takes anim attach`.
std::string DumpAttachments();

// Test switches for tracking down draw problems: see ActorAnimations.cpp.
void SetDebug(int mask, int mod, int k);

// Status summary for `mirv_filmmaker takes anim status`.
std::string StatusLine();

} // namespace Filmmaker::ActorAnim
