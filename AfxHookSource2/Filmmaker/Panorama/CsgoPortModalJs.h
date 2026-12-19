#pragma once

// Demo library map picker. C++ publishes "csgoport" on the host and runs renderCsgoPort.

R"FMJS(
    var csgoPort = null;
    var csgoPortState = null;
    var csgoPortPageSize = 7;

    function csgoPortCmd(sub) {
      api.addCommand('csgoport ' + sub);
    }

    function csgoPortLabel(parent, text, size, color) {
      var label = mvmLabel(parent, '', { text: text });
      label.style.fontSize = size + 'px';
      label.style.color = color || '#dde5eeff';
      label.hittest = false;
      return label;
    }

    function csgoPortMakeBtn(parent, text, primary, click, id) {
      var button = $.CreatePanel('Button', parent, id || '', {});
      button.style.height = '36px';
      button.style.padding = '0px 12px';
      button.style.borderRadius = '3px';
      button.style.backgroundColor = primary ? '#edb54dff' : '#252e39ff';
      button.style.border = '1px solid ' + (primary ? '#ffca6bff' : '#45515fff');
      button.style.verticalAlign = 'center';
      var label = csgoPortLabel(button, text, 14, primary ? '#19140bff' : '#f1f5faff');
      label.style.fontWeight = 'bold';
      label.style.verticalAlign = 'center';
      label.style.horizontalAlign = 'center';
      button.__lbl = label;
      button.SetPanelEvent('onactivate', click);
      button.SetPanelEvent('onmouseover', function () {
        if (button.enabled) button.style.backgroundColor = primary ? '#f8c775ff' : '#374657ff';
      });
      button.SetPanelEvent('onmouseout', function () {
        button.style.backgroundColor = primary ? '#edb54dff' : '#252e39ff';
      });
      return button;
    }

    function csgoPortEnable(button, enabled) {
      button.enabled = !!enabled;
      button.style.opacity = enabled ? '1' : '0.45';
    }

    function csgoPortEnsureDom() {
      if (csgoPort && csgoPort.backdrop.IsValid()) return csgoPort;
      var parent = (ctx && ctx.FindChildTraverse && ctx.FindChildTraverse('MainMenuInput')) || root3 || ctx;
      if (!parent) return null;

      var ui = {};
      var backdrop = ui.backdrop = $.CreatePanel('Panel', parent, 'MvmCsgoPortBackdrop', {});
      backdrop.style.width = '100%';
      backdrop.style.height = '100%';
      backdrop.style.backgroundColor = '#000000a6';
      backdrop.style.zIndex = '900';
      backdrop.hittest = true;
      backdrop.visible = false;

      var card = $.CreatePanel('Panel', backdrop, 'MvmCsgoPortModal', {});
      card.style.width = '960px';
      card.style.maxWidth = '94%';
      card.style.maxHeight = '94%';
      card.style.horizontalAlign = 'center';
      card.style.verticalAlign = 'center';
      card.style.backgroundColor = '#181d25ff';
      card.style.border = '1px solid #3a4653ff';
      card.style.borderRadius = '6px';
      card.style.flowChildren = 'down';
      card.hittest = true;

      var header = $.CreatePanel('Panel', card, '', {});
      header.style.width = '100%';
      header.style.padding = '17px 22px 14px 22px';
      header.style.flowChildren = 'down';
      header.style.borderBottom = '1px solid #313c48ff';
      ui.heading = csgoPortLabel(header, '', 27, '#f1f5faff');
      ui.heading.style.fontWeight = 'bold';
      ui.description = csgoPortLabel(header, '', 15, '#b9c6d3ff');

      var body = $.CreatePanel('Panel', card, '', {});
      body.style.width = '100%';
      body.style.flowChildren = 'right';
      body.style.padding = '16px 22px';

      var left = $.CreatePanel('Panel', body, '', {});
      left.style.width = '51%';
      left.style.marginRight = '18px';
      left.style.flowChildren = 'down';

      var searchWrap = $.CreatePanel('Panel', left, '', {});
      searchWrap.style.width = '100%';
      searchWrap.style.height = '42px';
      ui.search = $.CreatePanel('TextEntry', searchWrap, 'MvmCsgoPortSearch', {});
      ui.search.style.width = '100%';
      ui.search.style.height = '100%';
      ui.search.style.padding = '5px 12px';
      ui.search.style.fontSize = '16px';
      ui.search.style.color = '#f1f5faff';
      ui.search.style.backgroundColor = '#111820ff';
      ui.search.style.border = '1px solid #43515fff';
      ui.search.style.borderRadius = '3px';
      ui.placeholder = csgoPortLabel(searchWrap, T('Search maps by name or Workshop ID'), 15, '#a7b7c7ff');
      ui.placeholder.style.marginLeft = '13px';
      ui.placeholder.style.verticalAlign = 'center';
      function searchChanged() {
        if (!ui.backdrop.visible || !csgoPortState || !csgoPortState.open) return;
        var query = (ui.search.text || '').trim().toLowerCase();
        ui.placeholder.visible = !(ui.search.text || '');
        if (query === ui.query) return;
        ui.query = query;
        ui.page = 0;
        csgoPortRenderMaps(ui, csgoPortState);
      }
      ui.search.SetPanelEvent('ontextentrychange', searchChanged);
      try { $.RegisterEventHandler('TextEntryChanged', ui.search, searchChanged); } catch (e) {}

      var filters = $.CreatePanel('Panel', left, '', {});
      filters.style.flowChildren = 'right';
      filters.style.marginTop = '7px';
      ui.filters = {};
      function filter(key, label) {
        var button = csgoPortMakeBtn(filters, label, false, function () {
          ui.scope = key;
          ui.page = 0;
          csgoPortRenderMaps(ui, csgoPortState);
        });
        button.style.height = '30px';
        button.style.marginRight = '5px';
        ui.filters[key] = button;
      }
      filter('all', T('All maps'));
      filter('builtin', T('Built-in'));
      filter('workshop', T('Workshop'));

      var listHeader = $.CreatePanel('Panel', left, '', {});
      listHeader.style.flowChildren = 'right';
      listHeader.style.width = '100%';
      listHeader.style.padding = '10px 12px 4px 12px';
      var mapsLabel = csgoPortLabel(listHeader, T('Map'), 13, '#a7b7c7ff');
      mapsLabel.style.width = 'fill-parent-flow(1.0)';
      csgoPortLabel(listHeader, T('Floor match'), 13, '#a7b7c7ff');

      ui.list = $.CreatePanel('Panel', left, 'MvmCsgoPortMapList', {});
      ui.list.style.width = '100%';
      ui.list.style.height = '364px';
      ui.list.style.flowChildren = 'down';

      var pager = $.CreatePanel('Panel', left, '', {});
      pager.style.width = '100%';
      pager.style.flowChildren = 'right';
      pager.style.marginTop = '5px';
      ui.count = csgoPortLabel(pager, '', 13, '#a7b7c7ff');
      ui.count.style.width = 'fill-parent-flow(1.0)';
      ui.count.style.verticalAlign = 'center';
      ui.prev = csgoPortMakeBtn(pager, T('Previous'), false, function () {
        --ui.page;
        csgoPortRenderMaps(ui, csgoPortState);
      });
      ui.prev.style.marginRight = '5px';
      ui.next = csgoPortMakeBtn(pager, T('Next'), false, function () {
        ++ui.page;
        csgoPortRenderMaps(ui, csgoPortState);
      });

      var right = $.CreatePanel('Panel', body, '', {});
      right.style.width = 'fill-parent-flow(1.0)';
      right.style.flowChildren = 'down';
      right.style.backgroundColor = '#141b23ff';
      right.style.border = '1px solid #313c48ff';
      right.style.borderRadius = '4px';
      right.style.padding = '10px 12px 12px 12px';
      ui.target = csgoPortLabel(right, '', 20, '#f1f5faff');
      ui.target.style.fontWeight = 'bold';
      ui.target.style.width = '100%';
      ui.target.style.textOverflow = 'ellipsis';
      ui.fit = csgoPortLabel(right, '', 14, '#dde5eeff');
      ui.fit.style.marginTop = '2px';
      ui.fit.style.fontWeight = 'bold';

      var preview = $.CreatePanel('Panel', right, '', {});
      preview.style.width = '100%';
      preview.style.height = '315px';
      preview.style.marginTop = '9px';
      preview.style.backgroundColor = '#10161eff';
      preview.style.border = '1px solid #313c48ff';
      preview.style.borderRadius = '3px';
      ui.image = $.CreatePanel('Image', preview, '', { scaling: 'stretch-to-fit-preserve-aspect' });
      ui.image.style.width = '100%';
      ui.image.style.height = '100%';
      ui.previewMessage = csgoPortLabel(preview, '', 13, '#b9c6d3ff');
      ui.previewMessage.style.horizontalAlign = 'center';
      ui.previewMessage.style.verticalAlign = 'center';

      var legend = $.CreatePanel('Panel', right, '', {});
      legend.style.flowChildren = 'right';
      legend.style.marginTop = '6px';
      ui.legend = legend;
      function legendItem(label, color) {
        var item = $.CreatePanel('Panel', legend, '', {});
        item.style.flowChildren = 'right';
        item.style.marginRight = '11px';
        var swatch = $.CreatePanel('Panel', item, '', {});
        swatch.style.width = swatch.style.height = '7px';
        swatch.style.backgroundColor = color;
        swatch.style.verticalAlign = 'center';
        swatch.style.marginRight = '4px';
        csgoPortLabel(item, label, 12, '#b9c6d3ff');
      }
      legendItem(T('On floor'), '#4ade80ff');
      legendItem(T('Above'), '#facc15ff');
      legendItem(T('Below'), '#a855f7ff');
      legendItem(T('Outside'), '#f85252ff');
      ui.offset = csgoPortLabel(right, '', 12, '#a7b7c7ff');
      ui.offset.style.marginTop = '3px';
      var controls = $.CreatePanel('Panel', right, '', {});
      controls.style.marginTop = '8px';
      controls.style.flowChildren = 'right';
      ui.align = csgoPortMakeBtn(controls, T('Auto align'), false, function () { csgoPortCmd('align'); });
      ui.align.style.marginRight = '5px';
      ui.reset = csgoPortMakeBtn(controls, T('Reset offset'), false, function () { csgoPortCmd('reset'); });

      var footer = $.CreatePanel('Panel', card, '', {});
      footer.style.width = '100%';
      footer.style.padding = '11px 22px 12px 22px';
      footer.style.borderTop = '1px solid #313c48ff';
      footer.style.flowChildren = 'right';
      ui.status = csgoPortLabel(footer, '', 14, '#a7b7c7ff');
      ui.status.style.width = 'fill-parent-flow(1.0)';
      ui.status.style.verticalAlign = 'center';
      ui.status.style.whiteSpace = 'normal';
      ui.status.style.marginRight = '8px';
      ui.original = csgoPortMakeBtn(footer, T('Play original map'), false, function () { csgoPortCmd('original'); });
      ui.original.style.marginRight = '5px';
      var cancel = csgoPortMakeBtn(footer, T('Cancel'), false, function () { csgoPortCmd('close'); });
      cancel.style.marginRight = '5px';
      ui.launch = csgoPortMakeBtn(footer, '', true, function () { csgoPortCmd('launch'); }, 'MvmCsgoPortLaunch');

      ui.session = -1;
      ui.page = 0;
      ui.query = '';
      ui.scope = 'all';
      ui.checkKey = null;
      ui.mapKey = null;
      ui.rows = [];
      csgoPort = ui;
      return ui;
    }

    function csgoPortMapRow(parent, m) {
      var button = $.CreatePanel('Button', parent, '', {});
      button.style.width = '100%';
      button.style.height = '48px';
      button.style.marginBottom = '4px';
      button.style.padding = '0px 11px';
      button.style.borderRadius = '3px';
      button.style.flowChildren = 'right';
      var detail = $.CreatePanel('Panel', button, '', {});
      detail.style.width = 'fill-parent-flow(1.0)';
      detail.style.verticalAlign = 'center';
      detail.style.flowChildren = 'down';
      detail.hittest = false;
      detail.hittestchildren = false;
      var title = csgoPortLabel(detail, m.title || m.map, 16, '#edf2f8ff');
      title.style.fontWeight = 'bold';
      title.style.height = '21px';
      title.style.width = '100%';
      title.style.textOverflow = 'ellipsis';
      var type = m.original ? T('Original map') : (m.workshop ? T('Workshop') : T('Built-in'));
      var meta = csgoPortLabel(detail, type + '  ·  ' + m.map, 12, '#a7b7c7ff');
      meta.style.height = '17px';
      meta.style.width = '100%';
      meta.style.textOverflow = 'ellipsis';
      var score = csgoPortLabel(button, '', 16, '#a7b7c7ff');
      score.style.marginLeft = '5px';
      score.style.verticalAlign = 'center';
      score.style.fontWeight = 'bold';
      button.SetPanelEvent('onactivate', function () { csgoPortCmd('pick ' + m.index); });
      button.SetPanelEvent('onmouseover', function () {
        if (button.enabled && !button.__selected) button.style.backgroundColor = '#2c3947ff';
      });
      button.SetPanelEvent('onmouseout', function () {
        button.style.backgroundColor = button.__selected ? '#343230ff' : '#202a34ff';
      });
      return { button: button, score: score };
    }

    function csgoPortFitColor(value) {
      return value < 0 ? '#a7b7c7ff' : value >= 85 ? '#8cdaa0ff' : value >= 55 ? '#f1ba64ff' : '#ffa5a0ff';
    }
)FMJS"
R"FMJS(

    function csgoPortRenderMaps(ui, state) {
      var words = ui.query.split(/\s+/);
      var maps = state.maps.filter(function (m) {
        if ((ui.scope === 'workshop' && !m.workshop) || (ui.scope === 'builtin' && m.workshop)) return false;
        var haystack = [m.title, m.map, m.addon, m.original ? 'original' : m.workshop ? 'workshop' : 'built-in'].join(' ').toLowerCase();
        return words.every(function (word) { return haystack.indexOf(word) !== -1; });
      });
      var order = maps.map(function (m) { return m.index; }).join(' ');
      var checkKey = state.session + '|' + order;
      if (state.mapsScanned && ui.checkKey !== checkKey) {
        ui.checkKey = checkKey;
        csgoPortCmd('checks ' + order);
      }
      maps.sort(function (a, b) { return b.fitPercent - a.fitPercent || a.index - b.index; });
      Object.keys(ui.filters).forEach(function (key) {
        ui.filters[key].style.borderColor = key === ui.scope ? '#edb54dff' : '#45515fff';
        csgoPortEnable(ui.filters[key], !state.converting);
      });
      ui.page = Math.max(0, Math.min(ui.page, Math.ceil(maps.length / csgoPortPageSize) - 1));
      var start = ui.page * csgoPortPageSize;
      var visible = maps.slice(start, start + csgoPortPageSize);
      var indices = visible.map(function (m) { return m.index; });
      var key = state.session + '|' + state.mapsScanned + '|' + indices.join(' ');
      if (key !== ui.mapKey) {
        ui.mapKey = key;
        ui.list.RemoveAndDeleteChildren();
        ui.rows = visible.map(function (m) { return csgoPortMapRow(ui.list, m); });
        if (!visible.length) {
          var message = !state.mapsScanned ? T('Scanning installed maps…') :
            (state.maps.length ? T('No installed maps match this search.') : T('No installed maps found.'));
          var empty = csgoPortLabel(ui.list, message, 13, '#a7b7c7ff');
          empty.style.margin = '8px';
        }
      }

      visible.forEach(function (m, i) {
        var row = ui.rows[i];
        var selected = m.index === state.selectedIndex;
        row.button.__selected = selected;
        row.button.style.backgroundColor = selected ? '#343230ff' : '#202a34ff';
        row.button.style.border = '1px solid ' + (selected ? '#d8a247ff' : '#303d4bff');
        csgoPortEnable(row.button, !state.converting);
        var fit = m.fitPercent;
        row.score.style.color = csgoPortFitColor(fit);
        row.score.text = fit >= 0 ? fit + '%' :
          (m.checked || (!state.probing && !state.hasPaths) ? T('Unavailable') : T('Checking…'));
      });
      var checked = maps.filter(function (m) { return m.checked; }).length;
      ui.count.text = maps.length && (state.hasPaths || state.probing) && checked < maps.length ?
        T('Checked {0} of {1}', checked, maps.length) :
        (maps.length ? T('{0}–{1} of {2}', start + 1, start + visible.length, maps.length) : '');
      ui.prev.visible = ui.next.visible = maps.length > csgoPortPageSize;
      csgoPortEnable(ui.prev, !state.converting && ui.page > 0);
      csgoPortEnable(ui.next, !state.converting && start + visible.length < maps.length);
    }
    function csgoPortRender() {
      var raw = host.GetAttributeString('csgoport', '');
      if (!raw) return;
      try { csgoPortState = JSON.parse(raw); } catch (e) { return; }
      var state = csgoPortState;
      if (!state.open) {
        if (csgoPort && csgoPort.backdrop.IsValid()) csgoPort.backdrop.visible = false;
        return;
      }
      var ui = csgoPortEnsureDom();
      if (!ui) return;
      if (ui.session !== state.session) {
        ui.session = state.session;
        ui.query = '';
        ui.search.text = '';
        ui.placeholder.visible = true;
        ui.page = 0;
        ui.scope = 'all';
        ui.imageUrl = '';
      }
      ui.backdrop.visible = true;
      ui.search.enabled = !state.converting;
      ui.heading.text = state.legacy ? T('Choose a map for conversion') : T('Choose a playback map');
      ui.description.text = T('Recorded map') + '  ·  ' + (state.sourceMap || T('Unknown'));
      csgoPortRenderMaps(ui, state);

      var selected = state.selectedIndex >= 0 ? state.maps[state.selectedIndex] : null;
      ui.target.text = selected ? selected.title : T('Map preview');
      ui.image.visible = !!state.previewUrl;
      if (state.previewUrl && ui.imageUrl !== state.previewUrl) {
        ui.imageUrl = state.previewUrl;
        ui.image.SetImage(state.previewUrl);
      }
      ui.previewMessage.visible = !state.previewUrl;
      ui.previewMessage.text = state.probing ? T('Reading recorded player positions…') :
        (state.loadingMap ? T('Checking floor geometry…') : T('Preview unavailable'));
      ui.fit.text = state.fitPercent >= 0 ? T('{0}% of player positions on the floor', state.fitPercent) :
        (state.loadingMap ? T('Measuring floor match…') : T('Floor match unavailable'));
      ui.fit.style.color = csgoPortFitColor(state.fitPercent);
      ui.legend.visible = state.fitPercent >= 0;
      var round = function (n) { return Math.round((n || 0) * 10) / 10; };
      ui.offset.text = selected && !state.loadingMap && state.previewUrl ?
        T('Offset') + ' ' + round(state.ox) + ', ' + round(state.oy) + ', ' + round(state.oz) + '   ·   ' + T('Yaw') + ' ' + round(state.oyaw) + '°' : '';
      csgoPortEnable(ui.align, state.canAlign && !state.loadingMap && !state.converting);
      csgoPortEnable(ui.reset, ui.align.enabled);
      ui.original.visible = !state.legacy && !!state.sourceMap && !(selected && selected.original);
      csgoPortEnable(ui.original, !state.converting);
      csgoPortEnable(ui.launch, state.canLaunch && !state.converting);
      ui.launch.__lbl.text = state.legacy ? T('Convert and play') : T('Play selected map');
      ui.status.text = state.error || (state.converting ?
        (state.legacy ? T('Converting demo…') : T('Preparing playback map…')) :
        state.probeError || state.mapError || (state.legacy ?
          T('Ranked by floor match using grounded player positions.') : T('The playback map is saved with this demo.')));
      ui.status.style.color = state.error ? '#ffa5a0ff' : '#b9c6d3ff';
    }
)FMJS"
