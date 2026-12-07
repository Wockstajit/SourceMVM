// Shared reader for the localization catalog: finds every T('...') and TN(n, '...', '...') call in
// the Panorama script headers and returns the English keys they use.
//
// The scripts are ES5 inside C++ raw string literals, so this is a small scanner rather than a
// parser: it walks the text, skips comments and string/regex bodies, and reads the literal
// arguments of each call. A call whose text argument is not a plain string literal is reported as
// a problem, because the catalog (and so every translation) is built from these literals.

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export const REPO = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
export const LOCALIZATION_DIR = path.join(REPO, 'AfxHookSource2', 'Filmmaker', 'Localization');
export const LANG_DIR = path.join(LOCALIZATION_DIR, 'lang');

// CS2 only for now. Deadlock has its own UI scripts and is not localized yet.
export const SCRIPT_DIRS = [
  'AfxHookSource2/Filmmaker/Panorama',
  'AfxHookSource2/Filmmaker/PlayMenu',
  'AfxHookSource2/Filmmaker/Community',
];

// CS2's language names, as `cl_language` / $.Language() report them, with each language's own
// name for the picker. English is the source text and has no table.
export const LANGUAGES = [
  ['english', 'English', 1],
  ['brazilian', 'Português (Brasil)', 2],
  ['bulgarian', 'Български', 2],
  ['czech', 'Čeština', 3],
  ['danish', 'Dansk', 2],
  ['dutch', 'Nederlands', 2],
  ['finnish', 'Suomi', 2],
  ['french', 'Français', 2],
  ['german', 'Deutsch', 2],
  ['greek', 'Ελληνικά', 2],
  ['hungarian', 'Magyar', 2],
  ['indonesian', 'Bahasa Indonesia', 1],
  ['italian', 'Italiano', 2],
  ['japanese', '日本語', 1],
  ['koreana', '한국어', 1],
  ['latam', 'Español (Latinoamérica)', 2],
  ['norwegian', 'Norsk', 2],
  ['polish', 'Polski', 3],
  ['portuguese', 'Português', 2],
  ['romanian', 'Română', 3],
  ['russian', 'Русский', 3],
  ['schinese', '简体中文', 1],
  ['spanish', 'Español (España)', 2],
  ['swedish', 'Svenska', 2],
  ['tchinese', '繁體中文', 1],
  ['thai', 'ไทย', 1],
  ['turkish', 'Türkçe', 2],
  ['ukrainian', 'Українська', 3],
  ['vietnamese', 'Tiếng Việt', 1],
].map(([id, name, pluralForms]) => ({ id, name, pluralForms }));

export function scriptFiles() {
  const files = [];
  for (const dir of SCRIPT_DIRS) {
    const abs = path.join(REPO, dir);
    if (!fs.existsSync(abs)) continue;
    for (const f of fs.readdirSync(abs).sort()) {
      if (f.endsWith('Js.h')) files.push(path.join(dir, f).replace(/\\/g, '/'));
    }
  }
  return files;
}

function readStringLiteral(src, at) {
  const quote = src[at];
  let out = '';
  let i = at + 1;
  for (; i < src.length; i++) {
    const ch = src[i];
    if (ch === quote) return { value: out, end: i + 1 };
    if (ch === '\n') return null;
    if (ch !== '\\') { out += ch; continue; }
    const next = src[++i];
    if (next === 'n') out += '\n';
    else if (next === 't') out += '\t';
    else if (next === 'u') { out += String.fromCharCode(parseInt(src.substr(i + 1, 4), 16)); i += 4; }
    else if (next === 'x') { out += String.fromCharCode(parseInt(src.substr(i + 1, 2), 16)); i += 2; }
    else out += next;
  }
  return null;
}

function skipSpace(src, i) {
  while (i < src.length && /\s/.test(src[i])) i++;
  return i;
}

// Reads `'a' + 'b'` as one literal, so a long sentence can be broken across lines in the source.
function readLiteralArgument(src, at) {
  let i = skipSpace(src, at);
  if (src[i] !== "'" && src[i] !== '"') return null;
  let value = '';
  for (;;) {
    const lit = readStringLiteral(src, i);
    if (!lit) return null;
    value += lit.value;
    i = skipSpace(src, lit.end);
    if (src[i] !== '+') break;
    const after = skipSpace(src, i + 1);
    if (src[after] !== "'" && src[after] !== '"') return null;
    i = after;
  }
  return { value, end: i };
}

// Skips one argument that is an arbitrary expression (TN's count), up to its top-level comma.
function skipExpression(src, at) {
  let depth = 0;
  for (let i = at; i < src.length; i++) {
    const ch = src[i];
    if (ch === "'" || ch === '"') { const lit = readStringLiteral(src, i); if (!lit) return -1; i = lit.end - 1; continue; }
    if (ch === '(' || ch === '[' || ch === '{') depth++;
    else if (ch === ')' || ch === ']' || ch === '}') { if (depth === 0) return -1; depth--; }
    else if (ch === ',' && depth === 0) return i;
  }
  return -1;
}

export function pluralKey(one, other) { return one + ' || ' + other; }

// -> { keys: Map(key -> { plural, files:Set }), problems: [{file, line, text}] }
export function collect(files = scriptFiles()) {
  const keys = new Map();
  const problems = [];
  for (const file of files) {
    const src = fs.readFileSync(path.join(REPO, file), 'utf8');
    const lineOf = (index) => src.slice(0, index).split('\n').length;
    const add = (key, plural) => {
      if (!keys.has(key)) keys.set(key, { plural, files: new Set() });
      keys.get(key).files.add(file);
    };
    for (let i = 0; i < src.length; i++) {
      const ch = src[i];
      if (ch === '/' && src[i + 1] === '/') { i = src.indexOf('\n', i); if (i < 0) break; continue; }
      if (ch === '/' && src[i + 1] === '*') { i = src.indexOf('*/', i) + 1; if (i <= 0) break; continue; }
      if (ch === "'" || ch === '"') { const lit = readStringLiteral(src, i); if (lit) i = lit.end - 1; continue; }
      if (ch !== 'T') continue;
      if (i > 0 && /[\w$.)\]]/.test(src[i - 1])) continue;   // a name, a member, or a regex group
      const isPlural = src[i + 1] === 'N' && src[i + 2] === '(';
      if (!isPlural && src[i + 1] !== '(') continue;
      const open = i + (isPlural ? 2 : 1);
      if (!isPlural) {
        const arg = readLiteralArgument(src, open + 1);
        if (!arg || !/[,)]/.test(src[arg.end])) {
          problems.push({ file, line: lineOf(i), text: 'T() needs a string literal as its first argument' });
          continue;
        }
        add(arg.value, false);
        i = arg.end - 1;
      } else {
        const comma = skipExpression(src, open + 1);
        const one = comma >= 0 ? readLiteralArgument(src, comma + 1) : null;
        const other = one && src[one.end] === ',' ? readLiteralArgument(src, one.end + 1) : null;
        if (!other || !/[,)]/.test(src[other.end])) {
          problems.push({ file, line: lineOf(i), text: 'TN() needs two string literals after the count' });
          continue;
        }
        add(pluralKey(one.value, other.value), true);
        i = other.end - 1;
      }
    }
  }
  return { keys, problems };
}

// ---- The native UI (C++ / Dear ImGui) --------------------------------------------------------
//
// AfxHookSource2/Filmmaker/Ui/** writes T("..."), TF("...", args), TN(n, "one", "other") and the
// identity marker TX("...") (UiText.h). TX marks a literal that is translated later: a struct
// table's label, a helper's tooltip argument. The collector reads the literals of all four. A call
// whose first argument is not a literal (T(var), T(row.label)) is legal in C++, because the text
// reached the variable through a TX literal, so it is skipped and is not a problem.
//
// It is a scanner, not a parser: it skips comments and character literals, joins adjacent string
// literals ("a" "b"), and decodes escapes the way the compiler does. \xNN is one byte, so a run
// such as "\xC2\xB7" is decoded as UTF-8 (the middle dot), not as two characters.
export const NATIVE_DIRS = ['AfxHookSource2/Filmmaker/Ui'];

// Files outside Ui/ whose English text the native UI shows. CameraPath.cpp raises the on-screen
// path notices with Notify("..."); MarkerHud draws them through T(), so each literal is a key.
export const NATIVE_EXTRA_FILES = [
  'AfxHookSource2/Filmmaker/Movie/CameraPath.cpp',
  'AfxHookSource2/Filmmaker/Movie/SceneKeyframeCatalog.cpp',   // the Scene keys labels and group titles (TX)
  'AfxHookSource2/Filmmaker/EffectNodes/EffectNodesMath.h',    // the Nodes graph's refused-wire reasons (TX)
];

export function nativeFiles() {
  const files = [];
  const walk = (dir) => {
    const abs = path.join(REPO, dir);
    if (!fs.existsSync(abs)) return;
    for (const ent of fs.readdirSync(abs, { withFileTypes: true }).sort((a, b) => (a.name < b.name ? -1 : 1))) {
      const rel = dir + '/' + ent.name;
      if (ent.isDirectory()) walk(rel);
      else if (/\.(cpp|h)$/.test(ent.name)) files.push(rel);
    }
  };
  for (const dir of NATIVE_DIRS) walk(dir);
  for (const f of NATIVE_EXTRA_FILES) if (fs.existsSync(path.join(REPO, f))) files.push(f);
  return files;
}

// One C++ string literal starting at src[at] === '"'. -> { value, end } or null. Bytes come from
// \xNN and octal escapes; everything else is appended as UTF-8 text, then the whole run is decoded.
function readCppString(src, at) {
  const bytes = [];
  const push = (text) => { for (const b of Buffer.from(text, 'utf8')) bytes.push(b); };
  let i = at + 1;
  for (; i < src.length; i++) {
    const ch = src[i];
    if (ch === '"') return { value: Buffer.from(bytes).toString('utf8'), end: i + 1 };
    if (ch === '\n') return null;
    if (ch !== '\\') { push(ch === '\r' ? '' : src.codePointAt(i) > 0xFFFF ? src.slice(i, ++i + 1) : ch); continue; }
    const next = src[++i];
    if (next === 'n') bytes.push(0x0A);
    else if (next === 't') bytes.push(0x09);
    else if (next === 'r') bytes.push(0x0D);
    else if (next === 'x') {
      let hex = '';
      while (/[0-9a-fA-F]/.test(src[i + 1] || '')) hex += src[++i];
      bytes.push(parseInt(hex || '0', 16) & 0xFF);
    } else if (next === 'u') { push(String.fromCodePoint(parseInt(src.substr(i + 1, 4), 16))); i += 4; }
    else if (next === 'U') { push(String.fromCodePoint(parseInt(src.substr(i + 1, 8), 16))); i += 8; }
    else if (/[0-7]/.test(next)) {
      let oct = next;
      while (oct.length < 3 && /[0-7]/.test(src[i + 1] || '')) oct += src[++i];
      bytes.push(parseInt(oct, 8) & 0xFF);
    } else push(next);
  }
  return null;
}

// "a" "b" (with comments or blank space between) is one literal. -> { value, end } or null.
function readCppLiteralRun(src, at) {
  let i = skipCppSpace(src, at);
  if (src[i] !== '"') return null;
  let value = '';
  for (;;) {
    const lit = readCppString(src, i);
    if (!lit) return null;
    value += lit.value;
    i = skipCppSpace(src, lit.end);
    if (src[i] !== '"') break;
  }
  return { value, end: i };
}

function skipCppSpace(src, i) {
  for (;;) {
    while (i < src.length && /\s/.test(src[i])) i++;
    if (src[i] === '/' && src[i + 1] === '/') { const nl = src.indexOf('\n', i); i = nl < 0 ? src.length : nl; continue; }
    if (src[i] === '/' && src[i + 1] === '*') { const e = src.indexOf('*/', i + 2); i = e < 0 ? src.length : e + 2; continue; }
    return i;
  }
}

// Skips the count argument of TN up to its top-level comma. -> index of the comma, or -1.
function skipCppExpression(src, at) {
  let depth = 0;
  for (let i = at; i < src.length; i++) {
    const ch = src[i];
    if (ch === '"') { const lit = readCppString(src, i); if (!lit) return -1; i = lit.end - 1; continue; }
    if (ch === "'") { i = skipCharLiteral(src, i) - 1; continue; }
    if (ch === '(' || ch === '[' || ch === '{') depth++;
    else if (ch === ')' || ch === ']' || ch === '}') { if (depth === 0) return -1; depth--; }
    else if (ch === ',' && depth === 0) return i;
  }
  return -1;
}

function skipCharLiteral(src, at) {
  for (let i = at + 1; i < src.length; i++) {
    if (src[i] === '\\') { i++; continue; }
    if (src[i] === "'" || src[i] === '\n') return i + 1;
  }
  return src.length;
}

// -> { keys: Map(key -> { plural, files:Set }), problems: [{file, line, text}] }
export function collectNative(files = nativeFiles()) {
  const keys = new Map();
  const problems = [];
  for (const file of files) {
    const src = fs.readFileSync(path.join(REPO, file), 'utf8');
    const add = (key, plural) => {
      if (!keys.has(key)) keys.set(key, { plural, files: new Set() });
      keys.get(key).files.add(file);
    };
    for (let i = 0; i < src.length; i++) {
      const ch = src[i];
      if (ch === '/' && src[i + 1] === '/') { i = src.indexOf('\n', i); if (i < 0) break; continue; }
      if (ch === '/' && src[i + 1] === '*') { i = src.indexOf('*/', i + 2) + 1; if (i <= 0) break; continue; }
      if (ch === '"') { const lit = readCppString(src, i); if (lit) i = lit.end - 1; continue; }
      if (ch === "'") { i = skipCharLiteral(src, i) - 1; continue; }
      if (ch !== 'T' && ch !== 'P' && ch !== 'N') continue;
      if (i > 0 && /[\w$.>:]/.test(src[i - 1])) continue;   // a name, a member (v.T, p->T) or a scope (Ui::T is the call)
      // Plural(n, one, other) in the render section is a thin wrapper over TN, so it reads like TN.
      // Notify("...") is CameraPath's on-screen notice, drawn through T() by MarkerHud.
      // PN(idx, "label", ...) and PB(idx, "label") are the Nodes parameter rows (NodesData.cpp); the label is
      // the second argument and Info() translates it.
      const name = ch === 'P' ? (src.startsWith('Plural', i) ? 'Plural' : src.startsWith('PN', i) ? 'PN' : src.startsWith('PB', i) ? 'PB' : '')
        : ch === 'N' ? (src.startsWith('Notify', i) ? 'Notify' : '')
        : src.startsWith('TN', i) ? 'TN' : src.startsWith('TF', i) ? 'TF' : src.startsWith('TX', i) ? 'TX' : 'T';
      if (!name) continue;
      const open = skipCppSpace(src, i + name.length);
      if (src[open] !== '(') continue;
      if (name === 'PN' || name === 'PB') {
        const comma = skipCppExpression(src, open + 1);
        const label = comma >= 0 ? readCppLiteralRun(src, comma + 1) : null;
        if (!label || !/[,)]/.test(src[label.end])) continue;   // the macro's own definition line
        add(label.value, false);
        i = label.end - 1;
      } else if (name !== 'TN' && name !== 'Plural') {
        const arg = readCppLiteralRun(src, open + 1);
        if (!arg || !/[,)]/.test(src[arg.end])) continue;   // T(var): the text came from a TX literal
        add(arg.value, false);
        i = arg.end - 1;
      } else {
        const comma = skipCppExpression(src, open + 1);
        const one = comma >= 0 ? readCppLiteralRun(src, comma + 1) : null;
        const other = one && src[one.end] === ',' ? readCppLiteralRun(src, one.end + 1) : null;
        if (!other || !/[,)]/.test(src[other.end])) continue;   // TN(n, oneVar, otherVar)
        add(pluralKey(one.value, other.value), true);
        i = other.end - 1;
      }
    }
  }
  return { keys, problems };
}

// The whole catalog: the Panorama scripts plus the native UI. A key both use is one entry.
export function collectAll() {
  const pano = collect();
  const native = collectNative();
  const keys = new Map(pano.keys);
  for (const [key, info] of native.keys) {
    if (!keys.has(key)) keys.set(key, { plural: info.plural, files: new Set() });
    for (const f of info.files) keys.get(key).files.add(f);
  }
  return { keys, problems: [...pano.problems, ...native.problems], native: native.keys };
}

export function placeholders(text) {
  return [...new Set(String(text).match(/\{\d\}/g) || [])].sort();
}

export function readTable(lang) {
  const file = path.join(LANG_DIR, lang + '.json');
  return fs.existsSync(file) ? JSON.parse(fs.readFileSync(file, 'utf8')) : null;
}
