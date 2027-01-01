#pragma once

// Config › Effects: the card bodies the section (EffectsSection.cpp) draws, and the summaries its list
// and head read. The bodies live in EffectsCards.cpp: Particle packs (ConfigHudEffectsTabJs.h),
// Atmosphere (ConfigHudAtmosphereTabJs.h) and World effects (ConfigHudWorldWarpJs.h), with the same
// rows, ranges and console lines as the Panorama cards.
//
// Built from the shared widgets, the Config › Camera rows (ConfigCameraUi.h) and the Look rows
// (LookUi.h: TintRow, Channels, SubHead, Status, ButtonRow).
//
// Engine-free.

#include "EffectsButtonRow.h"
#include "LookUi.h"

#include "../Model/EffectsModel.h"

#include <string>

namespace Filmmaker {
namespace Ui {
namespace Fx {

constexpr const char* kDot = " \xC2\xB7 ";

// What only lives for this game session, like the Panorama closures' variables: which colour pickers
// are open, the colours they hold, and the last World Effects mode for non-destructive A/B toggles.
// Not saved with the shell.
struct Session {
	bool smokeOpen[2] = { false, false };          // T, CT
	int smokeCustom[2][3] = { { 255, 128, 0 }, { 0, 200, 255 } };
	bool tintOpen = false;
	int tintCustom[3] = { 255, 60, 224 };
	int lastWarpMode = EffectsModel::WarpOff;      // remembers active warp mode across Off->On toggle
};
Session& Local();

// The footer's RESET closes the open pickers (the commands settle everything else).
void CloseAllPickers();

// Each card's Reset: the same lines the Panorama header chip ran, in the same order.
void ResetParticles(PanelCtx& c);
void ResetAtmosphere(PanelCtx& c);
void ResetWorldWarp(PanelCtx& c);

// Whether a card's Reset has anything to do.
bool ParticlesAtDefault(const EffectsModel& m);
bool SmokeLookAtDefault(const EffectsModel& m);
bool AtmosphereAtDefault(const EffectsModel& m);
bool WorldWarpAtDefault(const EffectsModel& m);

// The card switches.
void ToggleParticles(PanelCtx& c);
void ToggleWorldWarp(PanelCtx& c);

void ParticlesCard(PanelCtx& c, Column& col);
void AtmosphereCard(PanelCtx& c, Column& col);
void WorldWarpCard(PanelCtx& c, Column& col);
// Whose settings World effects shows: 0 none (off), 1 Little Planet, 2 Rolling Horizon (Inception's too),
// 3 World Wave, 4 World Fold.
int WarpSettings(const EffectsModel& m);

// The summaries the list and the head read, translated.
std::string ParticlesSummary(const EffectsModel& m);
std::string AtmosphereSummary(const EffectsModel& m);
std::string WorldWarpSummary(const EffectsModel& m);

// The display name of a world effect ("Little Planet"), translated.
const char* WarpName(int mode);

} // namespace Fx
} // namespace Ui
} // namespace Filmmaker
