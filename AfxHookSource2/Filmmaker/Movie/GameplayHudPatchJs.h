#pragma once

// $.MvmHudPatch: the registered Panorama script behind Movie/GameplayHudPatch.h. It builds no panel
// of its own; it only changes CS2's: the demo bar (hidden under the native UI, decluttered, the 5 s
// skip, the speed dial centred), the gameplay HUD's view (full / in game / hidden, plus the kill
// feed and radar CS2's own switches keep), the HUD scaled into the native UI's preview, the F8
// blackout and the kill feed's names and filter. restore() hands every change back.
//
// The state comes in as JSON on the HUD context panel's "mvmhudpatch_state" attribute; apply() runs
// once a frame. Ported from the old camera timeline's script (Panorama/CameraTimelineJs.h), which
// did the same work while it was pumped.
//
// Split into several raw literals for MSVC's ~16380-byte cap on one literal (C2026). Adjacent
// literals concatenate, so the seams are invisible to the script.

namespace Filmmaker {

inline const char* kGameplayHudPatchJs = R"HPJS(
(function () {
  if ($.MvmHudPatch) return;
  var ctx = $.GetContextPanel();
  var st = {}, lastRaw = '';

  // Native panels by id, memoised (a full FindChildTraverse walk per id per frame was the old
  // timeline's biggest main-thread cost). IsValid() invalidates; a miss is retried after 20 frames.
  var cache = {}, miss = {};
  function findNative(id) {
    var hit = cache[id];
    if (hit) {
      try { if (!hit.IsValid || hit.IsValid()) return hit; } catch (e) {}
      delete cache[id];
    }
    if (miss[id] > 0) { miss[id]--; return null; }
    var top = ctx; while (top.GetParent && top.GetParent()) top = top.GetParent();
    var p = top.FindChildTraverse && top.FindChildTraverse(id);
    if (!p && ctx.FindChildTraverse) p = ctx.FindChildTraverse(id);
    if (p) { cache[id] = p; delete miss[id]; } else miss[id] = 20;
    return p;
  }
  function cmd(c) {
    try { GameInterfaceAPI.ConsoleCommand(c); }
    catch (e) { $.Msg('[hudpatch] cmd failed: ' + e + '\n'); }
  }

  // ---- CS2's demo bar (CSGOHudDemoController "Contents": SliderRow + ControlRow) ----------------
  var contents = null, barRoot = null;
  function ensureBar() {
    try { if (contents && contents.IsValid && !contents.IsValid()) { contents = null; barRoot = null; } } catch (e0) { contents = null; barRoot = null; }
    if (!contents) {
      var sr = findNative('SliderRow');
      if (sr && sr.GetParent) { contents = sr.GetParent(); barRoot = contents.GetParent && contents.GetParent(); }
    }
    return contents;
  }
  function setBarHidden(hide) {
    if (ensureBar() && contents.visible !== !hide) contents.visible = !hide;
  }
  // The stock demo controller applies these layout classes when a demo loads, and its mode cvar does
  // not update them during that demo. A render sets "hidden" so the HUD keeps no spacing for the bar.
  var demoHudClasses = ['DemoControllerHidden', 'DemoControllerMinimal', 'DemoControllerFull'];
  var demoHudBeforeCapture = null;
  function setDemoHudForCapture(capturing) {
    if (capturing) {
      if (!demoHudBeforeCapture) demoHudBeforeCapture = demoHudClasses.map(function (name) { return ctx.BHasClass(name); });
      demoHudClasses.forEach(function (name, index) {
        if (ctx.BHasClass(name) !== (index === 0)) ctx.SetHasClass(name, index === 0);
      });
    } else if (demoHudBeforeCapture) {
      demoHudClasses.forEach(function (name, index) { ctx.SetHasClass(name, demoHudBeforeCapture[index]); });
      demoHudBeforeCapture = null;
    }
  }
  // A dark translucent backing over CS2's world blur: CS2's own is too light to read the bar's text
  // over a bright sky. Written once per bar panel.
  var BAR_BG = 'rgba(12,14,18,0.9)';
  function barBacking() {
    if (!ensureBar() || contents.__mvmBg) return;
    contents.__mvmBg = 1;
    contents.style.backgroundColor = BAR_BG;
    if (barRoot && barRoot.style) barRoot.style.backgroundColor = 'rgba(0,0,0,0)';
  }
  // The 5 s skip. CS2's -15s / +15s buttons step by a constant in its own script, so their click is
  // retargeted to `mirv_filmmaker skip` (the arrow keys' path) and the `timestep_value` dialog
  // variable their labels print is set to match. Latched per panel.
  var SKIP_SECONDS = 5;   // keep equal to kSkipSeconds in Movie/MovieMode.cpp
  function patchTimeStep() {
    var back = findNative('TimeStepBackward'), fwd = findNative('TimeStepForward');
    if (back && !back.__mvmSkip) {
      back.__mvmSkip = 1;
      back.SetPanelEvent('onactivate', function () { cmd('mirv_filmmaker skip back'); });
    }
    if (fwd && !fwd.__mvmSkip) {
      fwd.__mvmSkip = 1;
      fwd.SetPanelEvent('onactivate', function () { cmd('mirv_filmmaker skip forward'); });
    }
    // The variable lives on the CSGOHudDemoController panel: Contents -> Root -> controller.
    var ctl = ensureBar() && barRoot && barRoot.GetParent && barRoot.GetParent();
    if (ctl && ctl.__mvmStep !== SKIP_SECONDS && ctl.SetDialogVariableInt) {
      ctl.__mvmStep = SKIP_SECONDS;
      ctl.SetDialogVariableInt('timestep_value', SKIP_SECONDS);
    }
  }
  // Centre the speed dial: [transport left] MvmSpeedSpacer | SpeedControls | ControlRowSpacer
  // [player / next event / camera right]. Two equal fill-parent-flow spacers put the dial in the
  // middle of the free space. Moves only what is out of place, so a settled row costs no relayout.
  var ROW_MIDDLE = ['MvmSpeedSpacer', 'SpeedControls', 'ControlRowSpacer', 'PlayerControls', 'NextEventButton'];
  function rowIndex(row, p) {
    var n = row.GetChildCount();
    for (var i = 0; i < n; i++) if (row.GetChild(i) === p) return i;
    return -1;
  }
  function arrangeRow(row) {
    var mid = row.FindChildTraverse('MvmSpeedSpacer');
    if (!mid) {
      mid = $.CreatePanel('Panel', row, 'MvmSpeedSpacer', {});
      mid.hittest = false;
      mid.style.width = 'fill-parent-flow(1.0)';
    }
    var speed = findNative('SpeedControls');
    if (speed && !speed.__mvmMid) {
      speed.__mvmMid = 1;   // symmetric margins: CS2 gives it margin-left 15px for its old slot
      speed.style.marginLeft = '20px'; speed.style.marginRight = '20px';
    }
    compactReadouts();
    var prev = findNative('RoundControls');
    if (!prev || prev.GetParent() !== row) return;
    for (var i = 0; i < ROW_MIDDLE.length; i++) {
      var p = (i === 0) ? mid : findNative(ROW_MIDDLE[i]);
      if (!p || p.GetParent() !== row) return;
      if (rowIndex(row, p) !== rowIndex(row, prev) + 1) row.MoveChildAfter(p, prev);
      prev = p;
    }
  }
  // Give the speed dial the room: smaller Time/Tick text and a narrower player name (CS2: 190px,
  // 18px text). Latched per panel, so a rebuilt HUD is restyled once.
  var READOUT_IDS = ['TimeTitle', 'TimeValue', 'TimeValueShort', 'TickLabel', 'TickValue'];
  function compactReadouts() {
    for (var i = 0; i < READOUT_IDS.length; i++) {
      var l = findNative(READOUT_IDS[i]);
      if (l && !l.__mvmSmall) { l.__mvmSmall = 1; l.style.fontSize = '15px'; }
    }
    var name = findNative('PlayerName');
    if (name && !name.__mvmSmall) {
      name.__mvmSmall = 1;
      name.style.width = '140px'; name.style.fontSize = '15px';
    }
  }
  // The declutter, re-asserted every frame because CS2 re-shows these: End Playback, CS2's gear
  // (its X-Ray/True View panel), the highlight-reel filter (film reel) and the spectator overview map
  // ([CTRL] Close / [Z] / [X]) have no place in a movie timeline.
  function patchBar() {
    patchTimeStep();
    var endBtn = findNative('EndPlayback');
    if (endBtn && endBtn.visible) endBtn.visible = false;
    var gearBtn = findNative('SettingsButton');
    if (gearBtn && gearBtn.visible) gearBtn.visible = false;
    var reelBtn = findNative('HighlightsButton');
    if (reelBtn && reelBtn.visible) reelBtn.visible = false;
    var overview = findNative('MapOverview');
    if (overview && overview.visible) overview.visible = false;
    var row = findNative('ControlRow');
    if (row) arrangeRow(row);
  }
)HPJS"
R"HPJS(
  // ---- The gameplay HUD's view -----------------------------------------------------------------
  // Our own roots are never part of the gameplay HUD a view hides: by name list and by prefix, so
  // a new root does not have to be added here by hand.
  var OURS = { 'CamTimelineRoot': 1, 'CamTimelineRangeRoot': 1, 'CamEditorRoot': 1, 'GraphExpRoot': 1,
    'CamEditorConfirmRoot': 1, 'CamEditorSettingsRoot': 1, 'CamEditorRenderRoot': 1, 'ConfigHudRoot': 1,
    'ConfigHudOverlayRoot': 1, 'CamEditorCustomizeRoot': 1, 'CamEditorCustomizeConfirmRoot': 1,
    'MvmBarTipRoot': 1, 'SceneEditorRoot': 1, 'MvmEggRoot': 1, 'MvmOnboardingRoot': 1 };
  var OURS_PREFIX = /^(CamEditor|CamTimeline|ConfigHud|ConfigEditor|Mvm|GraphExp|MarkerHud|MovieHud|SceneEditor)/;
  var VIEWPORT_HUD_ROOTS = {
    'HudBottomGradient': 1, 'HudInWorld': 1, 'HudTopCenter': 1, 'HudTopLeft': 1, 'HudLowerLeft': 1,
    'HudBottomCenter': 1, 'HudBottomRight': 1, 'HudTopRight': 1, 'HudCompass': 1, 'HudChat': 1,
    'HudRadar': 1, 'HudReticle': 1, 'HudAlerts': 1, 'HudProgressBar': 1, 'HudDamageIndicator': 1,
    'HudMoney': 1, 'HudHealthArmor': 1, 'jsHudHealthArmorAmmoMore': 1, 'HudWeaponSelection': 1,
    'HudDeathNotice': 1, 'ScoreAndTimeAndBomb': 1, 'HudTeamCounter': 1, 'HudWinPanel': 1,
    'HudSpectatorVignetting': 1, 'HudRadio': 1, 'HudInstructor': 1, 'HudVote': 1,
    'HudRosettaSelector': 1, 'MapOverview': 1, 'HudPerfStatsBasics': 1, 'Scoreboard': 1, 'HudDeathPanel': 1
  };
  // Spectator observer chrome stripped for the "in game" look: the player name/clan/weapon side bar,
  // the centred player avatar and the spectator vignette. Radar + HP/ammo stay.
  var SPEC_PANELS = ['jsHudSpecplayer__Bg', 'HudSpecplayer__Avatar', 'HudSpectatorVignetting'];
  var hiddenNatives = null; // [{p, v, id, spec}] captured while ANY panel is hidden
  var hiddenNativeIds = {};
  var curHudView = 'full';
  // CS2's own "keep this with the HUD off" switches (cl_drawhud_force_deathnotices / _radar = 1,
  // read in C++). The kill feed and the radar each sit inside a top-level group (HudTopRight,
  // HudTopLeft), so a kept panel's group stays up and only the group's other children are hidden.
  var hudKeepIn = {}, hudKeepKey = '', curHudKeepKey = '';
  function setHudKeep(state) {
    hudKeepIn = {}; hudKeepKey = '';
    if (state && state.forceDeathNotices === 1) { hudKeepIn.HudTopRight = 'HudDeathNotice'; hudKeepKey += 'k'; }
    if (state && state.forceRadar === 1) { hudKeepIn.HudTopLeft = 'HudRadar'; hudKeepKey += 'r'; }
  }
  // THE KILL FEED FOR MOVIES (Movie/KillFeed.h). Every notice has #Attacker, #Assister and #Victim
  // labels inside HudDeathNotice > #VisibleNotices. A name typed for a player replaces theirs; every
  // name written is remembered with the real name it stands for, so a label already showing it still
  // reads as that player and clearing a name puts the real one back. "Only the watched player" folds
  // the notices the watched player is not in.
  var KF_LABELS = ['Attacker', 'Assister', 'Victim'];
  var kfTouched = false, kfShownToReal = {}, kfDemo = -1;
  function killFeedApply(kf) {
    var demo = kf && kf.demo !== undefined ? kf.demo : kfDemo;
    if (demo !== kfDemo) { kfDemo = demo; kfShownToReal = {}; kfTouched = false; }
    var feed = null;
    try { feed = findNative('HudDeathNotice'); } catch (e) {}
    var list = null;
    try { list = feed && feed.FindChildTraverse ? feed.FindChildTraverse('VisibleNotices') : null; } catch (e1) {}
    if (!list) return;
    var names = {}, any = false;
    var players = (kf && kf.players) || [];
    for (var i = 0; i < players.length; i++) if (players[i][1]) {
      names[players[i][0]] = players[i][1]; any = true;
      kfShownToReal[players[i][1]] = players[i][0];
    }
    var only = !!(kf && kf.only) && !!(kf && kf.watched);
    if (!any && !only && !kfTouched) return;
    kfTouched = any || only;
    var n = 0;
    try { n = list.GetChildCount(); } catch (e2) { return; }
    for (var c = 0; c < n; c++) {
      var notice = null;
      try { notice = list.GetChild(c); } catch (e3) {}
      if (!notice) continue;
      var involved = false, filled = false;
      for (var k = 0; k < KF_LABELS.length; k++) {
        var l = null;
        try { l = notice.FindChildTraverse(KF_LABELS[k]); } catch (e4) {}
        if (!l) continue;
        var text = '';
        try { text = l.text || ''; } catch (e5) {}
        var real = kfShownToReal.hasOwnProperty(text) ? kfShownToReal[text] : text;
        var shown = names.hasOwnProperty(real) ? names[real] : real;
        if (text !== shown) { try { l.text = shown; } catch (e6) {} }
        if (real && kf && real === kf.watched) involved = true;
        if (real) filled = true;
      }
      // CS2 pools the notice panels and shows or hides them itself, so their visibility is never
      // touched: a notice left out is folded to no height and no opacity instead, and an empty slot
      // gets CS2's own values back.
      var want = !filled || !only || involved;
      try {
        notice.style.height = want ? null : '0px';
        notice.style.opacity = want ? null : '0';
      } catch (e7) {}
    }
  }
  // Hands a spectator panel's visibility back to the game: its stylesheet collapses these panels and
  // a class opens them while spectating, so `visible = true` would pin them on for good.
  function releaseSpecPanel(p) {
    if (p && p.style.visibility) p.style.visibility = null;
  }
  function restoreNativePanel(p, h) {
    if (h.spec) releaseSpecPanel(p);
    else p.visible = h.v;
  }
  function restoreGameHud() {
    if (hiddenNatives) {
      for (var j = 0; j < hiddenNatives.length; j++) {
        var h = hiddenNatives[j];
        try { if (h.p && !(h.p.IsValid && !h.p.IsValid())) restoreNativePanel(h.p, h); } catch (e2) {}
        // The HUD can rebuild meanwhile: restore by id too.
        try {
          if (h.id) {
            var cur = ctx.FindChildTraverse && ctx.FindChildTraverse(h.id);
            if (cur) restoreNativePanel(cur, h);
          }
        } catch (e3) {}
      }
    }
    hiddenNatives = null;
    hiddenNativeIds = {};
  }
  function forceFullHudPanels() {
    for (var i = 0; i < SPEC_PANELS.length; i++) {
      try { releaseSpecPanel(findNative(SPEC_PANELS[i])); } catch (e) {}
    }
  }
  function hidePanel(c, isSpecPanel) {
    if (!c) return;
    var id = '';
    try { id = c.id || ''; } catch (eid) {}
    if (!hiddenNatives) hiddenNatives = [];
    var key = id || ('__panel_' + hiddenNatives.length);
    if ((isSpecPanel || c.visible) && !hiddenNativeIds[key]) {
      hiddenNativeIds[key] = 1;
      hiddenNatives.push({ p: c, v: !!c.visible, id: id, spec: !!isSpecPanel });
    }
    try { c.visible = false; } catch (e) {}
  }
  function isOurPanel(p) {
    return !!(p && (OURS[p.id] || OURS_PREFIX.test(p.id || '')));
  }
  function isViewportHudRoot(p) {
    return !!(p && VIEWPORT_HUD_ROOTS[p.id]);
  }
  function isNativeDemoBarPanel(p) {
    return !!(p && p.FindChildTraverse && (p.FindChildTraverse('SliderRow') || p.FindChildTraverse('ControlRow')));
  }
  // view: 'full' | 'hidden' (the whole gameplay HUD) | 'game' (no spectator observer panel). Every
  // frame, so a panel the game re-shows is hidden again; a change restores the baseline first.
  function applyHudView(view) {
    var keyNow = view === 'hidden' ? hudKeepKey : '';
    if (view !== curHudView || keyNow !== curHudKeepKey) { restoreGameHud(); curHudView = view; curHudKeepKey = keyNow; }
    if (view === 'full') { forceFullHudPanels(); return; }
    if (!hiddenNatives) hiddenNatives = [];
    if (view === 'hidden') {
      var nk = ctx.GetChildCount ? ctx.GetChildCount() : 0;
      for (var i = 0; i < nk; i++) {
        var c = ctx.GetChild(i);
        if (!c || isOurPanel(c)) continue;
        if (isNativeDemoBarPanel(c)) continue;
        var kept = hudKeepIn[c.id];
        if (kept) {
          var gk = c.GetChildCount ? c.GetChildCount() : 0;
          for (var g = 0; g < gk; g++) {
            var gc = c.GetChild(g);
            if (gc && gc.id !== kept && gc.visible) hidePanel(gc, false);
          }
          continue;
        }
        if (c.visible) hidePanel(c, false);
      }
    } else { // 'game'
      for (var s = 0; s < SPEC_PANELS.length; s++)
        hidePanel(findNative(SPEC_PANELS[s]), true);
    }
  }
)HPJS"
R"HPJS(
  // ---- The HUD scaled into the native UI's preview ----------------------------------------------
  var viewportHudPanels = [];
  // Snap a transform back with NO animation, then on the next frame release every inline override
  // to CS2 (unless the panel was taken again meanwhile).
  function releaseLater(panel) {
    $.Schedule(0, function () {
      try {
        if (!panel || (panel.IsValid && !panel.IsValid())) return;
        if (panel.__camViewportAdjusted) return;
        panel.style.transformOrigin = null;
        panel.style.transform = null;
        panel.style.transition = null;
      } catch (e) {}
    });
  }
  function restoreHudViewport() {
    for (var i = 0; i < viewportHudPanels.length; i++) {
      var p = viewportHudPanels[i];
      try {
        if (!p || (p.IsValid && !p.IsValid())) continue;
        p.style.transition = 'none';
        p.style.transform = 'none';
        p.__camViewportAdjusted = false;
        p.__camViewportCss = '';
        releaseLater(p);
      } catch (e) {}
    }
    viewportHudPanels = [];
    forceClearViewportTransforms();
  }
  // The tracked list lives in this closure, but the HUD roots can still carry a transform from an
  // earlier script instance: sweep the live roots by their own flag too.
  function forceClearViewportTransforms() {
    var n = ctx.GetChildCount ? ctx.GetChildCount() : 0;
    for (var i = 0; i < n; i++) {
      var c = ctx.GetChild(i);
      if (!c || !isViewportHudRoot(c) || !c.__camViewportAdjusted) continue;
      try {
        c.style.transition = 'none';
        c.style.transform = 'none';
        c.__camViewportAdjusted = false;
        c.__camViewportCss = '';
        releaseLater(c);
      } catch (e) {}
    }
  }
  function rememberHudViewportPanel(p) {
    if (!p || p.__camViewportAdjusted) return;
    try {
      p.__camViewportAdjusted = true;
      viewportHudPanels.push(p);
    } catch (e) {}
  }
  // The HUD context is relaid out the moment the window is resized, so it answers the screen size.
  function hudSizeCss() {
    var sx = ctx.actualuiscale_x || 1, sy = ctx.actualuiscale_y || 1;
    return { w: (ctx.actuallayoutwidth || 0) / sx, h: (ctx.actuallayoutheight || 0) / sy, sx: sx, sy: sy };
  }
  // The HUD half of a VP scale break, reported once per change next to the render side's
  // vpscale.break lines (Render/VpScaleBreakMath.h).
  var hudBreak = '', hudBreaks = 0;
  function noteHudBreak(why, detail) {
    if (why === hudBreak) return;
    if (why) { hudBreaks++; $.Msg('[vpscale] hud break #' + hudBreaks + ' ' + why + ' ' + detail + '\n'); }
    else $.Msg('[vpscale] hud break #' + hudBreaks + ' recovered\n');
    hudBreak = why;
  }
  function applyGameHudViewport(active, rect) {
    if (!active || !rect || rect.length < 4) { noteHudBreak('', ''); restoreHudViewport(); return; }
    var hs = hudSizeCss();
    var rsx = hs.sx, rsy = hs.sy, rw = hs.w, rh = hs.h;
    if (!(rw > 1 && rh > 1)) {
      noteHudBreak('hud-size-unread', 'w=' + rw + ' h=' + rh);
      restoreHudViewport(); return;
    }
    var x0 = Number(rect[0]), y0 = Number(rect[1]), x1 = Number(rect[2]), y1 = Number(rect[3]);
    if (!(isFinite(x0) && isFinite(y0) && isFinite(x1) && isFinite(y1) && x1 > x0 && y1 > y0)) {
      noteHudBreak('bad-rect', 'rect=' + (Array.isArray(rect) ? rect.join(' ') : JSON.stringify(rect)));
      restoreHudViewport(); return;
    }
    noteHudBreak('', '');
    // Map the FULL screen 1:1 into the exact preview rect the world blit uses.
    var sx = x1 - x0, sy = y1 - y0;
    var tx = x0 * rw, ty = y0 * rh;
    var n = ctx.GetChildCount ? ctx.GetChildCount() : 0;
    for (var i = 0; i < n; i++) {
      var c = ctx.GetChild(i);
      if (!c || isOurPanel(c) || isNativeDemoBarPanel(c) || !isViewportHudRoot(c)) continue;
      rememberHudViewportPanel(c);
      try {
        // transform-origin stays '0% 0%' (the only form Panorama reliably accepts); scaling about
        // the SCREEN origin is compensated in the translate, which Panorama applies before the
        // scale, so it is fed pre-divided.
        var px = (c.actualxoffset || 0) / rsx, py = (c.actualyoffset || 0) / rsy;
        var ptx = tx - (1 - sx) * px, pty = ty - (1 - sy) * py;
        var cssTx = ptx / sx, cssTy = pty / sy;
        var css = 'translate3d(' + cssTx.toFixed(1) + 'px, ' + cssTy.toFixed(1) + 'px, 0px) scale3d('
          + sx.toFixed(5) + ', ' + sy.toFixed(5) + ', 1)';
        // Compare first: the transform only moves when the rect or the panel's layout does.
        if (c.__camViewportCss === css) continue;
        c.__camViewportCss = css;
        c.style.transition = 'none';
        c.style.transformOrigin = '0% 0%';
        c.style.transform = css;
      } catch (e2) {}
    }
  }

  // ---- api --------------------------------------------------------------------------------------
  $.MvmHudPatch = {
    apply: function () {
      var raw = '';
      try { raw = ctx.GetAttributeString('mvmhudpatch_state', ''); } catch (e) {}
      if (!raw) return;
      if (raw !== lastRaw) {
        try { st = JSON.parse(raw); lastRaw = raw; } catch (e1) { return; }
      }
      patchBar();
      setHudKeep(st);
      killFeedApply(st.killFeed);
      setDemoHudForCapture(!!st.captureHud);
      // F8 BLACKOUT: CS2's bar and the whole gameplay HUD go at once; nothing is closed, so the
      // second press restores exactly what was up.
      if (st.blackout) {
        applyHudView('hidden');
        applyGameHudViewport(false, null);
        setBarHidden(true);
        barBacking();
        return;
      }
      // CS2's native UI is up: its timeline replaces CS2's bar. The Game UI view applies (hidden
      // while the Bone Picker is open) and the HUD is scaled into the preview.
      if (st.nativeUi) {
        var v = st.bonePicker ? 'hidden' : (st.hudView || 'full');
        applyHudView(v);
        applyGameHudViewport(!!st.hudScale && v !== 'hidden', st.previewRect);
        setBarHidden(true);
        barBacking();
        return;
      }
      // Plain playback: the full HUD, CS2's bar shown unless a clean frame is wanted (a path
      // preview with the HUD masked, a render's capture).
      applyHudView(st.bonePicker ? 'hidden' : 'full');
      applyGameHudViewport(false, null);
      setBarHidden(!!st.previewHudHidden);
      barBacking();
    },
    // Hands every change back to CS2 (a demo closing, a recreated HUD).
    restore: function () {
      try { setDemoHudForCapture(false); setBarHidden(false); applyHudView('full'); restoreHudViewport(); } catch (e) {}
    }
  };
})();
)HPJS";

} // namespace Filmmaker
