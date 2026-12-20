#pragma once

R"EDJS(
    // Searches a fixed set of editor actions and uses the workspace's captured-input queue.
    var commandSearch = mk('Panel', root);
    commandSearch.visible = false;
    commandSearch.style.width = '100%'; commandSearch.style.height = '100%';
    commandSearch.style.zIndex = '201'; commandSearch.style.backgroundColor = '#00000080';
    commandSearch.SetPanelEvent('onactivate', closeCommandSearch);
    var commandCard = mk('Panel', commandSearch);
    commandCard.style.width = '460px'; commandCard.style.horizontalAlign = 'center';
    commandCard.style.marginTop = '92px'; commandCard.style.flowChildren = 'down';
    commandCard.style.backgroundColor = '#10141afa'; commandCard.style.border = '1px solid #ffffff3d';
    commandCard.style.borderRadius = '6px'; commandCard.style.padding = '14px';
    commandCard.SetPanelEvent('onactivate', function () {});
    var commandHeader = mk('Panel', commandCard);
    commandHeader.style.width = '100%'; commandHeader.style.flowChildren = 'right';
    var commandTitle = lbl(commandHeader, T('Find an editor command'), S.value, 17);
    commandTitle.style.width = 'fill-parent-flow(1.0)';
    btn(commandHeader, T('Close'), closeCommandSearch, S.label);
    var commandQueryLabel = lbl(commandCard, '', S.value, 15);
    commandQueryLabel.style.width = '100%'; commandQueryLabel.style.padding = '8px';
    commandQueryLabel.style.marginTop = '8px'; commandQueryLabel.style.marginBottom = '8px';
    commandQueryLabel.style.backgroundColor = '#ffffff10';
    commandQueryLabel.style.border = '1px solid ' + S.accent;
    commandQueryLabel.style.whiteSpace = 'nowrap'; commandQueryLabel.style.textOverflow = 'ellipsis';
    var commandRows = mk('Panel', commandCard);
    commandRows.style.width = '100%'; commandRows.style.flowChildren = 'down';
    var commandActions = [
      [T('Add camera key'), 'camera path marker keyframe', 'camtl addkey'],
      [T('Open Timeline'), 'graph keys', 'dock timeline'],
      [T('Open Render'), 'export capture record', 'editor render'],
      [T('Set render In'), 'range start', 'render in'],
      [T('Set render Out'), 'range end', 'render out'],
      [T('Customize player'), 'skin cosmetics character', 'editor customize'],
      [T('Blend to POV'), 'fly first person handoff', 'editor blendpov'],
      [T('Play camera path'), 'preview dolly', 'camtl play']
    ];
    var commandQuery = '', commandMatches = [];
    function closeCommandSearch() {
      commandSearch.visible = false;
      renderPublishTextCapture();
    }
    function runEditorAction(action) {
      if (!action) return;
      closeCommandSearch();
      var verb = action[2];
      if (verb === 'render in' || verb === 'render out') verb += ' ' + ((st && st.tick) | 0);
      cmd('mirv_filmmaker ' + verb);
    }
    function refreshCommandSearch() {
      commandRows.RemoveAndDeleteChildren();
      var words = commandQuery.toLowerCase().trim().split(/\s+/);
      commandQueryLabel.text = (commandQuery || T('Search commands')) + '  |';
      commandMatches = commandActions.filter(function (a) {
        var haystack = (a[0] + ' ' + a[1]).toLowerCase();
        return words.every(function (word) { return haystack.indexOf(word) >= 0; });
      });
      commandMatches.forEach(function (a) {
        var row = btn(commandRows, a[0], function () { runEditorAction(a); }, S.label);
        row.style.width = '100%'; row.style.marginBottom = '3px';
      });
      if (!commandMatches.length) lbl(commandRows, T('No matching commands'), S.hint, 13);
    }
    function openCommandSearch() {
      if (commandSearch.visible) return;
      if (renderFocusField) renderFieldBlur(true);
      commandQuery = '';
      commandSearch.visible = true;
      refreshCommandSearch();
      renderPublishTextCapture();
    }
    function commandSearchChar(code) {
      if (code === 27) { closeCommandSearch(); return; }
      if (code === 13) { runEditorAction(commandMatches[0]); return; }
      if (code === 8) commandQuery = commandQuery.slice(0, -1);
      else if (code >= 32 && code !== 127 && commandQuery.length < 60)
        commandQuery += String.fromCharCode(code);
      else return;
      refreshCommandSearch();
    }
)EDJS"
