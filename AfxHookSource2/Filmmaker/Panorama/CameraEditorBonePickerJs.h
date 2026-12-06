#pragma once

// BONE PICKER overlay (Movie/BonePicker.h): pick the bone an attached Follow Camera rides by
// pointing at the player. JS fragment concatenated (via #include, as an adjacent raw string
// literal) into the kCameraEditorJs body assembled in CameraEditorJs.h -- not a standalone script;
// it shares scope with the root IIFE. MUST follow CameraEditorFollowInspectorJs.h, whose Mount row
// opens it, and CameraEditorCardsJs.h, whose builders it uses.
//
// While st.follow.picker.open, a layer covers the preview:
//   the skeleton    every bone the backend projected (st.follow.picker.bones: [name, parent, x, y,
//                   visible], x/y as fractions of the frame), lines to each parent and a dot per
//                   joint; the common joints always, every bone with "Show every bone"
//   the pointer     click a dot to select it, drag anywhere else to circle the player, wheel to
//                   move in or out -- read off the OS-cursor pipe (st.mx / st.my / st.lmb)
//   the card        the selection, Overview / Camera view, Distance, the common joints as chips,
//                   Play, Cancel and Use this bone
//
// Every name here starts with folPk / folBone: all fragments share one function scope.

R"EDJS(
    // ---- bone names ---------------------------------------------------------------------------
    // "bone:hand_R" -> "hand_R"; anything else -> ''.
    function folBoneMountName(id) { return (typeof id === 'string' && id.indexOf('bone:') === 0) ? id.substring(5) : ''; }
    var FOL_BONE_PARTS = {
      head: T('Head'), neck: T('Neck'), spine: T('Spine'), pelvis: T('Pelvis'),
      clavicle: T('Collarbone'), arm_upper: T('Upper arm'), arm_lower: T('Forearm'), hand: T('Hand'),
      leg_upper: T('Thigh'), leg_lower: T('Shin'), ankle: T('Ankle'), ball: T('Toes')
    };
    // The joints a camera usually rides. Twist and helper bones (anything after the side letter)
    // and fingers are left to "Show every bone".
    var FOL_BONE_COMMON = { head: 1, neck: 1, spine: 1, pelvis: 1, clavicle: 1, arm_upper: 1,
                            arm_lower: 1, hand: 1, leg_upper: 1, leg_lower: 1, ankle: 1, ball: 1 };
    // Splits a skeleton name into { part, index, side ('l' | 'r' | ''), extra }:
    // "arm_upper_L" -> arm_upper / l, "spine_2" -> spine 2, "leg_upper_L_TWIST1" -> extra TWIST1.
    function folBoneParse(name) {
      var n = String(name || ''), side = '', extra = '', m = /^(.*?)_([lr])(?:_(.+))?$/i.exec(n);
      if (m) { n = m[1]; side = m[2].toLowerCase(); extra = m[3] || ''; }
      var index = '', mi = /^(.*?)_(\d+)$/.exec(n);
      if (mi) { n = mi[1]; index = mi[2]; }
      return { part: n.toLowerCase(), index: index, side: side, extra: extra };
    }
    function folBoneIsCommon(name) {
      var p = folBoneParse(name);
      return !p.extra && FOL_BONE_COMMON.hasOwnProperty(p.part);
    }
    // The joint in words. `short` leaves the side out, for a chip under a Left / Right heading.
    function folBoneLabel(name, short) {
      var p = folBoneParse(name);
      var word = FOL_BONE_PARTS.hasOwnProperty(p.part) ? FOL_BONE_PARTS[p.part] : p.part.replace(/_/g, ' ');
      // A numbered chain (spine_0..3) keeps its number; a lone numbered bone (head_0) drops it.
      if (p.index && p.part === 'spine') word += ' ' + p.index;
      else if (p.index && !FOL_BONE_PARTS.hasOwnProperty(p.part)) word += ' ' + p.index;
      if (p.extra) word += ' (' + p.extra.replace(/_/g, ' ').toLowerCase() + ')';
      if (short || !p.side) return word;
      return p.side === 'l' ? T('{0} · left', word) : T('{0} · right', word);
    }
)EDJS"
R"EDJS(

    // ---- the layer over the preview -------------------------------------------------------------
    var folPk = mk('Panel', root);
    folPk.hittest = false; folPk.visible = false;
    folPk.style.zIndex = '90';
    folPk.style.overflow = 'clip clip';
    var folPkLines = mk('Panel', folPk); folPkLines.hittest = false;
    folPkLines.style.width = '100%'; folPkLines.style.height = '100%';
    var folPkDots = mk('Panel', folPk); folPkDots.hittest = false;
    folPkDots.style.width = '100%'; folPkDots.style.height = '100%';
    var folPkTag = lbl(folPk, '', S.value, 13);
    folPkTag.hittest = false; folPkTag.visible = false;
    folPkTag.style.fontWeight = 'bold'; folPkTag.style.whiteSpace = 'nowrap';
    folPkTag.style.backgroundColor = '#0c0e12e6'; folPkTag.style.borderRadius = '3px';
    folPkTag.style.paddingLeft = '7px'; folPkTag.style.paddingRight = '7px';
    folPkTag.style.paddingTop = '3px'; folPkTag.style.paddingBottom = '3px';
    folPkTag.style.border = '1px solid #ffffff26';
    var folPkHint = lbl(folPk, '', S.label, 13);
    folPkHint.hittest = false;
    folPkHint.style.horizontalAlign = 'center'; folPkHint.style.verticalAlign = 'bottom';
    folPkHint.style.marginBottom = '12px'; folPkHint.style.whiteSpace = 'nowrap';
    folPkHint.style.backgroundColor = '#0c0e12d9'; folPkHint.style.borderRadius = '4px';
    folPkHint.style.paddingLeft = '12px'; folPkHint.style.paddingRight = '12px';
    folPkHint.style.paddingTop = '5px'; folPkHint.style.paddingBottom = '5px';

    // ---- the card ----------------------------------------------------------------------------
    var FOL_PK_CARD_W = 370;
    var folPkCard = mk('Panel', folPk);
    folPkCard.hittest = true; folPkCard.hittestchildren = true;
    folPkCard.style.position = '12px 12px 0px';
    folPkCard.style.width = FOL_PK_CARD_W + 'px';
    folPkCard.style.flowChildren = 'down';
    folPkCard.style.backgroundColor = S.sectionBg;
    folPkCard.style.border = '1px solid ' + S.accent.substring(0, 7) + '66';
    folPkCard.style.borderRadius = '4px';
    folPkCard.style.boxShadow = S.cardShadow;
    folPkCard.style.paddingTop = '10px'; folPkCard.style.paddingBottom = '10px';
    folPkCard.style.paddingLeft = '8px'; folPkCard.style.paddingRight = '8px';
    var folPkHead = mk('Panel', folPkCard); folPkHead.hittest = false;
    folPkHead.style.flowChildren = 'right'; folPkHead.style.width = '100%';
    folPkHead.style.paddingLeft = UI.line.padH + 'px'; folPkHead.style.paddingRight = UI.line.padH + 'px';
    var folPkTitle = lbl(folPkHead, T('PICK A BONE'), S.accent, 12);
    folPkTitle.hittest = false; folPkTitle.style.fontWeight = 'bold'; folPkTitle.style.letterSpacing = '1.5px';
    folPkTitle.style.verticalAlign = 'center'; folPkTitle.style.whiteSpace = 'nowrap';
    var folPkWho = lbl(folPkHead, '', S.label, 12);
    folPkWho.hittest = false; folPkWho.style.width = 'fill-parent-flow(1.0)'; folPkWho.style.textAlign = 'right';
    folPkWho.style.verticalAlign = 'center'; folPkWho.style.whiteSpace = 'nowrap'; folPkWho.style.textOverflow = 'ellipsis';
    folPkWho.style.marginLeft = '10px';
    var folPkSel = lbl(folPkCard, '', S.value, 18);
    folPkSel.hittest = false; folPkSel.style.fontWeight = 'bold'; folPkSel.style.marginTop = '8px';
    folPkSel.style.paddingLeft = UI.line.padH + 'px'; folPkSel.style.paddingRight = UI.line.padH + 'px';
    folPkSel.style.width = '100%'; folPkSel.style.whiteSpace = 'normal';
    var folPkRaw = lbl(folPkCard, '', S.hint, 12);
    folPkRaw.hittest = false; folPkRaw.style.fontFamily = S.fontMonodigit;
    folPkRaw.style.paddingLeft = UI.line.padH + 'px';

    var folPkViewRow = mk('Panel', folPkCard); folPkViewRow.hittest = false; folPkViewRow.hittestchildren = true;
    folPkViewRow.style.width = '100%'; folPkViewRow.style.marginTop = '10px';
    folPkViewRow.style.paddingLeft = UI.line.padH + 'px'; folPkViewRow.style.paddingRight = UI.line.padH + 'px';
    var folPkView = edSegmented(folPkViewRow, [['0', T('Overview')], ['1', T('Camera view')]], '100%',
      function (v) { cmd('mirv_filmmaker follow picker preview ' + v); }, 12);
    var folPkDistance = edValueTile(folPkCard, {
      label: T('Distance'), min: 12, max: 400, decimals: 0, unit: 'u', fill: S.accent,
      tip: T('How far the camera sits from the bone. The scroll wheel over the view does the same.'),
      onChange: function (v) { cmd('mirv_filmmaker follow picker distance ' + v.toFixed(0)); }
    });
    var folPkAll = edSwitchTile(folPkCard, T('Show every bone'),
      T('Dots for every bone of the model, fingers and twist bones included. Lines always show the whole skeleton.'),
      function () { folPkShowAll = !folPkShowAll; folPkAll.set(folPkShowAll); });
    var folPkShowAll = false;
    var folPkChips = mk('Panel', folPkCard); folPkChips.hittest = false; folPkChips.hittestchildren = true;
    folPkChips.style.flowChildren = 'down'; folPkChips.style.width = '100%';
    var folPkChipBtns = {}, folPkChipSig = '';
    function folPkChipGroup(title, names) {
      if (!names.length) return;
      edSubHead(folPkChips, title).style.paddingLeft = UI.line.padH + 'px';
      // Rows of four, built by hand: a Panorama right-wrap row does not grow, so wrapped chips
      // drew over the row above in game.
      var line = null;
      for (var i = 0; i < names.length; i++) (function (name) {
        if (i % 4 === 0) {
          line = mk('Panel', folPkChips); line.hittest = false; line.hittestchildren = true;
          line.style.flowChildren = 'right'; line.style.width = '100%';
          line.style.paddingLeft = UI.line.padH + 'px';
        }
        var b = btn(line, folBoneLabel(name, true), function () { cmd('mirv_filmmaker follow picker select ' + name); }, S.label);
        b.style.marginTop = '4px'; b.style.marginRight = '4px';
        b.style.paddingTop = '4px'; b.style.paddingBottom = '4px';
        b.style.paddingLeft = '8px'; b.style.paddingRight = '8px';
        b.__lbl.style.fontSize = '12px'; b.__lbl.style.whiteSpace = 'nowrap';
        edSegCell(b);
        b.__brBase = '#ffffff1a'; b.__brSel = S.accent.substring(0, 7) + '99'; btnVisual(b);
        folPkChipBtns[name] = b;
      })(names[i]);
    }
    // Rebuilt only when the skeleton changes (another player, another model).
    function folPkBuildChips(bones) {
      var centre = [], left = [], right = [], sig = '';
      for (var i = 0; i < bones.length; i++) {
        var name = bones[i][0];
        if (!folBoneIsCommon(name)) continue;
        sig += name + '|';
        var side = folBoneParse(name).side;
        (side === 'l' ? left : side === 'r' ? right : centre).push(name);
      }
      if (sig === folPkChipSig) return;
      folPkChipSig = sig;
      folPkChips.RemoveAndDeleteChildren();
      folPkChipBtns = {};
      folPkChipGroup(T('Head and body'), centre);
      folPkChipGroup(T('Left side'), left);
      folPkChipGroup(T('Right side'), right);
    }
    var folPkActions = mk('Panel', folPkCard); folPkActions.hittest = false; folPkActions.hittestchildren = true;
    folPkActions.style.flowChildren = 'right'; folPkActions.style.width = '100%'; folPkActions.style.marginTop = '12px';
    folPkActions.style.paddingLeft = UI.line.padH + 'px'; folPkActions.style.paddingRight = UI.line.padH + 'px';
    var folPkPlay = edButton(folPkActions, T('Play'), function () { cmd('mirv_filmmaker follow picker play'); });
    var folPkGap = mk('Panel', folPkActions); folPkGap.hittest = false; folPkGap.style.width = 'fill-parent-flow(1.0)';
    var folPkCancel = edButton(folPkActions, T('Cancel'), function () { cmd('mirv_filmmaker follow picker cancel'); });
    var folPkUse = edButton(folPkActions, T('Use this bone'), function () { cmd('mirv_filmmaker follow picker use'); }, 'primary');
    folPkUse.style.marginRight = '0px';
)EDJS"
R"EDJS(

    // ---- drawing --------------------------------------------------------------------------------
    var folPkDotPool = [], folPkLinePool = [];
    function folPkPooled(pool, parent, i) {
      if (!pool[i]) { var p = mk('Panel', parent); p.hittest = false; p.__k = ''; pool[i] = p; }
      return pool[i];
    }
    function folPkPlaceDot(i, x, y, size, fill, border) {
      var p = folPkPooled(folPkDotPool, folPkDots, i);
      var k = x.toFixed(1) + ',' + y.toFixed(1) + ',' + size + fill + border;
      p.visible = true;
      if (p.__k === k) return;
      p.__k = k;
      p.style.width = size + 'px'; p.style.height = size + 'px';
      p.style.borderRadius = '50%';
      p.style.backgroundColor = fill;
      p.style.border = '1.5px solid ' + border;
      p.style.position = (x - size / 2).toFixed(1) + 'px ' + (y - size / 2).toFixed(1) + 'px 0px';
    }
    function folPkPlaceLine(i, ax, ay, bx, by, color) {
      var p = folPkPooled(folPkLinePool, folPkLines, i);
      var dx = bx - ax, dy = by - ay, len = Math.sqrt(dx * dx + dy * dy);
      var k = ax.toFixed(1) + ',' + ay.toFixed(1) + ',' + bx.toFixed(1) + ',' + by.toFixed(1) + color;
      p.visible = true;
      if (p.__k === k) return;
      p.__k = k;
      p.style.width = len.toFixed(1) + 'px'; p.style.height = '2px';
      p.style.backgroundColor = color;
      p.style.position = ax.toFixed(1) + 'px ' + (ay - 1).toFixed(1) + 'px 0px';
      p.style.transformOrigin = '0% 50%';
      p.style.transform = 'rotateZ(' + (Math.atan2(dy, dx) * 180 / Math.PI).toFixed(2) + 'deg)';
    }
    function folPkHideFrom(pool, n) { for (var i = n; i < pool.length; i++) if (pool[i].visible) pool[i].visible = false; }

    // ---- the pointer ----------------------------------------------------------------------------
    var folPkWasDown = false, folPkPress = null, folPkHover = -1, folPkGeom = null;
    // Pixels the pointer may move before a press over a dot stops being a click.
    var FOL_PK_CLICK_SLOP = 4, FOL_PK_REACH = 14;
    function folPkSend(command) { cmd('mirv_filmmaker follow picker ' + command); }

    // The preview rect this frame, in the root's layout px, plus the window offset and scale the
    // OS-cursor pipe needs. Null when the editor has not laid a preview out.
    function folPkMeasure() {
      var rect = String(root.GetAttributeString('previewrect', '')).split(/\s+/);
      if (rect.length !== 4) return null;
      var sx = root.actualuiscale_x || ctx.actualuiscale_x || 1, sy = root.actualuiscale_y || ctx.actualuiscale_y || 1;
      var rw = (root.actuallayoutwidth || ctx.actuallayoutwidth || 0) / sx;
      var rh = (root.actuallayoutheight || ctx.actuallayoutheight || 0) / sy;
      var x0 = parseFloat(rect[0]), y0 = parseFloat(rect[1]), x1 = parseFloat(rect[2]), y1 = parseFloat(rect[3]);
      if (!(rw > 1 && rh > 1 && x1 > x0 && y1 > y0)) return null;
      var origin = root.GetPositionWithinWindow ? root.GetPositionWithinWindow() : { x: 0, y: 0 };
      return { x: x0 * rw, y: y0 * rh, w: (x1 - x0) * rw, h: (y1 - y0) * rh, sx: sx, sy: sy, ox: origin.x || 0, oy: origin.y || 0 };
    }

    // The scroll wheel over the view moves the camera in or out. Claimed before the column scrolls.
    function folPickerWheel(n) {
      var pk = st && st.follow && st.follow.picker;
      if (!pk || !pk.open || !folPkGeom || !st.cursor || typeof st.mx !== 'number') return false;
      var g = folPkGeom, lx = (st.mx - g.ox) / g.sx - g.x, ly = (st.my - g.oy) / g.sy - g.y;
      if (lx < 0 || ly < 0 || lx >= g.w || ly >= g.h || overPanel(folPkCard, st.mx, st.my)) return false;
      var d = Math.max(12, Math.min(400, num(pk.distance) * Math.pow(0.88, n)));
      folPkSend('distance ' + d.toFixed(0));
      return true;
    }

)EDJS"
R"EDJS(
    function folPickerFrame() {
      var f = st && st.follow, pk = f && f.picker;
      var open = !!(st && st.enabled && pk && pk.open);
      if (folPk.visible !== open) folPk.visible = open;
      if (!open) { folPkPress = null; folPkWasDown = false; folPkGeom = null; return; }
      var g = folPkMeasure();
      folPkGeom = g;
      if (!g) return;
      folPk.style.position = g.x.toFixed(1) + 'px ' + g.y.toFixed(1) + 'px 0px';
      folPk.style.width = g.w.toFixed(1) + 'px'; folPk.style.height = g.h.toFixed(1) + 'px';
      // The layer takes every click over the preview, so none reaches the game behind it.
      folPk.hittest = !!st.cursor;

      var bones = pk.bones || [];
      folPkBuildChips(bones);
      var pipe = typeof st.mx === 'number' && !!st.cursor;
      var lx = pipe ? (st.mx - g.ox) / g.sx - g.x : -1, ly = pipe ? (st.my - g.oy) / g.sy - g.y : -1;
      var overCard = pipe && overPanel(folPkCard, st.mx, st.my);
      var inside = pipe && lx >= 0 && ly >= 0 && lx < g.w && ly < g.h && !overCard;
      var dragging = !!(folPkPress && folPkPress.moved);

      // Hover: the nearest dot that is drawn, within reach of the pointer.
      folPkHover = -1;
      var best = FOL_PK_REACH * FOL_PK_REACH;
      if (inside && !dragging) {
        for (var h = 0; h < bones.length; h++) {
          var bh = bones[h];
          if (!bh[4] || !(folPkShowAll || folBoneIsCommon(bh[0]) || bh[0] === pk.selected)) continue;
          var hx = bh[2] * g.w - lx, hy = bh[3] * g.h - ly, d2 = hx * hx + hy * hy;
          if (d2 < best) { best = d2; folPkHover = h; }
        }
      }

      // Skeleton lines, then dots (the selection and the hover last, so they draw on top).
      var nl = 0, nd = 0, top = [];
      for (var i = 0; i < bones.length; i++) {
        var b = bones[i], parent = b[1] >= 0 && b[1] < bones.length ? bones[b[1]] : null;
        // No line to the root (root_motion sits on the floor) or along the weapon helpers.
        if (b[4] && parent && parent[4] && parent[1] >= 0 && !/^wpn/i.test(b[0]))
          folPkPlaceLine(nl++, parent[2] * g.w, parent[3] * g.h, b[2] * g.w, b[3] * g.h, '#ffffff59');
      }
      for (var j = 0; j < bones.length; j++) {
        var bj = bones[j];
        if (!bj[4]) continue;
        var common = folBoneIsCommon(bj[0]);
        if (bj[0] === pk.selected || j === folPkHover) { top.push(j); continue; }
        if (!common && !folPkShowAll) continue;
        folPkPlaceDot(nd++, bj[2] * g.w, bj[3] * g.h, common ? 9 : 6,
          common ? '#eef2f6e6' : '#c8d3dfb3', '#0c0e12cc');
      }
      for (var t = 0; t < top.length; t++) {
        var bt = bones[top[t]], sel = bt[0] === pk.selected;
        folPkPlaceDot(nd++, bt[2] * g.w, bt[3] * g.h, sel ? 14 : 12,
          sel ? S.accent : '#ffffffff', sel ? '#151004ff' : S.accent);
      }
      folPkHideFrom(folPkLinePool, nl);
      folPkHideFrom(folPkDotPool, nd);

      // The hover tag sits beside the pointer and stays inside the preview.
      if (folPkHover >= 0) {
        var hb = bones[folPkHover];
        folPkTag.text = folBoneLabel(hb[0]);
        var tx = Math.min(hb[2] * g.w + 12, g.w - 180), ty = Math.max(0, hb[3] * g.h - 30);
        folPkTag.style.position = tx.toFixed(1) + 'px ' + ty.toFixed(1) + 'px 0px';
        folPkTag.visible = true;
      } else folPkTag.visible = false;

      // Press: on a dot it selects at release; anywhere else, or once it moves, it circles.
      var down = pipe && !!st.lmb;
      if (down && !folPkWasDown && inside && !openDrop) {
        folPkPress = { x: st.mx, y: st.my, lastX: st.mx, lastY: st.my, hover: folPkHover, moved: false };
      }
      if (down && folPkPress) {
        var mdx = st.mx - folPkPress.x, mdy = st.my - folPkPress.y;
        if (!folPkPress.moved && mdx * mdx + mdy * mdy > FOL_PK_CLICK_SLOP * FOL_PK_CLICK_SLOP) folPkPress.moved = true;
        var sdx = st.mx - folPkPress.lastX, sdy = st.my - folPkPress.lastY;
        if (folPkPress.moved && (sdx || sdy)) {
          folPkSend('orbit ' + sdx + ' ' + sdy);
          folPkPress.lastX = st.mx; folPkPress.lastY = st.my;
        }
      }
      if (!down && folPkPress) {
        if (!folPkPress.moved && folPkPress.hover >= 0 && bones[folPkPress.hover])
          folPkSend('select ' + bones[folPkPress.hover][0]);
        folPkPress = null;
      }
      folPkWasDown = down;

      // The card.
      folPkWho.text = pk.name || '';
      folPkSel.text = pk.selected ? folBoneLabel(pk.selected) : T('No bone selected');
      folPkRaw.text = pk.selected || '';
      folPkView.sync(pk.preview ? '1' : '0');
      folPkDistance.sync(num(pk.distance));
      folPkAll.set(folPkShowAll);
      for (var cn in folPkChipBtns) if (folPkChipBtns.hasOwnProperty(cn)) btnSel(folPkChipBtns[cn], cn === pk.selected);
      folPkPlay.__lbl.text = pk.playing ? T('Pause') : T('Play');
      folPkHint.text = !st.cursor ? T('Show the cursor to pick a bone.')
        : pk.preview ? T('Camera view: the shot the follow camera will hold. Drag to swing it around the bone.')
        : T('Click a dot to pick that bone  ·  drag to circle the player  ·  scroll to move in or out');
    }
)EDJS"
