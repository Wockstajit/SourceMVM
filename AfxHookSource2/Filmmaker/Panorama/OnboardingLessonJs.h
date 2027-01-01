#pragma once

// LESSON fragment of the onboarding panel (concatenated into kOnboardingJs, shares its scope):
// finds the control the card on screen points at. The tour only points: it never opens, seeks,
// pauses or blocks anything.

R"OBJS(
    var ctxTop = ctx;
    while (ctxTop.GetParent && ctxTop.GetParent()) ctxTop = ctxTop.GetParent();

    var idCache = {};
    function findById(spec, sz, now) {
      var c = idCache[spec];
      if (c && c.p && rectOf(c.p, sz)) return c.p;
      if (c && now < c.next) return null;
      var p = null, gt = spec.indexOf('>');
      if (gt > 0) {
        var parent = ctxTop.FindChildTraverse(spec.substring(0, gt));
        p = parent ? parent.FindChildTraverse(spec.substring(gt + 1)) : null;
      } else p = ctxTop.FindChildTraverse(spec);
      idCache[spec] = { p: p, next: now + 250 };
      return rectOf(p, sz) ? p : null;
    }
    // The first of a card's targets that is on screen, as a rect, or null.
    function targetRect(target, sz, now) {
      if (!target) return null;
      var list = typeof target === 'string' ? [target] : target;
      for (var i = 0; i < list.length; i++) {
        var r = rectOf(findById(list[i], sz, now), sz);
        if (r) return r;
      }
      return null;
    }
    function stepNow() {
      var r = routeOf();
      return r && st.step >= 0 && st.step < r.steps.length ? r.steps[st.step] : null;
    }
)OBJS"
