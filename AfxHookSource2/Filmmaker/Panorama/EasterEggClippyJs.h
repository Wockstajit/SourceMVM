#pragma once

// PAPERCLIP fragment of the easter-egg overlay (concatenated into kEasterEggOverlayJs, shares its
// scope). Leave the game untouched for a few minutes -- anywhere -- and a page slides in from the
// right with a copper paperclip holding on to its top edge, saying one of a rotating set of lines
// (C++ picks the line and sends its text + answers in st.clippy). He is SOURCE:MVM's own design:
// a stubby copper wire with heavy eyelids, clipped onto the page he talks from.
//
// He is drawn from panels, because there is no image asset to ship. Every bend of the wire is a
// U: a panel with a border on three sides and two round corners. Four of them inside each other
// (outline, copper, light, glint) make it a round wire. Nothing with a long edge is ever rotated,
// because Panorama does not anti-alias the edges of a rotated box: he hops, squashes and leans on
// the page instead.
//
// The page is as tall as its text. Its answers and the close box are the only hittest panels on
// the whole overlay; they issue `mirv_filmmaker egg clippy <answer>` and C++ hides him and does
// the honours. Escape does the same without an answer.

R"EGJS(
    var clippy = null, clippyShown = false, clippySeen = -1;
    var CLIP = { ink: '#23272e', soft: '#6a7078', paper: '#f5f2ea', copper: '#a4552a', line: '#d9c8b8' };

    function clippyBuild() {
      var PAGE_W = 372, PAGE_Y = 88; // the page's top edge, under his head
      function box(parent, x, y, w, h, bg) {
        var p = $.CreatePanel('Panel', parent, '');
        p.hittest = false;
        p.style.horizontalAlign = 'left'; p.style.verticalAlign = 'top';
        p.style.marginLeft = x + 'px'; p.style.marginTop = y + 'px';
        if (w) p.style.width = w + 'px';
        if (h) p.style.height = h + 'px';
        if (bg) p.style.backgroundColor = bg;
        return p;
      }
      var c = $.CreatePanel('Panel', root, 'MvmEggClippy');
      c.hittest = false;
      c.style.zIndex = '30';
      c.style.width = PAGE_W + 'px'; c.style.height = 'fit-children';
      c.style.horizontalAlign = 'right'; c.style.verticalAlign = 'bottom';
      c.style.marginRight = '40px'; c.style.marginBottom = '200px';
      c.style.overflow = 'noclip noclip';
      c.visible = false;

      // --- the wire ---
      // x, y: the bend's outer corner; w: its outer width; h: how far the legs reach.
      // up: the bend is at the top. WIRE is the wire's thickness.
      var WIRE = 13;
      var LAYERS = [ // [inset from the wire's outer edge, thickness, colour]
        [0, WIRE, '#43200f'], [1.5, WIRE - 3, '#b4622f'], [3, 5.5, '#dd8f55'], [4.2, 2.2, '#ffd9b0']];
      function bend(parent, x, y, w, h, up) {
        for (var i = 0; i < LAYERS.length; i++) {
          var a = LAYERS[i], b = a[1] + 'px solid ' + a[2], r = (w / 2 - a[0]) + 'px';
          var p = box(parent, x + a[0], y + (up ? a[0] : 0), w - 2 * a[0], h - a[0], null);
          p.style.borderLeft = b; p.style.borderRight = b;
          if (up) { p.style.borderTop = b; p.style.borderRadius = r + ' ' + r + ' 0px 0px'; }
          else { p.style.borderBottom = b; p.style.borderRadius = '0px 0px ' + r + ' ' + r; }
        }
      }
      var CX = 236, CW = 104, CH = 170; // where he sits on the page, and his size
      function layer3(origin) {
        var g = box(c, CX, 0, CW, CH, null);
        g.style.overflow = 'noclip noclip';
        g.style.transformOrigin = origin;
        return g;
      }
      // Behind the page: the big loop and the small one inside it. In front: the tongue that holds
      // the page, which carries on the big loop's right leg and the small loop's left one.
      var back = layer3('50% ' + PAGE_Y + 'px');
      // The legs reach far down behind the page, so they never end in the air while he drops in.
      bend(back, 2, 6, 100, PAGE_Y + 125, true);
      bend(back, 24, 30, 54, PAGE_Y + 101, true);

      // --- the page ---
      var page = $.CreatePanel('Panel', c, '');
      page.hittest = true;
      page.style.width = '100%'; page.style.height = 'fit-children';
      page.style.horizontalAlign = 'left'; page.style.verticalAlign = 'top';
      page.style.marginTop = PAGE_Y + 'px';
      page.style.flowChildren = 'down';
      page.style.backgroundColor = CLIP.paper;
      page.style.borderRadius = '5px';
      page.style.padding = '18px 20px 20px 22px';
      page.style.boxShadow = '#000000a0 0px 10px 26px 0px';
      function text(parent, size, weight, mt, color) {
        var l = lbl(parent, '', color, size);
        l.style.fontWeight = weight;
        l.style.marginTop = mt + 'px';
        l.style.whiteSpace = 'normal'; // the main menu's own style keeps a label on one line
        return l;
      }
      // The title keeps to the left of the wire, and the text starts below it.
      var head = $.CreatePanel('Panel', page, '');
      head.hittest = false;
      head.style.width = '100%'; head.style.minHeight = '62px';
      var tTitle = text(head, 20, 'bold', 0, CLIP.ink); tTitle.style.width = '206px';
      var tBody = text(page, 16, 'normal', 8, CLIP.ink); tBody.style.width = '100%';
      var tAside = text(page, 13, 'normal', 5, CLIP.soft); tAside.style.width = '100%';

      // The answer rows are rebuilt for each line (clippyFill).
      var answers = $.CreatePanel('Panel', page, '');
      answers.hittest = false; answers.hittestchildren = true;
      answers.style.width = '100%'; answers.style.flowChildren = 'down'; answers.style.marginTop = '8px';
      function answer(label, word) {
        var b = $.CreatePanel('Panel', answers, '');
        b.hittest = true;
        b.style.width = '100%'; b.style.marginTop = '6px';
        b.style.border = '1px solid ' + CLIP.line;
        b.style.borderRadius = '5px';
        b.style.padding = '7px 12px';
        var l = lbl(b, label, CLIP.copper, 15);
        l.style.fontWeight = 'bold'; l.style.whiteSpace = 'normal'; l.style.width = '100%';
        b.SetPanelEvent('onmouseover', function () {
          if (clippy) clippy.hover = true;
          b.style.backgroundColor = CLIP.copper; b.style.border = '1px solid ' + CLIP.copper; l.style.color = '#ffffff';
        });
        b.SetPanelEvent('onmouseout', function () {
          if (clippy) clippy.hover = false;
          b.style.backgroundColor = '#00000000'; b.style.border = '1px solid ' + CLIP.line; l.style.color = CLIP.copper;
        });
        b.SetPanelEvent('onactivate', function () { cmd('mirv_filmmaker egg clippy ' + word); });
      }

      // The close box, on the page's top right corner.
      var close = box(c, PAGE_W - 30, PAGE_Y + 6, 24, 24, null);
      close.hittest = true;
      close.style.borderRadius = '4px';
      var bars = [];
      for (var i = 0; i < 2; i++) {
        var bar = box(close, 0, 0, 12, 2, CLIP.soft);
        bar.style.horizontalAlign = 'center'; bar.style.verticalAlign = 'center';
        bar.style.borderRadius = '1px';
        bar.style.transform = 'rotateZ(' + (i ? -45 : 45) + 'deg)';
        bars.push(bar);
      }
      close.SetPanelEvent('onmouseover', function () { close.style.backgroundColor = '#00000014'; });
      close.SetPanelEvent('onmouseout', function () { close.style.backgroundColor = '#00000000'; });
      close.SetPanelEvent('onactivate', function () { cmd('mirv_filmmaker egg clippy hide'); });

      // --- in front of the page ---
      // The shadow the tongue casts on the paper, then the tongue.
      var shade = box(c, CX + 27, PAGE_Y, 74, 66, null);
      shade.style.borderLeft = '10px solid #00000026'; shade.style.borderRight = '10px solid #00000026';
      shade.style.borderBottom = '10px solid #00000026';
      shade.style.borderRadius = '0px 0px 37px 37px';
      var front = layer3('50% ' + PAGE_Y + 'px');
      bend(front, 24, 56, 78, 104, false);

      // --- his face ---
      function eye(x) {
        var e = box(front, x, 40, 36, 38, '#fffdf7');
        e.style.border = '2px solid #2a1409';
        e.style.borderRadius = '19px';
        e.style.overflow = 'clip';
        var p = box(e, 9, 10, 15, 16, '#1a1310');
        p.style.borderRadius = '8px';
        var g = box(p, 3, 3, 5, 5, '#ffffff');
        g.style.borderRadius = '3px';
        // The lid: always a little down. It drops for a blink.
        var lid = box(e, -4, -40, 44, 42, '#c9753f');
        lid.style.borderBottom = '2px solid #43200f';
        return { eye: e, pupil: p, lid: lid };
      }
      var eyes = [eye(12), eye(54)];
      function brow(x) {
        var b = box(front, x, 26, 28, 7, '#5a2b14');
        b.style.border = '1px solid #ffd9b0';
        b.style.borderRadius = '4px';
        return b;
      }
      var brows = [brow(15), brow(59)];
      return { c: c, back: back, front: front, shade: shade, page: page, eyes: eyes, brows: brows, start: 0, gone: 0,
               hover: false, joy: 0, title: tTitle, body: tBody, aside: tAside, answers: answers, answer: answer };
    }

    // Puts the line C++ picked on the page. answers: ["label|word", ...]
    function clippyFill(k, line) {
      k.title.text = eggText(line.title);
      k.body.text = eggText(line.body);
      k.aside.text = eggText(line.aside);
      k.answers.RemoveAndDeleteChildren();
      k.hover = false;
      var list = line.answers || [];
      for (var i = 0; i < list.length; i++) {
        var bar = ('' + list[i]).indexOf('|');
        if (bar < 0) continue;
        k.answer(eggText(list[i].substring(0, bar)), list[i].substring(bar + 1));
      }
    }
)EGJS"
R"EGJS(
    // His lines (kClippyLines in EasterEggs.cpp), by their exact English: title, body, aside, answers.
    (function () {
      var X = EGG_TEXT;
      X["It looks like you're making a frag movie!"] = T("It looks like you're making a frag movie!");
      X['Would you like help with that?'] = T('Would you like help with that?');
      X["(you've been real quiet. you good?)"] = T("(you've been real quiet. you good?)");
      X['Yes'] = T('Yes');
      X['Absolutely'] = T('Absolutely');
      X['Drop the bass'] = T('Drop the bass');
      X["It looks like you're staring at the screen."] = T("It looks like you're staring at the screen.");
      X['Would you like to stare at it harder?'] = T('Would you like to stare at it harder?');
      X["(i can wait. i'm a paperclip.)"] = T("(i can wait. i'm a paperclip.)");
      X['Blink'] = T('Blink');
      X['Harder'] = T('Harder');
      X['Hi! I noticed you stopped moving.'] = T('Hi! I noticed you stopped moving.');
      X['Are you rendering, or just thinking?'] = T('Are you rendering, or just thinking?');
      X["(either is fine. i don't judge. much.)"] = T("(either is fine. i don't judge. much.)");
      X['Thinking'] = T('Thinking');
      X['Rendering'] = T('Rendering');
      X['Fun fact:'] = T('Fun fact:');
      X["Paperclips can't hold a crosshair either."] = T("Paperclips can't hold a crosshair either.");
      X['(we have that in common.)'] = T('(we have that in common.)');
      X['Neat'] = T('Neat');
      X['Prove it'] = T('Prove it');
      X['It looks like you need a break.'] = T('It looks like you need a break.');
      X['Would you like to click some circles?'] = T('Would you like to click some circles?');
      X["(three hundred, if you're good.)"] = T("(three hundred, if you're good.)");
      X['Click circles'] = T('Click circles');
      X['No thanks'] = T('No thanks');
      X['Did you know?'] = T('Did you know?');
      X['Most clips are 80% walking.'] = T('Most clips are 80% walking.');
      X['(the other 20% is walking back.)'] = T('(the other 20% is walking back.)');
      X['Skip the walk'] = T('Skip the walk');
      X['Make it cinematic'] = T('Make it cinematic');
      X['It looks like gravity is bothering you.'] = T('It looks like gravity is bothering you.');
      X['Would you like less of it?'] = T('Would you like less of it?');
      X['(nobody will notice.)'] = T('(nobody will notice.)');
      X['Less, please'] = T('Less, please');
      X['I like gravity'] = T('I like gravity');
      X['Weather report:'] = T('Weather report:');
      X['Clear skies. Mild breeze. Light poultry.'] = T('Clear skies. Mild breeze. Light poultry.');
      X["(i don't make the forecast.)"] = T("(i don't make the forecast.)");
      X['Bring it'] = T('Bring it');
      X['Stay inside'] = T('Stay inside');
      X["I've been here the whole time."] = T("I've been here the whole time.");
      X['Just so you know.'] = T('Just so you know.');
      X["(that's not creepy. i'm office supplies.)"] = T("(that's not creepy. i'm office supplies.)");
      X['...ok'] = T('...ok');
      X["It looks like you're idle."] = T("It looks like you're idle.");
      X['Would you like something inspiring?'] = T('Would you like something inspiring?');
      X['"every frag is a story." -- a paperclip'] = T('"every frag is a story." -- a paperclip');
      X['Thanks'] = T('Thanks');
      X['More'] = T('More');
      X['Psst.'] = T('Psst.');
      X["Some words work in the console that shouldn't."] = T("Some words work in the console that shouldn't.");
      X["(i didn't tell you that.)"] = T("(i didn't tell you that.)");
      X['Which ones?'] = T('Which ones?');
      X['Say a soft one'] = T('Say a soft one');
      X['Your movie needs more'] = T('Your movie needs more');
      X["...something. I can't put my finger on it."] = T("...something. I can't put my finger on it.");
      X["(i don't have fingers.)"] = T("(i don't have fingers.)");
      X['Explosions'] = T('Explosions');
      X['Disco'] = T('Disco');
      X['Symmetry'] = T('Symmetry');
    })();

    var CLIPPY_OUT = 0.28; // seconds to leave; C++ keeps drawing for 1.5 s after it hides him
    // Overshoots by a tenth, then settles.
    function clippyBack(q) { q = clamp01(q) - 1; return 1 + 2.7 * q * q * q + 1.7 * q * q; }
    function clippyFrame(t, sz) {
      var show = !!(st.clippy && st.clippy.show);
      if (show && !clippyShown) {
        if (!clippy) clippy = clippyBuild();
        clippy.start = t; clippy.gone = 0;
        if (st.clippy.id !== clippySeen) { clippySeen = st.clippy.id; clippyFill(clippy, st.clippy); }
        clippy.c.visible = true;
        clippy.c.hittestchildren = true;
      }
      if (!show && clippyShown && clippy) { clippy.gone = t; clippy.c.hittestchildren = false; }
      clippyShown = show;
      if (!clippy || !clippy.c.visible) return;
      var k = clippy, ct = t - k.start, out = k.gone ? clamp01((t - k.gone) / CLIPPY_OUT) : 0;
      if (out >= 1) { k.c.visible = false; return; }

      // The page slides in, then he drops onto its edge and it gives a little. No blur: a gaussian
      // that settles at zero width made the whole panel draw nothing in game.
      var x = (1 - expoOut(clamp01(ct / 0.8))) * 520;
      var land = 0.95, drop = clamp01((ct - 0.6) / (land - 0.6)), after = ct - land;
      var give = after > 0 ? Math.exp(-after * 9) * Math.sin(after * 26) : 0;
      k.c.style.transform = 'translate3d(' + x.toFixed(1) + 'px, ' + (give * 6 + out * out * 60).toFixed(1) + 'px, 0px)';
      k.c.style.opacity = (clamp01(ct / 0.3) * (1 - out)).toFixed(3);

      // Every few seconds: a hop while he waits for an answer, and a look of "well?".
      var beat = ct > 3 ? (ct - 3) % 5.2 : -1, hop = beat >= 0 && beat < 0.5 ? Math.sin(beat / 0.5 * Math.PI) : 0;
      var crouch = beat >= 0.5 && beat < 0.7 ? Math.sin((beat - 0.5) / 0.2 * Math.PI) : 0;
      var sy = 1 + Math.sin(ct * 2.1) * 0.008 + hop * 0.05 - crouch * 0.06 - give * 0.14;
      var y = -(1 - drop * drop) * 130 - hop * 7;
      var body = 'translate3d(0px, ' + y.toFixed(1) + 'px, 0px) scale3d(' + (2 - sy).toFixed(3) + ', ' + sy.toFixed(3) + ', 1)';
      k.back.style.transform = body; k.front.style.transform = body;
      var there = clamp01((ct - 0.5) / 0.15).toFixed(2);
      k.back.style.opacity = there; k.front.style.opacity = there;
      k.shade.style.opacity = (Math.pow(drop, 8) * (1 - hop * 0.5)).toFixed(2);

      // Eyes: he reads his own page to you, glances at the answers, then at you. Hovering an answer
      // lifts his brows and lids.
      k.joy += ((k.hover ? 1 : 0) - k.joy) * 0.2;
      var g = ct % 7, lx, ly;
      if (k.hover || (g > 1.2 && g < 3)) { lx = -5; ly = 6; }
      else if (g >= 4.6 && g < 5.6) { lx = 5; ly = -1; }
      else { lx = -1; ly = 0; }
      lx += Math.sin(ct * 0.9) * 0.8;
      if (k.lx === undefined) { k.lx = lx; k.ly = ly; }
      k.lx += (lx - k.lx) * 0.18; k.ly += (ly - k.ly) * 0.18;
      var bl = ct % 3.7, blink = bl > 3.5 ? Math.sin((bl - 3.5) / 0.2 * Math.PI) : 0;
      var raise = beat >= 0 && beat < 1.4 ? Math.sin(beat / 1.4 * Math.PI) : 0;
      for (var i = 0; i < 2; i++) {
        var rest = 9 - 6 * k.joy - (i ? 4 : 0) * raise;
        k.eyes[i].pupil.style.transform = 'translate3d(' + k.lx.toFixed(1) + 'px, ' + k.ly.toFixed(1) + 'px, 0px)';
        k.eyes[i].lid.style.transform = 'translate3d(0px, ' + (rest + (36 - rest) * blink).toFixed(1) + 'px, 0px)';
        var by = -3 * k.joy - (i ? 7 : 1) * raise + blink * 2;
        k.brows[i].style.transform = 'translate3d(0px, ' + by.toFixed(1) + 'px, 0px) rotateZ('
          + ((i ? 7 : -5) + (i ? 5 : 0) * raise).toFixed(1) + 'deg)';
      }
    }
)EGJS"
