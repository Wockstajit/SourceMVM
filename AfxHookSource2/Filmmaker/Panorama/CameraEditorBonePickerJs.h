#pragma once

// BONE PICKER overlay (Movie/BonePicker.h): pick the bone an attached Follow Camera rides, on the
// player or on the gun in their hands. JS fragment concatenated (via #include, as an adjacent raw
// string literal) into the kCameraEditorJs body assembled in CameraEditorJs.h -- not a standalone
// script; it shares scope with the root IIFE. MUST follow CameraEditorFollowInspectorJs.h, whose
// Mount row opens it, and CameraEditorCardsJs.h, whose builders it uses.
//
// While st.follow.picker.open, a layer covers the preview. Picking happens in the view itself:
//   the player's skeleton (round dots) and the held gun's points (diamonds), projected by the
//   backend as [name, parent, x, y, visible(, label)] with x/y fractions of the frame; other
//   players carry a name tag. Click a dot to pick it, a tag to switch player, drag anywhere else to
//   circle the player, wheel to move in or out. The pointer is read off the OS-cursor pipe
//   (st.mx / st.my / st.lmb) and Panorama's own click on the layer.
// One small bar along the top edge says what is picked and holds Overview / Camera view, All
// bones, Play, Cancel and Use. There is no second list of bones: the player is the list.
//
// Every name here starts with folPk / folBone / folGun: all fragments share one function scope.

R"EDJS(
    // ---- bone names ---------------------------------------------------------------------------
    // "bone:hand_R" -> "hand_R"; anything else -> ''.
    function folBoneMountName(id) { return (typeof id === 'string' && id.indexOf('bone:') === 0) ? id.substring(5) : ''; }
    // "gun:muzzle_flash" -> "muzzle_flash"; anything else -> ''.
    function folGunMountName(id) { return (typeof id === 'string' && id.indexOf('gun:') === 0) ? id.substring(4) : ''; }
    var FOL_BONE_PARTS = {
      head: T('Head'), neck: T('Neck'), spine: T('Spine'), pelvis: T('Pelvis'),
      clavicle: T('Collarbone'), arm_upper: T('Upper arm'), arm_lower: T('Forearm'), hand: T('Hand'),
      leg_upper: T('Thigh'), leg_lower: T('Shin'), ankle: T('Ankle'), ball: T('Toes')
    };
    // The joints a camera usually rides. Twist and helper bones (anything after the side letter)
    // and fingers are left to "All bones".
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
    // The joint in words. `short` leaves the side out.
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
    // A gun point in words. Attachments carry the Weapon mount row's label (entry[5]), shown as the
    // Mount dropdown shows it; a bone is the gun itself (its root, "weapon") or its own name with the
    // separators turned into spaces.
    function folGunLabel(name) {
      if (/^weapon$/i.test(String(name))) return T('Gun body');
      var s = String(name || '').replace(/_/g, ' ');
      return s ? s.charAt(0).toUpperCase() + s.substring(1) : String(name || '');
    }
    function folGunPointLabel(entry) { return entry && entry[5] ? String(entry[5]) : folGunLabel(entry ? entry[0] : ''); }
    function folGunLabelById(gun, id) {
      for (var i = 0; i < gun.length; i++) if (gun[i][0] === id) return folGunPointLabel(gun[i]);
      return folGunLabel(id);
    }
    var FOL_PK_T = '#e0b861', FOL_PK_CT = '#7fb2e5', FOL_PK_GUN = '#62d3e8';
    function folPkTeamColor(team) { return team === 3 ? FOL_PK_CT : team === 2 ? FOL_PK_T : '#aeb4bc'; }
)EDJS"
R"EDJS(

    // ---- the layer over the preview -------------------------------------------------------------
    var folPk = mk('Panel', root);
    folPk.hittest = false; folPk.visible = false;
    folPk.style.zIndex = '90';
    folPk.style.overflow = 'clip clip';
    // A click on a dot or a name. The cursor feed is read once a frame and a quick click can start
    // and end between two reads, so Panorama's own click on the layer acts too; whichever comes
    // first wins and the other is dropped. A press that turned into a drag never picks.
    var folPkActedAt = 0;
    function folPkAct(h, bones, gun, players) {
      if (!h || Date.now() - folPkActedAt < 350) return;
      folPkActedAt = Date.now();
      if (h.kind === 'body' && bones[h.i]) folPkSend('select ' + bones[h.i][0]);
      else if (h.kind === 'gun' && gun[h.i]) folPkSend('selectgun ' + gun[h.i][0]);
      else if (h.kind === 'player' && players[h.i]) folPkSend('player ' + players[h.i][0]);
    }
    folPk.SetPanelEvent('onactivate', function () {
      var pk = st && st.follow && st.follow.picker;
      if (!pk || !pk.open || (folPkPress && folPkPress.moved)) return;
      folPkAct(folPkHover, pk.bones || [], pk.gun || [], pk.players || []);
    });
    var folPkLines = mk('Panel', folPk); folPkLines.hittest = false;
    folPkLines.style.width = '100%'; folPkLines.style.height = '100%';
    var folPkDots = mk('Panel', folPk); folPkDots.hittest = false;
    folPkDots.style.width = '100%'; folPkDots.style.height = '100%';
    var folPkTags = mk('Panel', folPk); folPkTags.hittest = false;
    folPkTags.style.width = '100%'; folPkTags.style.height = '100%';
    var folPkTag = lbl(folPk, '', S.value, 14);
    folPkTag.hittest = false; folPkTag.visible = false;
    folPkTag.style.verticalAlign = 'top'; folPkTag.style.horizontalAlign = 'left';
    folPkTag.style.fontWeight = 'bold'; folPkTag.style.whiteSpace = 'nowrap';
    folPkTag.style.backgroundColor = '#0c0e12f0'; folPkTag.style.borderRadius = '3px';
    folPkTag.style.paddingLeft = '8px'; folPkTag.style.paddingRight = '8px';
    folPkTag.style.paddingTop = '4px'; folPkTag.style.paddingBottom = '4px';
    var folPkHint = lbl(folPk, '', S.label, 13);
    folPkHint.hittest = false;
    folPkHint.style.horizontalAlign = 'center'; folPkHint.style.verticalAlign = 'bottom';
    folPkHint.style.marginBottom = '14px'; folPkHint.style.whiteSpace = 'nowrap';
    folPkHint.style.backgroundColor = '#0c0e12e0'; folPkHint.style.borderRadius = '4px';
    folPkHint.style.paddingLeft = '14px'; folPkHint.style.paddingRight = '14px';
    folPkHint.style.paddingTop = '6px'; folPkHint.style.paddingBottom = '6px';

    // ---- the bar along the top edge ---------------------------------------------------------------
    // [team | player · pick (raw name)]  [Overview | Camera view]  [All bones]  [Play]  [Cancel] [Use]
    var folPkCard = mk('Panel', folPk);
    folPkCard.hittest = true; folPkCard.hittestchildren = true;
    folPkCard.style.horizontalAlign = 'center'; folPkCard.style.marginTop = '12px';
    folPkCard.style.flowChildren = 'right';
    folPkCard.style.backgroundColor = '#101318f0';
    folPkCard.style.border = '1px solid #ffffff1f';
    folPkCard.style.borderRadius = '6px';
    folPkCard.style.boxShadow = S.cardShadow;
    folPkCard.style.paddingLeft = '12px'; folPkCard.style.paddingRight = '6px';
    folPkCard.style.paddingTop = '6px'; folPkCard.style.paddingBottom = '6px';
    function folPkDivider() {
      var d = mk('Panel', folPkCard); d.hittest = false;
      d.style.width = '1px'; d.style.height = '20px'; d.style.verticalAlign = 'center';
      d.style.backgroundColor = '#ffffff1f'; d.style.marginLeft = '10px'; d.style.marginRight = '10px';
      return d;
    }
    function folPkBarBtn(text, onClick, tip) {
      var b = btn(folPkCard, text, onClick, S.label);
      b.style.paddingTop = '5px'; b.style.paddingBottom = '5px';
      b.style.paddingLeft = '10px'; b.style.paddingRight = '10px'; b.style.marginRight = '4px';
      b.__lbl.style.fontSize = '12px'; b.__lbl.style.whiteSpace = 'nowrap';
      if (tip) b.__tip = tip;
      return b;
    }
    // Who and what: a team-coloured bar, the player, the pick in words and its skeleton name.
    var folPkWhoBar = mk('Panel', folPkCard); folPkWhoBar.hittest = false;
    folPkWhoBar.style.width = '3px'; folPkWhoBar.style.height = '18px'; folPkWhoBar.style.borderRadius = '1px';
    folPkWhoBar.style.verticalAlign = 'center'; folPkWhoBar.style.marginRight = '8px';
    var folPkWho = lbl(folPkCard, '', S.label, 13);
    folPkWho.hittest = false; folPkWho.style.verticalAlign = 'center'; folPkWho.style.whiteSpace = 'nowrap';
    folPkWho.style.maxWidth = '140px'; folPkWho.style.textOverflow = 'ellipsis';
    var folPkDot = lbl(folPkCard, '·', S.hint, 13);
    folPkDot.hittest = false; folPkDot.style.verticalAlign = 'center';
    folPkDot.style.marginLeft = '6px'; folPkDot.style.marginRight = '6px';
    var folPkSel = lbl(folPkCard, '', S.value, 15);
    folPkSel.hittest = false; folPkSel.style.fontWeight = 'bold'; folPkSel.style.verticalAlign = 'center';
    folPkSel.style.whiteSpace = 'nowrap';
    var folPkRaw = lbl(folPkCard, '', S.hint, 12);
    folPkRaw.hittest = false; folPkRaw.style.fontFamily = S.fontMonodigit; folPkRaw.style.verticalAlign = 'center';
    folPkRaw.style.marginLeft = '8px'; folPkRaw.style.whiteSpace = 'nowrap';
    folPkDivider();
    var folPkOverview = folPkBarBtn(T('Overview'), function () { folPkSend('preview 0'); },
      T('Circle the player and click the point the camera should ride.'));
    var folPkCamView = folPkBarBtn(T('Camera view'), function () { folPkSend('preview 1'); },
      T('Look through the follow camera from the point you picked.'));
    var folPkAll = folPkBarBtn(T('All bones'), function () { folPkShowAll = !folPkShowAll; },
      T('Dots for every bone of the model, fingers and twist bones included.'));
    var folPkShowAll = false;
    folPkDivider();
    var folPkPlay = folPkBarBtn(T('Play'), function () { folPkSend('play'); });
    var folPkCancel = folPkBarBtn(T('Cancel'), function () { folPkSend('cancel'); });
    var folPkUse = edButton(folPkCard, T('Use this bone'), function () { folPkSend('use'); }, 'primary');
    folPkUse.style.marginRight = '0px';
)EDJS"
R"EDJS(

    // ---- drawing --------------------------------------------------------------------------------
    var folPkDotPool = [], folPkLinePool = [], folPkTagPool = [];
    function folPkPooled(pool, parent, i, type) {
      if (!pool[i]) {
        var p = type === 'Label' ? lbl(parent, '', S.value, 13) : mk('Panel', parent);
        // A Label sits vertically centred unless told otherwise, which would offset it by half the view.
        p.style.verticalAlign = 'top'; p.style.horizontalAlign = 'left';
        p.hittest = false; p.__k = ''; pool[i] = p;
      }
      return pool[i];
    }
    // A round dot for a player bone, a diamond for a gun point.
    function folPkPlaceDot(i, x, y, size, fill, border, diamond) {
      var p = folPkPooled(folPkDotPool, folPkDots, i);
      var k = x.toFixed(1) + ',' + y.toFixed(1) + ',' + size + fill + border + (diamond ? 'd' : 'o');
      p.visible = true;
      if (p.__k === k) return;
      p.__k = k;
      p.style.width = size + 'px'; p.style.height = size + 'px';
      p.style.borderRadius = diamond ? '2px' : '50%';
      p.style.transform = diamond ? 'rotateZ(45deg)' : 'rotateZ(0deg)';
      p.style.backgroundColor = fill;
      p.style.border = '2px solid ' + border;
      p.style.position = (x - size / 2).toFixed(1) + 'px ' + (y - size / 2).toFixed(1) + 'px 0px';
    }
    function folPkPlaceLine(i, ax, ay, bx, by, color, width) {
      var p = folPkPooled(folPkLinePool, folPkLines, i);
      var dx = bx - ax, dy = by - ay, len = Math.sqrt(dx * dx + dy * dy);
      var k = ax.toFixed(1) + ',' + ay.toFixed(1) + ',' + bx.toFixed(1) + ',' + by.toFixed(1) + color + width;
      p.visible = true;
      if (p.__k === k) return;
      p.__k = k;
      p.style.width = len.toFixed(1) + 'px'; p.style.height = width + 'px';
      p.style.backgroundColor = color;
      p.style.position = ax.toFixed(1) + 'px ' + (ay - width / 2).toFixed(1) + 'px 0px';
      p.style.transformOrigin = '0% 50%';
      p.style.transform = 'rotateZ(' + (Math.atan2(dy, dx) * 180 / Math.PI).toFixed(2) + 'deg)';
    }
    // A name tag's size: it stands centred on top of its anchor point.
    var FOL_PK_TAG_H = 24;
    function folPkTagW(name) { return Math.min(180, name.length * 7.5 + 22); }
    // A clickable name tag over another player. Returns its box for the pointer test.
    function folPkPlaceTag(i, x, y, name, team, hot) {
      var p = folPkPooled(folPkTagPool, folPkTags, i, 'Label');
      var w = folPkTagW(name), h = FOL_PK_TAG_H;
      var bx = x - w / 2, by = y - h;
      var k = bx.toFixed(1) + ',' + by.toFixed(1) + name + team + (hot ? 'h' : '');
      p.visible = true;
      if (p.__k !== k) {
        p.__k = k;
        p.text = name;
        p.style.fontSize = '13px'; p.style.fontWeight = 'bold'; p.style.whiteSpace = 'nowrap';
        p.style.textAlign = 'center'; p.style.textOverflow = 'shrink';
        p.style.width = w.toFixed(0) + 'px'; p.style.height = h + 'px';
        p.style.paddingTop = '4px';
        p.style.color = hot ? '#0c0e12' : S.value;
        p.style.backgroundColor = hot ? folPkTeamColor(team) : '#0c0e12d9';
        p.style.border = '1px solid ' + folPkTeamColor(team) + (hot ? 'ff' : '99');
        p.style.borderRadius = '3px';
        p.style.position = bx.toFixed(1) + 'px ' + by.toFixed(1) + 'px 0px';
      }
      return { x0: bx, y0: by, x1: bx + w, y1: by + h };
    }
    function folPkHideFrom(pool, n) { for (var i = n; i < pool.length; i++) if (pool[i].visible) pool[i].visible = false; }

    // ---- the pointer ----------------------------------------------------------------------------
    var folPkWasDown = false, folPkPress = null, folPkHover = null, folPkGeom = null;
    // Pixels the pointer may move before a press over a dot stops being a click.
    var FOL_PK_CLICK_SLOP = 4, FOL_PK_REACH = 16;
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

      var bones = pk.bones || [], gun = pk.gun || [], players = pk.players || [];
      var pipe = typeof st.mx === 'number' && !!st.cursor;
      var lx = pipe ? (st.mx - g.ox) / g.sx - g.x : -1, ly = pipe ? (st.my - g.oy) / g.sy - g.y : -1;
      var overBar = pipe && overPanel(folPkCard, st.mx, st.my);
      var inside = pipe && lx >= 0 && ly >= 0 && lx < g.w && ly < g.h && !overBar;
      var dragging = !!(folPkPress && folPkPress.moved);

      function shownBody(b) { return b[4] && (folPkShowAll || folBoneIsCommon(b[0]) || (!pk.selectedGun && b[0] === pk.selected)); }

      // Name tags over the other players: drawn first so the hover test can use their boxes. Players
      // far off stand close together on screen, so a tag that would cover one already placed goes
      // up above it: every name stays readable and clickable.
      var tagBoxes = [], nt = 0;
      for (var pi = 0; pi < players.length; pi++) {
        var pl = players[pi];
        if (pl[0] === pk.entity || pl[4] < 0) continue;
        var tx = pl[4] * g.w, ty = pl[5] * g.h, tw = folPkTagW(pl[1]);
        for (var lift = 0; lift < players.length; lift++) {
          var hit = false;
          for (var tb0 = 0; tb0 < tagBoxes.length && !hit; tb0++) {
            var ob = tagBoxes[tb0].box;
            hit = tx - tw / 2 < ob.x1 + 2 && tx + tw / 2 > ob.x0 - 2 && ty - FOL_PK_TAG_H < ob.y1 + 2 && ty > ob.y0 - 2;
          }
          if (!hit) break;
          ty -= FOL_PK_TAG_H + 3;
        }
        var hotTag = !!(folPkHover && folPkHover.kind === 'player' && folPkHover.i === pi);
        tagBoxes.push({ i: pi, box: folPkPlaceTag(nt++, tx, ty, pl[1], pl[2], hotTag) });
      }
      folPkHideFrom(folPkTagPool, nt);

      // Hover: a name tag under the pointer, else the nearest drawn dot within reach.
      folPkHover = null;
      if (inside && !dragging) {
        for (var tb = 0; tb < tagBoxes.length && !folPkHover; tb++) {
          var bx = tagBoxes[tb].box;
          if (lx >= bx.x0 && lx <= bx.x1 && ly >= bx.y0 && ly <= bx.y1) folPkHover = { kind: 'player', i: tagBoxes[tb].i };
        }
        var best = FOL_PK_REACH * FOL_PK_REACH;
        for (var h = 0; h < bones.length && (!folPkHover || folPkHover.kind !== 'player'); h++) {
          if (!shownBody(bones[h])) continue;
          var hx = bones[h][2] * g.w - lx, hy = bones[h][3] * g.h - ly, d2 = hx * hx + hy * hy;
          if (d2 < best) { best = d2; folPkHover = { kind: 'body', i: h }; }
        }
        for (var hg = 0; hg < gun.length && (!folPkHover || folPkHover.kind !== 'player'); hg++) {
          if (!gun[hg][4]) continue;
          var gx = gun[hg][2] * g.w - lx, gy = gun[hg][3] * g.h - ly, gd2 = gx * gx + gy * gy;
          if (gd2 < best) { best = gd2; folPkHover = { kind: 'gun', i: hg }; }
        }
      }

      // Skeleton lines, then the gun's, then dots: selection and hover last so they draw on top.
      var nl = 0, nd = 0, top = [];
      for (var i = 0; i < bones.length; i++) {
        var b = bones[i], parent = b[1] >= 0 && b[1] < bones.length ? bones[b[1]] : null;
        // No line to the root (root_motion sits on the floor) or along the weapon helpers.
        if (b[4] && parent && parent[4] && parent[1] >= 0 && !/^wpn/i.test(b[0]))
          folPkPlaceLine(nl++, parent[2] * g.w, parent[3] * g.h, b[2] * g.w, b[3] * g.h, '#ffffff66', 2);
      }
      for (var gi = 0; gi < gun.length; gi++) {
        var gb = gun[gi], gp = gb[1] >= 0 && gb[1] < gun.length ? gun[gb[1]] : null;
        if (gb[4] && gp && gp[4])
          folPkPlaceLine(nl++, gp[2] * g.w, gp[3] * g.h, gb[2] * g.w, gb[3] * g.h, '#62d3e866', 2);
      }
      for (var j = 0; j < bones.length; j++) {
        var bj = bones[j];
        if (!shownBody(bj)) continue;
        var isSel = !pk.selectedGun && bj[0] === pk.selected;
        if (isSel || (folPkHover && folPkHover.kind === 'body' && folPkHover.i === j)) { top.push({ kind: 'body', i: j }); continue; }
        var common = folBoneIsCommon(bj[0]);
        folPkPlaceDot(nd++, bj[2] * g.w, bj[3] * g.h, common ? 11 : 7, common ? '#eef2f6f0' : '#c8d3dfbf', '#0c0e12cc');
      }
      for (var gj = 0; gj < gun.length; gj++) {
        var gbj = gun[gj];
        if (!gbj[4]) continue;
        var gSel = pk.selectedGun && gbj[0] === pk.selected;
        if (gSel || (folPkHover && folPkHover.kind === 'gun' && folPkHover.i === gj)) { top.push({ kind: 'gun', i: gj }); continue; }
        folPkPlaceDot(nd++, gbj[2] * g.w, gbj[3] * g.h, 9, FOL_PK_GUN, '#0c0e12cc', true);
      }
      var tagFor = null;
      for (var t = 0; t < top.length; t++) {
        var it = top[t], src = it.kind === 'gun' ? gun : bones, bt = src[it.i];
        var sel = bt[0] === pk.selected && (it.kind === 'gun') === !!pk.selectedGun;
        var color = it.kind === 'gun' ? FOL_PK_GUN : S.accent;
        folPkPlaceDot(nd++, bt[2] * g.w, bt[3] * g.h, sel ? 17 : 15, sel ? color : '#ffffffff', sel ? '#0c0e12' : color, it.kind === 'gun');
        if (!sel || !tagFor) tagFor = it;
      }
      folPkHideFrom(folPkLinePool, nl);
      folPkHideFrom(folPkDotPool, nd);

      // The tag names what the pointer is on, or else the selection, beside its dot.
      var tagIt = folPkHover && folPkHover.kind !== 'player' ? folPkHover : tagFor;
      if (tagIt) {
        var ts = tagIt.kind === 'gun' ? gun : bones, tbone = ts[tagIt.i];
        folPkTag.text = tagIt.kind === 'gun' ? folGunPointLabel(tbone) : folBoneLabel(tbone[0]);
        folPkTag.style.color = tagIt.kind === 'gun' ? FOL_PK_GUN : S.value;
        folPkTag.style.border = '1px solid ' + (tagIt.kind === 'gun' ? '#62d3e899' : S.accent.substring(0, 7) + '99');
        var tx = Math.min(tbone[2] * g.w + 14, g.w - 200), ty = Math.max(0, tbone[3] * g.h - 34);
        folPkTag.style.position = tx.toFixed(1) + 'px ' + ty.toFixed(1) + 'px 0px';
        folPkTag.visible = true;
      } else folPkTag.visible = false;

      // Press: on a dot or a tag it acts at release; anywhere else, or once it moves, it circles.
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
        if (!folPkPress.moved) folPkAct(folPkPress.hover, bones, gun, players);
        else folPkActedAt = Date.now(); // the click that ends a drag picks nothing
        folPkPress = null;
      }
      folPkWasDown = down;

      // The bar.
      folPkWho.text = pk.name || T('Player');
      folPkWhoBar.style.backgroundColor = folPkTeamColor(pk.team);
      if (pk.selectedGun) {
        folPkSel.text = pk.selected ? (pk.gunName ? pk.gunName + ' ' : '') + folGunLabelById(gun, pk.selected) : T('Click a point');
        folPkSel.style.color = FOL_PK_GUN;
      } else {
        folPkSel.text = pk.selected ? folBoneLabel(pk.selected) : T('Click a point');
        folPkSel.style.color = S.value;
      }
      folPkRaw.text = pk.selected || '';
      btnSel(folPkOverview, !pk.preview); btnSel(folPkCamView, !!pk.preview);
      btnSel(folPkAll, folPkShowAll);
      folPkPlay.__lbl.text = pk.playing ? T('Pause') : T('Play');
      folPkHint.text = !st.cursor ? T('Show the cursor to pick a bone.')
        : pk.preview ? T('Camera view: the shot the follow camera will hold. Drag to swing it around the bone.')
        : T('Click a dot on the player or the gun  ·  click a name to switch player  ·  drag to circle  ·  scroll to zoom');
    }
)EDJS"
