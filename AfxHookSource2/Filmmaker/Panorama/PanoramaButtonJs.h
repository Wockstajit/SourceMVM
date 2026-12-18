#pragma once

// Shared ES5 Panorama button state helpers, included as an adjacent raw string literal inside
// CameraEditorWidgetsJs.h, CameraTimelineJs.h, and GraphEditorJs.h.
//
// Each including script keeps its own thin `panelAlive`, `btnVisual`, and `btnSel` entry points
// (and its own `S` palette) so workspace-specific styling (e.g. tabs, borders, opt-in press scale)
// and static layout tests stay intact.

R"PBTNJS(
    function mvmPanelAlive(b) {
      try {
        if (!b || (b.IsValid && !b.IsValid())) return false;
        if (!b.__lbl || (b.__lbl.IsValid && !b.__lbl.IsValid())) return false;
        return true;
      } catch (e) { return false; }
    }
    function mvmBtnPaintSimple(b) {
      var bg = b.__sel ? b.__bgSel : b.__bgBase;
      var fg = b.__sel ? b.__fgSel : b.__fgBase;
      if (b.__down) bg = S.btnDown;
      else if (b.__hot) bg = b.__sel ? S.btnOnHover : S.btnHover;
      b.style.backgroundColor = bg;
      b.__lbl.style.color = fg;
    }
    function mvmBtnSel(b, on, paint) {
      on = !!on;
      if (!b || b.__bgBase == null || b.__sel === on) return b;
      b.__sel = on; paint(b); return b;
    }
)PBTNJS"
