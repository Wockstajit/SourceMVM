#include "NativeDemoBar.h"

#include "../Debug/MvmDebugLog.h"
#include "../Panorama/PanoramaBridge.h"

#include "../../DeathMsg.h" // AfxHookSource2_GetPanoramaHudPanel

#include "../../../Deps/release/prop/AfxHookSource/SourceSdkShared.h"
#include "../../../Deps/release/prop/cs2/sdk_src/public/cdll_int.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <sstream>

extern SOURCESDK::CS2::ISource2EngineToClient* g_pEngineToClient;

namespace Filmmaker {

namespace {

// Defines $.MvmDemoBar on first use and publishes. One constant text, so it runs through
// RunScriptCached. The answers go onto the HUD context panel as attributes (mvmdemobar_*), only when
// they change. Panel lookups are memoised and re-resolved when a panel goes invalid; a miss is
// retried after 20 frames, so a bar created later is still found.
const char kNativeDemoBarJs[] = R"NDBJS(
(function () {
  if (!$.MvmDemoBar) {
    var cache = {}, miss = {}, last = {}, playersAge = 0, seq = 0, dirty = false;
    var find = function (id) {
      var hit = cache[id];
      if (hit) {
        try { if (!hit.IsValid || hit.IsValid()) return hit; } catch (e) {}
        delete cache[id];
      }
      if (miss[id] > 0) { miss[id]--; return null; }
      var ctx = $.GetContextPanel();
      var top = ctx; while (top.GetParent && top.GetParent()) top = top.GetParent();
      var p = top.FindChildTraverse && top.FindChildTraverse(id);
      if (!p && ctx.FindChildTraverse) p = ctx.FindChildTraverse(id);
      if (p) { cache[id] = p; delete miss[id]; } else miss[id] = 20;
      return p;
    };
    var put = function (k, v) {
      if (last[k] === v) return;
      last[k] = v;
      dirty = true;
      try { $.GetContextPanel().SetAttributeString(k, v); } catch (e) {}
    };
    var flushSeq = function () {
      if (!dirty) return;
      dirty = false;
      seq++;
      try { $.GetContextPanel().SetAttributeString('mvmdemobar_seq', String(seq)); } catch (e) {}
    };
    $.MvmDemoBar = {
      publish: function () {
        var dc = find('HudDemoController');
        var spec = '-1 -1';
        try {
          var s = (dc && dc.GetDemoControllerState) ? dc.GetDemoControllerState() : null;
          if (s) spec = (s.nSpectatingPlayerId | 0) + ' ' + (s.nObserverMode | 0);
        } catch (e) { spec = '-1 -1'; }
        if (spec !== last.mvmdemobar_spec) playersAge = 0;
        put('mvmdemobar_spec', spec);
        var m = -1;
        try {
          var lbl = find('CameraModeLabel');
          var t = lbl ? String(lbl.text || '').toLowerCase() : '';
          if (t.indexOf('first') >= 0) m = 0;
          else if (t.indexOf('chase') >= 0 || t.indexOf('third') >= 0) m = 1;
          else if (t.indexOf('free') >= 0 || t.indexOf('roam') >= 0) m = 2;
        } catch (e) { m = -1; }
        put('mvmdemobar_cam', String(m));
        var r = '';
        try {
          var sr = find('SliderRow');
          var c = (sr && sr.GetParent) ? sr.GetParent() : null;
          var on = !!c;
          for (var p = c; on && p; p = p.GetParent ? p.GetParent() : null) if (p.visible === false) on = false;
          if (on && c.GetPositionWithinWindow) {
            var a = c.GetPositionWithinWindow();
            var k = $.MirvBarFitK; if (!(typeof k === 'number' && k > 0.05 && k <= 1)) k = 1;
            var w = (c.actuallayoutwidth || 0) * k, h = (c.actuallayoutheight || 0) * k;
            if (a && w > 0 && h > 0)
              r = Math.round(a.x) + ' ' + Math.round(a.y) + ' ' + Math.round(a.x + w) + ' ' + Math.round(a.y + h);
          }
        } catch (e) { r = ''; }
        put('mvmdemobar_rect', r);
        if (playersAge-- > 0) { flushSeq(); return; }
        playersAge = 8;
        var rows = [];
        try {
          var ps = (dc && dc.GetDemoPlayers) ? dc.GetDemoPlayers() : null;
          for (var i = 0; ps && i < ps.length; i++) {
            var q = ps[i];
            rows.push((q.nEntIndex | 0) + ',' + (q.nPawnEntIndex | 0) + ',' + (q.bAlive ? 1 : 0) + ',' + (q.nTeam | 0) + ',' + (q.nPlayerSlot | 0));
          }
        } catch (e) { rows = []; }
        put('mvmdemobar_players', rows.join(';'));
        flushSeq();
      },
      spectate: function (controller) {
        var dc = find('HudDemoController');
        try { if (dc && dc.SpectatePlayer) { dc.SpectatePlayer(controller | 0); return true; } } catch (e) {}
        return false;
      }
    };
  }
  $.MvmDemoBar.publish();
})();
)NDBJS";

PanoramaBridge g_bridge;
void* g_hud = nullptr;        // the HUD panel the script last ran in
bool g_defined = false;       // $.MvmDemoBar may exist in g_hud's context
short g_symSpec = -1, g_symCam = -1, g_symRect = -1, g_symPlayers = -1, g_symSeq = -1;
std::string g_lastSeq;

int g_pawn = -1;
int g_observer = -1;
int g_camera = -1;
std::string g_players;
int g_request = -1;

std::string g_rectText;
std::atomic<int> g_bar[4] = {};
std::atomic<bool> g_barValid{ false };

int g_closedFrames = 0;

bool DemoLoadedRaw() {
	if (!g_pEngineToClient) return false;
	auto demo = g_pEngineToClient->GetDemoFile();
	// Paused is still loaded: IsPlayingDemo() is false while paused.
	return demo && (demo->IsPlayingDemo() || demo->IsDemoPaused());
}

void ResetValues() {
	g_pawn = -1;
	g_observer = -1;
	g_camera = -1;
	g_players.clear();
	g_request = -1;
	g_rectText.clear();
	g_lastSeq.clear();
	g_barValid.store(false);
}

void ReadRect(const std::string& text) {
	if (text == g_rectText) return;
	g_rectText = text;
	int r[4] = {};
	const bool ok = 4 == sscanf_s(text.c_str(), "%d %d %d %d", &r[0], &r[1], &r[2], &r[3]) && r[2] > r[0] && r[3] > r[1];
	g_barValid.store(false);
	for (int i = 0; i < 4; ++i) g_bar[i].store(r[i]);
	g_barValid.store(ok);
}

// One line whenever a value changes, at most once a second (60 frames): the main session checks the
// values live in the mvm_debug log.
void LogValues() {
	static int s_frames = 0;
	static std::string s_logged;
	static bool s_pending = false;
	++s_frames;
	if (!MvmDebugLog_Active()) return;
	std::ostringstream o;
	o << g_pawn << '|' << g_observer << '|' << g_camera << '|' << g_players << '|' << g_rectText;
	if (o.str() != s_logged) { s_logged = o.str(); s_pending = true; }
	if (!s_pending || s_frames < 60) return;
	s_pending = false;
	s_frames = 0;
	MvmDebugLog_Linef("demobar", "spectated pawn %d, observer mode %d, camera %d, bar rect '%s', players '%s'",
		g_pawn, g_observer, g_camera, g_rectText.c_str(), g_players.c_str());
}

} // namespace

void NativeDemoBar_MainThreadFrame() {
	g_bridge.Init();

	// A demo_gototick seek reports no demo for a few frames: only a sustained close resets.
	if (DemoLoadedRaw()) g_closedFrames = 0;
	else if (g_closedFrames < 0x40000000) ++g_closedFrames;
	const bool loaded = g_closedFrames <= 30;

	void* hud = loaded ? (void*)AfxHookSource2_GetPanoramaHudPanel() : nullptr;
	if (!hud) {
		if (g_defined && g_hud && g_hud == (void*)AfxHookSource2_GetPanoramaHudPanel() && g_bridge.ContextPanel())
			g_bridge.RunScript("$.MvmDemoBar = null;");
		g_bridge.SetContextPanel(nullptr);
		g_hud = nullptr;
		g_defined = false;
		if (!loaded) ResetValues();
		return;
	}
	if (hud != g_hud) {
		// A recreated HUD: the attributes on the old panel are gone, so the script starts over.
		g_hud = hud;
		g_bridge.SetContextPanel(hud);
		if (g_defined) g_bridge.RunScript("$.MvmDemoBar = null;");
		g_defined = false;
		g_lastSeq.clear();
	}
	if (!g_bridge.CanRunScript() || !g_bridge.ContextPanel()) return;
	if (g_symSpec < 0) {
		g_symSpec = g_bridge.MakeSymbol("mvmdemobar_spec");
		g_symCam = g_bridge.MakeSymbol("mvmdemobar_cam");
		g_symRect = g_bridge.MakeSymbol("mvmdemobar_rect");
		g_symPlayers = g_bridge.MakeSymbol("mvmdemobar_players");
		g_symSeq = g_bridge.MakeSymbol("mvmdemobar_seq");
	}

	if (!g_bridge.RunScriptCached(kNativeDemoBarJs, "mvm/demobar.publish")) return;
	g_defined = true;

	const std::string seq = g_bridge.GetAttributeString(hud, g_symSeq, "");
	if (seq.empty() || seq != g_lastSeq) {
		g_lastSeq = seq;
		const std::string spec = g_bridge.GetAttributeString(hud, g_symSpec, "-1 -1");
		int pawn = -1, mode = -1;
		if (2 == sscanf_s(spec.c_str(), "%d %d", &pawn, &mode)) { g_pawn = pawn; g_observer = mode; }
		else { g_pawn = -1; g_observer = -1; }
		g_camera = atoi(g_bridge.GetAttributeString(hud, g_symCam, "-1").c_str());
		g_players = g_bridge.GetAttributeString(hud, g_symPlayers, "");
		ReadRect(g_bridge.GetAttributeString(hud, g_symRect, ""));
	}

	if (g_request >= 0) {
		std::ostringstream js;
		js << "$.MvmDemoBar && $.MvmDemoBar.spectate(" << g_request << ");";
		g_bridge.RunScript(js.str());
		if (MvmDebugLog_Active())
			MvmDebugLog_LinefAlways("demobar", "spectate controller %d", g_request);
		g_request = -1;
	}

	LogValues();
}

int NativeDemoBar_SpectatedPawn() { return g_pawn; }
int NativeDemoBar_ObserverMode() { return g_observer; }
const std::string& NativeDemoBar_Players() { return g_players; }
int NativeDemoBar_CameraMode() { return g_camera; }
void NativeDemoBar_RequestSpectate(int controllerIndex) { g_request = controllerIndex; }
bool NativeDemoBar_DemoLoaded() { return g_closedFrames <= 30; }

bool NativeDemoBar_Contains(int x, int y) {
	return g_barValid.load() && x >= g_bar[0].load() && x < g_bar[2].load() && y >= g_bar[1].load() && y < g_bar[3].load();
}

} // namespace Filmmaker
