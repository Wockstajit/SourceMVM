#pragma once

// AimCrosshairHud: a crosshair at where the spectated player is ACTUALLY aiming, instead of at
// screen centre.
//
// WHY THIS EXISTS. Every camera effect we apply -- Smooth View's free-aim cone and smoothing
// lag, the handheld/recoil shake, breathing -- moves the RENDERED camera away from the angles
// the demo recorded. The bullets, however, were fired along the recorded angles and nothing can
// change that. So the moment any of those effects is on, screen centre stops being where rounds
// land, and a centre-locked crosshair is simply lying.
//
// The fix follows the same geometry as the GMod mod (cl_crosshair.lua): project the true aim
// direction into the rendered camera rather than drawing at centre. The crosshair then floats
// around the screen as the camera drifts and keeps marking the real impact direction. This is
// the honest way to have free aim in a demo --
// see [[smoothview-port]] for why re-aiming the bullets, which is the mod's other half, is
// impossible here.
//
// This module owns the projection, the settings and CS2's own centre reticle (`crosshair 0/1`).
// The reticle is drawn by the native UI (Ui/Huds/AimCrosshairHud.cpp), which reads the accessors
// below. It stays in Panorama/ only for its old include path; nothing here uses Panorama.

#include <cstdint>
#include <string>

namespace advancedfx { class ICommandArgs; }

namespace Filmmaker {

// Projects the true recorded aim into the final rendered camera. This deliberately uses the
// two directions directly instead of depending on an engine world-to-screen matrix whose
// storage convention and lifetime vary between view passes. Render thread.
void AimCrosshair_Publish(
	double truePitch, double trueYaw,
	double camPitch, double camYaw, double camRoll,
	double horizontalFovDegrees,
	int viewportWidth, int viewportHeight);

// Marks the aim geometry stale (no demo / not spectating a player). The reticle hides itself
// rather than drawing frozen wherever the last valid frame left it.
void AimCrosshair_Invalidate();

class AimCrosshairHud {
public:
	// Main/UI thread, once per frame from Filmmaker::RunMainThreadFrame: hides CS2's own reticle
	// while ours is up and puts it back after.
	void RunFrame();

	void SetEnabled(bool v);
	void Toggle() { SetEnabled(!m_enabled); }
	bool Enabled() const { return m_enabled; }
	// Enabled, in a view it supports (a demo or the bot practice match, with Smooth View on).
	bool Active() const;

	// Hide CS2's own centre crosshair while ours is up, so there are not two reticles. Off means
	// both are drawn, which is genuinely useful for verifying the offset is doing something.
	void SetHideNative(bool v) { m_hideNative = v; }
	bool HideNative() const { return m_hideNative; }

	void SetSize(double v);   // arm length, px
	double Size() const { return m_size; }
	void SetGap(double v);    // centre gap, px
	double Gap() const { return m_gap; }
	void SetThickness(double v);
	double Thickness() const { return m_thickness; }
	void SetDot(bool v) { m_dot = v; }
	bool Dot() const { return m_dot; }
	void SetColor(int r, int g, int b, int a);
	void GetColor(uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const;
	// Draws a faint marker at screen centre too, so the drift between "where the camera points"
	// and "where the shots go" is directly visible while tuning.
	void SetShowCentre(bool v) { m_showCentre = v; }
	bool ShowCentre() const { return m_showCentre; }
	// Paints the whole overlay translucent red. Answers the one question a reticle that is
	// "positioned correctly but invisible" cannot: is the overlay reaching the screen at all?
	void SetDebugBg(bool v) { m_debugBg = v; }
	bool DebugBg() const { return m_debugBg; }

	// The last projection (AimCrosshair_Publish). Valid: published since the last Invalidate.
	// Front: the aim points into the camera's half-space. sx, sy: screen fractions in [0,1],
	// sy = 1 is UP; only meaningful while front.
	struct Aim { bool valid = false, front = false; double sx = 0.5, sy = 0.5; };
	Aim GetAim() const;

	// `mirv_filmmaker xhair state`.
	std::string DebugStateJson() const;

private:
	bool m_enabled = false;
	bool m_wasEnabled = false; // actually active in a supported game/demo view; owns native reticle
	// One-shot guard: `crosshair` is persisted, so the native reticle is force-restored once per
	// session rather than only on an active->inactive edge. See AimCrosshairHud::RunFrame.
	bool m_restoredNativeOnce = false;
	bool m_hideNative = true;
	bool m_dot = true;
	bool m_showCentre = false;
	bool m_debugBg = false;
	double m_size = 7.0;
	double m_gap = 4.0;
	double m_thickness = 2.0;
	int m_r = 0, m_g = 255, m_b = 120, m_a = 255;
};

AimCrosshairHud& AimCrosshairHudRef();
void AimCrosshair_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd);

} // namespace Filmmaker
