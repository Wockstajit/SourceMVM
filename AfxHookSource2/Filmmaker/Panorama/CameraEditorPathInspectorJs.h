#pragma once

// PATH CAMERA inspector: the SELECTED CAMERA, PATH and SHORTCUTS cards. JS fragment concatenated
// (via #include, as an adjacent raw string literal) into the kCameraEditorJs body assembled in
// CameraEditorJs.h -- not a standalone script; it shares scope with the root IIFE. MUST follow
// CameraEditorCardsJs.h, whose card/tile builders it uses.
//
// LAYOUT (Docs/features/camera-editor-feature.md): two rail items.
//
//   KEYS / Camera 1..N       one rail row per camera (tick, curve, FOV), all opening the ONE
//                            SELECTED CAMERA card: nav, THIS CAMERA actions, Lens (FOV, Roll),
//                            Curve (Curve, Ease), Speed (Mode, Amount, Timing) as groups on one
//                            page; + Add / Clear all in the header; + Add camera under the list.
//
// The shortcuts are the key strip pinned above RENDER on this tab (CameraEditorJs.h).
// SELECTED CAMERA and PATH used to be two cards, then one card with three sub-tabs.
//
// NAME COLLISIONS ARE REAL HERE. Every *Js.h fragment is concatenated into ONE function scope,
// so a `var` in this file is visible to -- and clobberable by -- the render workspace, the
// Customize modal and the follow inspector. A plain `speedRow` here was silently overwritten
// by CameraEditorRenderJs.h's own `speedRow` (a Panel), and the PATH tab then stopped syncing
// entirely. Everything this fragment introduces is prefixed `path`.
//
// RULES KEPT FROM THE 2026-07-29 PASS: mutually-exclusive settings are segmented strips, never
// cycle buttons or dropdowns; and rows never appear or disappear as a value changes -- a control
// that does not apply is DISABLED in place, because a vanishing row reflows everything under it.

R"EDJS(
    // ===================== SELECTED CAMERA ==============================
    // ONE card (Docs/features/camera-editor-feature.md): the old SELECTED CAMERA and PATH cards merged into pages Camera /
    // Curve / Speed, so everything about the path is one rail item.
    var selSec = edCard(inspectorBody, T('SELECTED CAMERA'), { titleKey: 'SELECTED CAMERA', edge: S.accent, rail: { tab: 'path', key: 'selcam', group: T('Keys') } });
    var pathSec = selSec;   // the merged card answers to both names
    // Clear all lives in the header beside + Add (2026-10 sidebar cleanup): it is about the whole
    // path, not this camera. showClearConfirm is a hoisted declaration below.
    var clearAllBtn = selSec.__headerDanger(T('Clear all'), function () { showClearConfirm(); });
    var addBtn = selSec.__headerAction(T('+ Add'), function () { cmd('mirv_filmmaker camtl addkey'); });
    mvmTourAdd('editor.addkey', addBtn);

    // ---- the rail lists the cameras -----------------------------------------------------------
    // The Path rail is the KEY LIST (2026-10 sidebar cleanup): one row per camera with its tick,
    // all opening this one card; clicking a row selects that camera. Rows are rebuilt when the
    // count changes and their summaries follow the state every frame. With no cameras, one row
    // says so. `+ Add camera` closes the list.
    var pathRailKeys = -1, pathRailRows = [], pathRailAdd = null, pathRailSel = '';
    function pathRailRebuild(count) {
      var i, r0 = edRails.path;
      // Every row goes, the card's own 'selcam' row included: the list below is the whole rail.
      if (r0) for (var k0 in r0.items) edRailRemove('path', k0);
      pathRailRows = [];
      if (pathRailAdd) { try { pathRailAdd.DeleteAsync(0); } catch (e) {} pathRailAdd = null; }
      var n = Math.max(1, count);
      for (i = 0; i < n; i++) (function (idx) {
        var key = count > 0 ? ('key' + idx) : 'selcam';
        // The rail shows/hides the CARD panel (selSec.__card), not the body selSec is.
        var it = edRailAdd('path', key, T('Keys'), count > 0 ? T('Camera {0}', idx + 1) : T('No cameras'), S.accent, selSec.__card);
        if (count > 0) {
          it.row.SetPanelEvent('onactivate', function () {
            cmd('mirv_filmmaker camtl select ' + idx);
            edSelectCard('path', key, false);
          });
        }
        pathRailRows.push(key);
      })(i);
      var host = edRails.path.host;
      pathRailAdd = btn(host, T('+ Add camera'), function () { cmd('mirv_filmmaker camtl addkey'); }, S.label);
      pathRailAdd.style.width = '100%'; pathRailAdd.style.marginTop = '6px'; pathRailAdd.style.marginRight = '0px';
      pathRailAdd.style.paddingTop = '7px'; pathRailAdd.style.paddingBottom = '7px';
      pathRailAdd.__bgBase = S.clear; pathRailAdd.__brBase = '#ffffff22'; btnVisual(pathRailAdd);
      pathRailAdd.__lbl.style.fontSize = '12px'; pathRailAdd.__lbl.style.fontWeight = 'bold';
      pathRailAdd.__lbl.style.horizontalAlign = 'center'; pathRailAdd.__lbl.style.letterSpacing = '0.8px';
      pathRailKeys = count;
    }
    function pathRailSync(st) {
      var count = st.count || 0;
      if (count !== pathRailKeys) pathRailRebuild(count);
      var r = edRails.path, i;
      if (!r) return;
      var ticks = st.keyTicks || [];
      for (i = 0; i < pathRailRows.length; i++) {
        var it = r.items[pathRailRows[i]]; if (!it) continue;
        var text = count > 0
          ? (T('Tick {0}', ticks[i] !== undefined ? Math.round(ticks[i]) : '?') + ' · ' + ((st.interp || 'Linear') === 'Linear' ? T('Linear') : T('Smooth'))
             + (i === st.selected && st.sel ? ' · ' + T('FOV {0}', num(st.sel.fov).toFixed(1)) : ''))
          : T('Press {0} to place one', K('marker.place', 'K'));
        if (it.sum.text !== text) { it.sum.text = text; it.sum.visible = text.length > 0; }
      }
      var want = count > 0 && st.selected >= 0 ? ('key' + st.selected) : pathRailRows[0];
      if (want && want !== r.sel && r.items[want]) edSelectCard('path', want, false);
    }

    var pathSelPage = selSec;

    // ---- CAMERAS: more cameras per demo and the cuts between them (Movie/CameraTracks.h) ---------
    // A strip of camera buttons: the lit one is being edited, and every key on this card is its key.
    // + adds a camera and edits it. Under it the cut edit: cut to the edited camera at the playhead,
    // the cuts so far (✕ removes one), and Follow cuts, which makes playback and Camera Path renders
    // switch cameras at the cuts. Rows are rebuilt only when the cameras or the cuts change.
    edSubHead(pathSelPage, T('Cameras'));
    var pathTrackStrip = mk('Panel', pathSelPage); pathTrackStrip.hittest = false; pathTrackStrip.hittestchildren = true;
    pathTrackStrip.style.flowChildren = 'right-wrap'; pathTrackStrip.style.width = '100%';
    pathTrackStrip.style.marginTop = '4px';
    edEndTileLine(pathSelPage);
    var pathTrackSig = '', pathTrackBtns = [];
    function pathTrackCell(caption, onClick, tip) {
      var b = btn(pathTrackStrip, caption, onClick, S.label);
      b.style.height = '30px'; b.style.minWidth = '64px';
      b.style.paddingTop = '0px'; b.style.paddingBottom = '0px';
      b.style.paddingLeft = '10px'; b.style.paddingRight = '10px';
      b.style.marginRight = UI.line.cellGap + 'px'; b.style.marginBottom = UI.line.cellGap + 'px';
      b.__lbl.style.fontSize = '12px'; b.__lbl.style.fontWeight = 'bold'; b.__lbl.style.whiteSpace = 'nowrap';
      b.__lbl.style.horizontalAlign = 'center'; b.__lbl.style.verticalAlign = 'center';
      edSegCell(b);
      b.__brBase = '#ffffff1a'; b.__brSel = S.accent.substring(0, 7) + '99'; btnVisual(b);
      if (tip) edTip(b, tip);
      return b;
    }
    function pathTrackRebuild(tr) {
      pathTrackStrip.RemoveAndDeleteChildren();
      pathTrackBtns = [];
      (tr.list || []).forEach(function (cam, idx) {
        pathTrackBtns.push(pathTrackCell(cam.name, function () { cmd('mirv_filmmaker camtracks edit ' + idx); },
          T('Edit this camera. Its keys show on this card, the timeline and the graph.')));
      });
      pathTrackCell('+', function () { cmd('mirv_filmmaker camtracks add'); }, T('Add a camera and edit it.'));
    }
    var pathCutActions = edEvenActions(pathSelPage, T('Cuts'), [
      [T('Cut to it here'), function () {
        if (st && st.tracks) cmd('mirv_filmmaker camtracks cut ' + Math.round(num(st.tick)) + ' ' + st.tracks.active);
      }, 'primary'],
      [T('Remove camera'), function () {
        if (st && st.tracks && (st.tracks.list || []).length > 1) cmd('mirv_filmmaker camtracks remove ' + st.tracks.active);
      }, 'danger']
    ]);
    edTip(pathCutActions.btns[0], T('From the playhead on, the cut edit shows the camera being edited.'));
    edTip(pathCutActions.btns[1], T('Delete the camera being edited, its keys and its cuts.'));
    var pathCutList = mk('Panel', pathSelPage); pathCutList.hittest = false; pathCutList.hittestchildren = true;
    pathCutList.style.flowChildren = 'down'; pathCutList.style.width = '100%'; pathCutList.style.marginTop = '4px';
    edEndTileLine(pathSelPage);
    var pathCutSig = '';
    function pathCutRebuild(tr) {
      pathCutList.RemoveAndDeleteChildren();
      var cuts = tr.cuts || [], names = tr.list || [];
      if (!cuts.length) {
        var none = edNote(pathCutList, T('No cuts yet. A cut switches the shot to a camera from its tick on.'));
        none.style.marginTop = '0px';
        return;
      }
      cuts.forEach(function (c, n) {
        var row = mk('Panel', pathCutList); row.hittest = false; row.hittestchildren = true;
        row.style.flowChildren = 'right'; row.style.width = '100%'; row.style.height = '28px';
        row.style.marginBottom = '2px'; row.style.paddingLeft = UI.line.padH + 'px';
        row.style.borderRadius = '3px'; row.style.backgroundColor = S.tileBg;
        var name = names[c.track] ? names[c.track].name : '?';
        var t = lbl(row, T('Tick {0}', c.tick) + '  →  ' + name, S.value, 12); t.hittest = false;
        t.style.width = 'fill-parent-flow(1.0)'; t.style.verticalAlign = 'center'; t.style.fontFamily = S.fontMonodigit;
        var x = btn(row, '✕', function () { cmd('mirv_filmmaker camtracks uncut ' + n); }, S.label);
        x.style.width = '28px'; x.style.height = '24px'; x.style.verticalAlign = 'center';
        x.style.paddingTop = '0px'; x.style.paddingBottom = '0px'; x.style.marginRight = '2px';
        x.__lbl.style.horizontalAlign = 'center'; x.__lbl.style.verticalAlign = 'center'; x.__lbl.style.fontSize = '11px';
        edTip(x, T('Remove this cut'));
      });
    }
    var pathFollowCutsTog = edSwitchTile(pathSelPage, T('Follow cuts'),
      T('Playback and Camera Path renders switch cameras at the cuts. Scrubbing still shows the camera being edited.'),
      function () { cmd('mirv_filmmaker camtracks follow toggle'); });
    function pathTracksSync(tr) {
      if (!tr) return;
      var sig = JSON.stringify(tr.list ? tr.list.map(function (c) { return c.name; }) : []);
      if (sig !== pathTrackSig) { pathTrackSig = sig; pathTrackRebuild(tr); }
      for (var i = 0; i < pathTrackBtns.length; i++) btnSel(pathTrackBtns[i], i === tr.active);
      var csig = sig + JSON.stringify(tr.cuts || []);
      if (csig !== pathCutSig) { pathCutSig = csig; pathCutRebuild(tr); }
      btnEnable(pathCutActions.btns[1], (tr.list || []).length > 1);
      pathFollowCutsTog.set(!!tr.follow);
      pathFollowCutsTog.state(!(tr.cuts || []).length ? ''
        : tr.program ? T('ticks {0}–{1}', tr.first, tr.last)
        : (tr.follow ? T('every camera cut to needs 2 keys') : T('off')));
    }

    edSubHead(pathSelPage, T('Keys'));
    // The prev / next / which-one tile: ◀  Key #n / count + its tick  ▶
    var pathNavRow = mk('Panel', pathSelPage); pathNavRow.hittest = false; pathNavRow.hittestchildren = true;
    pathNavRow.style.flowChildren = 'right'; pathNavRow.style.width = '100%';
    pathNavRow.style.height = '52px'; pathNavRow.style.marginTop = '4px';
    pathNavRow.style.paddingLeft = '6px'; pathNavRow.style.paddingRight = '6px';
    pathNavRow.style.borderRadius = '3px';
    pathNavRow.style.backgroundColor = S.tileBg;
    edEndTileLine(pathSelPage);
    function pathNavBtn(glyph, delta) {
      var b = btn(pathNavRow, glyph, function () { cmd('mirv_filmmaker camtl selectdelta ' + delta); }, S.value);
      b.style.width = '44px'; b.style.height = '38px'; b.style.verticalAlign = 'center';
      b.style.paddingTop = '0px'; b.style.paddingBottom = '0px'; b.style.marginRight = '0px';
      b.__lbl.style.horizontalAlign = 'center'; b.__lbl.style.verticalAlign = 'center';
      b.__lbl.style.fontSize = '15px';
      return b;
    }
    var navPrev = pathNavBtn('◀', -1);
    var pathNavMid = mk('Panel', pathNavRow); pathNavMid.hittest = false;
    pathNavMid.style.flowChildren = 'down'; pathNavMid.style.width = 'fill-parent-flow(1.0)';
    pathNavMid.style.verticalAlign = 'center';
    var selLbl = lbl(pathNavMid, T('No cameras'), S.value, 15);
    // Centred by ALIGNMENT, not text-align: in game a 100%-wide label in this column kept its
    // text at the left edge.
    selLbl.hittest = false; selLbl.style.fontWeight = 'bold';
    selLbl.style.horizontalAlign = 'center'; selLbl.style.whiteSpace = 'nowrap';
    var selTickLbl = lbl(pathNavMid, '', S.muted, 11);
    selTickLbl.hittest = false; selTickLbl.style.horizontalAlign = 'center';
    selTickLbl.style.marginTop = '2px'; selTickLbl.style.fontFamily = S.fontMonodigit;
    var navNext = pathNavBtn('▶', 1);
    navNext.style.marginRight = '0px';
)EDJS"
R"EDJS(
    // ---- CAMERA KEY TABLE: scannable rows (tick/time, FOV, roll) + pager + Undo/Redo ----
    var PATH_TBL_PAGE = 5;
    var pathTblPage = 0, pathTblLastSel = -2, pathTblSig = '';
    var pathTblHead = mk('Panel', pathSelPage); pathTblHead.hittest = false; pathTblHead.hittestchildren = true;
    pathTblHead.style.flowChildren = 'right'; pathTblHead.style.width = '100%'; pathTblHead.style.height = '26px';
    pathTblHead.style.marginTop = '6px';
    var pathTblPager = lbl(pathTblHead, '', S.hint, 11); pathTblPager.hittest = false;
    pathTblPager.style.verticalAlign = 'center'; pathTblPager.style.width = 'fill-parent-flow(1.0)';
    pathTblPager.style.fontFamily = S.fontMonodigit;
    function pathTblMiniBtn(caption, onClick, tip) {
      var b = btn(pathTblHead, caption, onClick, S.label);
      b.style.height = '22px'; b.style.minWidth = '26px';
      b.style.paddingTop = '0px'; b.style.paddingBottom = '0px';
      b.style.paddingLeft = '6px'; b.style.paddingRight = '6px';
      b.style.marginRight = '4px'; b.style.verticalAlign = 'center';
      b.__lbl.style.fontSize = '11px'; b.__lbl.style.fontWeight = 'bold';
      b.__lbl.style.horizontalAlign = 'center'; b.__lbl.style.verticalAlign = 'center';
      if (tip) edTip(b, tip);
      return b;
    }
    var pathTblPrev = pathTblMiniBtn('◀', function () {
      if (pathTblPage > 0) { pathTblPage--; pathTblSig = ''; pathTableSync(st); }
    }, T('Previous page of camera keys'));
    var pathTblNext = pathTblMiniBtn('▶', function () {
      var n = (st && st.keys) ? st.keys.length : 0;
      if ((pathTblPage + 1) * PATH_TBL_PAGE < n) { pathTblPage++; pathTblSig = ''; pathTableSync(st); }
    }, T('Next page of camera keys'));
    var pathTblUndo = pathTblMiniBtn(T('Undo'), function () { cmd('mirv_filmmaker camtl undo'); }, T('Undo last camera key edit'));
    var pathTblRedo = pathTblMiniBtn(T('Redo'), function () { cmd('mirv_filmmaker camtl redo'); }, T('Redo camera key edit'));
    pathTblRedo.style.marginRight = '0px';

    var pathTblCols = mk('Panel', pathSelPage); pathTblCols.hittest = false;
    pathTblCols.style.flowChildren = 'right'; pathTblCols.style.width = '100%'; pathTblCols.style.height = '20px';
    pathTblCols.style.marginTop = '2px'; pathTblCols.style.paddingLeft = '8px'; pathTblCols.style.paddingRight = '8px';
    function pathTblColHdr(text, w, align) {
      var l = lbl(pathTblCols, text, S.hint, 10); l.hittest = false;
      l.style.width = w; l.style.verticalAlign = 'center'; l.style.fontWeight = 'bold';
      l.style.letterSpacing = '0.8px'; if (align) l.style.textAlign = align;
      return l;
    }
    pathTblColHdr('#', '28px');
    pathTblColHdr(T('Tick'), 'fill-parent-flow(1.0)');
    pathTblColHdr(T('Time'), '58px', 'right');
    pathTblColHdr(T('FOV'), '50px', 'right');
    pathTblColHdr(T('Roll'), '50px', 'right');

    var pathTblRows = mk('Panel', pathSelPage); pathTblRows.hittest = false; pathTblRows.hittestchildren = true;
    pathTblRows.style.flowChildren = 'down'; pathTblRows.style.width = '100%'; pathTblRows.style.marginTop = '2px';
    edEndTileLine(pathSelPage);

    function pathTableSync(cur) {
      if (!cur) return;
      var keys = cur.keys || [];
      var n = keys.length;
      var sel = cur.selected != null ? cur.selected : -1;
      if (sel !== pathTblLastSel) {
        pathTblLastSel = sel;
        if (sel >= 0 && sel < n) pathTblPage = Math.floor(sel / PATH_TBL_PAGE);
      }
      var maxPage = n > 0 ? Math.floor((n - 1) / PATH_TBL_PAGE) : 0;
      if (pathTblPage > maxPage) pathTblPage = maxPage;
      if (pathTblPage < 0) pathTblPage = 0;
      var start = pathTblPage * PATH_TBL_PAGE;
      var end = Math.min(n, start + PATH_TBL_PAGE);
      var rate = (cur.tickRate && cur.tickRate > 0) ? cur.tickRate : 64;
      var sig = pathTblPage + ':' + sel + ':' + n + ':' + rate.toFixed(1) + ':'
        + keys.slice(start, end).map(function (k) { return k.t + '/' + num(k.fov).toFixed(1) + '/' + num(k.roll).toFixed(1); }).join(';');
      if (sig === pathTblSig) return;
      pathTblSig = sig;
      pathTblPager.text = n > 0 ? T('{0}–{1} of {2}', start + 1, end, n) : T('No camera keys');
      pathTblPrev.visible = pathTblNext.visible = (n > PATH_TBL_PAGE);
      btnEnable(pathTblPrev, pathTblPage > 0);
      btnEnable(pathTblNext, end < n);
      pathTblCols.visible = (n > 0);
      pathTblRows.RemoveAndDeleteChildren();
      for (var i = start; i < end; i++) (function (idx, k) {
        var isSel = (idx === sel);
        var r = mk('Panel', pathTblRows); r.hittest = true;
        r.style.flowChildren = 'right'; r.style.width = '100%'; r.style.height = '26px';
        r.style.marginBottom = '2px'; r.style.paddingLeft = '6px'; r.style.paddingRight = '8px';
        r.style.borderRadius = '3px';
        r.style.backgroundColor = isSel ? S.bgRaised : S.tileBg;
        r.style.borderLeft = '2px solid ' + (isSel ? S.accent : S.clear);
        r.SetPanelEvent('onmouseover', function () { if (!isSel) r.style.backgroundColor = S.btnHover; });
        r.SetPanelEvent('onmouseout', function () { r.style.backgroundColor = isSel ? S.bgRaised : S.tileBg; });
        r.SetPanelEvent('onactivate', function () { cmd('mirv_filmmaker camtl select ' + idx); });
        function cell(text, w, col, align) {
          var l = lbl(r, text, col, 11); l.hittest = false;
          l.style.width = w; l.style.verticalAlign = 'center'; l.style.fontFamily = S.fontMonodigit;
          l.style.whiteSpace = 'nowrap'; if (align) l.style.textAlign = align;
          return l;
        }
        cell(String(idx + 1), '28px', isSel ? S.accent : S.hint);
        cell(String(Math.round(num(k.t))), 'fill-parent-flow(1.0)', isSel ? S.value : S.label);
        cell((num(k.t) / rate).toFixed(1) + 's', '58px', S.hint, 'right');
        cell(num(k.fov).toFixed(1), '50px', isSel ? S.value : S.label, 'right');
        cell(num(k.roll).toFixed(1) + '°', '50px', S.hint, 'right');
      })(i, keys[i]);
    }

    // THIS CAMERA: one row of equal-width buttons under a small heading (Docs/features/camera-editor-feature.md; original rail fix).
    // Disabled in place, never hidden, so the row never reflows under the pointer.
    // `marker reposition` is the INTERACTIVE move behind the marker popup: arm, fly the free cam,
    // left-click (or F) to drop it. It is this camera's primary action, so it leads the row.
    var pathKeyActions = edEvenActions(pathSelPage, T('This camera'), [
      [T('Reposition'), function () { if (st && st.selected >= 0) cmd('mirv_filmmaker marker reposition'); }, 'primary'],
      [T('Move to playhead'), function () {
        if (st && st.selected >= 0) cmd('mirv_filmmaker camtl movekey ' + st.selected + ' ' + st.tick);
      }],
      [T('Delete'), function () { if (st && st.selected >= 0) cmd('mirv_filmmaker camtl delkey ' + st.selected); }, 'danger']
    ]);
    var reposBtn = pathKeyActions.btns[0], retimeBtn = pathKeyActions.btns[1], delBtn = pathKeyActions.btns[2];
    mvmTourAdd('editor.repos', reposBtn);
    edNote(pathSelPage, T('Reposition: fly the free cam to where you want it, then click (or press {0}) to drop the camera there.', K('marker.edit', 'F')));
    // Pause after capture (editor.timeline.pauseaftercapture, saved): placing a key while the demo
    // plays pauses it, so the next one is lined up on a still frame. Same switch as the standalone
    // timeline's "Pause on add".
    var pathPauseTog = edSwitchTile(pathSelPage, T('Pause on add'),
      T('Adding a camera key while the demo plays pauses it, so you can line up the next one.'),
      function () { cmd('mirv_filmmaker camtl pausecapture toggle'); });

    edSubHead(pathSelPage, T('Lens'));
    var pathFovTile = edValueTile(pathSelPage, {
      label: T('FOV'), min: 1, max: 170, decimals: 1, unit: '', fill: S.axis[6],
      tip: T('Field of view on the selected camera.'),
      onChange: function (v) {
        if (st && st.selected >= 0) {
          cmd('mirv_filmmaker camtl setvalpreview ' + st.selected + ' ' + CH_FOV + ' ' + v.toFixed(3));
        }
      },
      onBegin: function () { if (st && st.selected >= 0) cmd('mirv_filmmaker camtl editbegin'); },
      onEnd: function () { cmd('mirv_filmmaker camtl editend'); }
    });
    mvmTourAdd('editor.fov', pathFovTile.tile);
    var pathRollTile = edValueTile(pathSelPage, {
      label: T('Roll'), min: -180, max: 180, decimals: 1, unit: '°', fill: S.axis[5],
      tip: T('Camera roll on the selected camera.'),
      onChange: function (v) {
        if (st && st.selected >= 0) {
          cmd('mirv_filmmaker camtl setvalpreview ' + st.selected + ' ' + CH_ROLL + ' ' + v.toFixed(3));
        }
      },
      onBegin: function () { if (st && st.selected >= 0) cmd('mirv_filmmaker camtl editbegin'); },
      onEnd: function () { cmd('mirv_filmmaker camtl editend'); }
    });
    var lensHint = edNote(pathSelPage, '');
)EDJS"
R"EDJS(
    // ===================== CURVE / SPEED (pages of the same card) ======================
    // Curve is the whole path; Ease belongs to the SELECTED key. Both mirror onto the graph
    // editor and the timeline, so the three surfaces are views of one value rather than copies.
    // ONE page (2026-10 sidebar cleanup): Camera, Curve and Speed were three sub-tabs; now they are
    // groups on the one page, so a camera is edited without a click per aspect.
    var pathCurvePage = selSec.__group(T('Curve · whole path'));
    var INTERP = [['Linear', T('Linear')], ['Smooth', T('Smooth')]];
    var pathInterpRow = edModeRow(pathCurvePage, T('Curve'), INTERP, null, function (which) {
      // The path interp is binary; mirror the value it is ABOUT to become onto the graph editor.
      cmd('mirv_filmmaker marker interp cycle');
      cmd('mirv_filmmaker grapheditor ' + (which === 'Linear' ? 'linear' : 'smooth'));
    }, T('How the camera moves between keys.'));

    var EASE = ['none', 'in', 'out', 'inout'];
    var pathEaseRow = edModeRow(pathCurvePage, T('Ease'),
      [['none', T('None')], ['in', T('In')], ['out', T('Out')], ['inout', T('In/Out')]], null,
      function (which) {
        if (!st || st.selected < 0) return;
        cmd('mirv_filmmaker camtl ease ' + st.selected + ' ' + which);
        cmd('mirv_filmmaker grapheditor ' + (which === 'none' ? 'linear' : ('ease ' + which + ' all')));
      },
      T('Ease on the SELECTED key — the same value the timeline’s Ease button and its right-click '
      + 'menu write.'));
    edNote(pathCurvePage, T('Ease belongs to the selected key; Curve is the whole path. Both mirror onto '
      + 'the graph editor and the timeline.'));

    var pathSpeedPage = selSec.__group(T('Speed'));
    var SPEEDMODE = [['Manual', T('Manual')], ['Per-Segment', T('Per-Seg')], ['Constant', T('Constant')]];
    var pathSpeedRow = edModeRow(pathSpeedPage, T('Mode'), SPEEDMODE, null, function (which) {
      // The command takes the mode by name (MarkerCommand.cpp: manual|constant|persegment).
      // It used to send `cycle` up to three times against the stale state, which with three
      // modes went full circle and left the mode where it was: Manual and Constant could not be
      // picked by clicking.
      var name = { 'Manual': 'manual', 'Per-Segment': 'persegment', 'Constant': 'constant' }[which];
      if (name) cmd('mirv_filmmaker marker speedmode ' + name);
    }, T('Manual follows the keys; Per-Segment and Constant drive the multiplier below.'));

    // One multiplier stepper serving both Per-Segment and Constant -- a LADDER (0.20 / 0.50 /
    // 0.80 / 1.00), not a slider. Disabled in Manual rather than removed.
    var pathMulRow = mk('Panel', pathSpeedPage); pathMulRow.hittest = false; pathMulRow.hittestchildren = true;
    pathMulRow.style.flowChildren = 'right'; pathMulRow.style.width = '100%';
    pathMulRow.style.marginTop = (UI.line.gap + 1) + 'px';
    pathMulRow.style.paddingLeft = UI.line.padH + 'px';
    edEndTileLine(pathSpeedPage);
    var pathMulName = lbl(pathMulRow, T('Amount'), S.label, 13);
    pathMulName.style.width = UI.line.label + 'px'; pathMulName.style.verticalAlign = 'center';
    pathMulName.style.whiteSpace = 'nowrap'; pathMulName.style.textOverflow = 'shrink';
    edTip(pathMulName, T('Steps through 0.20 / 0.50 / 0.80 / 1.00.'));
    var pathMulBox = mk('Panel', pathMulRow); pathMulBox.hittest = false; pathMulBox.hittestchildren = true;
    pathMulBox.style.flowChildren = 'right'; pathMulBox.style.width = 'fill-parent-flow(1.0)';
    pathMulBox.style.marginLeft = UI.line.colGap + 'px'; pathMulBox.style.height = '30px';
    pathMulBox.style.borderRadius = '3px'; pathMulBox.style.border = '1px solid #ffffff1a';
    var mulMinus = btn(pathMulBox, '−', function () { stepMul(-1); }, S.accent);
    var mulLbl = lbl(pathMulBox, '—', S.value, 13);
    mulLbl.hittest = false; mulLbl.style.width = 'fill-parent-flow(1.0)';
    mulLbl.style.textAlign = 'center'; mulLbl.style.verticalAlign = 'center';
    mulLbl.style.fontWeight = 'bold'; mulLbl.style.whiteSpace = 'nowrap'; mulLbl.style.textOverflow = 'shrink';
    mulLbl.style.fontFamily = S.fontMonodigit;
    var mulPlus = btn(pathMulBox, '+', function () { stepMul(1); }, S.accent);
    [mulMinus, mulPlus].forEach(function (b) {
      b.style.width = '34px'; b.style.height = '100%'; b.__lbl.style.horizontalAlign = 'center';
      b.__lbl.style.verticalAlign = 'center';
      b.style.paddingTop = '0px'; b.style.paddingBottom = '0px';
      b.style.marginRight = '0px'; b.style.borderRadius = '0px';
      b.__bgBase = S.clear; b.__brBase = S.clear; b.__accent = S.clear; btnVisual(b);
      b.__lbl.style.fontSize = '15px';
    });
    function stepMul(d) {
      if (!st) return;
      var perSeg = (st.speedMode === 'Per-Segment');
      var steps = [0.2, 0.5, 0.8, 1.0];
      var cur = perSeg ? (st.sel ? st.sel.speedMul : 1) : st.constSpeed;
      var idx = 0, best = 1e9;
      for (var i = 0; i < steps.length; i++) {
        var dd = Math.abs(steps[i] - cur);
        if (dd < best) { best = dd; idx = i; }
      }
      idx += (d > 0 ? 1 : -1);
      if (idx < 0) idx = 0;
      if (idx >= steps.length) idx = steps.length - 1;
      if (perSeg) {
        if (st.selected < 0) return;
        cmd('mirv_filmmaker camtl speed ' + st.selected + ' ' + steps[idx].toFixed(2));
      } else {
        cmd('mirv_filmmaker marker constspeed ' + steps[idx].toFixed(2));
      }
    }

    var TIMING = [['Live', T('Live')], ['Freeze', T('Freeze')]];
    var pathTimingRow = edModeRow(pathSpeedPage, T('Timing'), TIMING, null, function (which) {
      if (!st || st.timing !== which) cmd('mirv_filmmaker marker timing toggle');
    }, T('Live plays the demo along the path; Freeze holds the tick.'));
    var pathHint = edNote(pathSpeedPage, '');

    var dollyPage = selSec.__group(T('Dolly zoom'));
    var pathDollyHelp = T('Aim at a player. Each button creates camera keys from this view and playhead, even while paused.');
    var pathDollyNote = edNote(dollyPage, pathDollyHelp);
    pathDollyNote.style.minHeight = '30px';
    var dollySeconds = 3, dollyShare = 50;
    var dollyLenTile = edValueTile(dollyPage, { label: T('Duration'), min: 0.5, max: 12, decimals: 1, unit: 's', fill: S.value,
      tip: T('How long the shot lasts, from the current tick.'),
      onChange: function (v) { if (isFinite(v)) dollySeconds = Math.max(0.5, Math.min(12, v)); } });
    var dollyShareTile = edValueTile(dollyPage, { label: T('Travel'), min: 5, max: 90, decimals: 0, unit: '%', fill: S.value,
      tip: T('50% moves the camera half its starting distance from the subject.'),
      onChange: function (v) { if (isFinite(v)) dollyShare = Math.max(5, Math.min(90, v)); } });
    dollyLenTile.sync(dollySeconds); dollyShareTile.sync(dollyShare);
    function pathDollyRun(dir) {
      if (st && st.pathLive) return;
      cmd('mirv_filmmaker marker dollyzoom ' + dir + ' ' + dollySeconds.toFixed(1) + ' ' + Math.round(dollyShare) + '%');
    }
    var pathDollyActions = edActionGroup(dollyPage, T('Create'), [
      [T('Push in'), function () { pathDollyRun('in'); }],
      [T('Pull out'), function () { pathDollyRun('out'); }]
    ], 2, T('Replaces keys within the shot. Press {0} to play the camera path.', K('path.play', 'J')));
    edTip(pathDollyActions.btns[0], T('Move closer and widen the view to hold the subject’s size.'));
    edTip(pathDollyActions.btns[1], T('Move back and narrow the view to hold the subject’s size.'));
    var pathDollyMessage = '', pathDollyError = false, pathDollyUntil = 0;
    // DollyZoom::Build's failure reasons (DollyZoomMath.h), each a literal key for the catalog.
    function pathDollyReason(reason) {
      if (reason === 'the subject is too close to the camera') return T('The subject is too close to the camera.');
      if (reason === 'the shot needs a length') return T('The shot needs a length.');
      if (reason === 'the move is too small to see') return T('The move is too small to see.');
      return '';
    }
    function pathDollyResult(count, first, last, fallback, reason) {
      pathDollyError = !count;
      var why = count ? '' : pathDollyReason(reason);
      pathDollyMessage = count ? T('Created {0} camera keys at ticks {1}–{2}.', count, first, last)
        : T('Dolly zoom could not be created.') + (why ? ' ' + why : '');
      if (count && fallback) pathDollyMessage += ' ' + T('Used a point 300 units ahead.');
      if (count && reason) pathDollyMessage += ' ' + T('Travel was shortened to fit the lens.');
      pathDollyUntil = Date.now() + 8000;
    }

    // (The SHORTCUTS card is gone: the keys are the strip pinned above RENDER on this tab, built
    // in CameraEditorJs.h as edKeyStrip.)
    pathRailRebuild(0);
)EDJS"
R"EDJS(
    // ===================== the per-frame sync ===========================
    // One function rather than a block inside render(): the fragment that builds these controls
    // is the fragment that knows how to fill them, and render() then has nothing to say about
    // what the PATH tab contains.
    function syncPathInspector() {
      // Keep this a real BOOLEAN. Assigning the st.sel OBJECT to panel.visible throws in Panorama
      // and aborts the whole render, which previously blanked Transform, froze the lens tiles and
      // desynced the Path card.
      var has = (st.selected >= 0 && !!st.sel);

      pathRailSync(st);
      pathTracksSync(st.tracks);
      pathTableSync(st);
      selLbl.text = has ? T('Key #{0} / {1}', st.selected + 1, st.count)
                        : (st.count > 0 ? '— / ' + st.count : T('No cameras'));
      var tickTxt = has ? T('tick {0}', Math.round(num(st.sel.tick))) : (st.count > 0 ? T('No key selected') : T('Press {0} to place one', K('marker.place', 'K')));
      if (selTickLbl.text !== tickTxt) selTickLbl.text = tickTxt;
      // DISABLED, not hidden: hiding these changed the action grid's width budget under the user
      // every time the selection changed, so the whole row re-flowed.
      btnEnable(delBtn, has);
      btnEnable(retimeBtn, has);
      btnEnable(clearAllBtn, st.count > 0);
      btnEnable(reposBtn, has);
      pathPauseTog.set(!!st.pauseAfterCapture);
      var pathDollyPlaying = !!st.pathLive;
      btnEnable(pathDollyActions.btns[0], !pathDollyPlaying);
      btnEnable(pathDollyActions.btns[1], !pathDollyPlaying);
      var pathDollyHasResult = Date.now() < pathDollyUntil;
      var pathDollyCurrent = pathDollyPlaying ? T('Camera path playing')
        : (pathDollyHasResult ? pathDollyMessage : pathDollyHelp);
      if (pathDollyNote.text !== pathDollyCurrent) {
        pathDollyNote.text = pathDollyCurrent;
        pathDollyNote.style.color = pathDollyPlaying ? S.value
          : (pathDollyHasResult ? (pathDollyError ? S.dangerText : S.value) : S.hint);
      }

      pathFovTile.sync(has ? num(st.sel.fov) : 1);
      pathRollTile.sync(has ? num(st.sel.roll) : 0);
      lensHint.text = has ? T('FOV and roll belong to the selected camera and are keyed with it.')
                          : T('Select a camera to edit its lens.');

      var interpName = st.interp || 'Linear';
      pathInterpRow.sync(interpName);
      var easeIdx = (has && st.sel.ease) || 0;
      pathEaseRow.sync(has ? EASE[easeIdx] : '');
      for (var ek = 0; ek < EASE.length; ek++) btnEnable(pathEaseRow.btns[EASE[ek]], has);

      var speedName = st.speedMode || 'Manual';
      pathSpeedRow.sync(speedName);
      var timingName = (st.timing === 'Freeze') ? 'Freeze' : 'Live';
      pathTimingRow.sync(timingName);

      // The one multiplier stepper serves whichever speed mode is active, and is simply disabled
      // in Manual (where there is no multiplier to edit) rather than the row vanishing.
      var perSeg = (speedName === 'Per-Segment');
      var constMode = (speedName === 'Constant');
      var mulUsable = (perSeg && has && !st.sel.isLast) || constMode;
      btnEnable(mulMinus, mulUsable);
      btnEnable(mulPlus, mulUsable);
      var mulValue = perSeg ? (has ? st.sel.speedMul : null)
                            : (constMode ? (st.constSpeed != null ? st.constSpeed : 1) : null);
      mulLbl.text = perSeg
        ? (has ? T('Segment  x{0}', st.sel.speedMul.toFixed(2)) : T('select a key'))
        : (constMode ? T('Constant  x{0}', st.constSpeed != null ? st.constSpeed.toFixed(2) : '1.00')
                     : T('not used in Manual'));
      mulLbl.style.color = mulUsable ? S.value : S.inactive;
      pathHint.text = perSeg ? T('Per-Segment: each key carries its own speed into the next one.')
                    : (constMode ? T('Constant: one speed for the whole path.')
                                 : T('Manual: the path follows the demo timeline.'));

      // ---- the card summary: what the path is doing, for the pane header and the rail ----
      selSec.__note((has ? T('Camera {0} of {1}', st.selected + 1, st.count)
                         : (st.count > 0 ? TN(st.count, '{0} camera', '{0} cameras') : T('No cameras')))
        + ' · ' + (interpName === 'Linear' ? T('linear') : T('smooth')) + ' · '
        + (has ? ({ none: T('no ease'), in: T('ease in'), out: T('ease out'), inout: T('ease in/out') }[EASE[easeIdx]])
               : T('no key')) + ' · '
        + (perSeg ? T('per-segment {0}x', mulValue != null ? mulValue.toFixed(2) : '1.00')
           : constMode ? T('constant {0}x', mulValue != null ? mulValue.toFixed(2) : '1.00')
           : T('manual')));
    }
)EDJS"
