// NO `#pragma once`, on purpose: multiple Panorama scripts in the same or different
// translation units splice this fragment inside their host IIFE (same pattern as LocalizationJs.h).
//
// SHARED TOOLTIP CONTROLLER (`$.MvmTip`) for CS2 Panorama UI workspaces.
//
// Consolidates the four tooltip implementations (CameraEditorWidgetsJs.h, ConfigHudWidgetsJs.h,
// GraphEditorJs.h, CameraTimelineJs.h) into one ES5 factory with:
//   - `hittest = false` on BOTH the container and the inner Label (prevents click stealing),
//   - hover-intent delay + token cancellation + validity guards,
//   - optional fade-in/fade-out transition,
//   - consistent `actualuiscale_x` / `actualuiscale_y` division for layout measurements and clamping.
//
// z-index values are documented in PanoramaBridge.h (270 MvmBarTipRoot, 280 ConfigHudOverlayRoot,
// 500 CamEditorTip; GraphEditor tips live locally inside their dock at z30).

R"MVMTIP(
    if (!$.MvmTip || $.MvmTip.version !== 1) {
      $.MvmTip = {
        version: 1,
        create: function (opts) {
          opts = opts || {};
          var panel = null, label = null, token = 0;
          var delay = typeof opts.delay === 'number' ? opts.delay : 0.25;
          var fade = typeof opts.fade === 'number' ? opts.fade : 0.14;
          var width = opts.width || 0;
          var place = opts.place || 'below';

          function alive(p) { return !!(p && (!p.IsValid || p.IsValid())); }
          function getHost() {
            var h = typeof opts.host === 'function' ? opts.host() : opts.host;
            return h || $.GetContextPanel();
          }
          function ensure() {
            if (alive(panel)) return panel;
            var host = getHost();
            if (!alive(host)) return null;
            if (opts.id && host.FindChildTraverse) {
              var old = host.FindChildTraverse(opts.id);
              if (alive(old)) {
                panel = old;
                label = old.FindChildTraverse ? old.FindChildTraverse(opts.id + '_lbl') : null;
                if (alive(label)) return panel;
              }
            }
            panel = $.CreatePanel('Panel', host, opts.id || '', {});
            panel.hittest = false;
            panel.visible = false;
            if (opts.ignoreParentFlow !== false) panel.style.ignoreParentFlow = 'true';
            panel.style.zIndex = '' + (opts.zIndex || '500');
            panel.style.height = 'fit-children';
            panel.style.flowChildren = 'down';
            if (width > 0) panel.style.width = width + 'px';
            panel.style.backgroundColor = opts.bg || '#10141af2';
            panel.style.border = opts.border || '1px solid #aeb4bc66';
            panel.style.borderRadius = (opts.radius != null ? opts.radius : 4) + 'px';
            if (opts.shadow) panel.style.boxShadow = opts.shadow;
            panel.style.paddingLeft = (opts.padH != null ? opts.padH : 10) + 'px';
            panel.style.paddingRight = (opts.padH != null ? opts.padH : 10) + 'px';
            panel.style.paddingTop = (opts.padV != null ? opts.padV : 7) + 'px';
            panel.style.paddingBottom = (opts.padB != null ? opts.padB : (opts.padV != null ? opts.padV : 8)) + 'px';
            if (fade > 0) {
              panel.style.opacity = '0';
              panel.style.transitionProperty = 'opacity, transform';
              panel.style.transitionTimingFunction = opts.easing || 'ease-out';
            }
            label = $.CreatePanel('Label', panel, opts.id ? (opts.id + '_lbl') : '', {});
            // ALWAYS non-hittable so tooltip text never steals clicks or hover events.
            label.hittest = false;
            label.style.color = opts.color || '#eef2f6ff';
            label.style.fontSize = (opts.fontSize || 12) + 'px';
            if (opts.fontFamily) label.style.fontFamily = opts.fontFamily;
            if (width > 0) {
              label.style.whiteSpace = 'normal';
              label.style.width = '100%';
            } else {
              label.style.whiteSpace = 'nowrap';
            }
            return panel;
          }

          function position(anchor, text) {
            var host = getHost();
            var ctx = $.GetContextPanel();
            var sx = (host && host.actualuiscale_x) || (ctx && ctx.actualuiscale_x) || 1;
            var sy = (host && host.actualuiscale_y) || (ctx && ctx.actualuiscale_y) || sx;
            var a = (anchor && anchor.GetPositionWithinWindow) ? anchor.GetPositionWithinWindow() : null;
            if (!a) return false;
            if (place === 'dock' && opts.dockOrigin) {
              var d = opts.dockOrigin();
              if (!d) return false;
              var sc = d.uiscale || sx || 1;
              var tw = (panel.actuallayoutwidth || 0) / sc;
              var th = (panel.actuallayoutheight || 0) / sc;
              var axD = a.x / sc - d.x;
              var ayD = a.y / sc - d.y;
              if (axD + tw > d.w) axD = d.w - tw - 2;
              if (axD < 2) axD = 2;
              var tyD = ayD - th - 4;
              if (tyD < 2) tyD = ayD + 24;
              panel.style.position = Math.round(axD) + 'px ' + Math.round(tyD) + 'px 0px';
              return true;
            }
            var ax = a.x / sx, ay = a.y / sy;
            var aw = (anchor.actuallayoutwidth || 0) / sx;
            var ah = (anchor.actuallayoutheight || 0) / sy;
            var rootW = ((host && host.actuallayoutwidth) || (ctx && ctx.actuallayoutwidth) || 0) / sx;
            var rootH = ((host && host.actuallayoutheight) || (ctx && ctx.actuallayoutheight) || 0) / sy;
            var x = ax, y = ay;
            if (place === 'left') {
              var wL = width || ((panel.actuallayoutwidth || 0) / sx) || 300;
              x = ax - wL - 16;
              if (x < 8) x = Math.max(8, ax + aw + 12);
              var estHL = Math.ceil(('' + text).length / 42) * 18 + 20;
              if (rootH > 0 && y + estHL > rootH - 8) y = Math.max(8, rootH - 8 - estHL);
            } else if (place === 'above') {
              var wA = width || ((panel.actuallayoutwidth || 0) / sx) || 170;
              if (rootW > 0 && x + wA > rootW - 8) x = Math.max(8, rootW - 8 - wA);
              y = ay - 40;
            } else {
              var wB = width || ((panel.actuallayoutwidth || 0) / sx) || 280;
              if (rootW > 0 && x + wB > rootW - 8) x = Math.max(8, rootW - 8 - wB);
              var estHB = Math.ceil(('' + text).length / 40) * 18 + 18;
              var below = ay + ah + 6;
              y = (rootH > 0 && below + estHB > rootH - 8) ? Math.max(8, ay - estHB - 6) : below;
            }
            panel.style.position = Math.round(x) + 'px ' + Math.round(y) + 'px 0px';
            return true;
          }

          function show(anchor, text, extra) {
            if (!anchor || !text) { hide(); return; }
            var tok = ++token;
            try {
              $.Schedule(delay, function () {
                if (tok !== token) return;
                try {
                  if (!alive(anchor)) return;
                  if (opts.shouldShow && !opts.shouldShow(anchor, text, extra)) return;
                  if (!ensure()) return;
                  label.text = '' + text;
                  if (fade > 0) {
                    panel.style.transitionDuration = '0s';
                    panel.style.opacity = '0';
                    panel.style.transform = 'translateY(4px)';
                    panel.visible = true;
                    if (!position(anchor, text)) { panel.visible = false; return; }
                    $.Schedule(0, function () {
                      if (tok !== token || !alive(panel)) return;
                      try {
                        panel.style.transitionDuration = fade + 's';
                        panel.style.opacity = '1';
                        panel.style.transform = 'translateY(0px)';
                      } catch (e2) {}
                    });
                  } else {
                    panel.visible = true;
                    if (!position(anchor, text)) panel.visible = false;
                  }
                } catch (e) {}
              });
            } catch (e3) {}
          }

          function hide() {
            var tok = ++token;
            if (!alive(panel) || !panel.visible) return;
            try {
              if (fade > 0) {
                panel.style.transitionDuration = fade + 's';
                panel.style.opacity = '0';
                panel.style.transform = 'translateY(4px)';
                $.Schedule(fade + 0.02, function () {
                  if (tok !== token || !alive(panel)) return;
                  try { panel.visible = false; } catch (e2) {}
                });
              } else {
                panel.visible = false;
              }
            } catch (e) {}
          }

          return { show: show, hide: hide };
        }
      };
    }
)MVMTIP"
