#pragma once

// CS:GO DEMO PRE-LAUNCH MAP PICKER & AUTO-ALIGNMENT MODAL.
//
// Compact native CS2-styled modal (560x380px ~= 10% of 1080p screen, strictly <= 30% of viewport)
// shown before launching any Source 1 HL2DEMO (CS:GO) demo.
//
// C++ -> JS : host attribute "csgoport" (DemoCsgoPort_BuildJson), then $.Filmmaker.renderCsgoPort().
// JS -> C++ : "csgoport pick <idx>", "csgoport align", "csgoport reset", "csgoport launch", "csgoport close".

R"FMJS(
    var csgoPortState = null;
    var csgoPortBackdrop = null;
    var csgoPortCard = null;
    var csgoPortHeaderTitle = null;
    var csgoPortNotice = null;
    var csgoPortMapList = null;
    var csgoPortPreviewImg = null;
    var csgoPortPreviewMsg = null;
    var csgoPortFitLabel = null;
    var csgoPortOffsetLabel = null;
    var csgoPortStatusLabel = null;
    var csgoPortAlignBtn = null;
    var csgoPortResetBtn = null;
    var csgoPortLaunchBtn = null;
    var csgoPortLaunchLbl = null;
    var csgoPortLastMapSig = '';
    var csgoPortLastPreviewUrl = '';

    function csgoPortCmd(sub) {
      api.addCommand('csgoport ' + sub);
    }

    function csgoPortMakeBtn(parent, text, accent, onClick) {
      var b = $.CreatePanel('Button', parent, '', {});
      b.style.height = '28px';
      b.style.padding = '0px 12px';
      b.style.borderRadius = '2px';
      b.style.backgroundColor = accent ? '#3d6b47ff' : '#2b323bff';
      b.style.border = accent ? '1px solid #65d99588' : '1px solid #ffffff22';
      b.style.verticalAlign = 'center';
      var l = mvmLabel(b, '', { text: text });
      l.style.fontSize = '12px';
      l.style.fontWeight = 'bold';
      l.style.letterSpacing = '0.6px';
      l.style.color = '#ffffffff';
      l.style.verticalAlign = 'center';
      l.style.horizontalAlign = 'center';
      l.hittest = false;
      b.__lbl = l;
      b.SetPanelEvent('onactivate', onClick);
      return b;
    }

    function csgoPortEnsureDom() {
      if (csgoPortBackdrop && csgoPortBackdrop.IsValid()) return true;
      var parent = (ctx && ctx.FindChildTraverse && ctx.FindChildTraverse('MainMenuInput')) || root3 || ctx;
      if (!parent) return false;

      var bd = $.CreatePanel('Panel', parent, 'MvmCsgoPortBackdrop', {});
      bd.style.width = '100%';
      bd.style.height = '100%';
      bd.style.backgroundColor = '#00000088';
      bd.style.zIndex = '900';
      bd.hittest = true;
      bd.visible = false;

      // Compact regular-sized modal: 560x380 (~10% of 1920x1080, well under 30% screen).
      var card = $.CreatePanel('Panel', bd, 'MvmCsgoPortModal', {});
      card.style.width = '560px';
      card.style.height = '384px';
      card.style.horizontalAlign = 'center';
      card.style.verticalAlign = 'center';
      card.style.backgroundColor = '#181d23f7';
      card.style.border = '1px solid #ffffff26';
      card.style.borderRadius = '3px';
      card.style.boxShadow = '#000000cc 0px 8px 28px 0px';
      card.style.flowChildren = 'down';
      card.hittest = true;

      // Header
      var hdr = $.CreatePanel('Panel', card, '', {});
      hdr.style.width = '100%';
      hdr.style.height = '36px';
      hdr.style.backgroundColor = '#12161bff';
      hdr.style.borderBottom = '1px solid #ffffff1a';
      hdr.style.padding = '0px 12px';
      hdr.style.flowChildren = 'right';

      var badge = mvmLabel(hdr, '', { text: 'CS:GO' });
      badge.style.fontSize = '11px';
      badge.style.fontWeight = 'bold';
      badge.style.color = '#12161bff';
      badge.style.backgroundColor = '#f0b323ff';
      badge.style.padding = '2px 6px';
      badge.style.borderRadius = '2px';
      badge.style.verticalAlign = 'center';
      badge.style.marginRight = '8px';

      csgoPortHeaderTitle = mvmLabel(hdr, '', { text: T('CS:GO DEMO') });
      csgoPortHeaderTitle.style.fontSize = '14px';
      csgoPortHeaderTitle.style.fontWeight = 'bold';
      csgoPortHeaderTitle.style.color = '#ffffffff';
      csgoPortHeaderTitle.style.verticalAlign = 'center';
      csgoPortHeaderTitle.style.width = 'fill-parent-flow(1.0)';

      var closeBtn = $.CreatePanel('Button', hdr, '', {});
      closeBtn.style.width = '24px';
      closeBtn.style.height = '24px';
      closeBtn.style.verticalAlign = 'center';
      var closeLbl = mvmLabel(closeBtn, '', { text: 'X' });
      closeLbl.style.fontSize = '12px';
      closeLbl.style.fontWeight = 'bold';
      closeLbl.style.color = '#aab3beff';
      closeLbl.style.horizontalAlign = 'center';
      closeLbl.style.verticalAlign = 'center';
      closeLbl.hittest = false;
      closeBtn.SetPanelEvent('onactivate', function () { csgoPortCmd('close'); });

      // Recommendation notice
      var noticeWrap = $.CreatePanel('Panel', card, '', {});
      noticeWrap.style.width = '100%';
      noticeWrap.style.padding = '8px 12px 6px 12px';
      noticeWrap.style.backgroundColor = '#1e242cff';
      noticeWrap.style.borderBottom = '1px solid #ffffff12';
      csgoPortNotice = mvmLabel(noticeWrap, '', { text: '' });
      csgoPortNotice.style.fontSize = '12px';
      csgoPortNotice.style.color = '#d5dce4ff';
      csgoPortNotice.style.whiteSpace = 'normal';
      csgoPortNotice.style.width = '100%';

      // Body: left map list + right alignment preview
      var body = $.CreatePanel('Panel', card, '', {});
      body.style.width = '100%';
      body.style.height = 'fill-parent-flow(1.0)';
      body.style.padding = '10px 12px';
      body.style.flowChildren = 'right';

      // Left column: Target Map Picker
      var leftCol = $.CreatePanel('Panel', body, '', {});
      leftCol.style.width = '262px';
      leftCol.style.height = '100%';
      leftCol.style.flowChildren = 'down';
      leftCol.style.marginRight = '10px';

      var mapHdr = mvmLabel(leftCol, '', { text: T('TARGET MAP') });
      mapHdr.style.fontSize = '11px';
      mapHdr.style.fontWeight = 'bold';
      mapHdr.style.letterSpacing = '0.8px';
      mapHdr.style.color = '#8e99a6ff';
      mapHdr.style.marginBottom = '5px';

      csgoPortMapList = $.CreatePanel('Panel', leftCol, 'MvmCsgoPortMapList', {});
      csgoPortMapList.style.width = '100%';
      csgoPortMapList.style.height = 'fill-parent-flow(1.0)';
      csgoPortMapList.style.flowChildren = 'down';
      csgoPortMapList.style.overflow = 'squish scroll';
      csgoPortMapList.style.backgroundColor = '#12161bff';
      csgoPortMapList.style.border = '1px solid #ffffff14';
      csgoPortMapList.style.borderRadius = '2px';
      csgoPortMapList.style.padding = '4px';

      // Right column: Auto Map Alignment preview + controls
      var rightCol = $.CreatePanel('Panel', body, '', {});
      rightCol.style.width = 'fill-parent-flow(1.0)';
      rightCol.style.height = '100%';
      rightCol.style.flowChildren = 'down';

      var alignHdrRow = $.CreatePanel('Panel', rightCol, '', {});
      alignHdrRow.style.width = '100%';
      alignHdrRow.style.flowChildren = 'right';
      alignHdrRow.style.marginBottom = '5px';

      var alignHdr = mvmLabel(alignHdrRow, '', { text: T('MAP ALIGNMENT') });
      alignHdr.style.fontSize = '11px';
      alignHdr.style.fontWeight = 'bold';
      alignHdr.style.letterSpacing = '0.8px';
      alignHdr.style.color = '#8e99a6ff';
      alignHdr.style.width = 'fill-parent-flow(1.0)';

      csgoPortFitLabel = mvmLabel(alignHdrRow, '', { text: '' });
      csgoPortFitLabel.style.fontSize = '11px';
      csgoPortFitLabel.style.fontWeight = 'bold';
      csgoPortFitLabel.style.color = '#65d995ff';

      var previewBox = $.CreatePanel('Panel', rightCol, '', {});
      previewBox.style.width = '100%';
      previewBox.style.height = '154px';
      previewBox.style.backgroundColor = '#101419ff';
      previewBox.style.border = '1px solid #ffffff16';
      previewBox.style.borderRadius = '2px';
      previewBox.style.marginBottom = '6px';

      csgoPortPreviewImg = $.CreatePanel('Image', previewBox, '', { scaling: 'stretch-to-fit-preserve-aspect' });
      csgoPortPreviewImg.style.width = '100%';
      csgoPortPreviewImg.style.height = '100%';
      csgoPortPreviewImg.visible = false;

      csgoPortPreviewMsg = mvmLabel(previewBox, '', { text: T('Loading alignment preview…') });
      csgoPortPreviewMsg.style.fontSize = '11px';
      csgoPortPreviewMsg.style.color = '#8e99a6ff';
      csgoPortPreviewMsg.style.horizontalAlign = 'center';
      csgoPortPreviewMsg.style.verticalAlign = 'center';

      csgoPortOffsetLabel = mvmLabel(rightCol, '', { text: '' });
      csgoPortOffsetLabel.style.fontSize = '11px';
      csgoPortOffsetLabel.style.color = '#aab3beff';
      csgoPortOffsetLabel.style.marginBottom = '6px';

      var alignBtns = $.CreatePanel('Panel', rightCol, '', {});
      alignBtns.style.width = '100%';
      alignBtns.style.flowChildren = 'right';

      csgoPortAlignBtn = csgoPortMakeBtn(alignBtns, T('AUTO ALIGN'), false, function () { csgoPortCmd('align'); });
      csgoPortAlignBtn.style.marginRight = '6px';
      csgoPortResetBtn = csgoPortMakeBtn(alignBtns, T('RESET'), false, function () { csgoPortCmd('reset'); });

      // Footer: status + Cancel + Port & Play
      var ftr = $.CreatePanel('Panel', card, '', {});
      ftr.style.width = '100%';
      ftr.style.height = '44px';
      ftr.style.backgroundColor = '#12161bff';
      ftr.style.borderTop = '1px solid #ffffff1a';
      ftr.style.padding = '0px 12px';
      ftr.style.flowChildren = 'right';

      csgoPortStatusLabel = mvmLabel(ftr, '', { text: T('Ready') });
      csgoPortStatusLabel.style.fontSize = '11px';
      csgoPortStatusLabel.style.color = '#aab3beff';
      csgoPortStatusLabel.style.verticalAlign = 'center';
      csgoPortStatusLabel.style.width = 'fill-parent-flow(1.0)';
      csgoPortStatusLabel.style.textOverflow = 'ellipsis';

      var cancelBtn = csgoPortMakeBtn(ftr, T('CANCEL'), false, function () { csgoPortCmd('close'); });
      cancelBtn.style.marginRight = '6px';
      csgoPortLaunchBtn = csgoPortMakeBtn(ftr, T('PORT & PLAY'), true, function () { csgoPortCmd('launch'); });
      csgoPortLaunchLbl = csgoPortLaunchBtn.__lbl;

      csgoPortBackdrop = bd;
      csgoPortCard = card;
      return true;
    }

    function csgoPortRenderMaps(st) {
      if (!csgoPortMapList || !csgoPortMapList.IsValid()) return;
      var maps = st.maps || [];
      var sig = st.selectedIndex + '|' + maps.length + '|' + (maps[0] ? maps[0].map : '');
      if (sig === csgoPortLastMapSig) return;
      csgoPortLastMapSig = sig;

      csgoPortMapList.RemoveAndDeleteChildren();
      if (!st.mapsScanned) {
        var ld = mvmLabel(csgoPortMapList, '', { text: T('Scanning installed maps…') });
        ld.style.fontSize = '11px'; ld.style.color = '#8e99a6ff'; ld.style.margin = '6px';
        return;
      }
      if (!maps.length) {
        var em = mvmLabel(csgoPortMapList, '', { text: T('No CS2 maps found.') });
        em.style.fontSize = '11px'; em.style.color = '#e45b5bff'; em.style.margin = '6px';
        return;
      }
      for (var i = 0; i < maps.length; i++) {
        (function (m) {
          var selRow = (m.index === st.selectedIndex);
          var row = $.CreatePanel('Button', csgoPortMapList, '', {});
          row.style.width = '100%';
          row.style.height = '28px';
          row.style.padding = '0px 6px';
          row.style.marginBottom = '2px';
          row.style.borderRadius = '2px';
          row.style.flowChildren = 'right';
          row.style.backgroundColor = selRow ? '#2c3d4eff' : '#181d23ff';
          row.style.border = selRow ? '1px solid #69a6e888' : '1px solid #ffffff08';

          var nameLbl = mvmLabel(row, '', { text: m.title || m.map });
          nameLbl.style.fontSize = '12px';
          nameLbl.style.color = selRow ? '#ffffffff' : '#cfd6deff';
          nameLbl.style.verticalAlign = 'center';
          nameLbl.style.width = 'fill-parent-flow(1.0)';
          nameLbl.style.textOverflow = 'ellipsis';
          nameLbl.hittest = false;

          var tagText = m.recommended && m.workshop ? T('PORT') : (m.workshop ? 'WS' : 'CS2');
          var tag = mvmLabel(row, '', { text: tagText });
          tag.style.fontSize = '10px';
          tag.style.fontWeight = 'bold';
          tag.style.padding = '1px 4px';
          tag.style.borderRadius = '2px';
          tag.style.verticalAlign = 'center';
          tag.style.color = m.recommended && m.workshop ? '#12161bff' : '#cfd6deff';
          tag.style.backgroundColor = m.recommended && m.workshop ? '#65d995ff' : (m.workshop ? '#3b4a5eff' : '#2a3038ff');
          tag.hittest = false;

          row.SetPanelEvent('onactivate', function () { csgoPortCmd('pick ' + m.index); });
        })(maps[i]);
      }
    }

    function csgoPortRender() {
      var raw = host.GetAttributeString('csgoport', '');
      if (!raw) return;
      try { csgoPortState = JSON.parse(raw); } catch (e) { return; }
      if (!csgoPortState || !csgoPortState.open) {
        if (csgoPortBackdrop && csgoPortBackdrop.IsValid()) csgoPortBackdrop.visible = false;
        return;
      }
      if (!csgoPortEnsureDom()) return;
      var st = csgoPortState;
      csgoPortBackdrop.visible = true;

      var csgoMap = st.csgoMap || T('this map');
      csgoPortHeaderTitle.text = st.csgoMap ? T('CS:GO DEMO') + '  ·  ' + st.csgoMap : T('CS:GO DEMO');
      if (st.hasMatchingPort) {
        csgoPortNotice.text = T('This is a CS:GO demo. A Workshop port of {0} was found and picked. You can also pick a CS2 map below and use Auto Align.', csgoMap);
      } else {
        csgoPortNotice.text = T('This is a CS:GO demo. A Workshop port of {0} gives the best match. Or pick a CS2 map below and use Auto Align.', csgoMap);
      }

      csgoPortRenderMaps(st);

      if (st.previewUrl && st.previewUrl !== csgoPortLastPreviewUrl) {
        csgoPortLastPreviewUrl = st.previewUrl;
        csgoPortPreviewImg.SetImage(st.previewUrl);
        csgoPortPreviewImg.visible = true;
        csgoPortPreviewMsg.visible = false;
      } else if (!st.previewUrl) {
        csgoPortPreviewImg.visible = false;
        csgoPortPreviewMsg.visible = true;
        csgoPortPreviewMsg.text = st.loadingMap ? T('Loading the map floor…') : (st.probing ? T('Reading the CS:GO demo paths…') : T('No preview'));
      }

      if (st.fitPercent >= 0) {
        csgoPortFitLabel.text = T('{0}% ON FLOOR', st.fitPercent);
        csgoPortFitLabel.style.color = st.fitPercent >= 75 ? '#65d995ff' : (st.fitPercent >= 40 ? '#f0b323ff' : '#e45b5bff');
      } else {
        csgoPortFitLabel.text = st.aligning ? T('ALIGNING…') : '';
      }

      var r1 = function (n) { return Math.round((n || 0) * 10) / 10; };
      csgoPortOffsetLabel.text = T('Offset {0}, {1}, {2}  ·  Yaw {3}°', r1(st.ox), r1(st.oy), r1(st.oz), r1(st.oyaw));

      var busy = !!(st.converting || st.aligning);
      csgoPortAlignBtn.enabled = !busy && !st.probing && !st.loadingMap;
      csgoPortAlignBtn.style.opacity = csgoPortAlignBtn.enabled ? '1' : '0.45';
      csgoPortResetBtn.enabled = !busy;
      csgoPortLaunchBtn.enabled = !st.converting && st.selectedIndex >= 0;
      csgoPortLaunchBtn.style.opacity = csgoPortLaunchBtn.enabled ? '1' : '0.45';
      csgoPortLaunchLbl.text = st.converting ? T('CONVERTING…') : T('PORT & PLAY');

      csgoPortStatusLabel.text = st.error ? T('Error: {0}', st.error) : (st.status || T('Ready'));
      csgoPortStatusLabel.style.color = st.error ? '#e45b5bff' : '#aab3beff';
    }
)FMJS"
