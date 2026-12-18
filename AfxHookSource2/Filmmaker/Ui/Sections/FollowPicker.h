#pragma once

// The Bone Picker of Camera › Follow (Movie/BonePicker.h): names for skeleton bones and gun points, and
// the overlay that draws the player's skeleton over the game picture and takes the clicks. The
// inspector half (view, point, player, distance, Play / Cancel / Use) lives in FollowSection.cpp.
//
// Engine-free.

#include "../UiSection.h"

#include <string>

namespace Filmmaker {
namespace Ui {

// "bone:hand_R" -> "hand_R", "gun:muzzle_flash" -> "muzzle_flash"; anything else -> "".
std::string FollowBoneMountName(const std::string& id);
std::string FollowGunMountName(const std::string& id);

// A skeleton joint in words: "arm_upper_L" -> "Upper arm · left". shortForm leaves the side out.
std::string FollowBoneLabel(const std::string& name, bool shortForm = false);
// The joints a camera usually rides (no twist or helper bones, no fingers).
bool FollowBoneIsCommon(const std::string& name);
// A gun point in words: "weapon" -> "Gun body", "muzzle_flash" -> "Muzzle flash".
std::string FollowGunLabel(const std::string& id);
std::string FollowGunPointLabel(const FollowModel::Picker::GunPoint& point);

// Team colours of the picker and its status row (2 T, 3 CT, else neutral), and the gun's cyan.
ImU32 FollowTeamColor(int team);
ImU32 FollowGunColor();

// Draws the picker over `view` (the game picture's rect) and acts on clicks, drags and the wheel,
// sending `mirv_filmmaker follow picker ...` lines. Does nothing while the picker is closed. The shell
// calls it once a frame after the panels (Section::Overlay) with Shell::GameRect().
void FollowPickerOverlay(PanelCtx& c, const Rect& view);

} // namespace Ui
} // namespace Filmmaker
