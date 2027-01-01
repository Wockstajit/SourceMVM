#pragma once

namespace Filmmaker {

// This augments the native settings_video.xml controls instead of creating another settings
// page. Normal display modes still go through the CSGOResolutionSelectionChanged event; only filmmaker
// custom entries use the proven SDL-backed `mirv_filmmaker window size` path.
//
// Styling rule: reuse the native csgostyles classes (PopupPanel/PopupTitle/PopupButton and the
// default TextEntry chrome) so the popup and settings row read as Valve UI. Inline styles are
// for layout only (widths, flow, margins) — never for recreating button/panel chrome by hand.
inline constexpr const char* kVideoSettingsResolutionJs = R"MVMRES(
(function () {
)MVMRES"
#include "LocalizationJs.h"
R"MVMRES(
  var priorApi = $.MvmResolutionSettings;
  // The same script in the same language only needs a tick. After a language change (the i18n
  // `rev` moved) it runs again in full, so the row and the popup are rebuilt with the new text.
  if (priorApi && priorApi.version === 3 && priorApi.rev === $.MvmI18n.rev) { priorApi.tick(); return; }
  // What the replaced instance knew, so the rebuilt row still shows the active custom size.
  var priorState = null;
  try { if (priorApi && priorApi.state) priorState = priorApi.state(); } catch (e) { priorState = null; }
  // An older instance may still have a scheduled tick in a live-edited Panorama context.
  // Neutralize that closure before replacing it so it cannot keep re-injecting stale panels.
  if (priorApi) { priorApi.dead = true; priorApi.tick = function () {}; priorApi.setPresets = function () {}; priorApi.onPresets = function () {}; }

  var api = { dead: false };
  var presets = (priorState && priorState.presets) ? priorState.presets.slice(0) : [];
  var popup = null;
  var fitMode = 'exact';
  var widthField = null, heightField = null, preview = null, errorLabel = null, presetList = null, applyButton = null;
  var cachedResolution = null, cachedActionRow = null, cachedActionStatus = null, cachedActionCaption = null;
  var lastStatusText = null, lastCaptionText = null;
  var activeCustom = (priorState && priorState.active) || null;
  var ratios = [
    ['9:16',T('Vertical (mobile)'),9/16], ['4:5',T('Portrait (social)'),4/5],
    ['1:1',T('Square'),1], ['5:4','5:4',5/4], ['4:3',T('Full frame'),4/3],
    ['1.375:1',T('Academy'),1.375], ['1.43:1',T('IMAX film'),1.43],
    ['3:2',T('35mm still'),3/2], ['16:10',T('Widescreen'),16/10],
    ['1.66:1',T('European widescreen'),5/3], ['16:9',T('Widescreen HD'),16/9],
    ['1.85:1',T('US widescreen'),1.85], ['1.90:1',T('IMAX digital'),1.90],
    ['2:1','Univisium',2], ['2.20:1','70mm',2.20], ['21:9',T('Ultrawide'),21/9],
    ['2.35:1','CinemaScope',2.35], ['2.39:1',T('Anamorphic scope'),2.39],
    ['2.76:1','Ultra Panavision 70',2.76]
  ];

  function root() {
    var panel = $.GetContextPanel();
    try { while (panel && panel.GetParent()) panel = panel.GetParent(); } catch (e) {}
    return panel;
  }
  function find(id) { try { return root().FindChildTraverse(id); } catch (e) { return null; } }
  function valid(p) { try { return !!p && (!p.IsValid || p.IsValid()); } catch (e) { return false; } }
  function send(command) { try { GameInterfaceAPI.ConsoleCommand(command); } catch (e) {} }
  function even(value) { var n = 2 * Math.floor(value / 2 + 0.5); return n < 2 ? 2 : n; }
  function validSize(width, height) { return width >= 640 && height >= 360 && width <= 16384 && height <= 16384; }
  function match(width, height) {
    var measured = width / height, best = ratios[0], distance = 999;
    for (var i = 0; i < ratios.length; i++) {
      var d = Math.abs(Math.log(measured) - Math.log(ratios[i][2]));
      if (d < distance) { distance = d; best = ratios[i]; }
    }
    return { entry: best, error: (measured / best[2] - 1) * 100 };
  }
  function aspectText(width, height, fitted) {
    var m = match(width, height), exact = Math.abs(m.error) <= 0.2;
    var named = m.entry[0] + ' · ' + m.entry[1] + (exact ? '' : ' · ' + (m.error > 0 ? '+' : '') + m.error.toFixed(1) + '%');
    return fitted || exact ? named : T('Closest {0}', named);
  }
  function commandSize(width, height) {
    send('mirv_filmmaker window size ' + width + ' ' + height);
    activeCustom = { width: width, height: height };
    paintAction();
  }
  function persistPresets() {
    send('mirv_filmmaker settings ui video.customResolutions ' + (presets.length ? presets.join(',') : '-'));
  }
  function savePreset(width, height) {
    var value = width + 'x' + height;
    if (presets.indexOf(value) < 0) presets.push(value);
    if (presets.length > 6) presets.shift();
    persistPresets();
  }
  function parsePreset(value) {
    var m = /^(\d{3,5})x(\d{3,5})$/.exec(value || '');
    if (!m) return null;
    var width = parseInt(m[1], 10), height = parseInt(m[2], 10);
    return validSize(width, height) ? { width: width, height: height } : null;
  }
)MVMRES" R"MVMRES(

  // Muted settings-row label look, matching CSGOSettingsEnum Label in settings_enum.css.
  function styleSettingsLabel(label, size) {
    label.style.fontFamily = 'Stratum2, Arial';
    label.style.fontSize = (size || 18) + 'px';
    label.style.fontWeight = 'thin';
    label.style.letterSpacing = '1px';
    label.style.color = '#7d8688ff';
  }

  // The native UI's Studio tokens (Ui/UiTheme.h), so this dialog reads as the same app as the
  // filmmaker's own windows. Every value is set inline: the settings context does not resolve every
  // csgostyles variable, and an unresolved colour renders as red.
  var TK = {
    scrim: '#000000b3', panel: '#15171bd9', line: '#ffffff12', rule: '#ffffff0d',
    btn: '#1c1f24', btnHot: '#23272d', btnDown: '#2a2e35', btnLine: '#ffffff1a',
    acc: '#6cb6ff', accHot: '#8cc6ff', accDown: '#58a6f0', ink: '#0a1220',
    field: '#0f1114', fieldHot: '#ffffff26', seg: '#2a2e35',
    title: '#f3f4f6', label: '#e7e9ec', label2: '#c9cdd3', caption: '#a7adb7', hint: '#8a919c',
    danger: '#ff8f8f', dangerLine: '#ff6b6b55'
  };
  function styleText(label, size, color, weight) {
    label.style.fontFamily = 'Stratum2, Arial';
    label.style.fontSize = size + 'px';
    label.style.fontWeight = weight || 'normal';
    label.style.letterSpacing = '0px';
    label.style.color = color;
  }
  // Section caption: 11 bold, upper case, tracked 1.3 px.
  function styleCaption(label) {
    styleText(label, 11, TK.caption, 'bold');
    label.style.textTransform = 'uppercase';
    label.style.letterSpacing = '1.3px';
  }
  function rule(parent) {
    var r = $.CreatePanel('Panel', parent, '', {});
    r.style.width = '100%'; r.style.height = '1px'; r.style.backgroundColor = TK.rule;
    return r;
  }
  function section(parent) {
    var s = $.CreatePanel('Panel', parent, '', {});
    s.style.width = '100%'; s.style.flowChildren = 'down'; s.style.padding = '10px 14px 12px 14px';
    return s;
  }

  function paintAction() {
    var status = valid(cachedActionStatus) ? cachedActionStatus : (cachedActionStatus = find('MvmResolutionActionStatus'));
    if (!status) return;
    var nextStatus = activeCustom
      ? activeCustom.width + ' × ' + activeCustom.height + ' · ' + aspectText(activeCustom.width, activeCustom.height, false)
      : '';
    if (nextStatus !== lastStatusText) {
      lastStatusText = nextStatus;
      status.text = nextStatus;
      status.style.color = TK.acc;
    }
    var caption = valid(cachedActionCaption) ? cachedActionCaption : (cachedActionCaption = find('MvmResolutionActionCaption'));
    if (caption) {
      var nextCaption = activeCustom ? T('EDIT CUSTOM…') : T('SET CUSTOM…');
      if (nextCaption !== lastCaptionText) { lastCaptionText = nextCaption; caption.text = nextCaption; }
    }
  }
  function ensureActionRow(resolution) {
    var nativeRow = resolution.GetParent(), list = nativeRow && nativeRow.GetParent();
    if (!nativeRow || !list) return;
    var row = valid(cachedActionRow) ? cachedActionRow : (cachedActionRow = find('MvmResolutionActionRow'));
    if (!row || row.__mvmStale) {
      row = $.CreatePanel('Panel', list, 'MvmResolutionActionRow', {});
      cachedActionRow = row;
      cachedActionStatus = null; cachedActionCaption = null;
      lastStatusText = null; lastCaptionText = null;
      row.AddClass('SettingsMenuDropdownContainer');
      row.style.flowChildren = 'right';
      var title = mvmLabel(row, 'MvmResolutionActionTitle', {});
      title.text = T('Custom Resolution'); title.style.width = '50%'; title.style.verticalAlign = 'middle';
      title.style.whiteSpace = 'nowrap'; title.style.textOverflow = 'shrink';
      styleSettingsLabel(title, 18);
      // Match the brightness of the neighboring native row labels, not the muted caption gray.
      title.style.color = '#e8eaecff';
      var controls = $.CreatePanel('Panel', row, 'MvmResolutionActionControls', {});
      controls.style.width = '50%'; controls.style.height = '100%'; controls.style.flowChildren = 'down';
      controls.style.paddingTop = '4px'; controls.style.paddingBottom = '4px';
      // A native settings row, so its button is a little taller than the dialog's 28 px controls
      // to sit level with the row's 18 px neighbours.
      var button = makeButton(controls, 'MvmResolutionActionButton', T('SET CUSTOM…'), false, openPopup, 'MvmResolutionActionCaption');
      button.style.horizontalAlign = 'right'; button.style.marginLeft = '0px';
      button.style.height = '32px'; button.__label.style.fontSize = '14px';
      var status = mvmLabel(controls, 'MvmResolutionActionStatus', {});
      styleText(status, 12, TK.acc, 'normal');
      // Full width and right aligned, so a long aspect name in a long language wraps, never clips.
      status.style.width = '100%'; status.style.textAlign = 'right'; status.style.marginTop = '3px';
      status.style.whiteSpace = 'normal';
      try { list.MoveChildAfter(row, nativeRow); } catch (e) {}
    }
    paintAction();
  }

  // Studio buttons, 28 px, radius 4. kind: 'plain' (filled #1c1f24), 'primary' (accent), 'quiet'
  // (no fill until hovered), 'danger' (red text, red hairline), 'seg' (a segmented-track option).
  // Panorama has no :hover here, so hover and press are painted from the panel events.
  function paintButton(button, state) {
    var k = button.__kind, s = state || button.__state || 'rest';
    button.__state = s;
    var fill, line, ink = TK.label;
    if (k === 'primary') {
      fill = s === 'down' ? TK.accDown : s === 'hot' ? TK.accHot : TK.acc; line = fill; ink = TK.ink;
    } else if (k === 'seg') {
      fill = button.__chosen ? TK.seg : (s === 'rest' ? 'rgba(0, 0, 0, 0)' : TK.btnHot);
      line = 'rgba(0, 0, 0, 0)'; ink = button.__chosen ? TK.title : TK.caption;
      if (s !== 'rest') ink = TK.title;
    } else if (k === 'danger') {
      fill = s === 'down' ? '#ff6b6b33' : s === 'hot' ? '#ff6b6b1f' : 'rgba(0, 0, 0, 0)'; line = TK.dangerLine; ink = TK.danger;
    } else if (k === 'quiet') {
      fill = s === 'down' ? TK.btnDown : s === 'hot' ? TK.btnHot : 'rgba(0, 0, 0, 0)'; line = s === 'rest' ? 'rgba(0, 0, 0, 0)' : TK.btnLine;
    } else {
      fill = s === 'down' ? TK.btnDown : s === 'hot' ? TK.btnHot : TK.btn; line = TK.btnLine;
    }
    button.style.backgroundColor = fill;
    button.style.border = '1px solid ' + line;
    if (button.__label) button.__label.style.color = ink;
  }
  function setPrimary(button, primary) { button.__kind = primary ? 'primary' : 'plain'; paintButton(button); }
  function setChosen(button, chosen) { button.__chosen = !!chosen; paintButton(button); }
  function makeButton(parent, id, caption, primary, action, labelId, kind) {
    var button = $.CreatePanel('Button', parent, id || '', {});
    // Keeps CS2's UI sounds where csgostyles is live; every visual property is set below.
    try { button.AddClass('PopupButton'); } catch (e) {}
    button.style.height = '28px';
    button.style.padding = '0px 12px';
    button.style.margin = '0px 0px 0px 8px';
    button.style.borderRadius = '4px';
    button.style.transitionProperty = 'background-color, border';
    button.style.transitionDuration = '0.08s';
    var label = mvmLabel(button, labelId || '', {});
    label.text = caption;
    styleText(label, 12, TK.label, 'bold');
    label.style.letterSpacing = '0.6px';
    label.style.textTransform = 'uppercase';
    label.style.textAlign = 'center';
    label.style.horizontalAlign = 'center';
    label.style.verticalAlign = 'center';
    label.style.whiteSpace = 'nowrap';
    label.style.margin = '1px 0px 0px 0px';
    button.__label = label;
    button.__kind = kind || (primary ? 'primary' : 'plain');
    paintButton(button, 'rest');
    button.SetPanelEvent('onmouseover', function () { paintButton(button, 'hot'); });
    button.SetPanelEvent('onmouseout', function () { paintButton(button, 'rest'); });
    button.SetPanelEvent('onactivate', function () {
      paintButton(button, 'down');
      try { $.Schedule(0.09, function () { try { if (button.IsValid()) paintButton(button, 'hot'); } catch (e) {} }); } catch (e) {}
      action();
    });
    return button;
  }
  function closePopup() {
    if (popup) { popup.DeleteAsync(0); popup = null; }
    // These live inside the popup; keeping the references past the delete makes the periodic
    // setPresets refresh throw "Underlying panel is deleted" in renderPresets.
    widthField = null; heightField = null; preview = null; errorLabel = null; presetList = null; applyButton = null;
  }
  function popupValues() {
    var width = parseInt(widthField ? widthField.text : '', 10);
    var height = parseInt(heightField ? heightField.text : '', 10);
    if (!validSize(width, height)) return null;
    width = even(width); height = even(height);
    var fitted = false;
    if (fitMode === 'nearest') {
      var nearest = match(width, height).entry;
      height = even(width / nearest[2]); fitted = true;
    }
    return { width: width, height: height, fitted: fitted };
  }
  function paintPopup() {
    if (!popup) return;
    var value = popupValues();
    if (!value) {
      preview.text = T('Enter at least 640 × 360.'); preview.style.color = TK.danger;
      errorLabel.text = T('Width and height must be whole pixels.'); errorLabel.visible = true; return;
    }
    if (applyButton) applyButton.__label.text = isSaved(value) ? T('Apply') : T('Save & Apply');
    preview.text = value.width + ' × ' + value.height + '  ·  ' + aspectText(value.width, value.height, value.fitted);
    // An empty error line would still hold its height, so it leaves the layout while it is empty.
    preview.style.color = TK.acc; errorLabel.text = ''; errorLabel.visible = false;
  }
  function isSaved(value) { return presets.indexOf(value.width + 'x' + value.height) >= 0; }
  function applyPopup() {
    var value = popupValues();
    if (!value) { paintPopup(); return; }
    commandSize(value.width, value.height);
    if (!isSaved(value)) savePreset(value.width, value.height);
    closePopup();
  }
  function loadPreset(index) {
    var size = parsePreset(presets[index]);
    if (!size || !widthField || !heightField) return;
    widthField.text = '' + size.width; heightField.text = '' + size.height; paintPopup();
  }
  function removePreset(index) {
    if (index < 0 || index >= presets.length) return;
    presets.splice(index, 1); persistPresets(); renderPresets(); paintPopup();
  }
  function renderPresets() {
    if (!presetList) return;
    try { if (presetList.IsValid && !presetList.IsValid()) { presetList = null; return; } } catch (e) { presetList = null; return; }
    var old = presetList.Children();
    for (var c = 0; c < old.length; c++) old[c].DeleteAsync(0);
    if (!presets.length) {
      var empty = mvmLabel(presetList, 'MvmSavedResolutionEmpty', {});
      empty.text = T('No saved resolutions yet.');
      styleText(empty, 12, TK.hint, 'normal');
      empty.style.marginTop = '2px';
      return;
    }
    for (var i = 0; i < presets.length; i++) {
      var size = parsePreset(presets[i]); if (!size) continue;
      // One 30 px row per size with a 4 px gap: the size loads into the fields, REMOVE forgets it.
      var row = $.CreatePanel('Panel', presetList, 'MvmSavedResolutionRow' + i, {});
      row.style.width = '100%'; row.style.flowChildren = 'right'; row.style.marginBottom = '4px';
      var load = makeButton(row, 'MvmSavedResolution' + i,
        size.width + ' × ' + size.height + '  ·  ' + aspectText(size.width, size.height, false), false,
        (function (index) { return function () { loadPreset(index); }; })(i), '', 'quiet');
      load.style.width = 'fill-parent-flow(1.0)'; load.style.marginLeft = '0px';
      load.style.height = 'fit-children'; load.style.padding = '0px 8px';
      // A size, not a command: sentence case, 13 px body text, left aligned, free to wrap.
      styleText(load.__label, 13, TK.label, 'normal');
      load.__label.style.textTransform = 'none'; load.__label.style.horizontalAlign = 'left';
      load.__label.style.textAlign = 'left'; load.__label.style.whiteSpace = 'normal';
      load.__label.style.width = '100%'; load.__label.style.margin = '7px 0px 6px 0px';
      paintButton(load, 'rest');
      var remove = makeButton(row, 'MvmSavedResolutionDelete' + i, T('REMOVE'), false,
        (function (index) { return function () { removePreset(index); }; })(i), '', 'danger');
      remove.style.verticalAlign = 'center';
    }
  }
)MVMRES" R"MVMRES(
  function openPopup() {
    closePopup(); fitMode = 'exact';
    var currentWidth = 1920, currentHeight = 1080;
    if (activeCustom) { currentWidth = activeCustom.width; currentHeight = activeCustom.height; }

    popup = $.CreatePanel('Panel', root(), 'MvmCustomResolutionPopup', {});
    popup.style.width = '100%'; popup.style.height = '100%'; popup.style.zIndex = '900';
    popup.style.backgroundColor = TK.scrim; popup.hittest = true;
    popup.SetPanelEvent('onactivate', closePopup);
    // A floating Studio dialog: #15171b at 85% over the scrim, a 1 px hairline, radius 6, a soft
    // shadow. All inline: popups_shared.css is NOT loaded in the settings context (verified
    // 2026-08-28: relying on its classes renders an unstyled, scattered popup).
    var card = $.CreatePanel('Panel', popup, 'MvmCustomResolutionCard', {});
    card.style.width = '560px'; card.style.flowChildren = 'down';
    card.style.horizontalAlign = 'center'; card.style.verticalAlign = 'center';
    card.style.backgroundColor = TK.panel; card.style.border = '1px solid ' + TK.line;
    card.style.borderRadius = '6px'; card.style.boxShadow = '#000000a0 0px 12px 40px 0px';
    card.hittest = true;
    card.SetPanelEvent('onactivate', function () {});
    var head = $.CreatePanel('Panel', card, '', {});
    head.style.width = '100%'; head.style.flowChildren = 'down'; head.style.padding = '14px 14px 12px 14px';
    var title = mvmLabel(head, '', {});
    title.text = T('Custom Resolution');
    title.style.width = '100%'; title.style.whiteSpace = 'normal';
    styleText(title, 18, TK.title, 'bold');
    var subtitle = mvmLabel(head, '', {});
    subtitle.text = T('Set the live CS2 render size for filming.');
    subtitle.style.width = '100%'; subtitle.style.whiteSpace = 'normal'; subtitle.style.marginTop = '3px';
    styleText(subtitle, 12, TK.hint, 'normal');
    rule(card);
    var body = section(card);

    var fields = $.CreatePanel('Panel', body, '', {}); fields.style.width = '100%'; fields.style.flowChildren = 'right';
    function makeField(id, caption, value) {
      var col = $.CreatePanel('Panel', fields, '', {}); col.style.width = 'fill-parent-flow(1.0)'; col.style.flowChildren = 'down'; col.style.marginRight = '10px';
      var label = mvmLabel(col, '', {}); label.text = caption;
      styleCaption(label); label.style.marginBottom = '6px';
      var field = $.CreatePanel('TextEntry', col, id, {}); field.text = '' + value;
      field.style.width = '100%'; field.style.height = '28px';
      field.style.padding = '5px 8px 3px 8px'; field.style.fontFamily = 'Stratum2, Arial';
      field.style.fontSize = '13px'; field.style.color = TK.label;
      field.style.backgroundColor = TK.field;
      field.style.border = '1px solid ' + TK.line; field.style.borderRadius = '4px';
      field.SetPanelEvent('onmouseover', function () { field.style.border = '1px solid ' + TK.fieldHot; });
      field.SetPanelEvent('onmouseout', function () { field.style.border = '1px solid ' + TK.line; });
      field.SetPanelEvent('ontextchanged', paintPopup); return field;
    }
    widthField = makeField('MvmCustomWidth', T('WIDTH'), currentWidth);
    heightField = makeField('MvmCustomHeight', T('HEIGHT'), currentHeight);
    heightField.GetParent().style.marginRight = '0px';

    var fitTitle = mvmLabel(body, '', {}); fitTitle.text = T('ASPECT FIT');
    styleCaption(fitTitle); fitTitle.style.marginTop = '12px'; fitTitle.style.marginBottom = '6px';
    // Segmented track: #0f1114 with the chosen option lifted to #2a2e35.
    var fit = $.CreatePanel('Panel', body, '', {}); fit.style.width = '100%'; fit.style.flowChildren = 'right';
    fit.style.padding = '2px'; fit.style.backgroundColor = TK.field;
    fit.style.border = '1px solid ' + TK.line; fit.style.borderRadius = '4px';
    var exactButton, nearestButton;
    function paintFit() {
      setChosen(exactButton, fitMode === 'exact');
      setChosen(nearestButton, fitMode === 'nearest');
      paintPopup();
    }
    function segment(id, caption, mode) {
      var b = makeButton(fit, id, caption, false, function () { fitMode = mode; paintFit(); }, '', 'seg');
      b.style.margin = '0px'; b.style.width = 'fill-parent-flow(1.0)';
      b.style.height = 'fit-children'; b.style.minHeight = '24px'; b.style.padding = '0px 8px'; b.style.borderRadius = '3px';
      // Wraps rather than clips if a translation is longer than half the track.
      b.__label.style.whiteSpace = 'normal'; b.__label.style.margin = '5px 0px 4px 0px';
      return b;
    }
    exactButton = segment('MvmFitCustom', T('FIT TO CUSTOM'), 'exact');
    nearestButton = segment('MvmFitNearest', T('FIT TO NEAREST ASPECT'), 'nearest');

    preview = mvmLabel(body, '', {}); styleText(preview, 13, TK.acc, 'normal');
    preview.style.marginTop = '10px'; preview.style.width = '100%'; preview.style.whiteSpace = 'normal';
    errorLabel = mvmLabel(body, '', {});
    styleText(errorLabel, 12, TK.danger, 'normal');
    errorLabel.style.marginTop = '2px'; errorLabel.style.width = '100%'; errorLabel.style.whiteSpace = 'normal';
    rule(card);
    var saved = section(card);
    var savedTitle = mvmLabel(saved, '', {}); savedTitle.text = T('SAVED RESOLUTIONS');
    styleCaption(savedTitle); savedTitle.style.marginBottom = '6px';
    presetList = $.CreatePanel('Panel', saved, 'MvmSavedResolutionList', {});
    presetList.style.width = '100%'; presetList.style.flowChildren = 'down'; renderPresets();
    rule(card);
    var actions = $.CreatePanel('Panel', card, '', {});
    actions.style.flowChildren = 'right-wrap'; actions.style.horizontalAlign = 'right';
    actions.style.margin = '12px 14px 14px 14px';
    makeButton(actions, 'MvmCustomResolutionCancel', T('Cancel'), false, closePopup);
    // One confirm button. Its caption says whether the size will also be saved, so it is decided by
    // the saved list itself (paintPopup) rather than by showing two buttons for the same action.
    applyButton = makeButton(actions, 'MvmCustomResolutionApply', T('Save & Apply'), true, applyPopup);
    paintFit(); widthField.SetFocus();
  }

  function removeLegacyOptions(resolution) {
    if (resolution.__mvmLegacyCleaned) return;
    resolution.__mvmLegacyCleaned = true;
    var hadLegacy = false;
    var children = resolution.Children();
    for (var i = 0; i < children.length; i++) {
      var id = children[i].id || '';
      if (id === 'MvmResolutionCustom' || id.indexOf('MvmResolutionPreset') === 0) {
        hadLegacy = true; children[i].DeleteAsync(0);
      }
    }
    var oldStatus = find('MvmResolutionStatusRow');
    if (oldStatus) oldStatus.DeleteAsync(0);
    if (hadLegacy) {
      // v1 registered action panels as real options. Clearing and asking Valve to rebuild is the
      // only reliable way to remove the stale registrations as well as their visible panels.
      try { resolution.RemoveAllOptions(); $.DispatchEvent('CSGOAspectRatioSelectionChanged'); } catch (e) {}
    }
  }
  function hookResolution(resolution) {
    removeLegacyOptions(resolution); ensureActionRow(resolution);
    // Hooked by THIS instance: a replaced instance's handler would clear its own, dead state.
    if (resolution.__mvmActionHooked === api) return;
    resolution.__mvmActionHooked = api;
    resolution.SetPanelEvent('oninputsubmit', function () {
      // SetPanelEvent REPLACES the XML's oninputsubmit="CSGOResolutionSelectionChanged()", so the
      // native handler has to be re-issued here. In the XML that call is a Panorama EVENT, not a JS
      // function: `typeof CSGOResolutionSelectionChanged` is 'undefined' in this context (measured
      // 2026-10-13), and calling it as a function threw a ReferenceError the catch swallowed -- so
      // picking a normal resolution never reached the engine's pending-settings handler.
      try { $.DispatchEvent('CSGOResolutionSelectionChanged'); } catch (e) {}
      activeCustom = null; paintAction();
    });
  }

  // A live-edited context may still hold pre-v3 panels with the old inline chrome, and after a
  // language change the row and popup carry the previous language; rebuild them. The delete lands
  // next frame, so the row is marked: ensureActionRow must not adopt a panel that is on its way out.
  (function dropStalePanels() {
    var oldRow = find('MvmResolutionActionRow');
    if (oldRow) { oldRow.__mvmStale = true; oldRow.DeleteAsync(0); }
    var oldPopup = find('MvmCustomResolutionPopup'); if (oldPopup) oldPopup.DeleteAsync(0);
  })();

  api.setPresets = function (csv) {
    presets = [];
    var parts = (csv || '').split(',');
    for (var i = 0; i < parts.length; i++) if (parsePreset(parts[i]) && presets.indexOf(parts[i]) < 0) presets.push(parts[i]);
    while (presets.length > 6) presets.shift();
    renderPresets();
    api.tick();
  };
  api.onPresets = function () {
    try { api.setPresets($.GetContextPanel().GetAttributeString('mvmvidrespresets', '')); } catch (e) {}
  };
  api.version = 3;
  api.rev = $.MvmI18n.rev;
  api.state = function () { return { active: activeCustom, presets: presets }; };
  api.open = openPopup;
  api.tick = function () {
    var resolution = valid(cachedResolution) ? cachedResolution : (cachedResolution = find('ResolutionEnum'));
    if (resolution) { hookResolution(resolution); return true; }
    return false;
  };
  $.MvmResolutionSettings = api;

  var menuShown = true;
  try {
    var initMap = GameStateAPI.GetMapBSPName() || '';
    var initPaused = $.GetContextPanel().BHasClass('MainMenuRootPanel--PauseMenuMode');
    if (initMap && initMap.charAt(0) !== '<' && !initPaused) menuShown = false;
  } catch (e) {}
  var scheduled = false;
  function repeat() {
    scheduled = false;
    if (api.dead || !menuShown) return;
    var active = api.tick();
    scheduled = true;
    try { $.Schedule(active ? 0.35 : 0.6, repeat); } catch (e) { scheduled = false; }
  }
  function wake() {
    if (api.dead) return;
    menuShown = true;
    if (!scheduled) { scheduled = true; try { $.Schedule(0.05, repeat); } catch (e) { scheduled = false; } }
  }
  function sleep() { menuShown = false; }
  try {
    $.RegisterForUnhandledEvent('CSGOShowMainMenu', wake);
    $.RegisterForUnhandledEvent('CSGOShowPauseMenu', wake);
    $.RegisterForUnhandledEvent('CSGOHideMainMenu', sleep);
    $.RegisterForUnhandledEvent('CSGOHidePauseMenu', sleep);
  } catch (e) {}
  if (menuShown) repeat();
})();
)MVMRES";

} // namespace Filmmaker
