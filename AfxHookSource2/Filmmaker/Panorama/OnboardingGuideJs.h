#pragma once

// GUIDE fragment of the onboarding panel (concatenated into kOnboardingJs, shares its scope): the
// spotlight. A card can name a target (one or more panel ids, searched in this Panorama context).
// While it is on screen the rest is dimmed a little (four dark panels around a hole) and a gold
// ring pulses around it. Nothing here takes clicks: everything stays usable.
//
// Panel rects are measured in window space (GetPositionWithinWindow) against the root, never with
// actualxoffset, which is relative to each panel's own parent.

R"OBJS(
    var guide = P(root, 'MvmObSpot');    // the dim and the ring, faded together
    guide.style.width = '100%'; guide.style.height = '100%';
    guide.style.overflow = 'noclip noclip';
    guide.style.zIndex = '1';
    var dims = [];
    for (var di = 0; di < 4; di++) {
      var dp = P(guide, '');
      dp.style.backgroundColor = '#05070a66';
      dp.visible = false;
      dims.push(dp);
    }
    var ring = P(guide, 'MvmObRing');
    ring.style.border = '2px solid ' + C.gold;
    ring.style.borderRadius = '9px';
    ring.style.boxShadow = '#f0b32366 0px 0px 14px 2px';
    ring.visible = false;
    var dimOpacity = 0, spotRect = null;
    var lastSpotShow = false, lastSpotRectKey = '', lastGuideOp = '', lastRingOp = '';

    // On-screen rect of a panel in this context, in css px, or null when it is missing, hidden,
    // not laid out yet (positions near 3.4e38) or off screen.
    function rectOf(p, sz) {
      if (!p || !p.IsValid || !p.IsValid()) return null;
      var inBar = false;
      for (var q = p; q; q = q.GetParent()) {
        if (q.visible === false) return null;
        if (q.BHasClass && (q.BHasClass('WatchMenu--Hide') || q.BHasClass('hide'))) return null;
        if (q.id === 'ControlRow') inBar = true;
        if (q === ctx) break;
      }
      var a = p.GetPositionWithinWindow(), o = root.GetPositionWithinWindow();
      if (!a || !o || !(Math.abs(a.x) < 1e30 && Math.abs(a.y) < 1e30)) return null;
      // A docked demo bar is drawn scaled down by $.MirvBarFitK (CameraTimelineJs.h). The window
      // position already includes that; the layout size does not.
      var fit = inBar && typeof $.MirvBarFitK === 'number' && $.MirvBarFitK > 0.05 && $.MirvBarFitK <= 1 ? $.MirvBarFitK : 1;
      var w = (p.actuallayoutwidth || 0) * fit / sz.sx, h = (p.actuallayoutheight || 0) * fit / sz.sy;
      if (!(w > 2 && h > 2)) return null;
      var r = { x: (a.x - o.x) / sz.sx, y: (a.y - o.y) / sz.sy, w: w, h: h };
      if (!isFinite(r.x) || !isFinite(r.y) || !isFinite(r.w) || !isFinite(r.h)) return null;
      // Off screen counts as not found: a ring around nothing is worse than no ring.
      if (r.x + r.w < 0 || r.y + r.h < 0 || r.x > sz.w || r.y > sz.h) return null;
      return r;
    }

    // The window procedure keeps a press on Clappy from CS2 and the camera (Onboarding.cpp,
    // Onboarding_ClickOnAssistant): the bubble's rect and his own, in client fractions.
    var asstSent = '';
    function zoneSpec(r, sz, pad) {
      function q(v) {
        var c = v < 0 ? 0 : (v > 1 ? 1 : v);
        return (Math.round(c * 200) / 200).toFixed(3);
      }
      return q((r.x0 - pad) / sz.w) + ' ' + q((r.y0 - pad) / sz.h) + ' ' + q((r.x1 + pad) / sz.w) + ' ' + q((r.y1 + pad) / sz.h);
    }
    function sendAssistantZones(sz, asstParts) {
      var asst = 'none';
      if (asstParts) {
        asst = '';
        for (var k = 0; k < asstParts.length; k++) asst += (k ? ' ' : '') + zoneSpec(asstParts[k], sz, 4);
      }
      if (asst !== asstSent) { asstSent = asst; cmd('asst ' + asst); }
    }
    function place4(p, x, y, w, h) {
      p.style.marginLeft = Math.round(x) + 'px'; p.style.marginTop = Math.round(y) + 'px';
      p.style.width = Math.max(0, Math.round(w)) + 'px'; p.style.height = Math.max(0, Math.round(h)) + 'px';
    }
    // rect: what to light, or null. Pads it a little so the ring does not sit on the control.
    function spotlight(rect, sz, dt, now) {
      var want = rect ? 1 : 0;
      dimOpacity += (want - dimOpacity) * Math.min(1, dt * 8);
      if (Math.abs(want - dimOpacity) < 0.01) dimOpacity = want;
      if (rect) {
        if (!spotRect || dimOpacity <= 0.02) {
          spotRect = { x: rect.x, y: rect.y, w: rect.w, h: rect.h };
        } else {
          var lk = Math.min(1, dt * 14);
          spotRect.x += (rect.x - spotRect.x) * lk;
          spotRect.y += (rect.y - spotRect.y) * lk;
          spotRect.w += (rect.w - spotRect.w) * lk;
          spotRect.h += (rect.h - spotRect.h) * lk;
          if (Math.abs(rect.x - spotRect.x) < 0.5) spotRect.x = rect.x;
          if (Math.abs(rect.y - spotRect.y) < 0.5) spotRect.y = rect.y;
          if (Math.abs(rect.w - spotRect.w) < 0.5) spotRect.w = rect.w;
          if (Math.abs(rect.h - spotRect.h) < 0.5) spotRect.h = rect.h;
        }
      } else if (dimOpacity === 0) {
        spotRect = null;
      }
      var show = dimOpacity > 0 && !!spotRect;
      if (show !== lastSpotShow) {
        lastSpotShow = show;
        for (var i = 0; i < 4; i++) dims[i].visible = show;
        ring.visible = show;
        if (!show) { lastSpotRectKey = ''; lastGuideOp = ''; lastRingOp = ''; }
      }
      if (!show) return;
      var rw = Math.max(0, Math.round(sz.w)), rh = Math.max(0, Math.round(sz.h));
      var pad = 6;
      var x0 = Math.max(0, Math.min(rw, Math.round(spotRect.x - pad)));
      var y0 = Math.max(0, Math.min(rh, Math.round(spotRect.y - pad)));
      var x1 = Math.max(x0, Math.min(rw, Math.round(spotRect.x + spotRect.w + pad)));
      var y1 = Math.max(y0, Math.min(rh, Math.round(spotRect.y + spotRect.h + pad)));
      var rk = x0 + ',' + y0 + ',' + x1 + ',' + y1 + ',' + rw + ',' + rh;
      if (rk !== lastSpotRectKey) {
        lastSpotRectKey = rk;
        place4(dims[0], 0, 0, rw, y0);
        place4(dims[1], 0, y1, rw, rh - y1);
        place4(dims[2], 0, y0, x0, y1 - y0);
        place4(dims[3], x1, y0, rw - x1, y1 - y0);
        var rx = Math.max(0, x0 - 2), ry = Math.max(0, y0 - 2);
        var rx1 = Math.min(rw, x1 + 2), ry1 = Math.min(rh, y1 + 2);
        place4(ring, rx, ry, rx1 - rx, ry1 - ry);
      }
      var guideOp = dimOpacity.toFixed(2);
      if (guideOp !== lastGuideOp) { lastGuideOp = guideOp; guide.style.opacity = guideOp; }
      var pulse = 0.72 + 0.28 * (0.5 + 0.5 * Math.sin(now / 1000 * Math.PI * 2 / 1.8));
      var ringOp = pulse.toFixed(2);
      if (ringOp !== lastRingOp) { lastRingOp = ringOp; ring.style.opacity = ringOp; }
    }
)OBJS"
