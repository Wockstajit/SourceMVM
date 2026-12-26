// CS2's native UI host. See NativeUiHost.h and Docs/ui/native-ui.md.

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "NativeUiHost.h"

#include "UiEconImages.h"
#include "ModelStage.h"
#include "UiFontFiles.h"
#include "UiInput.h"
#include "UiLanguageTable.h"
#include "UiModelFill.h"
#include "UiRenderDx11.h"
#include "UiLayoutSetting.h"
#include "UiShellSettings.h"

#include "../UiActions.h"
#include "../UiDraw.h"
#include "../UiFonts.h"
#include "../UiSection.h"   // kGameViewWindow
#include "../UiShell.h"
#include "../UiText.h"
#include "../UiTheme.h"
#include "../UiWidgets.h"

#include "../../Debug/MvmDebugLog.h"
#include "../../Filmmaker.h"                 // MovieHud_Visible
#include "../../Localization/Localization.h"
#include "../../MouseCapture.h"
#include "../../MvmTest.h"                   // MvmTest_CanUseMenu: the Live context
#include "../../WorldReady.h"                // nothing of ours over a loading screen
#include "../../SceneEditor/SceneEditor.h"   // its own cursor while it is on (G flies)
#include "../../Takes/Takes.h"               // JoinedMatch: past the team choice
#include "../../Movie/CameraPath.h"          // MarkerHud visibility & preview HUD hide
#include "../../Movie/GameHudView.h"         // Crosshair & ViewportDebug visibility
#include "../../Movie/GraphExpHost.h"        // the graph model for the timeline's Graph view
#include "../../Movie/HudBlackout.h"         // F8 blackout hides all overlays
#include "../../Movie/ParticleFx.h"          // FxDebugHud visibility
#include "../../Panorama/AimCrosshairHud.h"  // CrosshairHud visibility
#include "../../Panorama/PanoramaPerfProbe.h"// Param-update latency instrumentation
#include "../../Render/RenderSessionDriver.h"// Chrome hidden while recording
#include "../../Render/WorkspacePreview.h"
#include "../../Render/RenderBlender.h"
#include "../../Window/WindowResize.h"
#include "../../../RenderSystemDX11Hooks.h"  // AfxStreams_RecordingCapturesAfterUi
#include "../../../UiInputGate.h"            // CS2's pause menu: our UI hides under it
#include "../../../WindowInputHooks.h"

#include "../../../../Shared/AfxConsole.h"
#include "../../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

struct Host {
	ImGuiContext* context = nullptr;
	std::unique_ptr<ImFontAtlas> atlas;
	Ui::Shell shell;
	Ui::ShellState state;
	Ui::Model model;
	Ui::Actions actions;

	bool stateLoaded = false;
	Ui::Layout syncedLayout = Ui::Layout::Studio;

	Ui::FontSources fonts;
	std::string fontFolder;
	bool fontsRead = false;
	bool fontsDirty = true;
	bool atlasBuilt = false;
	int atlasBuilds = 0;
	uint32_t fontDeviceEpoch = 0;

	// Async atlas rebuild worker (keeps UI scale / glyph rebuilds off the main thread).
	std::thread atlasWorker;
	std::mutex atlasMutex;
	bool atlasBuilding = false;
	bool atlasReady = false;
	bool atlasBuildWanted = false;
	unsigned long long atlasBuildMs = 0;
	Ui::FontBuildResult atlasPending;

	float wantedAtlasScale = 0.0f;
	unsigned long long scaleChangedMs = 0;
	float shownScale = 1.0f;
	bool scaleInit = false;
	int lastClientH = 0;

	~Host() {
		if (atlasWorker.joinable()) atlasWorker.join();
	}

	uint64_t languageEpoch = 0;
	bool languageLoaded = false;
	std::string language;

	LARGE_INTEGER lastQpc = {};
	uint64_t mainFrames = 0;
	uint32_t lastVertices = 0, lastCmds = 0;
	float scale = 1.0f;

	unsigned savedRevision = 0;
	unsigned long long changedMs = 0;

	bool lastVisible = false;
	bool lastFramed = false;
	bool hadActiveFrame = false;
	bool publishedEmpty = false;
	std::vector<Ui::PanelRect> panels;
	std::string clipboard;
};

Host& H() {
	static Host h;
	return h;
}

std::atomic<bool> g_visible{ false };
// The answers to NativeUi_Up / EditorUp / ConfigUp for the other threads (see NativeUiHost.h).
std::atomic<bool> g_open{ false };
std::atomic<bool> g_inDemo{ false };
// The Live context (an offline private match, MvmTest_CanUseMenu) and its mouse: the UI holds it
// (true) or the mouse aims the player (false). Live shows Config's sections only, whatever workspace
// was last picked in a demo.
std::atomic<bool> g_inLive{ false };
std::atomic<bool> g_liveCursor{ false };
// `mvm_test start <map>`: open once the match is up. AfterLoad first waits for the old map to go.
enum OpenWhenLive : int { kNoOpen = 0, kAfterLoad, kOnceIn };
std::atomic<int> g_openWhenLive{ kNoOpen };
std::atomic<int> g_workspace{ 0 };

void SyncFlags() {
	const Host& h = H();
	g_open.store(h.state.open, std::memory_order_relaxed);
	g_workspace.store((int)h.state.workspace, std::memory_order_relaxed);
}

bool DemoPlaying() {
	if (!g_pEngineToClient) return false;
	if (auto demo = g_pEngineToClient->GetDemoFile()) return demo->IsPlayingDemo() || demo->IsDemoPaused();
	return false;
}

// The engine names the level and reports a demo seconds before the loading screen is gone, so neither
// counts until the world shows (WorldReady.h).
Ui::ShellModel::Context CurrentContext() {
	if (!WorldReady()) return Ui::ShellModel::Context::None;
	if (DemoPlaying()) return Ui::ShellModel::Context::Demo;
	if (MvmTest_CanUseMenu() && Takes::JoinedMatch()) return Ui::ShellModel::Context::Live; // not over the team choice
	return Ui::ShellModel::Context::None;
}

// Live: who has the mouse. The Scene Editor keeps its own flag while it is on (G there switches
// between its cursor and flying), so the two never disagree.
bool LiveCursorEffective() {
	if (SceneEditor::Enabled()) return SceneEditor::WantsCursor();
	return g_liveCursor.load(std::memory_order_relaxed);
}

const char* LayoutName(Ui::Layout l) { return l == Ui::Layout::Viewfinder ? "viewfinder" : "studio"; }

void EnsureStateLoaded() {
	Host& h = H();
	if (h.stateLoaded) return;
	h.stateLoaded = true;
	Ui::LoadShellState(h.state);
	h.state.layout = UiLayout_Viewfinder() ? Ui::Layout::Viewfinder : Ui::Layout::Studio;
	h.syncedLayout = h.state.layout;
	h.savedRevision = h.state.revision;
	SyncFlags();
	MvmDebugLog_LinefAlways("nativeui", "state loaded: open=%d workspace=%s layout=%s uiSize=%.2f", h.state.open ? 1 : 0,
		Ui::WorkspaceId(h.state.workspace), LayoutName(h.state.layout), h.state.uiSize);
}

// ---- clipboard (IMGUI_DISABLE_WIN32_FUNCTIONS: the host provides it)

const char* GetClipboard(ImGuiContext*) {
	Host& h = H();
	h.clipboard.clear();
	if (!OpenClipboard(nullptr)) return "";
	if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
		if (const wchar_t* w = static_cast<const wchar_t*>(GlobalLock(data))) {
			const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
			if (n > 1) {
				h.clipboard.resize((size_t)n);
				WideCharToMultiByte(CP_UTF8, 0, w, -1, &h.clipboard[0], n, nullptr, nullptr);
				h.clipboard.resize((size_t)n - 1);
			}
			GlobalUnlock(data);
		}
	}
	CloseClipboard();
	return h.clipboard.c_str();
}

void SetClipboard(ImGuiContext*, const char* text) {
	if (!text || !OpenClipboard(nullptr)) return;
	EmptyClipboard();
	const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
	if (n > 0) {
		if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (size_t)n * sizeof(wchar_t))) {
			if (wchar_t* w = static_cast<wchar_t*>(GlobalLock(mem))) {
				MultiByteToWideChar(CP_UTF8, 0, text, -1, w, n);
				GlobalUnlock(mem);
				if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
			} else {
				GlobalFree(mem);
			}
		}
	}
	CloseClipboard();
}

void EnsureContext() {
	Host& h = H();
	if (h.context) {
		ImGui::SetCurrentContext(h.context);
		return;
	}
	IMGUI_CHECKVERSION();
	h.atlas = std::make_unique<ImFontAtlas>();
	h.context = ImGui::CreateContext(h.atlas.get());
	ImGui::SetCurrentContext(h.context);
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.LogFilename = nullptr;
	io.BackendPlatformName = "sourcemvm_cs2";
	io.BackendRendererName = "sourcemvm_dx11";
	io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
	ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
	pio.Platform_GetClipboardTextFn = &GetClipboard;
	pio.Platform_SetClipboardTextFn = &SetClipboard;
	QueryPerformanceCounter(&h.lastQpc);
	Ui::EconImages_Install();
	Ui::ModelStage_Install();
	MvmDebugLog_LinefAlways("nativeui", "ImGui %s context created", IMGUI_VERSION);
}

// The active language's table and the atlas seed, on the first frame and on every language change.
void PumpLanguage() {
	Host& h = H();
	const bool changed = Localization_TakeUiEpoch(h.languageEpoch);
	if (h.languageLoaded && !changed) return;
	h.languageLoaded = true;
	const char* id = Localization_ActiveLanguage();
	h.language = id ? id : "english";
	Ui::LoadLanguageTable(h.language.c_str());
	Ui::GlobalFonts().SetSeedText(Ui::TableText());
	h.fontsDirty = true;
}

// Builds the atlas for the target scale when it changed, when the seed changed, or when text noted
// glyphs the atlas lacked; hands the pixels to the renderer. The first build is synchronous so the
// very first frame has valid glyphs; subsequent rebuilds run on a worker thread (with UI scale
// changes debounced 250 ms) and swap in cleanly between frames so the game never hitches.
void PumpFonts(float targetScale) {
	Host& h = H();
	if (!h.fontsRead) {
		h.fontsRead = true;
		Ui::LoadFontSources(h.fonts, h.fontFolder);
	}
	Ui::Fonts& f = Ui::GlobalFonts();
	ImGuiIO& io = ImGui::GetIO();
	const uint32_t devEpoch = Ui::RendererRef().DeviceEpoch();
	if (h.atlasBuilt && devEpoch != h.fontDeviceEpoch) {
		h.fontsDirty = true;
		h.fontDeviceEpoch = devEpoch;
	}

	// 1. Adopt any completed background atlas build between frames.
	{
		Ui::FontBuildResult done;
		bool got = false;
		unsigned long long ms = 0;
		bool wanted = false;
		{
			std::lock_guard<std::mutex> lk(h.atlasMutex);
			if (h.atlasReady) {
				done = std::move(h.atlasPending);
				h.atlasReady = false;
				ms = h.atlasBuildMs;
				wanted = h.atlasBuildWanted;
				got = true;
			}
		}
		if (got && done.atlas) {
			if (h.atlasWorker.joinable()) h.atlasWorker.join();
			h.atlas = std::move(done.atlas);
			io.Fonts = h.atlas.get();
			io.Fonts->SetTexID((ImTextureID)(uintptr_t)Ui::kTexFont);
			f.Adopt(done);
			Ui::RendererRef().SetFont(done.pixels, done.texW, done.texH);
			h.atlas->ClearTexData(); // free duplicate CPU atlas pixels once handed to renderer
			h.fontDeviceEpoch = devEpoch;
			h.atlasBuilt = true;
			++h.atlasBuilds;
			if (MvmDebugLog_Active() || h.atlasBuilds <= 2)
				MvmDebugLog_LinefAlways("nativeui.fonts", "atlas #%d swapped at scale %.3f: %dx%d, %s fonts, %llu ms async%s",
					h.atlasBuilds, done.scale, done.texW, done.texH, done.ok ? "game" : "default", ms,
					wanted ? " (new glyphs)" : "");
		}
	}

	// 2. First frame: build synchronously once so ImGui::NewFrame always has a built atlas.
	if (!h.atlasBuilt) {
		bool needCjk = false, needKr = false, needThai = false;
		f.QueryScriptFallbacks(needCjk, needKr, needThai);
		if (Ui::LoadOptionalFontFallbacks(h.fonts, h.fontFolder, needCjk, needKr, needThai))
			f.ClearUnavailable();
		const unsigned long long t0 = GetTickCount64();
		const bool ok = f.Build(io.Fonts, h.fonts, targetScale);
		io.Fonts->SetTexID((ImTextureID)(uintptr_t)Ui::kTexFont);
		unsigned char* pixels = nullptr;
		int w = 0, hgt = 0;
		io.Fonts->GetTexDataAsAlpha8(&pixels, &w, &hgt);
		Ui::RendererRef().SetFont(pixels, w, hgt);
		io.Fonts->ClearTexData(); // free duplicate CPU atlas pixels once handed to renderer
		h.fontDeviceEpoch = devEpoch;
		h.atlasBuilt = true;
		h.fontsDirty = false;
		h.wantedAtlasScale = targetScale;
		++h.atlasBuilds;
		MvmDebugLog_LinefAlways("nativeui.fonts", "atlas #%d built at scale %.3f: %dx%d, %s fonts, %llu ms",
			h.atlasBuilds, targetScale, w, hgt, ok ? "game" : "default", GetTickCount64() - t0);
		return;
	}

	// 3. Check if a new build is needed; debounce UI scale changes so stepping the size settles first.
	const bool scaleChanged = std::fabs(f.BuiltScale() - targetScale) > 1e-4f;
	const bool urgent = h.fontsDirty || f.WantsRebuild();
	if (!scaleChanged && !urgent) {
		h.wantedAtlasScale = targetScale;
		h.scaleChangedMs = 0;
		return;
	}

	const unsigned long long now = GetTickCount64();
	if (scaleChanged) {
		if (std::fabs(targetScale - h.wantedAtlasScale) > 1e-4f) {
			h.wantedAtlasScale = targetScale;
			h.scaleChangedMs = now;
		}
		if (!urgent && h.scaleChangedMs && (now - h.scaleChangedMs) < 250) return;
	}

	bool busy = false;
	{
		std::lock_guard<std::mutex> lk(h.atlasMutex);
		busy = h.atlasBuilding || h.atlasReady;
	}
	if (busy) return;

	if (h.atlasWorker.joinable()) h.atlasWorker.join();
	// Lazily load heavy CJK / Korean / Thai font files on demand before spawning the worker.
	{
		bool needCjk = false, needKr = false, needThai = false;
		f.QueryScriptFallbacks(needCjk, needKr, needThai);
		if (Ui::LoadOptionalFontFallbacks(h.fonts, h.fontFolder, needCjk, needKr, needThai))
			f.ClearUnavailable();
	}
	std::string seed;
	std::unordered_set<unsigned> extra, asked;
	const bool wanted = f.WantsRebuild();
	f.SnapshotInputs(seed, extra, asked);
	h.fontsDirty = false;
	h.wantedAtlasScale = targetScale;
	h.scaleChangedMs = 0;
	{
		std::lock_guard<std::mutex> lk(h.atlasMutex);
		h.atlasBuilding = true;
	}
	const Ui::FontSources* srcPtr = &h.fonts;
	h.atlasWorker = std::thread([srcPtr, targetScale, seed = std::move(seed), extra = std::move(extra),
		asked = std::move(asked), wanted]() {
		const unsigned long long t0 = GetTickCount64();
		Ui::FontBuildResult res = Ui::BuildAtlasStandalone(*srcPtr, targetScale, seed, extra, asked);
		const unsigned long long ms = GetTickCount64() - t0;
		Host& host = H();
		std::lock_guard<std::mutex> lk(host.atlasMutex);
		host.atlasPending = std::move(res);
		host.atlasBuildMs = ms;
		host.atlasBuildWanted = wanted;
		host.atlasBuilding = false;
		host.atlasReady = true;
	});
}

// Deep copy of this frame's draw data for the render thread.
void Snapshot(ImDrawData* data, float displayW, float displayH) {
	Host& h = H();
	Ui::Renderer& renderer = Ui::RendererRef();
	Ui::DrawSnapshot& s = renderer.WriteBuffer();
	s.Clear();
	s.displayW = displayW;
	s.displayH = displayH;
	s.frame = h.mainFrames;
	const Ui::Rect game = h.shell.GameRect();
	// The blurred copy shows the game picture: Studio's viewer, or the whole screen.
	if (h.shell.GameFramed() && game.Valid()) {
		s.backdropRect[0] = game.min.x; s.backdropRect[1] = game.min.y; s.backdropRect[2] = game.max.x; s.backdropRect[3] = game.max.y;
	} else {
		s.backdropRect[0] = 0.0f; s.backdropRect[1] = 0.0f; s.backdropRect[2] = displayW; s.backdropRect[3] = displayH;
	}
	if (data && data->Valid && data->TotalVtxCount > 0) {
		s.vertices.reserve((size_t)data->TotalVtxCount);
		s.indices.reserve((size_t)data->TotalIdxCount);
		// Studio's shell draws its backdrop around the viewer only (UiShell.cpp), so every list is
		// copied as it is: nothing here needs to keep off the scaled game picture.
		for (int n = 0; n < data->CmdListsCount; ++n) {
			const ImDrawList* list = data->CmdLists[n];
			const uint32_t vbase = (uint32_t)s.vertices.size();
			const uint32_t ibase = (uint32_t)s.indices.size();
			s.vertices.insert(s.vertices.end(), list->VtxBuffer.Data, list->VtxBuffer.Data + list->VtxBuffer.Size);
			s.indices.insert(s.indices.end(), list->IdxBuffer.Data, list->IdxBuffer.Data + list->IdxBuffer.Size);
			for (const ImDrawCmd& cmd : list->CmdBuffer) {
				if (cmd.UserCallback) continue; // the UI core uses none; a reset callback needs nothing here
				if (cmd.ElemCount == 0) continue;
				Ui::DrawSnapshot::Cmd c;
				c.clip[0] = cmd.ClipRect.x - data->DisplayPos.x;
				c.clip[1] = cmd.ClipRect.y - data->DisplayPos.y;
				c.clip[2] = cmd.ClipRect.z - data->DisplayPos.x;
				c.clip[3] = cmd.ClipRect.w - data->DisplayPos.y;
				c.texture = (uint64_t)cmd.GetTexID();
				c.vertexOffset = vbase + cmd.VtxOffset;
				c.indexOffset = ibase + cmd.IdxOffset;
				c.indexCount = cmd.ElemCount;
				if (c.texture == Ui::kTexBackdrop) s.backdrop = true;
				s.cmds.push_back(c);
			}
		}
	}
	Ui::ModelStage_FillShot(s);
	h.lastVertices = (uint32_t)s.vertices.size();
	h.lastCmds = (uint32_t)s.cmds.size();
	renderer.Publish();
}

// The rects of every ImGui window drawn this frame: what the window thread hit-tests presses against.
void CollectPanels(std::vector<Ui::PanelRect>& out) {
	out.clear();
	ImGuiContext& g = *GImGui;
	for (ImGuiWindow* w : g.Windows) {
		if (!w || !w->Active || w->Hidden || w->IsFallbackWindow) continue;
		if (w->Flags & ImGuiWindowFlags_Tooltip) continue; // a tooltip follows the pointer; it never takes a press
		if (w->Flags & ImGuiWindowFlags_ChildWindow) continue; // inside its parent
		const ImRect r = w->Rect();
		if (r.GetWidth() < 1.0f || r.GetHeight() < 1.0f) continue;
		const bool lookThrough = w->Name && !strncmp(w->Name, Ui::kGameViewWindow, sizeof(Ui::kGameViewWindow) - 1);
		out.push_back({ r.Min.x, r.Min.y, r.Max.x, r.Max.y, lookThrough });
	}
}

// Returns a coalescing key for continuous-drag / hover idempotent setter commands so at most one
// command per control is dispatched per frame (non-setter / action commands return empty).
std::string ActionCoalesceKey(const std::string& line) {
	if (line.find(';') != std::string::npos) return {};
	const char* p = line.c_str();
	auto nextTok = [&](std::string& out) -> bool {
		while (*p == ' ' || *p == '\t') ++p;
		if (!*p) return false;
		const char* s = p;
		while (*p && *p != ' ' && *p != '\t') ++p;
		out.assign(s, (size_t)(p - s));
		return true;
	};
	std::string t0, t1, t2, t3, t4, t5;
	if (!nextTok(t0)) return {};
	if (t0 == "demo_timescale" && nextTok(t1)) return "demo_timescale";
	if (t0 != "mirv_filmmaker" || !nextTok(t1)) return {};
	if (t1 == "environment" && nextTok(t2)) {
		if ((t2 == "climate" || t2 == "set") && nextTok(t3) && t3 != "reset" && nextTok(t4))
			return "env." + t2 + "." + t3;
		if (t2 == "object" && nextTok(t3) && nextTok(t4) && nextTok(t5))
			return "env.obj." + t3 + "." + t4;
		return {};
	}
	if (t1 == "props" && nextTok(t2) && t2 == "hoverat") return "props.hoverat";
	if (t1 == "nodes" && nextTok(t2) && t2 == "param" && nextTok(t3) && nextTok(t4))
		return "nodes.param." + t3 + "." + t4;
	if (t1 == "world" && nextTok(t2)) {
		if (t2 == "modulate" && nextTok(t3) && t3 != "reset") return "world.mod." + t3;
		if (t2 == "smoke" && nextTok(t3) && t3 == "appearance" && nextTok(t4) && t4 != "toggle" && t4 != "reset" && nextTok(t5))
			return "world.smoke." + t4;
		// `exposure <EV>`, or one of its own settings (auto, adapt, speed, compensation): "auto" and "adapt off"
		// go out together, and one must not swallow the other.
		if (t2 == "exposure" && nextTok(t3)) return "world.exposure." + (std::isalpha((unsigned char)t3[0]) ? t3 : std::string());
		return {};
	}
	if (t1 == "worldwarp" && nextTok(t2) && t2 == "set" && nextTok(t3) && nextTok(t4)) return "worldwarp." + t3;
	if (t1 == "camtl" && nextTok(t2) && t2 == "setvalpreview" && nextTok(t3) && nextTok(t4)) return "camtl.prev." + t3 + "." + t4;
	if (t1 == "grapheditor" && nextTok(t2) && t2 == "playhead" && nextTok(t3) && t3 != "release") return "graph.playhead";
	if (t1 == "altenv" && nextTok(t2) && t2 == "align") return "altenv.align";
	if (t1 == "heatmap" && nextTok(t2) && t2 == "radius") return "heatmap.radius";
	if (t1 == "lens" && nextTok(t2) && t2 == "set" && nextTok(t3) && nextTok(t4)) return "lens." + t3;
	if (t1 == "eventfx" && nextTok(t2) && t2 == "set" && nextTok(t3) && nextTok(t4) && nextTok(t5)) return "eventfx." + t3 + "." + t4;
	if (t1 == "sceneeditor" && nextTok(t2) && t2 == "scrub") return "se.scrub";
	return {};
}

// Fast closed-UI / recording pre-check matching Shell::DrawHuds & all 8 Hud::Visible/InRenders
// predicates so closed/idle/recording frames skip fonts, model fills, ImGui, and draw snapshots.
bool AnyHudVisible(bool demo, bool live, bool openInContext, bool capturing, bool blackout, bool worldCovered) {
	if (worldCovered) return false;
	if (blackout) return !capturing && HudBlackout_HintShowing();
	const bool hideAll = GameHudView_Get() == GameHudView::HideAll;
	const bool crosshairHidden = hideAll && (openInContext || RenderSessionDriver_IsActive());
	if (capturing) {
		// Only CrosshairHud overrides InRenders(c) == true.
		return !crosshairHidden && AimCrosshairHudRef().Active();
	}
	if (!crosshairHidden && AimCrosshairHudRef().Active()) return true;
	if (demo && !openInContext && MovieHud_Visible() && !CameraPath_PreviewHudHidden()) return true;
	if (demo && ParticleFx_DebugHudEnabled()) return true;
	const Takes::HudStatus::Kind takesKind = Takes::GetHudStatus().kind;
	if (takesKind != Takes::HudStatus::Kind::None) return true;
	if (Takes::JoinedMatch() && !openInContext && takesKind == Takes::HudStatus::Kind::None
		&& MovieHud_Visible() && !SceneEditor::Enabled())
		return true;
	if (GameHudView_DebugOverlay()) return true;
	if (demo) {
		CameraPath& cp = CameraPathRef();
		const CameraPath::Mode mode = cp.GetMode();
		const char* notice = cp.Notice();
		if ((mode == CameraPath::Mode::Editing && cp.MenuOpen())
			|| mode == CameraPath::Mode::Reposition
			|| (notice && *notice))
			return true;
	}
	(void)live;
	return false;
}

void RunActions() {
	Host& h = H();
	std::vector<std::string> lines = h.actions.Take();
	if (lines.empty()) return;

	// Coalesce duplicate continuous-drag setter commands within this frame (keep the latest value
	// per control key, and drop exact duplicate idempotent lines) while preserving command order.
	std::vector<bool> keep(lines.size(), true);
	if (lines.size() > 1) {
		std::unordered_map<std::string, size_t> lastByKey;
		lastByKey.reserve(lines.size());
		for (size_t i = 0; i < lines.size(); ++i) {
			const std::string key = ActionCoalesceKey(lines[i]);
			if (!key.empty()) {
				auto it = lastByKey.find(key);
				if (it != lastByKey.end()) keep[it->second] = false;
				lastByKey[key] = i;
			}
		}
	}

	PanoramaPerf_NoteParamStart();
	for (size_t i = 0; i < lines.size(); ++i) {
		if (!keep[i]) continue;
		const std::string& line = lines[i];
		if (MvmDebugLog_Active()) MvmDebugLog_Linef("nativeui.action", "%s", line.c_str());
		if (g_pEngineToClient) g_pEngineToClient->ExecuteClientCmd(0, line.c_str(), true);
	}
	PanoramaPerf_NoteParamApplied();
}

void PersistState() {
	Host& h = H();
	// The layout is the settings store's own `layout` key (UiLayout), shared with the command.
	if (h.state.layout != h.syncedLayout) {
		UiLayout_SetViewfinder(h.state.layout == Ui::Layout::Viewfinder);
		h.syncedLayout = h.state.layout;
		MvmDebugLog_LinefAlways("nativeui", "layout -> %s (the UI's switch)", LayoutName(h.state.layout));
	}
	if (h.state.revision == h.savedRevision) { h.changedMs = 0; return; }
	const unsigned long long now = GetTickCount64();
	if (!h.changedMs) h.changedMs = now;
	if (now - h.changedMs < 400) return; // a drag writes once it settles
	Ui::SaveShellState(h.state);
	h.savedRevision = h.state.revision;
	h.changedMs = 0;
	if (MvmDebugLog_Active()) MvmDebugLog_Linef("nativeui", "state saved (revision %u)", h.state.revision);
}

void ApplyOpen(bool open, NativeUiWorkspace workspace, const char* why) {
	Host& h = H();
	EnsureStateLoaded();
	const bool wasOpen = h.state.open;
	h.state.open = open;
	// Asking for the editor always shows it: under the blackout it would open and stay invisible.
	if (open) HudBlackout_Set(false);
	if (open && workspace != NativeUiWorkspace::Keep) h.state.workspace = (Ui::Workspace)(int)workspace;
	h.state.Touch();
	SyncFlags();
	// The pointer is the UI's while it is up (the default click-to-capture mode; explicit mouse modes stay).
	if (open && !wasOpen) MouseCapture_ReleaseForUi("native ui open");
	// Live: the UI opens holding the mouse, so its cards are clickable at once; closing hands the
	// mouse back to the player.
	if (open != wasOpen) g_liveCursor.store(open, std::memory_order_relaxed);
	MvmDebugLog_LinefAlways("nativeui", "%s: open=%d workspace=%s", why, open ? 1 : 0, Ui::WorkspaceId(h.state.workspace));
}

NativeUiWorkspace ParseWorkspace(const char* s, bool& ok) {
	ok = true;
	if (!s || !*s) return NativeUiWorkspace::Keep;
	if (0 == _stricmp(s, "camera") || 0 == _stricmp(s, "editor")) return NativeUiWorkspace::Camera;
	if (0 == _stricmp(s, "config")) return NativeUiWorkspace::Config;
	if (0 == _stricmp(s, "render")) return NativeUiWorkspace::Render;
	ok = false;
	return NativeUiWorkspace::Keep;
}

} // namespace

// ------------------------------------------------------------------------------------- main thread

void NativeUi_MainThreadFrame() {
	Host& h = H();
	EnsureStateLoaded();

	// The layout written by `mirv_filmmaker layout` or a settings load since the last frame.
	{
		const Ui::Layout stored = UiLayout_Viewfinder() ? Ui::Layout::Viewfinder : Ui::Layout::Studio;
		if (stored != h.syncedLayout) {
			h.state.layout = stored;
			h.syncedLayout = stored;
			MvmDebugLog_LinefAlways("nativeui", "layout -> %s (settings)", LayoutName(stored));
		}
	}

	int clientW = 0, clientH = 0;
	if (!WindowResize_GetClientSize(clientW, clientH) || clientW < 64 || clientH < 64) {
		// No window yet: nothing to draw, nothing to take.
		if (!h.publishedEmpty) {
			Ui::RendererRef().WriteBuffer().Clear();
			Ui::RendererRef().Publish();
			Ui::InputPublish(false, false, false, {});
			g_visible.store(false);
			h.publishedEmpty = true;
		}
		return;
	}

	// Where the UI runs: a demo (the editor), an offline private match (the test layout, Config's
	// sections only) or neither (the shell is told nothing is open; the HUDs still draw). A UI left
	// open in one context does not carry into the other: the user opens the one they want there.
	//
	// CS2's pause menu covers the world like a loading screen does: nothing of ours draws over it, the
	// picture goes back to the full window, and the UI is as it was once the menu closes.
	const bool paused = UiInputGate_PauseMenuOpen();
	const Ui::ShellModel::Context ctx = paused ? Ui::ShellModel::Context::None : CurrentContext();
	const bool demo = ctx == Ui::ShellModel::Context::Demo;
	const bool live = ctx == Ui::ShellModel::Context::Live;
	{
		static Ui::ShellModel::Context s_lastReal = Ui::ShellModel::Context::None;
		if (ctx != Ui::ShellModel::Context::None) {
			if (s_lastReal != Ui::ShellModel::Context::None && s_lastReal != ctx && h.state.open)
				ApplyOpen(false, NativeUiWorkspace::Keep, demo ? "context: demo" : "context: private match");
			s_lastReal = ctx;
		}
		if (!WorldReady()) {
			int waiting = kAfterLoad;
			g_openWhenLive.compare_exchange_strong(waiting, kOnceIn);
		} else if (live && g_openWhenLive.load() == kOnceIn) {
			g_openWhenLive.store(kNoOpen);
			ApplyOpen(true, NativeUiWorkspace::Keep, "private match up (mvm_test start)");
		} else if (demo) {
			int waiting = kOnceIn;
			g_openWhenLive.compare_exchange_strong(waiting, kNoOpen);
		}
	}
	{
		// Closing the menu in a private match, whichever way, puts the player back in their own eyes with
		// the mouse. The Scene Editor's free camera is only of use with its cards up, and left on it had no
		// visible way out (user report 2026-12-25).
		static bool s_liveOpen = false;
		const bool liveOpen = live && h.state.open;
		if (s_liveOpen && !liveOpen && live && SceneEditor::Enabled()) {
			MvmDebugLog_LinefAlways("nativeui", "menu closed: scene editor off, back to the player's view");
			SceneEditor::SetEnabled(false);
		}
		s_liveOpen = liveOpen;
	}
	const bool liveCursor = live && LiveCursorEffective();
	{
		// The menu takes the mouse with a button held (G or Insert while shooting): the release may never
		// reach the game, so its buttons are let go here.
		static bool s_menuHadMouse = false;
		const bool menuHasMouse = liveCursor && h.state.open;
		if (menuHasMouse && !s_menuHadMouse && g_pEngineToClient) {
			g_pEngineToClient->ExecuteClientCmd(0, "-attack", true);
			g_pEngineToClient->ExecuteClientCmd(0, "-attack2", true);
		}
		s_menuHadMouse = menuHasMouse;
	}

	g_inDemo.store(demo, std::memory_order_relaxed);
	g_inLive.store(live, std::memory_order_relaxed);

	const bool capturing = RenderSessionDriver_WantsChromeHidden() || AfxStreams_RecordingCapturesAfterUi();
	const bool blackout = HudBlackout_Active();
	const bool worldCovered = paused || !WorldReady();
	const bool openInContext = (demo || live) && h.state.open;
	const bool editorDraws = openInContext && !capturing && !blackout;
	const bool hudsDraw = AnyHudVisible(demo, live, openInContext, capturing, blackout, worldCovered);

	// Fast closed / idle / recording exit: skip font loading, all 6 model fillers, ImGui NewFrame/
	// Render, panel collection, and draw snapshot publishing whenever nothing draws this frame
	// (after running one clean transition frame when closing so Shell::Frame runs Leave/render close).
	if (!editorDraws && !hudsDraw && !h.hadActiveFrame) {
		GraphExpHostRef().SetUiModel(false);
		Ui::InputDiscard();
		if (!h.publishedEmpty) {
			Ui::RendererRef().WriteBuffer().Clear();
			Ui::RendererRef().Publish();
			Ui::InputPublish(false, false, false, {});
			g_visible.store(false);
			WorkspacePreviewRef().Release(WorkspacePreview::Owner::NativeUi);
			h.lastVertices = 0;
			h.lastCmds = 0;
			h.lastVisible = false;
			h.lastFramed = false;
			h.publishedEmpty = true;
		}
		PersistState();
		SyncFlags();
		++h.mainFrames;
		return;
	}

	EnsureContext();

	ImGuiIO& io = ImGui::GetIO();
	LARGE_INTEGER now, freq;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&freq);
	float dt = (float)((double)(now.QuadPart - h.lastQpc.QuadPart) / (double)freq.QuadPart);
	h.lastQpc = now;
	if (!(dt > 0.0f)) dt = 1.0f / 60.0f;
	if (dt > 0.25f) dt = 0.25f;

	PumpLanguage();
	const float targetScale = Ui::ScaleFor((float)clientH, h.state.uiSize);
	if (!h.scaleInit || clientH != h.lastClientH) {
		h.shownScale = targetScale;
		h.scaleInit = true;
		h.lastClientH = clientH;
	} else if (std::fabs(targetScale - h.shownScale) > 5e-4f) {
		const float k = 1.0f - std::exp(-dt * 18.0f);
		h.shownScale += (targetScale - h.shownScale) * k;
		if (std::fabs(targetScale - h.shownScale) <= 5e-4f) h.shownScale = targetScale;
	} else {
		h.shownScale = targetScale;
	}
	h.scale = h.shownScale;
	PumpFonts(targetScale);

	io.DisplaySize = ImVec2((float)clientW, (float)clientH);
	io.DeltaTime = dt;
	Ui::SetScale(h.scale);
	io.FontGlobalScale = Ui::GlobalFonts().TextScale();
	Ui::SetFrameTime(dt);

	// The camera holds the mouse (free cam steered with it), or in a private match the mouse aims the
	// player (G): no pointer for the UI.
	Ui::InputApply(io, !WindowInputHooks_MouseSteersCamera() && (!live || liveCursor));

	// Live always shows Config (its sections are the ones that work in a match); the workspace picked
	// in a demo is kept for the next demo.
	const Ui::Workspace userWorkspace = h.state.workspace;
	if (live) h.state.workspace = Ui::Workspace::Config;
	{
		const int ws = (int)h.state.workspace;
		const bool shows = editorDraws && ws >= 0 && ws < Ui::kWorkspaceCount;
		Ui::FillModel(h.model, shows ? h.state.section[ws].c_str() : nullptr, live);
	}
	h.model.shell.context = ctx;
	h.model.shell.worldCovered = worldCovered;
	h.model.shell.liveCursor = liveCursor;
	const bool userOpen = h.state.open;
	if (!demo && !live) h.state.open = false;

	// The timeline's Graph view reads the graph model (Host/ModelTimeline.cpp): it runs while that
	// view is up (Movie/GraphExpHost.h).
	GraphExpHostRef().SetUiModel(demo && editorDraws && h.model.timeline.view == Ui::TimelineModel::View::Graph);

	ImGui::NewFrame();
	const unsigned long long drawFrom = GetTickCount64();
	h.shell.Frame(h.model, h.actions, h.state);
	if (const unsigned long long ms = GetTickCount64() - drawFrom; ms > 30)
		MvmDebugLog_LinefAlways("nativeui.slow", "drawing the UI took %llu ms", ms);
	if (demo && h.shell.Visible() && h.state.workspace == Ui::Workspace::Render && !h.model.render.jobActive) {
		// Keep export guides off movie frames and out of unrelated workspaces.
		const bool framedNow = h.shell.Visible() && h.shell.GameFramed();
		const Ui::Rect gr = framedNow ? h.shell.GameRect() : Ui::Rect(0.0f, 0.0f, (float)clientW, (float)clientH);
		RenderBlender_DrawAreaOverlay(ImGui::GetBackgroundDrawList(), gr.min.x, gr.min.y, gr.W(), gr.H());
	}
	ImGui::Render();

	if (!demo && !live) h.state.open = userOpen;
	if (live) h.state.workspace = userWorkspace;

	const bool visible = h.shell.Visible();
	CollectPanels(h.panels);
	const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
	// In a private match with the mouse on the player, the cards stay drawn but take nothing: every
	// press, the wheel and Esc are the game's.
	Ui::InputPublish(visible && (!live || liveCursor), io.WantTextInput, popup, h.panels, h.state.timelineKeys);
	g_visible.store(visible);

	Snapshot(ImGui::GetDrawData(), (float)clientW, (float)clientH);
	h.publishedEmpty = (h.lastCmds == 0);
	h.hadActiveFrame = editorDraws || hudsDraw;

	// Studio frames the game: the engine viewport is scaled into the viewer.
	const bool framed = visible && h.shell.GameFramed();
	if (framed) {
		const Ui::Rect r = h.shell.GameRect();
		WorkspacePreviewRef().Submit(WorkspacePreview::Owner::NativeUi, r.min.x / (float)clientW, r.min.y / (float)clientH,
			r.max.x / (float)clientW, r.max.y / (float)clientH);
	} else {
		WorkspacePreviewRef().Release(WorkspacePreview::Owner::NativeUi);
	}

	if (visible != h.lastVisible || framed != h.lastFramed) {
		const Ui::InputState in = Ui::InputStatus();
		MvmDebugLog_LinefAlways("nativeui", "visible=%d framed=%d layout=%s workspace=%s scale=%.3f client=%dx%d panels=%d",
			visible ? 1 : 0, framed ? 1 : 0, LayoutName(h.state.layout), Ui::WorkspaceId(h.state.workspace), h.scale, clientW,
			clientH, in.panels);
		h.lastVisible = visible;
		h.lastFramed = framed;
	}
	if (MvmDebugLog_Active()) {
		static int s_lastCapture = -1;
		const Ui::InputState in = Ui::InputStatus();
		const int capture = (in.visible ? 1 : 0) | (in.wantText ? 2 : 0) | (in.popupOpen ? 4 : 0) | (in.pressOnUi ? 8 : 0)
			| (in.pressOnGame ? 16 : 0);
		if (capture != s_lastCapture) {
			s_lastCapture = capture;
			MvmDebugLog_Linef("nativeui.input", "capture visible=%d text=%d popup=%d pressUi=%d pressGame=%d (consumed %llu, passed %llu)",
				in.visible ? 1 : 0, in.wantText ? 1 : 0, in.popupOpen ? 1 : 0, in.pressOnUi ? 1 : 0, in.pressOnGame ? 1 : 0,
				in.consumed, in.passed);
		}
	}

	RunActions();
	PersistState();
	SyncFlags(); // the shell's own Exit button and workspace switch change state.open / workspace
	++h.mainFrames;
}

void NativeUi_Open(NativeUiWorkspace workspace) { ApplyOpen(true, workspace, "open"); }

void NativeUi_Close() { ApplyOpen(false, NativeUiWorkspace::Keep, "close"); }

void NativeUi_Toggle(NativeUiWorkspace workspace) {
	Host& h = H();
	EnsureStateLoaded();
	const bool onIt = h.state.open && !HudBlackout_Active()
		&& (workspace == NativeUiWorkspace::Keep || (int)h.state.workspace == (int)workspace);
	ApplyOpen(!onIt, workspace, "toggle");
}

bool NativeUi_IsOpen() {
	EnsureStateLoaded();
	return H().state.open;
}

NativeUiWorkspace NativeUi_CurrentWorkspace() {
	EnsureStateLoaded();
	return (NativeUiWorkspace)(int)H().state.workspace;
}

void NativeUi_OpenSection(NativeUiWorkspace workspace, const char* sectionId) {
	Host& h = H();
	EnsureStateLoaded();
	const int ws = (int)workspace;
	if (ws >= 0 && ws < Ui::kWorkspaceCount && sectionId && *sectionId) h.state.section[ws] = sectionId;
	ApplyOpen(true, workspace, "open section");
}

bool NativeUi_ShowsSection(const char* sectionId) {
	if (!sectionId || !NativeUi_Up()) return false;
	const Host& h = H();
	// A private match always shows Config (see NativeUi_MainThreadFrame).
	const int ws = g_inLive.load(std::memory_order_relaxed) ? (int)Ui::Workspace::Config : (int)h.state.workspace;
	return ws >= 0 && ws < Ui::kWorkspaceCount && h.state.section[ws] == sectionId;
}

bool NativeUi_CustomizeUp() {
	return NativeUi_ShowsSection("camera.customize") || NativeUi_ShowsSection("config.customize");
}

std::string NativeUi_StateText() {
	Host& h = H();
	EnsureStateLoaded();
	if (!h.state.open) return "closed";
	const Ui::ShellModel::Context ctx = CurrentContext();
	if (ctx == Ui::ShellModel::Context::Live)
		return std::string("open (private match, config, mouse ") + (LiveCursorEffective() ? "ui" : "game") + ")";
	std::string s = std::string("open (") + Ui::WorkspaceId(h.state.workspace) + ", " + LayoutName(h.state.layout);
	if (ctx == Ui::ShellModel::Context::None) s += ", no demo or private match: not drawn";
	return s + ")";
}

bool NativeUi_HandleConfigVerb(const char* arg) {
	if (!arg) return false;
	const Ui::ShellModel::Context ctx = CurrentContext();
	if (ctx == Ui::ShellModel::Context::None) return false;
	// In a private match the UI is Config whatever workspace a demo left picked.
	const bool live = ctx == Ui::ShellModel::Context::Live;
	const bool onConfig = NativeUi_IsOpen() && (live || NativeUi_CurrentWorkspace() == NativeUiWorkspace::Config);
	const bool hidden = HudBlackout_Active(); // open but not seen: asking for it shows it (ApplyOpen)
	if (0 == _stricmp(arg, "on") || 0 == _stricmp(arg, "open") || 0 == _stricmp(arg, "1")) {
		if (!onConfig || hidden) NativeUi_Open(live ? NativeUiWorkspace::Keep : NativeUiWorkspace::Config);
	} else if (0 == _stricmp(arg, "off") || 0 == _stricmp(arg, "close") || 0 == _stricmp(arg, "0")) {
		if (onConfig) NativeUi_Close();
	} else if (0 == _stricmp(arg, "toggle")) {
		if (onConfig && !hidden) NativeUi_Close();
		else NativeUi_Open(live ? NativeUiWorkspace::Keep : NativeUiWorkspace::Config);
	} else return false;
	advancedfx::Message("mirv_filmmaker: native UI %s (%s).\n", NativeUi_IsOpen() ? "open" : "closed",
		Ui::WorkspaceId(H().state.workspace));
	return true;
}

bool NativeUi_HandleEditorVerb(const char* arg) {
	if (!arg) return false;
	if (0 == _stricmp(arg, "render")) {
		// The shell sends `render open` itself once the Render workspace shows.
		NativeUi_Open(NativeUiWorkspace::Render);
		advancedfx::Message("mirv_filmmaker: native UI open (render).\n");
		return true;
	}
	return false;
}

void NativeUi_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* verb = argc >= 3 ? args->ArgV(2) : "status";
	const char* a3 = argc >= 4 ? args->ArgV(3) : "";
	bool ok = true;
	if (0 == _stricmp(verb, "open") && strchr(a3, '.')) {
		// A section by key ("config.look"), as the mockup's capture opens one.
		const Ui::Section* sec = Ui::FindSection(a3);
		if (!sec) { advancedfx::Warning("%s ui open: unknown section \"%s\".\n", cmd, a3); return; }
		NativeUi_OpenSection((NativeUiWorkspace)(int)sec->Space(), sec->Key());
	} else if (0 == _stricmp(verb, "open")) {
		const NativeUiWorkspace ws = ParseWorkspace(a3, ok);
		if (!ok) { advancedfx::Warning("%s ui open: unknown workspace \"%s\" (camera|config|render).\n", cmd, a3); return; }
		NativeUi_Open(ws);
	} else if ((0 == _stricmp(verb, "flag") || 0 == _stricmp(verb, "value")) && argc >= 5) {
		// A panel flag or value by id (PanelCtx::Flag / Value): opens a group, picks a card
		// ("config.look.card" 5), the way the mockup's capture --flag / --value do.
		Host& h = H();
		EnsureStateLoaded();
		if (0 == _stricmp(verb, "flag")) h.state.flags[a3] = atoi(args->ArgV(4)) != 0;
		else h.state.values[a3] = (float)atof(args->ArgV(4));
		h.state.Touch();
		advancedfx::Message("native UI: %s %s = %s\n", verb, a3, args->ArgV(4));
		return;
	} else if (0 == _stricmp(verb, "mouse")) {
		// A private match: who has the mouse, the UI or the player (G does the same; the test bar's
		// Mouse chip sends `ui mouse game`). The Scene Editor's own cursor while it is on.
		if (!NativeUi_LiveUp()) { advancedfx::Warning("%s ui mouse: only in a private match with the UI open.\n", cmd); return; }
		const bool cur = LiveCursorEffective();
		bool next = !cur;
		if (0 == _stricmp(a3, "ui")) next = true;
		else if (0 == _stricmp(a3, "game")) next = false;
		else if (*a3 && 0 != _stricmp(a3, "toggle")) { advancedfx::Warning("%s ui mouse ui|game|toggle\n", cmd); return; }
		NativeUi_SetLiveCursor(next);
		advancedfx::Message("native UI: private match, mouse %s\n", next ? "ui" : "game");
		return;
	} else if (0 == _stricmp(verb, "close")) {
		NativeUi_Close();
	} else if (0 == _stricmp(verb, "toggle")) {
		const NativeUiWorkspace ws = ParseWorkspace(a3, ok);
		if (!ok) { advancedfx::Warning("%s ui toggle: unknown workspace \"%s\" (camera|config|render).\n", cmd, a3); return; }
		NativeUi_Toggle(ws);
	} else if (0 != _stricmp(verb, "status")) {
		advancedfx::Warning("usage: %s ui open [camera|config|render|<section key>] | close | toggle [camera|config|render] | status\n"
			"       %s ui flag <id> 0|1 | value <id> <number>   (panel state: open a group, pick a card)\n"
			"       %s ui mouse ui|game|toggle   (private match: the mouse on the UI or on the player)\n", cmd, cmd, cmd);
		return;
	}
	Host& h = H();
	EnsureStateLoaded();
	const Ui::RendererStats r = Ui::RendererRef().Stats();
	const Ui::InputState in = Ui::InputStatus();
	const int ws = (int)h.state.workspace;
	advancedfx::Message("native UI: %s%s, layout %s, workspace %s, section \"%s\"\n", h.state.open ? "open" : "closed",
		g_visible.load() ? (g_inLive.load() ? (LiveCursorEffective() ? " (visible, private match, mouse ui)" : " (visible, private match, mouse game)") : " (visible)")
			: (h.state.open && CurrentContext() == Ui::ShellModel::Context::None ? " (no demo or private match: not drawn)" : ""),
		LayoutName(h.state.layout),
		Ui::WorkspaceId(h.state.workspace), (ws >= 0 && ws < Ui::kWorkspaceCount) ? h.state.section[ws].c_str() : "");
	advancedfx::Message("  scale %.3f (ui size %.2f), language %s, fonts %s (%d atlas builds)\n", h.scale, h.state.uiSize,
		h.language.c_str(), h.fontFolder.empty() ? "default" : h.fontFolder.c_str(), h.atlasBuilds);
	advancedfx::Message("  main frames %llu, last frame %u vertices in %u commands\n", (unsigned long long)h.mainFrames,
		h.lastVertices, h.lastCmds);
	advancedfx::Message("  render pump: %llu drawn of %llu calls, last %u vertices, back buffer %ux%u fmt %d, shaders %s, backdrop %ux%u\n",
		(unsigned long long)r.frames, (unsigned long long)r.calls, r.lastVertices, r.backBufferW, r.backBufferH, r.backBufferFormat,
		r.shadersFailed ? "FAILED" : (r.shadersReady ? "ready" : "pending"), r.backdropW, r.backdropH);
	advancedfx::Message("  input: %d panels, text %d, popup %d, held ui %d game %d, consumed %llu passed %llu\n", in.panels,
		in.wantText ? 1 : 0, in.popupOpen ? 1 : 0, in.pressOnUi ? 1 : 0, in.pressOnGame ? 1 : 0, in.consumed, in.passed);
	// The HUD model as last filled (Host/ModelHud.cpp, Host/ModelShell.cpp): refresh on demand so
	// `ui status` always reports live readouts even when closed-UI frames were skipped.
	{
		Ui::FillShellModel(h.model.shell);
		Ui::FillHudModel(h.model.hud);
		const Ui::HudModel::Movie& mv = h.model.hud.movie;
		const Ui::ShellModel& sh = h.model.shell;
		const char* mode = mv.mode == Ui::HudModel::Movie::Mode::FreeCam ? "free"
			: mv.mode == Ui::HudModel::Movie::Mode::Chase ? "chase" : "first";
		advancedfx::Message("  hud movie: shown %d mode %s ownFreeCam %d playing %d paused %d tick %d speed %.3f\n",
			mv.shown ? 1 : 0, mode, mv.ownFreeCam ? 1 : 0, mv.playing ? 1 : 0, mv.paused ? 1 : 0,
			mv.haveTick ? mv.tick : -1, mv.speed);
		advancedfx::Message("  camera: pos %.2f %.2f %.2f ang %.2f %.2f %.2f fov %.2f\n",
			sh.camX, sh.camY, sh.camZ, sh.camPitch, sh.camYaw, sh.camRoll, sh.camFov);
	}
}

void NativeUi_PumpCounts(uint64_t& mainFrames, uint64_t& renderFrames, uint64_t& renderCalls) {
	const Ui::RendererStats r = Ui::RendererRef().Stats();
	mainFrames = H().mainFrames;
	renderFrames = r.frames;
	renderCalls = r.calls;
}

// ------------------------------------------------------------------------------------- any thread

bool NativeUi_Visible() { return g_visible.load(std::memory_order_relaxed); }

bool NativeUi_Up() {
	return g_open.load(std::memory_order_relaxed)
		&& (g_inDemo.load(std::memory_order_relaxed) || g_inLive.load(std::memory_order_relaxed));
}

// A private match shows Config only: the Camera and Render workspaces are a demo's.
bool NativeUi_EditorUp() {
	const int ws = g_workspace.load(std::memory_order_relaxed);
	return NativeUi_Up() && !g_inLive.load(std::memory_order_relaxed)
		&& (ws == (int)NativeUiWorkspace::Camera || ws == (int)NativeUiWorkspace::Render);
}

bool NativeUi_ConfigUp() {
	return NativeUi_Up()
		&& (g_inLive.load(std::memory_order_relaxed) || g_workspace.load(std::memory_order_relaxed) == (int)NativeUiWorkspace::Config);
}

bool NativeUi_LiveUp() { return NativeUi_Up() && g_inLive.load(std::memory_order_relaxed); }

bool NativeUi_LiveWantsMouse() { return NativeUi_LiveUp() && LiveCursorEffective(); }

void NativeUi_ToggleLiveCursor() {
	if (!NativeUi_LiveUp()) return;
	// The Scene Editor's own flag while it is on (its G path in MovieMode handles that case first).
	const bool next = !g_liveCursor.load(std::memory_order_relaxed);
	g_liveCursor.store(next, std::memory_order_relaxed);
	if (next) MouseCapture_ReleaseForUi("native ui live: G -> mouse ui");
	MvmDebugLog_LinefAlways("nativeui", "private match: mouse %s (G)", next ? "ui" : "game");
}

void NativeUi_OpenWhenLive(bool afterLoad) { g_openWhenLive.store(afterLoad ? kAfterLoad : kOnceIn); }

void NativeUi_SetLiveCursor(bool ui) {
	if (LiveCursorEffective() == ui) return;
	if (SceneEditor::Enabled()) {
		SceneEditor::SetCursor(ui);
		if (!ui) MouseCapture_TakeForCamera("native ui live: mouse game (scene editor)");
	} else {
		g_liveCursor.store(ui, std::memory_order_relaxed);
	}
	if (ui) MouseCapture_ReleaseForUi("native ui live: mouse ui");
	MvmDebugLog_LinefAlways("nativeui", "private match: mouse %s", ui ? "ui" : "game");
}

bool NativeUi_WantsKeyboard() { return Ui::InputStatus().wantText; }

// ----------------------------------------------------------------------------------- render thread

void NativeUi_RenderFrame(ID3D11Device* device, IDXGISwapChain* swapChain) {
	// The main thread stands still for seconds while a map loads: its last frame of UI must not stay
	// painted over the loading screen until it runs again.
	if (!WorldReady() || UiInputGate_PauseMenuOpen()) return;
	Ui::RendererRef().Render(device, swapChain);
}

void NativeUi_EndDevice() { Ui::RendererRef().EndDevice(); }

} // namespace Filmmaker
