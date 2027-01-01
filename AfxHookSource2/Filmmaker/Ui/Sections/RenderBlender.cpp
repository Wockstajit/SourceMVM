// Render: the BLENDER EXPORT tab inside the in-game Export / Render workspace.
// Controls `mirv_filmmaker render blender ...` (Render/RenderBlender.cpp) and integrates directly
// with the workspace's RANGE, CAMERA, and output folder for a clean above-the-fold export red route.

#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>

namespace Filmmaker {
namespace Ui {
namespace RenderParts {

void BlenderGroup(PanelCtx& c, Column& col, Local& local) {
	const RenderModel& r = c.m.render;
	const RenderModel::Blender& b = r.blender;

	const char* summary = b.running ? Fmt("%d%%", b.percent)
		: (b.mode == 0 ? T("Current map") : (b.mode == 1 ? T("Selected area") : T("Demo sequence")));
	if (!Group(c, col, "render.blender", T("BLENDER EXPORT"), true, summary)) return;

	// ---- 1. Export target mode
	{
		const char* const modeLabels[3] = { T("Current map"), T("Selected area"), T("Demo sequence") };
		static const char* const modeTokens[3] = { "map", "area", "demo" };
		int mode = std::clamp(b.mode, 0, 2);
		if (ChoiceRow("bl.mode", col, T("Export"), modeLabels, 3, mode, !b.running))
			c.act.Run("mirv_filmmaker render blender mode %s", modeTokens[mode]);
		Tooltip(T("Current map: full map .blend. Selected area: cropped around an in-game 3D box (preserving lighting/sky). Demo sequence: captures the active range and camera into an editable .blend."));
	}

	// ---- 2. Pre-flight context & blocker diagnostics (above the fold)
	{
		const char* mapText = b.mapName.empty() ? T("No map loaded") : b.mapName.c_str();
		Readout(col, T("MAP"), mapText, b.mapName.empty() ? Ink::Warn : Ink::Strong);
		const char* camText = CameraLabel(r.cameraSource);
		if (b.mode == 2) {
			if (r.resOk) {
				const char* rangeText = Fmt("%s \xE2\x86\x92 %s  \xC2\xB7  %s", Digits(r.resStart), Digits(r.resEnd - 1), camText);
				Readout(col, T("SEQUENCE"), rangeText, Ink::Strong, false, true);
			} else {
				if (NoticeBanner("bl.range", col, NoticeTone::Warn, T("SEQUENCE"),
					T("Set In and Out on the Shot tab"), T("Shot"), ButtonKind::Plain))
					ShowGroup(c, "render.range");
			}
		}
		if (!r.out.folder.empty()) {
			PathReadoutRow(col, "bl.dest", T("Folder"), r.out.folder, Ink::Muted, r.openPath,
				r.out.folderStatus != RenderModel::Output::FolderStatus::InvalidSyntax
				&& r.out.folderStatus != RenderModel::Output::FolderStatus::MissingRoot);
		}
	}
	if (!b.lastError.empty()) {
		NoticeBanner("bl.err", col, NoticeTone::Danger, b.phase.empty() ? T("BLENDER EXPORT") : b.phase.c_str(),
			b.lastError.c_str());
	} else if (!b.toolsReady && !b.toolsNote.empty()) {
		NoticeBanner("bl.tools", col, NoticeTone::Warn, T("Unavailable"), b.toolsNote.c_str());
	}

	// ---- 3. Selected map area controls (spatially stable; active preview uses Toggled, never Primary)
	{
		SubCaption(col, T("SELECTED MAP AREA"));
		const char* const scopeLabels[3] = { T("Shot"), T("Selected area"), T("Full map") };
		static const char* const scopeTokens[3] = { "shot", "area", "full" };
		int scope = std::clamp(b.mapScope, 0, 2);
		if (ChoiceRow("bl.scope", col, T("Map"), scopeLabels, 3, scope, !b.running && b.mode == 2))
			c.act.Run("mirv_filmmaker render blender scope %s", scopeTokens[scope]);
		Tooltip(T("Shot follows the camera. Selected area uses the box even when its preview is hidden. Full map skips cropping."));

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
			b.areaPreview ? ButtonKind::Toggled : ButtonKind::Plain, areaEditable))
			c.act.Run("mirv_filmmaker render blender area preview %d", b.areaPreview ? 0 : 1);
		Tooltip(T("Draws a 3D bounding box directly in the CS2 viewport showing the exact area that will be exported."));

		float rad = b.areaRadius;
		SliderSpec spec;
		spec.min = 4.0f; spec.max = 120.0f; spec.step = 1.0f;
		spec.hasDefault = true; spec.defaultValue = 24.0f;
		if (SliderRow("bl.radius", col, T("Area radius"), rad, spec, Fmt("%.0f m", rad), areaEditable))
			c.act.Run("mirv_filmmaker render blender area radius %.1f", rad);
		Tooltip(T("Half-width of the exported map area in metres. Surrounding skybox and lighting contributors are preserved automatically."));

		if (b.areaCenterSet) {
			WrapText(col, FontRole::NumSmall, Fmt("Center (%.0f, %.0f, %.0f)  \xC2\xB7  Box %.0fm \xC3\x97 %.0fm",
				b.areaCenter[0], b.areaCenter[1], b.areaCenter[2], b.areaRadius * 2.0f, b.areaRadius * 2.0f), Ink::Muted);
		}
	}

	// ---- 4. Primary CTA above the fold: Export to Blender / Cancel + Render area in-game
	{
		col.Gap(Metric::SpaceXs);
		const Rect row = col.Row(Surf().controlH);
		const float gap = S(6.0f);
		const float nativeW = ButtonWidth(T("Render area in-game"));
		const float goW = std::max(S(110.0f), row.W() - nativeW - gap);
		const bool needsCenter = (b.mode == 1 || (b.mode == 2 && b.mapScope == 1)) && !b.areaCenterSet;
		const bool needsRange = b.mode == 2 && !r.resOk;
		const bool canExport = b.running
			? !local.blenderCancelRequested
			: (b.toolsReady && !b.mapName.empty() && !r.jobActive && !needsCenter && !needsRange);
		const ButtonKind goKind = b.running
			? (local.blenderCancelRequested ? ButtonKind::Danger : ButtonKind::DangerFill)
			: ButtonKind::Primary;
		if (Button("bl.start", Rect(row.min.x, row.min.y, row.min.x + goW, row.max.y),
			b.running ? T("Cancel Blender export") : T("Export to Blender"), goKind, canExport)) {
			if (b.running) {
				local.blenderCancelRequested = true;
				c.act.Run("mirv_filmmaker render blender cancel");
			} else {
				c.act.Run("mirv_filmmaker render blender start");
			}
		}
		const char* tip = b.running
			? (b.phase.empty() ? T("Cancel Blender export") : b.phase.c_str())
			: (!b.toolsReady && !b.toolsNote.empty() ? b.toolsNote.c_str()
				: (b.mapName.empty() ? T("No map loaded")
					: (r.jobActive ? T("RENDER \xC2\xB7 RUNNING")
						: (needsCenter ? T("Set area from camera before exporting.")
							: (needsRange ? T("Set In and Out on the Shot tab")
								: T("Builds a ready-to-open, editable .blend project using cached CS2 map assets."))))));
		Tooltip(tip);

		const bool canNative = !r.jobActive && !b.running;
		if (Button("bl.native", Rect(row.max.x - nativeW, row.min.y, row.max.x, row.max.y),
			T("Render area in-game"), ButtonKind::Plain, canNative))
			c.act.Run("mirv_filmmaker render blender rendernative");
		Tooltip(T("Renders the current camera and selected range directly through CS2's native renderer for comparison or standalone output."));
	}

	// ---- 5. Determinate progress, wall-clock ETA & completed-export 1-click Open / Copy
	if (b.running) {
		const int pct = std::clamp(b.percent, 0, 100);
		Filmmaker::Ui::ProgressBarRow(col, (float)pct / 100.0f, Fmt("%d%%", pct),
			local.blenderCancelRequested ? Ink::Warn : PrimaryAccent().base);
		std::string statusLine = b.phase;
		if (local.blenderStartTime > 0.0 && pct >= 3 && pct < 100) {
			const double elapsed = ImGui::GetTime() - local.blenderStartTime;
			if (elapsed >= 1.5) {
				const double eta = elapsed * (double)(100 - pct) / (double)pct;
				if (!statusLine.empty()) statusLine += "  \xC2\xB7  ";
				statusLine += TF("render ~{0} left", Duration(eta));
			}
		}
		if (!statusLine.empty()) WrapText(col, FontRole::NumSmall, statusLine.c_str(), Ink::Strong);
	} else if (!b.phase.empty() && b.lastError.empty()) {
		NoteRow(col, b.phase.c_str(), Ink::Ok);
	}
	if (!b.lastOutput.empty()) {
		PathReadoutRow(col, "bl.lastout", T("LAST EXPORT"), b.lastOutput, Ink::Ok, r.openPath, true);
	}

	// ---- 6. Tier-2 Progressive Disclosure: Scene & Quality + Asset Cache (folded by default)
	{
		const char* const engineLabels[2] = { T("Cycles GPU"), T("EEVEE") };
		const char* const resLabels[5] = { T("Game"), "960\xC3\x97" "540", "640\xC3\x97" "360", "720p", "1080p" };
		const char* const qualLabels[3] = { T("Preview (1K)"), T("Balanced (2K)"), T("Full (4K)") };
		const int eng = std::clamp(b.engine, 0, 1);
		const int res = std::clamp(b.resPreset, 0, 4);
		const int qual = std::clamp(b.quality, 0, 2);
		const char* qualSummary = Fmt("%s \xC2\xB7 %s \xC2\xB7 %d fps", engineLabels[eng], resLabels[res], b.fps);
		SectionHeader("bl.quality", col, T("SCENE & QUALITY"), local.blenderQualityOpen, qualSummary);
		if (local.blenderQualityOpen) {
			static const char* const engineTokens[2] = { "cycles", "eevee" };
			int engPick = eng;
			if (ChoiceRow("bl.engine", col, T("Engine"), engineLabels, 2, engPick, !b.running))
				c.act.Run("mirv_filmmaker render blender engine %s", engineTokens[engPick]);

			static const char* const resTokens[5] = { "game", "540p", "360p", "720p", "1080p" };
			int resPick = res;
			if (ChoiceRow("bl.res", col, T("Resolution"), resLabels, 5, resPick, !b.running))
				c.act.Run("mirv_filmmaker render blender res %s", resTokens[resPick]);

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

			static const char* const qualTokens[3] = { "preview", "balanced", "full" };
			int qualPick = qual;
			if (ChoiceRow("bl.qual", col, T("Texture quality"), qualLabels, 3, qualPick, !b.running))
				c.act.Run("mirv_filmmaker render blender quality %s", qualTokens[qualPick]);

			bool pack = b.packTextures;
			if (SwitchRow("bl.pack", col, T("Pack textures & assets"), pack, nullptr, !b.running))
				c.act.Run("mirv_filmmaker render blender pack %d", pack ? 1 : 0);
			Tooltip(T("Embeds textures, lightmaps, and smoke atlases inside the .blend file so it opens anywhere."));

			bool cmp = b.matchComparison;
			if (SwitchRow("bl.cmp", col, T("Export matching comparison renders"), cmp, nullptr, !b.running))
				c.act.Run("mirv_filmmaker render blender compare %d", cmp ? 1 : 0);
			Tooltip(T("Also renders matching Blender and native CS2 frames so you can inspect visual accuracy side by side."));

			if (!b.cacheDir.empty()) {
				PathReadoutRow(col, "bl.cache", T("ASSET CACHE"), b.cacheDir, Ink::Muted, r.openPath, true);
			}
		}
	}
}

} // namespace RenderParts
} // namespace Ui
} // namespace Filmmaker
