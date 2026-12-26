// Render: the BLENDER EXPORT group inside the in-game Export / Render workspace.
// Controls `mirv_filmmaker render blender ...` (Render/RenderBlender.cpp) and integrates directly
// with the workspace's RANGE and CAMERA settings for zero-configuration export.

#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>

namespace Filmmaker {
namespace Ui {
namespace RenderParts {

void BlenderGroup(PanelCtx& c, Column& col) {
	const RenderModel& r = c.m.render;
	const RenderModel::Blender& b = r.blender;

	const char* summary = b.running ? Fmt("%d%%", b.percent)
		: (b.mode == 0 ? T("Current map") : (b.mode == 1 ? T("Selected area") : T("Demo sequence")));
	if (!Group(c, col, "render.blender", T("BLENDER EXPORT"), false, summary)) return;

	// ---- Export target mode
	{
		const char* const modeLabels[3] = { T("Current map"), T("Selected area"), T("Demo sequence") };
		static const char* const modeTokens[3] = { "map", "area", "demo" };
		int mode = std::clamp(b.mode, 0, 2);
		if (ChoiceRow("bl.mode", col, T("Export"), modeLabels, 3, mode, !b.running))
			c.act.Run("mirv_filmmaker render blender mode %s", modeTokens[mode]);
		Tooltip(T("Current map: full map .blend. Selected area: cropped around an in-game 3D box (preserving lighting/sky). Demo sequence: captures the active range and camera into an editable .blend."));
	}

	// ---- Context readout: active map, camera perspective, and range
	{
		const char* mapText = b.mapName.empty() ? T("No map loaded") : b.mapName.c_str();
		Readout(col, T("MAP"), mapText, b.mapName.empty() ? Ink::Warn : Ink::Strong);
		const char* camText = CameraLabel(r.cameraSource);
		if (b.mode == 2) {
			const char* rangeText = r.resOk
				? Fmt("%s \xE2\x86\x92 %s  \xC2\xB7  %s", Digits(r.resStart), Digits(r.resEnd - 1), camText)
				: Fmt("%s  \xC2\xB7  %s", T("Set In and Out on the Shot tab"), camText);
			Readout(col, T("SEQUENCE"), rangeText, r.resOk ? Ink::Strong : Ink::Warn);
		}
	}

	// ---- Selected map area controls (always visible per workspace rule; relevant controls enabled for Area / Demo)
	{
		SubCaption(col, T("SELECTED MAP AREA"));
		if (b.mode == 2) {
			const char* const scopeLabels[3] = { T("Shot"), T("Selected area"), T("Full map") };
			static const char* const scopeTokens[3] = { "shot", "area", "full" };
			int scope = std::clamp(b.mapScope, 0, 2);
			if (ChoiceRow("bl.scope", col, T("Map"), scopeLabels, 3, scope, !b.running))
				c.act.Run("mirv_filmmaker render blender scope %s", scopeTokens[scope]);
			Tooltip(T("Shot follows the camera. Selected area uses the box even when its preview is hidden. Full map skips cropping."));
		}
		const bool areaEditable = !b.running && (b.mode == 1 || (b.mode == 2 && b.mapScope == 1));
		const Rect row = col.Row(Surf().controlH);
		const float gap = S(6.0f);
		const float halfW = (row.W() - gap) * 0.5f;
		if (Button("bl.here", Rect(row.min.x, row.min.y, row.min.x + halfW, row.max.y),
			T("Set area from camera"), ButtonKind::Plain, areaEditable))
			c.act.Run("mirv_filmmaker render blender area here");
		Tooltip(T("Centers the export bounding box at your current camera position and turns on the live 3D wireframe preview."));
		if (Button("bl.preview", Rect(row.min.x + halfW + gap, row.min.y, row.max.x, row.max.y),
			b.areaPreview ? T("Hide area preview") : T("Preview area in-game"),
			b.areaPreview ? ButtonKind::Primary : ButtonKind::Plain, areaEditable))
			c.act.Run("mirv_filmmaker render blender area preview %d", b.areaPreview ? 0 : 1);
		Tooltip(T("Draws a 3D bounding box directly in the CS2 viewport showing the exact area that will be exported."));

		float rad = b.areaRadius;
		SliderSpec spec;
		spec.min = 4.0f; spec.max = 120.0f; spec.step = 1.0f;
		if (SliderRow("bl.radius", col, T("Area radius"), rad, spec, Fmt("%.0f m", rad), areaEditable))
			c.act.Run("mirv_filmmaker render blender area radius %.1f", rad);
		Tooltip(T("Half-width of the exported map area in metres. Surrounding skybox and lighting contributors are preserved automatically."));

		if (b.areaCenterSet) {
			NoteRow(col, Fmt("Center (%.0f, %.0f, %.0f)  \xC2\xB7  Box %.0fm \xC3\x97 %.0fm",
				b.areaCenter[0], b.areaCenter[1], b.areaCenter[2], b.areaRadius * 2.0f, b.areaRadius * 2.0f), Ink::Muted);
		}
	}

	// ---- Engine, Resolution, FPS, Lighting, Quality, Packing & Comparison
	{
		SubCaption(col, T("SCENE & QUALITY"));
		const char* const engineLabels[2] = { T("Cycles GPU"), T("EEVEE") };
		static const char* const engineTokens[2] = { "cycles", "eevee" };
		int eng = std::clamp(b.engine, 0, 1);
		if (ChoiceRow("bl.engine", col, T("Engine"), engineLabels, 2, eng, !b.running))
			c.act.Run("mirv_filmmaker render blender engine %s", engineTokens[eng]);

		const char* const resLabels[5] = { T("Game"), "960\xC3\x97" "540", "640\xC3\x97" "360", "720p", "1080p" };
		static const char* const resTokens[5] = { "game", "540p", "360p", "720p", "1080p" };
		int res = std::clamp(b.resPreset, 0, 4);
		if (ChoiceRow("bl.res", col, T("Resolution"), resLabels, 5, res, !b.running))
			c.act.Run("mirv_filmmaker render blender res %s", resTokens[res]);

		static const char* const fpsLabels[4] = { "30", "60", "64", "120" };
		static const int fpsValues[4] = { 30, 60, 64, 120 };
		int fpsIdx = 2;
		for (int i = 0; i < 4; ++i) if (b.fps == fpsValues[i]) fpsIdx = i;
		if (ChoiceRow("bl.fps", col, T("FPS"), fpsLabels, 4, fpsIdx, !b.running))
			c.act.Run("mirv_filmmaker render blender fps %d", fpsValues[fpsIdx]);

		const char* const lightLabels[3] = { T("Baked + Probes"), T("Authored"), T("Basic") };
		static const char* const lightTokens[3] = { "baked", "authored", "basic" };
		int light = std::clamp(b.lighting, 0, 2);
		if (ChoiceRow("bl.light", col, T("Lighting"), lightLabels, 3, light, !b.running))
			c.act.Run("mirv_filmmaker render blender lighting %s", lightTokens[light]);

		const char* const qualLabels[3] = { T("Preview (1K)"), T("Balanced (2K)"), T("Full (4K)") };
		static const char* const qualTokens[3] = { "preview", "balanced", "full" };
		int qual = std::clamp(b.quality, 0, 2);
		if (ChoiceRow("bl.qual", col, T("Texture quality"), qualLabels, 3, qual, !b.running))
			c.act.Run("mirv_filmmaker render blender quality %s", qualTokens[qual]);

		bool pack = b.packTextures;
		if (SwitchRow("bl.pack", col, T("Pack textures & assets"), pack, nullptr, !b.running))
			c.act.Run("mirv_filmmaker render blender pack %d", pack ? 1 : 0);
		Tooltip(T("Embeds textures, lightmaps, and smoke atlases inside the .blend file so it opens anywhere."));

		bool cmp = b.matchComparison;
		if (SwitchRow("bl.cmp", col, T("Export matching comparison renders"), cmp, nullptr, !b.running))
			c.act.Run("mirv_filmmaker render blender compare %d", cmp ? 1 : 0);
		Tooltip(T("Also renders matching Blender and native CS2 frames so you can inspect visual accuracy side by side."));
	}

	// ---- Actions: Export to Blender / Cancel + Render same area in-game
	{
		col.Gap(4.0f);
		const Rect row = col.Row(Surf().controlH);
		const float gap = S(6.0f);
		const float nativeW = ButtonWidth(T("Render area in-game"));
		const float goW = std::max(S(110.0f), row.W() - nativeW - gap);
		const bool needsCenter = (b.mode == 1 || (b.mode == 2 && b.mapScope == 1)) && !b.areaCenterSet;
		const bool canExport = b.running || (b.toolsReady && !b.mapName.empty() && !r.jobActive && !needsCenter
			&& (b.mode != 2 || r.resOk));
		if (Button("bl.start", Rect(row.min.x, row.min.y, row.min.x + goW, row.max.y),
			b.running ? T("Cancel Blender export") : T("Export to Blender"),
			b.running ? ButtonKind::Danger : ButtonKind::Primary, canExport))
			c.act.Run(b.running ? "mirv_filmmaker render blender cancel" : "mirv_filmmaker render blender start");
		Tooltip(needsCenter ? T("Set area from camera before exporting.")
			: T("Builds a ready-to-open, editable .blend project using cached CS2 map assets."));

		const bool canNative = !r.jobActive && !b.running;
		if (Button("bl.native", Rect(row.max.x - nativeW, row.min.y, row.max.x, row.max.y),
			T("Render area in-game"), ButtonKind::Plain, canNative))
			c.act.Run("mirv_filmmaker render blender rendernative");
		Tooltip(T("Renders the current camera and selected range directly through CS2's native renderer for comparison or standalone output."));
	}

	// ---- Progress, cache & status / error reporting
	if (b.running) {
		ProgressRow(col, (float)std::clamp(b.percent, 0, 100) / 100.0f, Fmt("%d%%", b.percent));
	}
	if (!b.phase.empty()) {
		NoteRow(col, b.phase.c_str(), b.running ? Ink::Strong : (b.lastError.empty() ? Ink::Ok : Ink::Danger));
	}
	if (!b.lastError.empty()) {
		NoteRow(col, b.lastError.c_str(), Ink::Danger);
	} else if (!b.toolsReady) {
		NoteRow(col, b.toolsNote.c_str(), Ink::Warn);
	}
	if (!b.lastOutput.empty()) {
		Readout(col, T("LAST EXPORT"), TailPath(b.lastOutput, 48).c_str(), Ink::Ok, true);
	}
	if (!b.cacheDir.empty()) {
		Readout(col, T("ASSET CACHE"), TailPath(b.cacheDir, 48).c_str(), Ink::Muted, true);
	}
}

} // namespace RenderParts
} // namespace Ui
} // namespace Filmmaker
