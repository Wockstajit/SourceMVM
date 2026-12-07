#!/usr/bin/env node
// Generates the native UI's icon table (AfxHookSource2/Filmmaker/Ui/UiIconsLucide.inc) from the Lucide
// icon set, and copies Lucide's license beside it (Ui/LUCIDE-LICENSE). Each `Icon` value of Ui/UiDraw.h maps to one Lucide glyph below; the glyph's SVG elements
// are flattened here, in Lucide's 24-unit space, into polylines, circles and cap dots that DrawIcon
// draws with ImGui (Ui/UiDraw.cpp). Nothing is read at run time.
//
//   node Automation/ui/gen-lucide-icons.mjs [path-to-lucide-react]
//
// lucide-react comes from the argument, then LUCIDE_REACT_DIR, then the launcher's
// SourceMovieMakerLauncher/node_modules/lucide-react (a dependency the launcher already installs) in
// this checkout or, from a worktree, in the main checkout. Only
// its dist/esm/icons/<name>.mjs files and LICENSE are read. Rerun after changing the mapping or
// updating Lucide; the output is committed.
import fs from 'node:fs';
import path from 'node:path';
import { execFileSync } from 'node:child_process';

const ROOT = path.resolve(import.meta.dirname, '..', '..');
const UI = path.join(ROOT, 'AfxHookSource2', 'Filmmaker', 'Ui');
const OUT = path.join(UI, 'UiIconsLucide.inc');
const LICENSE_OUT = path.join(UI, 'LUCIDE-LICENSE');
const LUCIDE = path.resolve(process.argv[2] || process.env.LUCIDE_REACT_DIR || defaultLucide());

// The launcher's copy in this checkout, else in the main checkout (a worktree has no node_modules).
function defaultLucide() {
  const rel = path.join('SourceMovieMakerLauncher', 'node_modules', 'lucide-react');
  const own = path.join(ROOT, rel);
  if (fs.existsSync(own)) return own;
  try {
    const common = execFileSync('git', ['rev-parse', '--path-format=absolute', '--git-common-dir'], { cwd: ROOT, encoding: 'utf8' }).trim();
    const main = path.join(path.dirname(common), rel);
    if (fs.existsSync(main)) return main;
  } catch { /* not a git checkout */ }
  throw new Error(`lucide-react not found under ${own}. Run npm install in SourceMovieMakerLauncher, or pass its path.`);
}

// Icon enum value -> Lucide glyph. null: drawn by hand in DrawIcon (the timeline's marker shapes).
// fill: the glyph's closed outlines are filled (transport buttons read better solid at 16 px).
const MAP = {
  Path: 'spline',
  Follow: 'locate-fixed',
  SceneKeys: 'diamond',
  Player: 'user-round',
  Camera: 'video',
  Look: 'sun-moon',
  Effects: 'sparkles',
  Nodes: 'workflow',
  Ragdolls: 'person-standing',
  Bots: 'bot',
  Render: 'clapperboard',
  Search: 'search',
  Play: { name: 'play', fill: true },
  Pause: { name: 'pause', fill: true },
  SkipBack: { name: 'skip-back', fill: true },
  SkipForward: { name: 'skip-forward', fill: true },
  StepBack: { name: 'step-back', fill: true },
  StepForward: { name: 'step-forward', fill: true },
  ChevronLeft: 'chevron-left',
  ChevronRight: 'chevron-right',
  ChevronUp: 'chevron-up',
  ChevronDown: 'chevron-down',
  Close: 'x',
  Plus: 'plus',
  Minus: 'minus',
  Gear: 'settings',
  Eye: 'eye',
  EyeOff: 'eye-off',
  Expand: 'maximize-2',
  Grip: 'grip-vertical',
  Check: 'check',
  Trash: 'trash-2',
  Undo: 'undo-2',
  Redo: 'redo-2',
  Lock: 'lock',
  Unlock: 'lock-open',
  Folder: 'folder',
  Layout: 'panels-top-left',
  Info: 'info',
  Warning: 'triangle-alert',
  Pin: 'map-pin',
  Diamond: null,
  Circle: null,
  Dot: null,
};

const TOL = 0.1;             // flattening tolerance, 24-unit space
const DOT_EXTENT = 0.05;     // a subpath this small is a round-capped dot (Lucide's `h.01`)
const JOIN_TURN_DEG = 50;    // a corner turning more than this gets a round join disc

// ---------------------------------------------------------------------------------------------------
// Reading Lucide

function iconFile(name) {
  let file = path.join(LUCIDE, 'dist', 'esm', 'icons', `${name}.mjs`);
  if (!fs.existsSync(file)) throw new Error(`Lucide has no icon "${name}" (${file})`);
  // Renamed icons re-export the current one.
  const alias = fs.readFileSync(file, 'utf8').match(/export \{ default \} from '\.\/(.+?)'/);
  if (alias) file = path.join(path.dirname(file), alias[1]);
  return file;
}

function readIconNode(name) {
  const text = fs.readFileSync(iconFile(name), 'utf8');
  const m = text.match(/const __iconNode = (\[[\s\S]*?\]);\n/);
  if (!m) throw new Error(`No __iconNode in ${name}`);
  // An array literal of [tag, { attr: "value" }]: quote the keys and it is JSON.
  return JSON.parse(m[1].replace(/([{,]\s*)([A-Za-z_][\w-]*)\s*:/g, '$1"$2":'));
}

// ---------------------------------------------------------------------------------------------------
// Geometry

const dist = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1]);

function distToLine(p, a, b) {
  const dx = b[0] - a[0], dy = b[1] - a[1];
  const len = Math.hypot(dx, dy);
  if (len < 1e-9) return dist(p, a);
  return Math.abs((p[0] - a[0]) * dy - (p[1] - a[1]) * dx) / len;
}

function flattenCubic(out, p0, p1, p2, p3, depth = 0) {
  if (depth >= 16 || Math.max(distToLine(p1, p0, p3), distToLine(p2, p0, p3)) <= TOL) {
    out.push(p3);
    return;
  }
  const mid = (a, b) => [(a[0] + b[0]) / 2, (a[1] + b[1]) / 2];
  const p01 = mid(p0, p1), p12 = mid(p1, p2), p23 = mid(p2, p3);
  const p012 = mid(p01, p12), p123 = mid(p12, p23), m = mid(p012, p123);
  flattenCubic(out, p0, p01, p012, m, depth + 1);
  flattenCubic(out, m, p123, p23, p3, depth + 1);
}

// Points along an ellipse from angle t0 by dt (radians), excluding the start, so the chord error stays
// under TOL.
function arcPoints(out, cx, cy, rx, ry, phi, t0, dt) {
  const r = Math.max(rx, ry);
  const step = r > TOL ? 2 * Math.acos(Math.max(-1, 1 - TOL / r)) : Math.PI / 2;
  const n = Math.max(1, Math.ceil(Math.abs(dt) / step));
  const cos = Math.cos(phi), sin = Math.sin(phi);
  for (let i = 1; i <= n; i++) {
    const t = t0 + (dt * i) / n;
    const x = rx * Math.cos(t), y = ry * Math.sin(t);
    out.push([cx + cos * x - sin * y, cy + sin * x + cos * y]);
  }
}

// SVG endpoint arc (F.6.5 of the SVG spec) to points.
function flattenArc(out, p0, rx, ry, angleDeg, large, sweep, p1) {
  if (dist(p0, p1) < 1e-9) return;
  rx = Math.abs(rx); ry = Math.abs(ry);
  if (rx < 1e-9 || ry < 1e-9) { out.push(p1); return; }
  const phi = (angleDeg * Math.PI) / 180;
  const cos = Math.cos(phi), sin = Math.sin(phi);
  const dx = (p0[0] - p1[0]) / 2, dy = (p0[1] - p1[1]) / 2;
  const x1 = cos * dx + sin * dy, y1 = -sin * dx + cos * dy;
  const lambda = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
  if (lambda > 1) { rx *= Math.sqrt(lambda); ry *= Math.sqrt(lambda); }
  const num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
  const den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
  let co = Math.sqrt(Math.max(0, num / den));
  if (large === sweep) co = -co;
  const cxp = (co * rx * y1) / ry, cyp = (-co * ry * x1) / rx;
  const cx = cos * cxp - sin * cyp + (p0[0] + p1[0]) / 2;
  const cy = sin * cxp + cos * cyp + (p0[1] + p1[1]) / 2;
  const ang = (ux, uy, vx, vy) => Math.atan2(ux * vy - uy * vx, ux * vx + uy * vy);
  const t0 = ang(1, 0, (x1 - cxp) / rx, (y1 - cyp) / ry);
  let dt = ang((x1 - cxp) / rx, (y1 - cyp) / ry, (-x1 - cxp) / rx, (-y1 - cyp) / ry);
  if (!sweep && dt > 0) dt -= 2 * Math.PI;
  else if (sweep && dt < 0) dt += 2 * Math.PI;
  arcPoints(out, cx, cy, rx, ry, phi, t0, dt);
  out[out.length - 1] = p1; // land exactly on the endpoint
}

// ---------------------------------------------------------------------------------------------------
// SVG path data: M L H V C S Q T A Z, absolute and relative, implicit repeats, compact numbers.

function parsePath(d) {
  let i = 0;
  const skip = () => { while (i < d.length && /[\s,]/.test(d[i])) i++; };
  const num = () => {
    skip();
    const m = /^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?/.exec(d.slice(i));
    if (!m) throw new Error(`Bad number at ${i} in "${d}"`);
    i += m[0].length;
    return parseFloat(m[0]);
  };
  const flag = () => {
    skip();
    if (d[i] !== '0' && d[i] !== '1') throw new Error(`Bad arc flag at ${i} in "${d}"`);
    return d[i++] === '1';
  };

  const subpaths = [];
  let cur = null;
  let p = [0, 0], start = [0, 0];
  let lastC = null, lastQ = null; // reflected control points for S and T
  let cmd = null;
  const begin = (q) => { cur = { pts: [q], closed: false }; subpaths.push(cur); start = q; };
  const lineTo = (q) => { if (!cur) begin(p); cur.pts.push(q); p = q; };

  while (true) {
    skip();
    if (i >= d.length) break;
    if (/[A-Za-z]/.test(d[i])) cmd = d[i++];
    else if (!cmd) throw new Error(`Path data must start with a command: "${d}"`);
    const rel = cmd === cmd.toLowerCase();
    const ox = rel ? p[0] : 0, oy = rel ? p[1] : 0;
    const C = cmd.toUpperCase();
    let nextC = null, nextQ = null;
    switch (C) {
      case 'M': {
        const q = [ox + num(), oy + num()];
        begin(q); p = q;
        cmd = rel ? 'l' : 'L'; // further pairs are line-tos
        break;
      }
      case 'L': lineTo([ox + num(), oy + num()]); break;
      case 'H': lineTo([ox + num(), p[1]]); break;
      case 'V': lineTo([p[0], oy + num()]); break;
      case 'C': case 'S': {
        let c1;
        if (C === 'C') c1 = [ox + num(), oy + num()];
        else c1 = lastC ? [2 * p[0] - lastC[0], 2 * p[1] - lastC[1]] : p;
        const c2 = [ox + num(), oy + num()], q = [ox + num(), oy + num()];
        if (!cur) begin(p);
        flattenCubic(cur.pts, p, c1, c2, q);
        nextC = c2; p = q;
        break;
      }
      case 'Q': case 'T': {
        let c;
        if (C === 'Q') c = [ox + num(), oy + num()];
        else c = lastQ ? [2 * p[0] - lastQ[0], 2 * p[1] - lastQ[1]] : p;
        const q = [ox + num(), oy + num()];
        if (!cur) begin(p);
        const c1 = [p[0] + (2 / 3) * (c[0] - p[0]), p[1] + (2 / 3) * (c[1] - p[1])];
        const c2 = [q[0] + (2 / 3) * (c[0] - q[0]), q[1] + (2 / 3) * (c[1] - q[1])];
        flattenCubic(cur.pts, p, c1, c2, q);
        nextQ = c; p = q;
        break;
      }
      case 'A': {
        const rx = num(), ry = num(), rot = num(), large = flag(), sweep = flag();
        const q = [ox + num(), oy + num()];
        if (!cur) begin(p);
        flattenArc(cur.pts, p, rx, ry, rot, large, sweep, q);
        p = q;
        break;
      }
      case 'Z':
        if (cur) cur.closed = true;
        p = start; cur = null;
        break;
      default: throw new Error(`Unknown path command "${cmd}" in "${d}"`);
    }
    lastC = nextC; lastQ = nextQ;
    // A number where a command letter could be repeats the command (after M, as L).
  }
  return subpaths;
}

function rectPath(a) {
  const x = +a.x || 0, y = +a.y || 0, w = +a.width, h = +a.height;
  let rx = a.rx !== undefined ? +a.rx : (a.ry !== undefined ? +a.ry : 0);
  let ry = a.ry !== undefined ? +a.ry : rx;
  rx = Math.min(rx, w / 2); ry = Math.min(ry, h / 2);
  if (rx <= 0 || ry <= 0) return `M${x} ${y}H${x + w}V${y + h}H${x}Z`;
  return `M${x + rx} ${y}H${x + w - rx}A${rx} ${ry} 0 0 1 ${x + w} ${y + ry}V${y + h - ry}`
    + `A${rx} ${ry} 0 0 1 ${x + w - rx} ${y + h}H${x + rx}A${rx} ${ry} 0 0 1 ${x} ${y + h - ry}`
    + `V${y + ry}A${rx} ${ry} 0 0 1 ${x + rx} ${y}Z`;
}

const pointsAttr = (s) => s.trim().split(/[\s,]+/).map(Number);

// One Lucide element -> shapes: { kind: 'open'|'closed'|'circle', pts } (circle pts = [[cx, cy, r]]).
function elementShapes(tag, a) {
  switch (tag) {
    case 'path': return parsePath(a.d).map((s) => ({ kind: s.closed ? 'closed' : 'open', pts: s.pts }));
    case 'rect': return parsePath(rectPath(a)).map((s) => ({ kind: 'closed', pts: s.pts }));
    case 'line': return [{ kind: 'open', pts: [[+a.x1, +a.y1], [+a.x2, +a.y2]] }];
    case 'polyline': case 'polygon': {
      const n = pointsAttr(a.points), pts = [];
      for (let k = 0; k + 1 < n.length; k += 2) pts.push([n[k], n[k + 1]]);
      return [{ kind: tag === 'polygon' ? 'closed' : 'open', pts }];
    }
    case 'circle': return [{ kind: 'circle', pts: [[+a.cx, +a.cy, +a.r]] }];
    case 'ellipse': {
      const pts = [[+a.cx + +a.rx, +a.cy]];
      arcPoints(pts, +a.cx, +a.cy, +a.rx, +a.ry, 0, 0, 2 * Math.PI);
      pts.pop(); // the last point repeats the first
      return [{ kind: 'closed', pts }];
    }
    default: throw new Error(`Unsupported Lucide element <${tag}>`);
  }
}

// Drops repeated points and points that sit on the line through their neighbours.
function simplify(pts, closed) {
  const out = [];
  for (const q of pts) if (!out.length || dist(out[out.length - 1], q) > 1e-4) out.push(q);
  if (closed && out.length > 1 && dist(out[0], out[out.length - 1]) <= 1e-4) out.pop();
  for (let k = out.length - 2; k >= 1; k--) {
    if (distToLine(out[k], out[k - 1], out[k + 1]) < 0.005 && dist(out[k - 1], out[k + 1]) > 1e-4) out.splice(k, 1);
  }
  return out;
}

function turnDeg(a, b, c) {
  const u = [b[0] - a[0], b[1] - a[1]], v = [c[0] - b[0], c[1] - b[1]];
  const lu = Math.hypot(...u), lv = Math.hypot(...v);
  if (lu < 1e-9 || lv < 1e-9) return 0;
  return (Math.acos(Math.max(-1, Math.min(1, (u[0] * v[0] + u[1] * v[1]) / (lu * lv)))) * 180) / Math.PI;
}

function signedArea(pts) {
  let s = 0;
  for (let k = 0; k < pts.length; k++) {
    const a = pts[k], b = pts[(k + 1) % pts.length];
    s += a[0] * b[1] - b[0] * a[1];
  }
  return s / 2;
}

function isConvex(pts) {
  let sign = 0;
  for (let k = 0; k < pts.length; k++) {
    const a = pts[k], b = pts[(k + 1) % pts.length], c = pts[(k + 2) % pts.length];
    const cross = (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0]);
    if (Math.abs(cross) < 1e-6) continue;
    if (sign && Math.sign(cross) !== sign) return false;
    sign = Math.sign(cross);
  }
  return true;
}

// One glyph -> { shapes: [{ kind, pts }], dots: [[x, y]], caps: [[x, y]] }. Kinds: 'open', 'closed',
// 'fill', 'circle'. dots are Lucide's dots (zero-length round-capped strokes); caps are the round caps
// and round joins of the strokes. Both are discs as wide as the stroke.
function buildGlyph(name, fill) {
  const shapes = [], dots = [], caps = [];
  for (const [tag, attrs] of readIconNode(name)) {
    for (const s of elementShapes(tag, attrs)) {
      if (s.kind === 'circle') { shapes.push(s); continue; }
      const closed = s.kind === 'closed';
      const pts = simplify(s.pts, closed);
      const xs = pts.map((q) => q[0]), ys = pts.map((q) => q[1]);
      if (Math.max(...xs) - Math.min(...xs) <= DOT_EXTENT && Math.max(...ys) - Math.min(...ys) <= DOT_EXTENT) {
        dots.push(pts[0]);
        continue;
      }
      if (fill && closed) {
        if (!isConvex(pts)) throw new Error(`${name}: a filled outline is not convex`);
        if (signedArea(pts) < 0) pts.reverse(); // the runtime offsets along the outward normal of this winding
        shapes.push({ kind: 'fill', pts });
        continue;
      }
      shapes.push({ kind: closed ? 'closed' : 'open', pts });
      const n = pts.length;
      if (!closed) { caps.push(pts[0]); caps.push(pts[n - 1]); }
      for (let k = closed ? 0 : 1; k < (closed ? n : n - 1); k++) {
        if (turnDeg(pts[(k - 1 + n) % n], pts[k], pts[(k + 1) % n]) > JOIN_TURN_DEG) caps.push(pts[k]);
      }
    }
  }
  // Coincident discs (two lines meeting at one end) are drawn once.
  const unique = (list) => {
    const out = [];
    for (const q of list) if (!out.some((u) => dist(u, q) < 1e-3)) out.push(q);
    return out;
  };
  return { shapes, dots: unique(dots), caps: unique(caps) };
}

// ---------------------------------------------------------------------------------------------------
// Output

function iconEnum() {
  const h = fs.readFileSync(path.join(UI, 'UiDraw.h'), 'utf8');
  const m = h.match(/enum class Icon : uint8_t \{([^}]*)\}/);
  if (!m) throw new Error('enum class Icon not found in UiDraw.h');
  return m[1].split(',').map((s) => s.trim()).filter((s) => s && s !== 'Count');
}

function licenseNotice() {
  const text = fs.readFileSync(path.join(LUCIDE, 'LICENSE'), 'utf8').replace(/\r\n/g, '\n').trim();
  const wrapped = [];
  for (const line of text.split('\n')) {
    let rest = line;
    while (rest.length > 110) { // the Feather icon list is one long line
      const cut = rest.lastIndexOf(' ', 110);
      if (cut <= 0) break;
      wrapped.push(rest.slice(0, cut));
      rest = rest.slice(cut + 1);
    }
    wrapped.push(rest);
  }
  return wrapped.map((l) => (l ? `// ${l}` : '//')).join('\n');
}

const fmt = (v) => {
  const s = (Math.round(v * 1000) / 1000).toFixed(3).replace(/\.?0+$/, '');
  if (s === '-0') return '0';
  return s.includes('.') ? `${s}f` : s; // float literals, so MSVC does not warn about double truncation
};

function main() {
  const names = iconEnum();
  const missing = names.filter((n) => !(n in MAP));
  const extra = Object.keys(MAP).filter((n) => !names.includes(n));
  if (missing.length || extra.length) throw new Error(`Mapping and enum differ. Missing: ${missing.join(', ')}; unknown: ${extra.join(', ')}`);
  const version = JSON.parse(fs.readFileSync(path.join(LUCIDE, 'package.json'), 'utf8')).version;

  const floats = [], shapes = [], glyphs = [];
  let maxPts = 0;
  const KIND = { open: 'kOpen', closed: 'kClosed', fill: 'kFill', circle: 'kCircle', dots: 'kDots', caps: 'kCaps' };
  for (const n of names) {
    const entry = MAP[n];
    if (!entry) { glyphs.push({ n, lucide: null, first: 0, count: 0 }); continue; }
    const lucide = typeof entry === 'string' ? entry : entry.name;
    const g = buildGlyph(lucide, typeof entry === 'object' && entry.fill);
    const first = shapes.length;
    const push = (kind, pts) => {
      shapes.push({ kind, first: floats.length / 2, count: pts.length });
      for (const q of pts) {
        if (kind === 'circle') floats.push(q[0], q[1], q[2], 0); // cx, cy, r, pad: two "points"
        else floats.push(q[0], q[1]);
      }
      if (kind === 'circle') shapes[shapes.length - 1].count = 2;
      if (kind !== 'circle' && kind !== 'dots' && kind !== 'caps') maxPts = Math.max(maxPts, pts.length);
    };
    for (const s of g.shapes) {
      if (s.kind === 'circle') for (const c of s.pts) push('circle', [c]);
      else push(s.kind, s.pts);
    }
    if (g.dots.length) push('dots', g.dots);
    if (g.caps.length) push('caps', g.caps);
    glyphs.push({ n, lucide, first, count: shapes.length - first });
  }
  if (floats.length / 2 > 65535 || shapes.length > 65535) throw new Error('Icon table too large for uint16 indices');

  const lines = [];
  lines.push('// GENERATED by Automation/ui/gen-lucide-icons.mjs from Lucide ' + version + '. Do not edit by hand.');
  lines.push('// Rerun: node Automation/ui/gen-lucide-icons.mjs [path-to-lucide-react]');
  lines.push('//');
  lines.push('// The icon geometry below is derived from Lucide (https://lucide.dev), used under its license:');
  lines.push('//');
  lines.push(licenseNotice());
  lines.push('//');
  lines.push('// Included by UiDraw.cpp inside namespace Filmmaker::Ui. Coordinates are Lucide\'s 24-unit space.');
  lines.push('// Shapes: kOpen and kClosed are stroked polylines, kFill a convex outline filled (grown by half the');
  lines.push('// stroke), kCircle a stroked circle (cx, cy, r, 0), kDots Lucide\'s dots and kCaps the round caps and');
  lines.push('// round joins of the strokes, both discs as wide as the stroke.');
  lines.push('');
  lines.push('namespace LucideIcons {');
  lines.push('');
  lines.push('enum ShapeKind : uint8_t { kOpen, kClosed, kFill, kCircle, kDots, kCaps };');
  lines.push('struct Shape { uint8_t kind; uint16_t first; uint16_t count; }; // first/count in points of kPoints');
  lines.push('struct Glyph { uint16_t first; uint16_t count; };                // first/count in kShapes');
  lines.push('');
  lines.push(`constexpr int kMaxShapePoints = ${maxPts};`);
  lines.push('');
  lines.push('const float kPoints[] = {');
  for (let k = 0; k < floats.length; k += 16) lines.push('\t' + floats.slice(k, k + 16).map(fmt).join(', ') + ',');
  lines.push('};');
  lines.push('');
  lines.push('const Shape kShapes[] = {');
  for (const s of shapes) lines.push(`\t{ ${KIND[s.kind]}, ${s.first}, ${s.count} },`);
  lines.push('};');
  lines.push('');
  lines.push('// Indexed by Icon. Empty glyphs are drawn by hand in DrawIcon.');
  lines.push('const Glyph kGlyphs[] = {');
  for (const g of glyphs) lines.push(`\t{ ${g.first}, ${g.count} }, // ${g.n}${g.lucide ? ': ' + g.lucide : ' (hand-drawn)'}`);
  lines.push('};');
  lines.push(`static_assert(sizeof(kGlyphs) / sizeof(kGlyphs[0]) == (size_t)Icon::Count, "UiIconsLucide.inc is out of date: rerun Automation/ui/gen-lucide-icons.mjs");`);
  lines.push('');
  lines.push('} // namespace LucideIcons');
  lines.push('');
  fs.writeFileSync(OUT, lines.join('\n'));
  // Lucide's license (ISC, with the Feather MIT notice) sits beside the table, as it does beside the
  // Panorama icons compiled from Lucide (FX/ui/panorama/images/sourcemvm/LUCIDE-LICENSE).
  fs.copyFileSync(path.join(LUCIDE, 'LICENSE'), LICENSE_OUT);
  console.log(`Wrote ${path.relative(ROOT, OUT)}: ${glyphs.length} icons, ${shapes.length} shapes, ${floats.length / 2} points (Lucide ${version}).`);
}

main();
