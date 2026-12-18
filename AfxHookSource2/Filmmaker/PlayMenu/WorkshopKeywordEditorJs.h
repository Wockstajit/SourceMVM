#pragma once

// Fragment 3 of the Play-page script: the editor for the "hide training maps" keyword list.
//
// A CENTRED POPUP, not an inline sidebar section. The first version stacked a label and a
// TextEntry per category directly into the play page's left sidebar, which is a narrow fixed
// column -- it stretched the sidebar and pushed the controls that matter out of view. A list of
// words needs a wide field; the sidebar cannot give it one, so the editor overlays the menu
// instead and the sidebar keeps a single "Keywords" button.
//
// One list, one field. See WorkshopOrganizerStore.h for why categories were dropped.
//
// Enter on a TextEntry is 'oninputsubmit', NOT 'onactivate' (which is button activation and
// never fires here); Esc is 'oncancel'.

namespace Filmmaker {

inline const char* kWorkshopKeywordEditorJs = R"FMJS(
(function () {
)FMJS"
#include "../Panorama/LocalizationJs.h"
R"FMJS(
  try {
    var M = $.MvmPlay;
    if (!M) return;

    var overlay = null;
    var popup = null;
    var entry = null;

    function joined() {
      var w = (M.wsData() || {}).words || [];
      return w.join(', ');
    }

    function commit() {
      var text = '';
      try { text = '' + entry.text; } catch (e) {}
      // The command queue is newline separated, so a pasted newline would split the line in
      // half and the tail would be parsed as its own (unknown) command.
      text = text.replace(/[\r\n]/g, ' ');
      var live = M.wsData();
      if (live) {
        live.words = [];
        var parts = text.split(',');
        for (var p = 0; p < parts.length; ++p) {
          var w = parts[p].replace(/^\s+|\s+$/g, '').toLowerCase();
          if (w) live.words.push(w);
        }
      }
      M.cmd('ws words ' + text);
      if (M.wsApply) M.wsApply();
    }

    function ensurePopup() {
      if (M.overlayAlive(overlay)) return true;
      overlay = null; popup = null; entry = null;

      // Shared overlay plumbing: a click-eating backdrop and top-root parenting, so editing the
      // list cannot also click the map tile behind it. See the note in PlayMenuStripJs.
      overlay = M.makeOverlay('MvmWsKeywordPopup', '560px');
      popup = overlay.panel;

      var title = M.styleText(mvmLabel(popup, '', { text: T('TRAINING KEYWORDS') }), 18, M.TK.title, 'bold');
      title.style.width = '100%';
      title.style.whiteSpace = 'normal';

      // Wraps onto as many lines as a translation needs; never clipped.
      var hint = M.styleText(mvmLabel(popup, '', {
        text: T('A workshop map is treated as a training map when its NAME or TITLE contains one of these words. Comma separated. Press Enter to save.')
      }), 12, M.TK.hint, 'normal');
      hint.style.width = '100%';
      hint.style.whiteSpace = 'normal';
      hint.style.marginTop = '3px';
      hint.style.marginBottom = '12px';

      M.rule(popup, 'MvmWsWordsRuleTop').style.marginBottom = '12px';

      // A Studio field: #0f1114 with a hairline that brightens under the mouse. Single line on
      // purpose: Enter has to stay 'oninputsubmit' (save), which a multi-line entry would eat.
      entry = $.CreatePanel('TextEntry', popup, 'MvmWsWords', {});
      entry.maxchars = 400;
      entry.style.width = '100%';
      entry.style.height = '30px';
      entry.style.padding = '6px 8px 4px 8px';
      entry.style.fontFamily = 'Stratum2';
      entry.style.fontSize = '13px';
      entry.style.color = M.TK.label;
      entry.style.backgroundColor = M.TK.field;
      entry.style.border = '1px solid ' + M.TK.line;
      entry.style.borderRadius = '4px';
      entry.SetPanelEvent('onmouseover', function () { entry.style.border = '1px solid ' + M.TK.fieldHot; });
      entry.SetPanelEvent('onmouseout', function () { entry.style.border = '1px solid ' + M.TK.line; });
      entry.text = joined();
      entry.SetPanelEvent('oninputsubmit', commit);
      entry.SetPanelEvent('oncancel', function () { M.showOverlay(overlay, false); });

      M.rule(popup, 'MvmWsWordsRuleBottom').style.marginTop = '14px';

      // Wraps to a second line before any caption could be cut.
      var row = $.CreatePanel('Panel', popup, '', {});
      row.style.flowChildren = 'right-wrap';
      row.style.width = '100%';
      row.style.marginTop = '12px';

      var saveBtn = M.button(row, 'MvmWsWordsSave', T('Save'), 'primary', commit);
      saveBtn.style.marginRight = '8px';

      var resetBtn = M.button(row, 'MvmWsWordsReset', T('Reset to defaults'), 'plain', function () { M.cmd('ws reset'); });
      resetBtn.style.marginRight = '8px';

      M.button(row, 'MvmWsWordsClose', T('Close'), 'plain', function () { M.showOverlay(overlay, false); });

      return true;
    }

    M.wsToggleEditor = function () {
      if (!ensurePopup()) return false;
      var show = !M.overlayVisible(overlay);
      if (show) { try { entry.text = joined(); } catch (e) {} }
      return M.showOverlay(overlay, show);
    };

    // Called after every C++ payload push. Only writes when the text actually changed, so a
    // push that lands while the user is mid-edit does not move their caret.
    M.wsSyncEditor = function () {
      if (!entry) return;
      var want = joined();
      try { if (('' + entry.text) !== want) entry.text = want; } catch (e) {}
    };
  } catch (e) {
    try { $.Msg('[mvmplay] keyword editor inject failed: ' + e + '\n'); } catch (e2) {}
  }
})();
)FMJS";

} // namespace Filmmaker
