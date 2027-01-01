#pragma once

// Fragment 1 of the Play-page script: the $.MvmPlay namespace, the hidden host panel that
// carries the C++<->JS bridge attributes, the self-heal tick, and the tab strip itself.
//
// WHY A TICK AND NOT A ONE-SHOT: mainmenu_play.xml is created and destroyed as the user
// navigates the main menu, and CS2 restores the saved server setting (which may be Official
// Matchmaking) every time it comes back. A single pass at inject time would be undone by the
// first navigation. The tick is cheap: it caches PlayTypeTopNav and only re-traverses the
// panel tree when that cached panel stops being valid.
//
// WHAT IT DOES NOT DO: it never replaces a native onactivate handler. The tabs keep CS2's own
// handlers, so PlayMenu's internal bookkeeping (m_serverSetting, the map-group containers)
// stays correct; we only hide panels, relabel one, and -- when the page lands on the hidden
// Official tab -- dispatch Activated on Practice exactly the way a click would.

namespace Filmmaker {

inline const char* kPlayMenuStripJs = R"FMJS(
(function () {
)FMJS"
#include "../Panorama/LocalizationJs.h"
R"FMJS(
  try {
    function topRootOf(p) { var r = p; while (r && r.GetParent && r.GetParent()) r = r.GetParent(); return r; }
    var ctx = $.GetContextPanel();
    var root = topRootOf(ctx);

    // Sweep ONLY PlayMenu/Workshop-owned panels left behind by a previous injection.
    // Narrowed from the broad 'Mvm' prefix so rebuilding PlayMenu never deletes unrelated
    // main-menu roots (Community, SettingsTab, VideoSettingsResolution, EasterEggs, Onboarding).
    function isPlayMenuId(id) {
      return !!id && (id.indexOf('MvmPlay') === 0 || id.indexOf('MvmWorkshop') === 0 || id.indexOf('MvmWs') === 0);
    }
    var doomed = [];
    (function collect(p) {
      try {
        if (isPlayMenuId(p.id)) { doomed.push(p); return; }  // children go with it
        for (var i = 0; i < p.GetChildCount(); ++i) collect(p.GetChild(i));
      } catch (e) {}
    })(root);
    for (var d = 0; d < doomed.length; ++d) {
      try { doomed[d].DeleteAsync(0); } catch (e) {}
    }

    var menuContent = root.FindChildTraverse('JsMainMenuContent');
    var host = $.CreatePanel('Panel', menuContent || ctx, 'MvmPlayMenuHost', {});
    host.visible = false; host.style.width = '0px'; host.style.height = '0px';

    var M = {};
    $.MvmPlay = M;
    M.host = host;
    M.root = root;
    M.ticks = 0;
    M.hooks = [];          // extra per-tick work, registered by later fragments
    M.strips = 0;          // how many times we bounced the page off Official Matchmaking

    // JS -> C++ command queue. FilmmakerMenu-style: newline separated, drained and cleared by
    // the C++ pump every frame.
    M.cmd = function (line) {
      try { host.SetAttributeString('cmd', host.GetAttributeString('cmd', '') + line + '\n'); } catch (e) {}
    };

    // ---- panel helpers -------------------------------------------------------------------
    // PlayTypeTopNav is the whole top navbar; everything the strip touches lives inside it, so
    // caching it turns a full-tree traversal per tick into a validity check.
    var navCache = null;
    M.nav = function () {
      try { if (navCache && navCache.IsValid()) return navCache; } catch (e) { navCache = null; }
      try { navCache = root.FindChildTraverse('PlayTypeTopNav'); } catch (e) { navCache = null; }
      return navCache;
    };
    M.find = function (id) { try { return root.FindChildTraverse(id); } catch (e) { return null; } };
    M.hide = function (p) {
      if (!p) return;
      try { p.visible = false; } catch (e) {}
      try { p.enabled = false; } catch (e) {}
    };
    // The Practice tab's caption is an unnamed <Label> child of the RadioButton, so it has to
    // be found by shape. GameModeAlert (the notification dot) is the other child and must not
    // be mistaken for it.
    M.labelOf = function (p) {
      if (!p) return null;
      try {
        for (var i = 0; i < p.GetChildCount(); ++i) {
          var c = p.GetChild(i);
          if (!c || c.id === 'GameModeAlert') continue;
          if (c.paneltype === 'Label') return c;
        }
      } catch (e) {}
      return null;
    };

    // Clicks a native button for real. The THIRD argument is not optional: native
    // mainmenu.js:999 dispatches ('Activated', panel, 'mouse'), and without the source string
    // the event does not reach the panel's onactivate. Setting `checked` alone only moves the
    // radio highlight -- CS2's own _UpdateServerSettingBtns relies on that NOT firing the
    // handler -- so a strip that only set checked would leave PlayMenu's internal
    // m_serverSetting pointing at the tab we just hid.
    function activate(p) {
      if (!p) return false;
      try { p.checked = true; } catch (e) {}
      try { $.DispatchEvent('Activated', p, 'mouse'); } catch (e) { return false; }
      return true;
    }
    M.activate = activate;

    // ---- the strip -----------------------------------------------------------------------
    function applyStrip() {
      var nv = M.nav();
      if (!nv) return false;

      var off = nv.FindChildTraverse('Play-official');
      var com = nv.FindChildTraverse('PlayCommunity');
      var lis = nv.FindChildTraverse('Play-listen');

      M.hide(off);
      M.hide(com);

      if (lis) {
        var lbl = M.labelOf(lis);
        var practice = T('Practice');
        if (lbl) { try { if (lbl.text !== practice) lbl.text = practice; } catch (e) {} }
      }

      // CS2 restores the last used server setting on every visit. If that is Official the page
      // would open on a tab we just hid, leaving the user staring at matchmaking controls with
      // no way back. Dispatch the same event a click sends so PlayMenu.OnPressListenServers()
      // runs and its bookkeeping stays in sync. Guarded on off.checked, which our own dispatch
      // clears -- so this fires once per landing, not once per tick.
      if (off && lis) {
        var onOfficial = false;
        try { onOfficial = !!off.checked; } catch (e) {}
        if (onOfficial) {
          M.strips++;
          activate(lis);
        }
      }
      return true;
    }
    M.applyStrip = applyStrip;

    // ---- tick ----------------------------------------------------------------------------
    // STOPS WHEN THIS INJECTION'S HOST DIES. That is what makes a rebuild produce one set of
    // panels instead of two.
    //
    // $.Schedule loops are not tied to the script that started them: a re-injection leaves the
    // PREVIOUS round's tick running forever, holding its own `openBtn` / `bar` references. The
    // sweep at the top of the new round deletes those panels, the old loop sees its references
    // die, and it dutifully rebuilds them -- a second workshop sidebar, one more per rebuild.
    // (Measured: 1, then 2, then 3.)
    //
    // The sweep also deletes the old HOST, and the old loop closes over it, so "is my host still
    // alive" is the one question that distinguishes this round from a dead one -- no counter or
    // generation id needed, and none would survive anyway (each injection gets a fresh context).
    // Pauses while hidden in-demo (0 Hz) and backs off to 1.5 s when not on the Play page.
    var menuShown = true;
    try {
      var initMap = GameStateAPI.GetMapBSPName() || '';
      if (initMap && initMap.charAt(0) !== '<') menuShown = false;
    } catch (e) {}
    var tickScheduled = false;
    function tick() {
      tickScheduled = false;
      var mine = false;
      try { mine = !!(host && host.IsValid()); } catch (e) { mine = false; }
      if (!mine || !menuShown) return;   // superseded or hidden in-demo: stop until woken

      M.ticks++;
      var onPlay = false;
      try { onPlay = applyStrip(); } catch (e) {}
      if (onPlay) {
        for (var i = 0; i < M.hooks.length; ++i) {
          try { M.hooks[i](); } catch (e) {}
        }
      }
      tickScheduled = true;
      $.Schedule(onPlay ? 0.5 : 1.5, tick);
    }
    function wakeTick() {
      try { if (!host || !host.IsValid()) return; } catch (e) { return; }
      menuShown = true;
      if (!tickScheduled) { tickScheduled = true; $.Schedule(0.1, tick); }
    }
    function sleepTick() { menuShown = false; }
    try {
      $.RegisterForUnhandledEvent('CSGOShowMainMenu', wakeTick);
      $.RegisterForUnhandledEvent('CSGOHideMainMenu', sleepTick);
    } catch (e) {}
    if (menuShown) { tickScheduled = true; $.Schedule(0.1, tick); }

    // ---- shared modal plumbing -------------------------------------------------------------
    // Two things every overlay on this page needs, learned the hard way from shipping one
    // without them:
    //
    //   1. A CLICK-EATING BACKDROP. A floating panel does not stop input reaching what is behind
    //      it, so clicking "Head" in a settings modal also clicked the map tile underneath and
    //      the page navigated out from under the user.
    //   2. A PARENT THAT CARRIES THE MENU STYLESHEET. Panorama cascades styles from the layout
    //      file that owns a subtree, so a panel parented to the TOP ROOT gets no text styling at
    //      all and every Label renders in the default red-on-nothing fallback. Parent under the
    //      same panel the host lives in (JsMainMenuContent) and the menu's own styles apply.
    //      The cost is that the friends list, which owns its own stacking context, can still
    //      overlap the right edge; that is cosmetic, whereas unreadable text is not.
    //
    // The backdrop is a Button rather than a Panel because only a Button reliably swallows the
    // click, and giving it a close handler makes click-outside-to-dismiss fall out for free.
    M.overlayParent = function () {
      try {
        var p = M.host.GetParent();
        if (p) return p;
      } catch (e) {}
      return M.root;
    };
    // Every panel any fragment creates MUST have an id starting with 'Mvm' -- that prefix is what
    // the sweep above finds. A panel created with '' for an id is invisible to it and becomes the
    // next duplicate.
    //
    // netcon diagnostic: every panel of ours currently in the tree, with a count. One of each is
    // correct; a 2 means an injection left a copy behind. Short enough to drive over netcon,
    // which truncates an eval at 256 bytes -- the walk has to live here, not in the command.
    M.dupes = function () {
      var seen = {};
      function walk(p) {
        try {
          if (isPlayMenuId(p.id)) seen[p.id] = (seen[p.id] || 0) + 1;
          for (var i = 0; i < p.GetChildCount(); ++i) walk(p.GetChild(i));
        } catch (e) {}
      }
      walk(M.root);
      var out = '[mvmpanels]';
      for (var k in seen) if (seen.hasOwnProperty(k)) out += ' ' + k + '=' + seen[k];
      return out + '\n';
    };

)FMJS"
// MSVC caps one string literal at ~16 KB (C2026): the script continues in a second literal.
R"FMJS(
    // ---- Studio look -----------------------------------------------------------------------
    // The popups and the small controls this page adds use the native UI's Studio tokens
    // (Ui/UiTheme.h), so they read as the same app as the filmmaker's own windows. The page itself
    // stays CS2's. Every value is inline; Panorama has no :hover here, so hover and press are
    // painted from the panel events.
    var TK = M.TK = {
      scrim: 'rgba(0,0,0,0.70)', panel: '#15171bd9', line: '#ffffff12', rule: '#ffffff0d',
      btn: '#1c1f24', btnHot: '#23272d', btnDown: '#2a2e35', btnLine: '#ffffff1a',
      acc: '#6cb6ff', accHot: '#8cc6ff', accDown: '#58a6f0', ink: '#0a1220',
      field: '#0f1114', fieldHot: '#ffffff26', seg: '#2a2e35', on: '#34c26b', knob: '#a7adb7',
      title: '#f3f4f6', label: '#e7e9ec', label2: '#c9cdd3', caption: '#a7adb7', hint: '#8a919c'
    };
    M.styleText = function (l, size, color, weight) {
      l.style.fontFamily = 'Stratum2';
      l.style.fontSize = size + 'px';
      l.style.fontWeight = weight || 'normal';
      l.style.color = color;
      return l;
    };
    // Section caption: 11 bold, upper case, tracked 1.3 px.
    M.styleCaption = function (l) {
      M.styleText(l, 11, TK.caption, 'bold');
      l.style.textTransform = 'uppercase';
      l.style.letterSpacing = '1.3px';
      return l;
    };
    M.rule = function (parent, id) {
      var r = $.CreatePanel('Panel', parent, id, {});
      r.style.width = '100%'; r.style.height = '1px'; r.style.backgroundColor = TK.rule;
      return r;
    };
    // 28 px button, radius 4. kind 'primary' fills with the accent; anything else is the plain
    // #1c1f24 button. The caption is never clipped: the button grows to fit it.
    M.paintButton = function (b, state) {
      var s = state || 'rest', p = b.__kind === 'primary';
      var fill = p ? (s === 'down' ? TK.accDown : s === 'hot' ? TK.accHot : TK.acc)
                   : (s === 'down' ? TK.btnDown : s === 'hot' ? TK.btnHot : TK.btn);
      try {
        b.style.backgroundColor = fill;
        b.style.border = '1px solid ' + (p ? fill : TK.btnLine);
        if (b.__label) b.__label.style.color = p ? TK.ink : TK.label;
      } catch (e) {}
    };
    M.button = function (parent, id, caption, kind, action) {
      var b = $.CreatePanel('Button', parent, id, {});
      b.style.height = '28px';
      b.style.padding = '0px 12px';
      b.style.borderRadius = '4px';
      b.style.transitionProperty = 'background-color, border';
      b.style.transitionDuration = '0.08s';
      var l = mvmLabel(b, id + 'Label', { text: caption });
      M.styleText(l, 12, TK.label, 'bold');
      l.style.letterSpacing = '0.6px';
      l.style.textTransform = 'uppercase';
      l.style.whiteSpace = 'nowrap';
      l.style.horizontalAlign = 'center';
      l.style.verticalAlign = 'center';
      l.style.marginTop = '1px';
      b.__label = l;
      b.__kind = kind || 'plain';
      M.paintButton(b, 'rest');
      b.SetPanelEvent('onmouseover', function () { M.paintButton(b, 'hot'); });
      b.SetPanelEvent('onmouseout', function () { M.paintButton(b, 'rest'); });
      b.SetPanelEvent('onactivate', function () {
        M.paintButton(b, 'down');
        $.Schedule(0.09, function () { try { if (b.IsValid()) M.paintButton(b, 'hot'); } catch (e) {} });
        if (action) action();
      });
      return b;
    };

    M.makeOverlay = function (id, width) {
      var parent = M.overlayParent();
      var back = $.CreatePanel('Button', parent, id + 'Back', {});
      back.style.width = '100%';
      back.style.height = '100%';
      back.style.backgroundColor = TK.scrim;
      back.style.zIndex = '298';
      back.visible = false;

      // A floating Studio dialog: #15171b at 85% over the scrim, 1 px hairline, radius 6, a soft
      // shadow, 14 px padding.
      var panel = $.CreatePanel('Panel', parent, id, {});
      panel.style.zIndex = '299';
      panel.style.horizontalAlign = 'center';
      panel.style.verticalAlign = 'center';
      panel.style.width = width || '640px';
      panel.style.padding = '14px';
      panel.style.flowChildren = 'down';
      panel.style.backgroundColor = TK.panel;
      panel.style.border = '1px solid ' + TK.line;
      panel.style.borderRadius = '6px';
      panel.style.boxShadow = '#000000a0 0px 12px 40px 0px';
      panel.visible = false;

      var overlay = { back: back, panel: panel };
      back.SetPanelEvent('onactivate', function () { M.showOverlay(overlay, false); });
      return overlay;
    };
    M.showOverlay = function (overlay, show) {
      if (!overlay) return false;
      try { overlay.panel.visible = show; } catch (e) {}
      try { overlay.back.visible = show; } catch (e) {}
      return show;
    };
    M.overlayVisible = function (overlay) {
      try { return !!(overlay && overlay.panel.visible); } catch (e) { return false; }
    };
    M.overlayAlive = function (overlay) {
      try { return !!(overlay && overlay.panel.IsValid() && overlay.back.IsValid()); }
      catch (e) { return false; }
    };

    // Explicit checked styling. The native gamemode-setting-radiobutton class draws a small tick
    // box that is legible in a sidebar of five rows but not in a modal of twenty controls -- at
    // a glance there was no telling which option in a row was the active one.
    M.markChecked = function (btn, on) {
      try { btn.checked = !!on; } catch (e) {}
      try {
        // The segmented-track look: the chosen option lifted to #2a2e35, the rest left on the track.
        btn.style.backgroundColor = on ? TK.seg : TK.field;
        btn.style.color = on ? TK.title : TK.caption;
      } catch (e) {}
    };

    // ---- netcon navigation ---------------------------------------------------------------
    // CS2's console tokenizer rewrites a quoted string inside an eval ('Activated' comes out as
    // ' Activated ' and DispatchEvent rejects it), so live checks cannot pass string literals.
    // These wrap the navigation a check needs so the eval carries no quotes at all:
    //   mirv_filmmaker play eval $.MvmPlay.gotoPlay()
    //   mirv_filmmaker play eval $.MvmPlay.gotoWorkshop()
    M.gotoPlay = function () { return activate(M.find('MainMenuNavBarPlay')); };
    M.gotoWorkshop = function () {
      var nv = M.nav();
      return activate(nv ? nv.FindChildTraverse('PlayWorkshop') : null);
    };
    M.gotoPractice = function () {
      var nv = M.nav();
      return activate(nv ? nv.FindChildTraverse('Play-listen') : null);
    };

    // ---- netcon report -------------------------------------------------------------------
    // ui_eval truncates at 256 bytes, so live checks go through this instead of inline JS:
    //   mirv_filmmaker play eval $.Msg($.MvmPlay.report())
    M.report = function () {
      var nv = M.nav();
      var off = nv ? nv.FindChildTraverse('Play-official') : null;
      var lis = nv ? nv.FindChildTraverse('Play-listen') : null;
      var com = nv ? nv.FindChildTraverse('PlayCommunity') : null;
      var lbl = M.labelOf(lis);
      return '[mvmplay] ticks=' + M.ticks + ' nav=' + (nv ? 1 : 0) +
             ' offVis=' + (off ? (off.visible ? 1 : 0) : '-') +
             ' comVis=' + (com ? (com.visible ? 1 : 0) : '-') +
             ' lis=' + (lbl ? lbl.text : '-') +
             ' bounced=' + M.strips + '\n';
    };
  } catch (e) {
    try { $.Msg('[mvmplay] strip inject failed: ' + e + '\n'); } catch (e2) {}
  }
})();
)FMJS";

} // namespace Filmmaker
