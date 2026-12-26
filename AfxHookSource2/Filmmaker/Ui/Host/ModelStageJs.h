#pragma once

// The Panorama side of Ui/Host/ModelStage.cpp: one MapPlayerPreviewPanel on a plain dark backing.
//
// The panel hangs off a full-screen root of its own: nested in a flowing panel its composition target comes
// up blank. One panel per model and size, and a new texture name every time: the target keeps the size the
// panel had when it was made, and smears when the panel grows (Docs/panorama/panorama-player-preview-summary.md).

namespace Filmmaker {

inline const char* kModelStageJs = R"MSJS(
(function () {
  var old = $('#MvmStageRoot'); if (old) old.DeleteAsync(0);
  var root = $.CreatePanel('Panel', $.GetContextPanel(), 'MvmStageRoot');
  root.hittest = false;
  root.style.width = '100%'; root.style.height = '100%';
  root.style.position = '0px 0px 0px';
  root.style.zIndex = '240';
  root.style.overflow = 'noclip noclip';
  var box = null, view = null, serial = 0;

  function alive(p) { return !!(p && p.IsValid && p.IsValid()); }
  function drop() {
    if (alive(box)) box.DeleteAsync(0);
    box = null; view = null;
  }
  // x y w h are fractions of the screen.
  function place(x, y, w, h) {
    if (!alive(box)) return;
    var W = root.actuallayoutwidth / (root.actualuiscale_x || 1), H = root.actuallayoutheight / (root.actualuiscale_y || 1);
    if (!(W > 0 && H > 0)) return;
    function px(v) { return v.toFixed(2) + 'px'; }
    box.style.position = px(x * W) + ' ' + px(y * H) + ' 0px';
    box.style.width = px(w * W); box.style.height = px(h * H);
    if (alive(view)) { view.style.width = px(w * W); view.style.height = px(h * H); }
    box.visible = true;
  }
  function make(model, x, y, w, h) {
    drop();
    box = $.CreatePanel('Panel', root, '');
    box.hittest = false;
    box.style.overflow = 'clip';
    box.style.horizontalAlign = 'left'; box.style.verticalAlign = 'top';
    box.style.backgroundColor = '#11151bff';
    var tex = 'MvmStageTex' + (++serial);
    view = $.CreatePanel('MapPlayerPreviewPanel', box, tex, {
      'require-composition-layer': 'true', 'composition-layer-texture-name': tex,
      'pin-fov': 'vertical', 'transparent-background': 'true', 'class': 'mvp_map',
      map: 'ui/buy_menu', camera: 'cam_loadoutmenu_ct', animgraphcharactermode: 'buy-menu',
      playername: 'vanity_character', player: 'true', mouse_rotate: 'false', sync_spawn_addons: 'true',
      csm_split_plane0_distance_override: '250.0', hide_while_waiting_for_composite_materials: 'false',
      hittest: 'false', playermodel: model
    });
    if (!alive(view)) { view = null; return; }
    view.style.horizontalAlign = 'left'; view.style.verticalAlign = 'top';
    place(x, y, w, h);
    view.SetPlayerModel(model);
  }
  $.MvmStage = {
    make: make, place: place, drop: drop,
    hide: function () { if (alive(box)) box.visible = false; },
    // What lets the panel draw at all. A call before it has been laid out is lost, so it is repeated.
    ready: function () { if (alive(view)) view.SetReadyForDisplay(true); }
  };
})();
)MSJS";

} // namespace Filmmaker
