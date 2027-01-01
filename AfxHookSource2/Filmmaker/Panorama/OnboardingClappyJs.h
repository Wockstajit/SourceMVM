#pragma once

// CLAPPY fragment of the onboarding panel (concatenated into kOnboardingJs, shares its scope): the
// clapperboard guide, SOURCE:MVM's own. (The paperclip is an easter egg, EasterEggClippyJs.h.) Every
// part is a plain box, because there is no image asset to ship: a slate with a face, two striped
// sticks on a hinge, legs, and arms with white gloves.
//
// Panorama does not anti-alias the edges of a rotated box, so nothing with a long straight edge is
// drawn rotated: the stripes are gradients on unrotated squares, the hearts are round lobes plus
// half-filled squares, and the arms and fingers are rows of overlapping circles, which can bend.
//
// Coordinates are in rig units (a 124 x 190 design) and pass through u() to size him for a
// 1080-tall screen.
//
// clappyBuild() makes the panels; clappyFrame() poses him every frame: idle bob, blink, pupils on
// the cursor or on what he points at, brows, mouth and hands per expression, the top stick while he
// talks, a clap when a new card comes up, confetti, the fall, the way in and the way out.

R"OBJS(
    var RIG = 1.08;                                // rig units -> Panorama px
    function u(v) { return (v * RIG).toFixed(1) + 'px'; }
    function box(parent, x, y, w, h, bg) {
      var p = P(parent, '');
      p.style.marginLeft = u(x + (parent.mvmLeft || 0)); p.style.marginTop = u(y + (parent.mvmTop || 0));
      p.style.width = u(w); p.style.height = u(h);
      if (bg) p.style.backgroundColor = bg;
      return p;
    }
    function round(p, r) { p.style.borderRadius = u(r); return p; }
    // Top-to-bottom shading: two colours only (see halfPlane).
    function shade(p, top, bottom) {
      p.style.backgroundColor = 'gradient(linear, 0% 0%, 0% 100%, from(' + top + '), to(' + bottom + '))';
      return p;
    }
    // A soft-edged half-plane on a square panel: transparent before the edge, `color` after it.
    // The edge is perpendicular to (dx, dy) and sits `at` rig units from the top-left corner along
    // it. The two gradient points are half a pixel apart, so the edge is a sub-pixel ramp.
    //
    // No colour stops on purpose. A first draft drew all the stripes as one gradient with ~28
    // color-stop()s, and CS2 crashed in panorama.dll the first frame it was drawn. Nothing else in
    // the repo uses more than one, so every gradient here is a plain from() -> to().
    function halfPlane(parent, x, y, side, dx, dy, at, color, clear) {
      var q = box(parent, x, y, side, side, null);
      var n = Math.sqrt(dx * dx + dy * dy), ux = dx / n, uy = dy / n, half = 0.25 / RIG;
      function pt(d) { return (d * ux / side * 100).toFixed(3) + '% ' + (d * uy / side * 100).toFixed(3) + '%'; }
      q.style.backgroundColor = 'gradient(linear, ' + pt(at - half) + ', ' + pt(at + half)
        + ', from(' + clear + '), to(' + color + '))';
      return q;
    }

    // A clapstick: cream with slanted ink stripes, 27 units apart. For each stripe an ink
    // half-plane from its leading edge, then a cream one from its trailing edge. The squares are
    // bigger than the stick, which clips them; none of them is rotated. `mirror` leans the stripes
    // the other way, as the two sticks of a real slate do, so they make chevrons when shut.
    var STRIPE_SIDE = 124, LIGHT = '#f6f3e6', INK = '#171b22';
    function stripedBar(parent, y, h, radius, mirror) {
      var b = box(parent, 2, y, 120, h, LIGHT);
      b.style.border = '1px solid #aab2bd';
      b.style.borderRadius = radius;
      b.style.overflow = 'clip';
      var art = box(b, 0, 0, 120, h, null);
      if (mirror) art.style.transform = 'scale3d(-1, 1, 1)';
      var top = -(STRIPE_SIDE - h) / 2, dx = 1, dy = 0.7;
      var period = 27 * Math.cos(35 * Math.PI / 180), dark = period * 13 / 27;
      var len = STRIPE_SIDE * Math.sqrt(dx * dx + dy * dy);
      for (var at = 4; at < len; at += period) {
        halfPlane(art, -2, top, STRIPE_SIDE, dx, dy, at, INK, INK + '00');
        if (at + dark < len) halfPlane(art, -2, top, STRIPE_SIDE, dx, dy, at + dark, LIGHT, LIGHT + '00');
      }
      // A lit top edge and a shaded bottom edge give the stick some thickness.
      box(b, 0, 0, 120, 2, '#ffffff66');
      box(b, 0, h - 4, 120, 3, '#00000038');
      return b;
    }

    // Heart eyes: two round lobes over a diamond built from four squares, each half filled along
    // its diagonal. `fill` names the filled half: 'br' bottom-right, 'bl', 'tr', 'tl'.
    var HEART = '#ff4d6d', HEART_CLEAR = '#ff4d6d00';
    function halfSquare(parent, x, y, side, fill) {
      var diag = side * Math.SQRT2 / 2; // distance from the start corner to the other diagonal
      if (fill === 'br') return halfPlane(parent, x, y, side, 1, 1, diag, HEART, HEART_CLEAR);
      if (fill === 'tl') return halfPlane(parent, x, y, side, 1, 1, diag, HEART_CLEAR, HEART);
      // 'bl' / 'tr' run from the top-right corner, so the gradient is mirrored: flip the square.
      var m = halfPlane(parent, x, y, side, 1, 1, diag, fill === 'bl' ? HEART : HEART_CLEAR,
        fill === 'bl' ? HEART_CLEAR : HEART);
      m.style.transform = 'scale3d(-1, 1, 1)';
      return m;
    }
    // Classic heart in a 28 x 26 box: diamond half-diagonal H, lobes of radius H / sqrt(2) centred
    // on the diamond's upper sides.
    function heartShape(parent, x, y) {
      var H = 11.6, R = H / Math.SQRT2, cx = 14, cy = H / 2 + R;
      var hb = box(parent, x, y, 28, 26, null);
      hb.style.overflow = 'noclip noclip';
      hb.style.transformOrigin = '50% 60%';
      halfSquare(hb, cx - H, cy - H, H, 'br');
      halfSquare(hb, cx, cy - H, H, 'bl');
      halfSquare(hb, cx - H, cy, H, 'tr');
      halfSquare(hb, cx, cy, H, 'tl');
      round(box(hb, cx - H / 2 - R, cy - H / 2 - R, 2 * R, 2 * R, HEART), R);
      round(box(hb, cx + H / 2 - R, cy - H / 2 - R, 2 * R, 2 * R, HEART), R);
      round(box(hb, 4, 4, 5, 4, '#ffd1da'), 2.5);
      hb.visible = false;
      return hb;
    }

    // ---- arms and hands: circles only
    // A circle that is moved by its centre: put(d, x, y) in rig units.
    function disc(parent, r, bg) {
      var p = round(box(parent, 0, 0, 2 * r, 2 * r, bg), r);
      return { p: p, r: r, last: '' };
    }
    function put(d, x, y) {
      var s = 'translate3d(' + u(x - d.r) + ', ' + u(y - d.r) + ', 0px)';
      if (s !== d.last) { d.last = s; d.p.style.transform = s; }
    }
    // A bendable tube: n circles over n slightly bigger dark ones, which are its outline.
    function tube(parent, n, r, color, outline) {
      var t = { back: [], front: [] };
      for (var i = 0; i < n; i++) t.back.push(disc(parent, r + 1.2, outline));
      for (var j = 0; j < n; j++) t.front.push(disc(parent, r, color));
      return t;
    }
    // Lays a tube from a to b, bowed towards c, starting `from` (0..1) of the way along.
    function layTube(t, a, b, c, from) {
      var n = t.front.length;
      for (var i = 0; i < n; i++) {
        var s = from + (1 - from) * i / (n - 1), q = 1 - s;
        var x = q * q * a.x + 2 * q * s * c.x + s * s * b.x, y = q * q * a.y + 2 * q * s * c.y + s * s * b.y;
        put(t.back[i], x, y); put(t.front[i], x, y);
      }
    }
    var GLOVE = '#f4f6f9', GLOVE_LINE = '#2a313b';
    function clappyArm(parent) {
      var a = { bone: tube(parent, 15, 3.2, '#aab3c0', '#262d37') };
      // The palm's outline goes under the fingers and its fill over them, so they grow out of it.
      a.palmBack = disc(parent, 9.8, GLOVE_LINE);
      a.fingers = [tube(parent, 4, 4, GLOVE, GLOVE_LINE), tube(parent, 4, 4, GLOVE, GLOVE_LINE),
        tube(parent, 4, 4, GLOVE, GLOVE_LINE), tube(parent, 4, 3.7, GLOVE, GLOVE_LINE)];
      a.palm = disc(parent, 8.5, null);
      shade(a.palm.p, '#ffffff', '#dde2e9');
      return a;
    }
    // Finger directions off the hand's own axis (degrees) and lengths: index, middle, ring, thumb.
    var FINGERS = {
      fist: [[-40, 7.5], [0, 8], [40, 7.5], [100, 6]],
      open: [[-40, 14.5], [0, 16.5], [40, 14.5], [98, 12.5]],
      point: [[0, 21], [48, 8], [84, 7.5], [-86, 10.5]]
    };
    // Shoulder and hand in rig units, `ang` where the fingers go (0 = right, 90 = down).
    function layArm(a, sx, sy, h, side) {
      var mx = (sx + h.x) / 2, my = (sy + h.y) / 2;
      layTube(a.bone, { x: sx, y: sy }, h, { x: mx + side * 7, y: my + 9 }, 0);
      for (var i = 0; i < 4; i++) {
        var f = h.f[i], g = (h.ang + side * f[0]) * Math.PI / 180;
        var tip = { x: h.x + Math.cos(g) * f[1], y: h.y + Math.sin(g) * f[1] };
        layTube(a.fingers[i], h, tip, { x: (h.x + tip.x) / 2, y: (h.y + tip.y) / 2 }, 0.35);
      }
      put(a.palmBack, h.x, h.y); put(a.palm, h.x, h.y);
    }
)OBJS"
// Split: MSVC caps one raw string literal at ~16 KB (C2026); adjacent literals concatenate.
R"OBJS(
    // His body sits 40 units in from the panel's left edge and 40 down from its top: room for a
    // raised arm on either side and for the open stick above.
    var CLAPPY_W = 204, CLAPPY_X = 40, CLAPPY_HEAD = 40, CLAPPY_H = 194 + CLAPPY_HEAD;
    var PAPER = ['#f0b323', '#ff6f8b', '#80bdff', '#a8ffd8', '#f6f3e6'];
    function clappyBuild(parent) {
      var c = P(parent, 'MvmObClappy');
      c.style.width = u(CLAPPY_W); c.style.height = u(CLAPPY_H);
      c.style.overflow = 'noclip noclip';
      // His only shadow: a soft one on the ground. Shadows on the slate and the sticks showed as a
      // dark edge around him in game, because they tilt with him.
      var floor = round(box(c, CLAPPY_X + 24, CLAPPY_HEAD + 188, 76, 5, '#00000030'), 2.5);
      floor.style.boxShadow = '#00000060 0px 0px 10px 2px';
      // As big as the whole panel: CS2 cuts his arms and the open stick off at this panel's edge,
      // whatever its overflow says. mvmLeft and mvmTop keep (0, 0) at his body's corner for
      // everything inside, and he tilts around a point just above his shoes.
      var rig = box(c, 0, 0, CLAPPY_W, CLAPPY_H, null);
      rig.mvmLeft = CLAPPY_X; rig.mvmTop = CLAPPY_HEAD + 2;
      rig.style.overflow = 'noclip noclip';
      rig.style.transformOrigin = '50% ' + ((CLAPPY_HEAD + 173) / CLAPPY_H * 100).toFixed(1) + '%';
      var body = box(rig, 0, 0, 124, 190, null); // takes his clicks

      // Shoes, tucked under the slate.
      function shoe(x) {
        var f = box(rig, x, 176, 30, 13, null);
        shade(f, '#f0b323', '#b07c0d');
        f.style.border = '1px solid #262d37';
        f.style.borderRadius = u(10) + ' ' + u(10) + ' ' + u(3) + ' ' + u(3);
        round(box(f, 5, 3, 10, 2, '#ffffff70'), 1);
        round(box(f, 0, 10, 30, 2, '#f6f3e6'), 1);
      }
      shoe(19); shoe(75);

      var slate = box(rig, 2, 80, 120, 94, null);
      shade(slate, '#3a4556', '#1a2029');
      slate.style.border = '2px solid #8b94a1';
      slate.style.borderRadius = '0px 0px ' + u(12) + ' ' + u(12);
      // The slate's fields: a chalk rule, the brand, and the number of the card, like a take.
      box(rig, 10, 150, 104, 1, '#e9ece266');
      var plate = box(rig, 2, 153, 120, 18, null);
      var name = P(plate, '');
      name.style.flowChildren = 'right';
      name.style.horizontalAlign = 'center'; name.style.verticalAlign = 'center';
      var n1 = L(name, 'SOURCE', '#f5f3e7', 11.5 * RIG), n2 = L(name, ':MVM', '#f0b323', 11.5 * RIG);
      n1.style.fontWeight = 'bold'; n2.style.fontWeight = 'bold';
      // Two labels so ":MVM" can be gold; the first label's box ends a little past its last
      // letter, which read as "SOURCE :MVM" in game.
      n2.style.marginLeft = u(-3);
      var takeRule = box(plate, 88, 0, 1, 18, '#e9ece266');
      var takeBox = box(plate, 89, 0, 28, 18, null);
      var take = L(takeBox, '', '#f5f3e7', 13 * RIG);
      take.style.fontWeight = 'bold';
      take.style.horizontalAlign = 'center'; take.style.verticalAlign = 'center';

      stripedBar(rig, 62, 20, u(2), true);
      var stick = stripedBar(rig, 40, 22, u(5) + ' ' + u(5) + ' ' + u(2) + ' ' + u(2), false);
      stick.style.transformOrigin = '7.5% 100%';
      // The hinge: a steel plate with two screws where the sticks meet.
      var hinge = box(rig, 4, 52, 15, 20, null);
      shade(hinge, '#e7ecf2', '#8b95a3');
      hinge.style.border = '1px solid #3b424d';
      hinge.style.borderRadius = u(5);
      round(box(rig, 8.5, 56, 6, 6, '#434b57'), 3);
      round(box(rig, 8.5, 64, 6, 6, '#434b57'), 3);

      function eye(x) {
        var e = box(rig, x, 92, 30, 34, '#fffef8');
        e.style.borderRadius = u(15);
        e.style.border = '2px solid #0c0f14';
        e.style.overflow = 'clip';
        e.style.transformOrigin = '50% 50%';
        var p = round(box(e, 7, 9, 13, 15, '#14171c'), 7);
        round(box(p, 2, 2, 5, 5, '#ffffff'), 2.5);
        round(box(p, 8, 9, 2, 2, '#ffffff'), 1);
        return { eye: e, pupil: p };
      }
      var eyes = [eye(27), eye(67)];
      var brows = [round(box(rig, 31, 85, 22, 4.5, '#07090c'), 2.2), round(box(rig, 71, 85, 22, 4.5, '#07090c'), 2.2)];
      // Heart eyes for when he falls for your shot, in place of each eye. Hidden until his
      // expression is 'love' or he is falling.
      var hearts = [heartShape(rig, 28, 96), heartShape(rig, 68, 96)];
      round(box(rig, 16, 128, 14, 7, '#ff6f8b66'), 3.5);
      round(box(rig, 94, 128, 14, 7, '#ff6f8b66'), 3.5);
      // The mouth: a D shape whose height is how far it is open, with a tongue inside.
      var mouth = box(rig, 46, 130, 32, 9, '#0a0c10');
      mouth.style.border = '1px solid #f5f3e766';
      mouth.style.borderRadius = u(4) + ' ' + u(4) + ' ' + u(16) + ' ' + u(16);
      mouth.style.overflow = 'clip';
      var tongue = round(box(mouth, 8, 8, 16, 10, '#e8697f'), 5);
      // In front of the face, so a hand can go to a cheek or the chin.
      var arms = [clappyArm(rig), clappyArm(rig)];

      // Dots that burst from the sticks' open end when they shut.
      var snaps = [];
      for (var s = 0; s < 5; s++) { var sn = disc(rig, 2.4 - 0.2 * Math.abs(s - 2), '#f0b323'); sn.p.style.opacity = '0'; snaps.push(sn); }
      var confetti = [];
      for (var k = 0; k < 16; k++) {
        var cf = round(box(c, CLAPPY_X + 62, CLAPPY_HEAD + 40, k % 2 ? 5 : 7, k % 2 ? 9 : 7, PAPER[k % PAPER.length]), k % 2 ? 1.5 : 3.5);
        cf.style.opacity = '0';
        confetti.push({ p: cf, vx: (k - 7.5) * 13 + (k % 3) * 6, vy: -150 - (k * 37) % 90, spin: (k % 2 ? 1 : -1) * (260 + k * 20) });
      }
      return { c: c, rig: rig, body: body, stick: stick, eyes: eyes, hearts: hearts, brows: brows, arms: arms,
               mouth: mouth, tongue: tongue, snaps: snaps, confetti: confetti, floor: floor,
               name: name, take: take, takeBox: takeBox, takeRule: takeRule,
               hands: null, expr: 'curious', bornAt: Date.now(), hopAt: -1e9, fallAt: -1e9, confettiAt: -1e9,
               lastStick: '', lastMouth: '', lastSnap: '', inLove: false, pose: '' };
    }
    // The number on the slate: the card he is on, or '' for the brand alone.
    function clappyTake(k, text) {
      k.take.text = text;
      k.takeBox.visible = !!text; k.takeRule.visible = !!text;
      k.name.style.horizontalAlign = text ? 'left' : 'center';
      k.name.style.marginLeft = text ? u(7) : '0px';
    }

    // [left brow, right brow] as [lift px, tilt deg]: the inner ends sit a little high, so even
    // at rest he looks friendly rather than cross.
    var BROWS = { curious: [[-5, -12], [-2, 3]], happy: [[-5, -8], [-5, 8]], focused: [[-2, 5], [-4, -3]],
      love: [[-7, -14], [-7, 14]] };
    // Per expression, [left hand, right hand]: where, in rig units, and where the fingers go.
    // Curious: a finger to the chin. Focused: hand on hip, one finger up. Love: hands to the cheeks.
    var HANDS = {
      curious: [{ x: -12, y: 152, ang: 40, f: 'fist' }, { x: 97, y: 151, ang: -125, f: 'point' }],
      happy: [{ x: -20, y: 98, ang: -120, f: 'open' }, { x: 144, y: 98, ang: -60, f: 'open' }],
      focused: [{ x: -12, y: 152, ang: 40, f: 'fist' }, { x: 143, y: 106, ang: -80, f: 'point' }],
      love: [{ x: 13, y: 137, ang: -75, f: 'open' }, { x: 111, y: 137, ang: -105, f: 'open' }]
    };
    // [mouth width, mouth height when shut] per expression.
    var MOUTHS = { curious: [24, 8], happy: [34, 14], focused: [20, 6], love: [30, 12] };

    var CLAP_MS = 620, FALL_MS = 2600, ENTER_MS = 520;
    function clappyHop(k) { k.hopAt = Date.now(); }
    // Tips over onto his side, bounces once, lies there in love for a second, gets back up.
    function clappyFall(k, confetti) { k.fallAt = Date.now(); if (confetti) k.confettiAt = k.fallAt; }
    function clappyFallAngle(f) {
      if (f < 0.15) { var p = f / 0.15; return 84 * p * p; }
      if (f < 0.27) return 84 - 7 * Math.sin((f - 0.15) / 0.12 * Math.PI);
      if (f < 0.73) return 84;
      var q = (f - 0.73) / 0.27;
      return 84 * (1 - (1 - (1 - q) * (1 - q)));
    }
    // The clap: the stick swings open, snaps shut (the slam accelerates) and stays.
    function clapAngle(h) {
      if (h < 0.42) { var a = h / 0.42; return -8 - 34 * (1 - (1 - a) * (1 - a)); }
      if (h < 0.56) { var b = (h - 0.42) / 0.14; return -42 + 42 * b * b; }
      return 0;
    }
    // Overshoots by a tenth, then settles.
    function backOut(q) { q = clamp(q, 0, 1) - 1; return 1 + 2.7 * q * q * q + 1.7 * q * q; }

    // Where both hands want to be this frame.
    function clappyHands(k, t, mood, talking, point, waving) {
      var out = [];
      for (var i = 0; i < 2; i++) {
        var side = i ? 1 : -1, h = HANDS[mood][i], x = h.x, y = h.y, ang = h.ang, f = h.f;
        var sway = Math.sin(t / 1000 * Math.PI * 2 / 3.1 + i * 1.3) * 2;
        if (waving && i === 1) {
          var w = Math.sin(t / 1000 * Math.PI * 2 / 0.62);
          x = 146 + w * 9; y = 84 - Math.abs(w) * 2; ang = -84 + w * 26; f = 'open';
        } else if (point && (point.x >= 0) === !!i) {
          var jab = 3 * Math.max(0, Math.sin(t / 1000 * Math.PI * 2 / 1.1));
          x = (i ? 122 : 2) + point.x * (34 + jab); y = 122 + point.y * (38 + jab);
          ang = Math.atan2(point.y, point.x) * 180 / Math.PI; f = 'point';
        } else {
          if (point) { h = HANDS.focused[0]; x = i ? 136 : -12; y = h.y; ang = i ? 180 - h.ang : h.ang; f = h.f; }
          // Talking hands: small beats, the two out of step.
          if (talking) { y += Math.sin(t / 1000 * Math.PI * 2 / 0.9 + i * 2.1) * 5; x += side * Math.sin(t / 1000 * Math.PI * 2 / 1.3 + i) * 3; }
          y += sway;
        }
        out.push({ x: x, y: y, ang: ang, f: FINGERS[f] });
      }
      return out;
    }
)OBJS"
R"OBJS(
    // a: { t, dt (s), stick (the top stick's angle: -8 at rest, more negative is more open),
    //      talking, look ({x, y} from his eyes in px, or null to glance idly), point (unit vector to
    //      what the card is about, or null), bye (0..1 through the goodbye, or -1) }
    function clappyFrame(k, a) {
      var t = a.t, stickDeg = a.stick, talking = a.talking, now = Date.now();
      var bob = Math.sin(t / 1000 * Math.PI * 2 / 4.8);
      var rot = -0.5 + bob * 1.6, y = -1.5 - bob * 1.5, squash = 1, lift = 0, snap = 0;
      var h = (now - k.hopAt) / CLAP_MS;
      if (h >= 0 && h < 1) {
        stickDeg = clapAngle(h);
        y += h < 0.42 ? -9 * Math.sin(h / 0.42 * Math.PI / 2) : (h < 0.56 ? -9 + 9 * ((h - 0.42) / 0.14) : 0);
        if (h >= 0.56) {
          var after = (h - 0.56) / 0.44;
          squash = 1 - 0.05 * Math.sin(after * Math.PI);
          snap = 1 - after;
        }
        lift = Math.sin(h * Math.PI) * 16;
      }
      // In: up from below, a little too far. Out: a last clap, then down and away.
      var enter = (now - k.bornAt) / ENTER_MS, op = 1;
      if (enter < 1) { y += 150 * (1 - backOut(enter)); op = clamp(enter * 3, 0, 1); }
      if (a.bye > 0.7) { var g = (a.bye - 0.7) / 0.3; y += 190 * g * g; op = clamp((1 - g) * 1.8, 0, 1); }
      var f = (now - k.fallAt) / FALL_MS, falling = f >= 0 && f < 1;
      if (falling) rot += clappyFallAngle(f);
      k.rig.style.transform = 'translate3d(0px, ' + u(y) + ', 0px) rotateZ(' + rot.toFixed(2) + 'deg) scale3d('
        + (2 - squash).toFixed(3) + ', ' + squash.toFixed(3) + ', 1)';
      k.c.style.opacity = op.toFixed(2);
      k.floor.style.opacity = falling ? '0.3' : '1';

      var s = 'rotateZ(' + stickDeg.toFixed(1) + 'deg)';
      if (s !== k.lastStick) { k.stick.style.transform = s; k.lastStick = s; }
      var sn = snap.toFixed(2);
      if (sn !== k.lastSnap) {
        k.lastSnap = sn;
        for (var q0 = 0; q0 < 5; q0++) {
          var ga = (q0 - 2) * 26 * Math.PI / 180, far = 6 + 16 * (1 - snap);
          k.snaps[q0].p.style.opacity = sn;
          put(k.snaps[q0], 124 + Math.cos(ga) * far, 62 + Math.sin(ga) * far);
        }
      }

      var love = falling || k.expr === 'love';
      var mood = love ? 'love' : (HANDS[k.expr] ? k.expr : 'curious');
      var want = clappyHands(k, t, mood, talking, a.point, a.bye >= 0);
      // Hands travel to a new pose; how open the fingers are travels with them.
      var step = k.hands ? Math.min(1, a.dt * 13) : 1;
      if (!k.hands) k.hands = want;
      for (var i0 = 0; i0 < 2; i0++) {
        var cur = k.hands[i0], w = want[i0], turn = ((w.ang - cur.ang + 540) % 360) - 180, fs = [];
        for (var fi = 0; fi < 4; fi++) fs.push([cur.f[fi][0] + (w.f[fi][0] - cur.f[fi][0]) * step, cur.f[fi][1] + (w.f[fi][1] - cur.f[fi][1]) * step]);
        cur = k.hands[i0] = { x: cur.x + (w.x - cur.x) * step, y: cur.y + (w.y - cur.y) * step, ang: cur.ang + turn * step, f: fs };
        layArm(k.arms[i0], i0 ? 121 : 3, 122, { x: cur.x, y: cur.y - lift, ang: cur.ang, f: cur.f }, i0 ? 1 : -1);
      }

      var m = MOUTHS[mood];
      var open = talking ? Math.max(0, Math.sin(t / 1000 * Math.PI * 2 / 0.26)) * 9 + 1 : 0;
      var mh = m[1] + open, ms = m[0] + ' ' + mh.toFixed(1);
      if (ms !== k.lastMouth) {
        k.lastMouth = ms;
        k.mouth.style.width = u(m[0]); k.mouth.style.marginLeft = u(CLAPPY_X + 62 - m[0] / 2);
        k.mouth.style.height = u(mh);
        k.tongue.style.marginLeft = u(m[0] / 2 - 8); k.tongue.style.marginTop = u(Math.max(5, mh - 6));
      }

      var blink = (t / 1000 % 5.3) / 5.3, sy = (blink > 0.43 && blink < 0.46) || (blink > 0.49 && blink < 0.515) ? 0.1 : 1;
      var dx, dy;
      if (a.point) { dx = a.point.x * 5; dy = a.point.y * 4; }
      else if (a.look) { dx = clamp(a.look.x / 70, -5, 5); dy = clamp(a.look.y / 90, -3, 3); }
      else { dx = Math.sin(t / 1000 * 0.7) * 3; dy = Math.cos(t / 1000 * 1.1) * 1.5; }
      if (love !== k.inLove) {
        k.inLove = love;
        for (var e = 0; e < 2; e++) { k.eyes[e].eye.visible = !love; k.hearts[e].visible = love; }
      }
      if (love) {
        var beat = 1 + 0.09 * Math.max(0, Math.sin(t / 1000 * Math.PI * 2 / 0.8));
        for (var hh = 0; hh < 2; hh++) k.hearts[hh].style.transform = 'scale3d(' + beat.toFixed(3) + ', ' + beat.toFixed(3) + ', 1)';
      }
      for (var i = 0; i < 2; i++) {
        k.eyes[i].eye.style.transform = 'scale3d(1, ' + sy + ', 1)';
        k.eyes[i].pupil.style.transform = 'translate3d(' + u(dx) + ', ' + u(dy) + ', 0px)';
        var b = BROWS[mood][i];
        var chat = talking ? Math.sin(t / 1000 * Math.PI * 2 / 0.6) * 1.5 - 0.5 : 0;
        k.brows[i].style.transform = 'translate3d(0px, ' + u(b[0] + chat) + ', 0px) rotateZ(' + b[1] + 'deg)';
      }
      // Confetti: thrown up, pulled down.
      var cq = (now - k.confettiAt) / 1000;
      for (var j = 0; j < k.confetti.length; j++) {
        var cf = k.confetti[j];
        if (cq >= 0 && cq < 1.7) {
          cf.p.style.opacity = clamp((1.7 - cq) * 2.5, 0, 1).toFixed(2);
          cf.p.style.transform = 'translate3d(' + u(cf.vx * cq) + ', ' + u(cf.vy * cq + 130 * cq * cq) + ', 0px) rotateZ(' + (cf.spin * cq).toFixed(0) + 'deg)';
        } else if (cf.p.style.opacity !== '0') cf.p.style.opacity = '0';
      }
    }
)OBJS"
