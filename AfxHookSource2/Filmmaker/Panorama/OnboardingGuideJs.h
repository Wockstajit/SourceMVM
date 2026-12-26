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
      dp.style.backgroundColor = '#05070a80';
      dp.visible = false;
      dims.push(dp);
    }
    var ring = P(guide, 'MvmObRing');
    ring.style.border = '2px solid ' + C.gold;
    ring.style.borderRadius = '9px';
    ring.style.boxShadow = '#f0b32366 0px 0px 14px 2px';
    ring.visible = false;
    var dimOpacity = 0, spotRect = null;

    // On-screen rect of a panel in this context, in css px, or null when it is missing, hidden,
    // not laid out yet (positions near 3.4e38) or off screen.
    function rectOf(p, sz) {
      if (!p || !p.IsValid || !p.IsValid()) return null;
      var inBar = false;
      for (var q = p; q; q = q.GetParent()) {
        if (q.visible === false) return null;
        if (q.id === 'ControlRow') inBar = true;
        if (q === ctx) break;
      }
      var a = p.GetPositionWithinWindow(), o = root.GetPositionWithinWindow();
      if (!a || !(Math.abs(a.x) < 1e30 && Math.abs(a.y) < 1e30)) return null;
      // A docked demo bar is drawn scaled down by $.MirvBarFitK (CameraTimelineJs.h). The window
      // position already includes that; the layout size does not.
      var fit = inBar && typeof $.MirvBarFitK === 'number' && $.MirvBarFitK > 0.05 && $.MirvBarFitK <= 1 ? $.MirvBarFitK : 1;
      var w = (p.actuallayoutwidth || 0) * fit / sz.sx, h = (p.actuallayoutheight || 0) * fit / sz.sy;
      if (!(w > 2 && h > 2)) return null;
      var r = { x: (a.x - o.x) / sz.sx, y: (a.y - o.y) / sz.sy, w: w, h: h };
      // Off screen counts as not found: a ring around nothing is worse than no ring.
      if (r.x + r.w < 0 || r.y + r.h < 0 || r.x > sz.w || r.y > sz.h) return null;
      return r;
    }

    // The window procedure keeps a press on Clappy from CS2 and the camera (Onboarding.cpp,
    // Onboarding_ClickOnAssistant): the bubble's rect and his own, in client fractions.
    var asstSent = '';
    function zoneSpec(r, sz, pad) {
      function q(v) { return (Math.round(v * 200) / 200).toFixed(3); }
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
      if (rect) spotRect = rect;
      var show = dimOpacity > 0 && !!spotRect;
      for (var i = 0; i < 4; i++) dims[i].visible = show;
      ring.visible = show;
      if (!show) return;
      var pad = 6, x0 = spotRect.x - pad, y0 = spotRect.y - pad;
      var x1 = spotRect.x + spotRect.w + pad, y1 = spotRect.y + spotRect.h + pad;
      place4(dims[0], 0, 0, sz.w, y0);
      place4(dims[1], 0, y1, sz.w, sz.h - y1);
      place4(dims[2], 0, y0, x0, y1 - y0);
      place4(dims[3], x1, y0, sz.w - x1, y1 - y0);
      place4(ring, x0 - 2, y0 - 2, x1 - x0 + 4, y1 - y0 + 4);
      var pulse = 0.65 + 0.35 * (0.5 + 0.5 * Math.sin(now / 1000 * Math.PI * 2 / 1.4));
      guide.style.opacity = dimOpacity.toFixed(3);
      ring.style.opacity = pulse.toFixed(3);
    }
)OBJS"
