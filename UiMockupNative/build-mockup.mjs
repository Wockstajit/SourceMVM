#!/usr/bin/env node
// Builds the CS2 native UI mockup: the engine-free UI C++ (AfxHookSource2/Filmmaker/Ui, never Ui/Host)
// plus ImGui, mockup-host.cpp, the renderer and the stand-ins, compiled to WebAssembly with Emscripten
// into build/ui-mockup-native/.
//
//   node UiMockupNative/build-mockup.mjs
//
// Incremental: every object is rebuilt only when its source or a header it includes (em++ writes the
// list with -MMD) is newer than the object, so a rebuild after one edit compiles one file and links.
//
// Emscripten is found through SOURCEMVM_EMSDK, then EMSDK, then %USERPROFILE%\emsdk. The fonts are
// CS2's own and are read from the CS2 install (SOURCEMVM_CS2_DIR, or Steam's library list) at build
// time and packed into the git-ignored output. The localization tables and the stand-in game picture
// are packed or copied the same way.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { execFile, execFileSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const HERE = import.meta.dirname;
export const ROOT = path.resolve(HERE, '..');
export const OUT = path.join(ROOT, 'build', 'ui-mockup-native');
const IMGUI = path.join(ROOT, 'Deps', 'release', 'imgui');
const FILMMAKER = path.join(ROOT, 'AfxHookSource2', 'Filmmaker');
const UI = path.join(FILMMAKER, 'Ui');
const LANG = path.join(FILMMAKER, 'Localization', 'lang');

// Everything the build reads, for the preview's change watcher.
export const SOURCE_DIRS = [UI, path.join(UI, 'Sections'), path.join(UI, 'Huds'), path.join(UI, 'Model'), HERE, path.join(HERE, 'standins')];

const FONTS = ['stratum2-regular.otf', 'stratum2-medium.otf', 'stratum2-bold.otf', 'stratum2_tf_medium.otf', 'stratum2_tf_bold.otf',
  'notosans-regular.ttf', 'notosans-bold.ttf', 'notosanssymbols-regular.ttf', 'notosansjp-regular.ttf', 'notosanskr-regular.ttf',
  'notosanssc-regular.ttf', 'notosanstc-regular.ttf', 'notosansthai-regular.ttf'];

export function findEmscripten() {
  const roots = [process.env.SOURCEMVM_EMSDK, process.env.EMSDK, path.join(os.homedir(), 'emsdk')].filter(Boolean);
  for (const root of roots) {
    for (const name of ['em++.exe', 'em++.bat', 'em++']) {
      const candidate = path.join(root, 'upstream', 'emscripten', name);
      if (fs.existsSync(candidate)) return candidate;
    }
  }
  throw new Error(`Emscripten not found (looked in ${roots.join(', ')}). Install emsdk or set SOURCEMVM_EMSDK.`);
}

// CS2's panorama fonts folder: SOURCEMVM_CS2_DIR, then every Steam library (what Automation/lib/
// steam_paths.py does).
export function findCs2Fonts() {
  const rel = path.join('game', 'csgo', 'panorama', 'fonts');
  const app = path.join('steamapps', 'common', 'Counter-Strike Global Offensive');
  const installs = [];
  if (process.env.SOURCEMVM_CS2_DIR) installs.push(process.env.SOURCEMVM_CS2_DIR);
  const steamRoots = [];
  for (const key of ['HKCU\\SOFTWARE\\Valve\\Steam', 'HKLM\\SOFTWARE\\WOW6432Node\\Valve\\Steam']) {
    for (const value of ['SteamPath', 'InstallPath']) {
      try {
        const text = execFileSync('reg', ['query', key, '/v', value], { encoding: 'utf8', windowsHide: true, stdio: ['ignore', 'pipe', 'ignore'] });
        const m = /REG_SZ\s+(.+)/.exec(text);
        if (m) steamRoots.push(m[1].trim().replace(/\//g, '\\'));
      } catch { /* not registered */ }
    }
  }
  steamRoots.push('C:\\Program Files (x86)\\Steam', 'C:\\Program Files\\Steam', 'D:\\Steam', 'D:\\SteamLibrary');
  const libraries = [];
  for (const root of steamRoots) {
    if (fs.existsSync(root)) libraries.push(root);
    try {
      const vdf = fs.readFileSync(path.join(root, 'steamapps', 'libraryfolders.vdf'), 'utf8');
      for (const m of vdf.matchAll(/"path"\s+"([^"]+)"/gi)) libraries.push(m[1].replace(/\\\\/g, '\\'));
    } catch { /* no vdf here */ }
  }
  for (const lib of libraries) installs.push(path.join(lib, app));
  for (const install of installs) {
    const dir = path.join(install, rel);
    // Current CS2 builds pack Stratum2 into stratum2.uifont, so Noto alone also marks the folder.
    if (fs.existsSync(path.join(dir, 'stratum2-regular.otf')) || fs.existsSync(path.join(dir, 'notosans-regular.ttf'))) return dir;
  }
  return null;
}

// The stand-in game picture: a local capture of Mirage. Game pixels stay out of git, so it is only
// ever copied into the ignored build output, from wherever this machine has one.
function findBackdrop() {
  const candidates = [
    process.env.SOURCEMVM_MOCKUP_BACKDROP,
    path.join(HERE, 'assets', 'backdrop.jpg'),
    path.join(ROOT, 'UiMockup', 'assets', 'backdrop.jpg'),
  ].filter(Boolean);
  try {
    const common = execFileSync('git', ['rev-parse', '--git-common-dir'], { cwd: ROOT, encoding: 'utf8', windowsHide: true, stdio: ['ignore', 'pipe', 'ignore'] }).trim();
    const main = path.dirname(path.resolve(ROOT, common));
    candidates.push(path.join(main, 'UiMockupNative', 'assets', 'backdrop.jpg'), path.join(main, 'UiMockup', 'assets', 'backdrop.jpg'));
  } catch { /* not a git checkout */ }
  return candidates.find((c) => fs.existsSync(c)) || null;
}

function listCpp(dir) {
  if (!fs.existsSync(dir)) return [];
  return fs.readdirSync(dir).filter((f) => f.endsWith('.cpp')).sort().map((f) => path.join(dir, f));
}

const COMPILE_FLAGS = ['-std=c++17', '-O2', '-Wall', '-Wno-unused-function', '-Wno-nontrivial-memaccess',
  `-DIMGUI_USER_CONFIG="${path.join(UI, 'UiImConfig.h').replace(/\\/g, '/')}"`,
  '-I', IMGUI, '-I', ROOT];

function run(tool, args, label) {
  return new Promise((resolve, reject) => {
    execFile(tool, args, { cwd: ROOT, windowsHide: true, maxBuffer: 64 << 20 }, (error, stdout, stderr) => {
      if (error) reject(new Error(`${label} failed:\n${stderr || stdout || error.message}`));
      else resolve(stderr);
    });
  });
}

// The files a .d file (make syntax, from -MMD) lists.
function readDeps(depFile) {
  let text;
  try { text = fs.readFileSync(depFile, 'utf8'); } catch { return null; }
  const joined = text.replace(/\\\r?\n/g, ' ');
  const colon = joined.indexOf(': ');
  if (colon < 0) return null;
  return joined.slice(colon + 2).match(/(?:\\ |[^\s])+/g)?.map((d) => d.replace(/\\ /g, ' ')) ?? [];
}

function upToDate(obj, depFile) {
  let objTime;
  try { objTime = fs.statSync(obj).mtimeMs; } catch { return false; }
  const deps = readDeps(depFile);
  if (!deps) return false;
  for (const d of deps) {
    try { if (fs.statSync(d).mtimeMs > objTime) return false; } catch { return false; }
  }
  return true;
}

async function pool(items, limit, worker) {
  const queue = [...items];
  const workers = Array.from({ length: Math.min(limit, queue.length) }, async () => {
    while (queue.length) await worker(queue.shift());
  });
  await Promise.all(workers);
}

function copyIfChanged(from, to) {
  const a = fs.readFileSync(from);
  if (fs.existsSync(to) && Buffer.compare(a, fs.readFileSync(to)) === 0) return false;
  fs.mkdirSync(path.dirname(to), { recursive: true });
  fs.writeFileSync(to, a);
  return true;
}

function writeIfChanged(file, text) {
  if (fs.existsSync(file) && fs.readFileSync(file, 'utf8') === text) return;
  fs.writeFileSync(file, text);
}

// languages.json (id and native name, for the page's picker) from the same list the game uses.
function languagesJson() {
  const header = fs.readFileSync(path.join(FILMMAKER, 'Localization', 'LocalizationLanguages.h'), 'utf8');
  const list = [...header.matchAll(/\{\s*"([a-z]+)",\s*"([^"]+)",\s*\d\s*\}/g)].map((m) => ({ id: m[1], name: m[2] }));
  return JSON.stringify(list);
}

// The Customize grid's pictures: the econ images of the items the Customize stand-in lists, read out
// of this machine's CS2 install by MapDataTool (`thumbs`) into the ignored build output, with
// thumbs/index.json pairing each stand-in item name with its picture's key. Game pixels never go into
// git. Without MapDataTool (SOURCEMVM_MAPDATATOOL, or a build under build/) or CS2 the tiles show their
// placeholders.
function findMapDataTool() {
  const candidates = [process.env.SOURCEMVM_MAPDATATOOL];
  const build = path.join(ROOT, 'build');
  if (fs.existsSync(build))
    for (const d of fs.readdirSync(build)) candidates.push(path.join(build, d, 'AfxHookSource2', 'Release', 'MapDataTool.exe'));
  return candidates.filter(Boolean).find((c) => fs.existsSync(c)) || null;
}

function cString(s) {
  // The stand-in's C escapes (\xC2\xB7) as UTF-8.
  const bytes = [];
  for (let i = 0; i < s.length; ++i) {
    if (s[i] === '\\' && s[i + 1] === 'x') { bytes.push(parseInt(s.substr(i + 2, 2), 16)); i += 3; }
    else if (s[i] === '\\') { bytes.push(s.charCodeAt(++i)); }
    else bytes.push(...Buffer.from(s[i], 'utf8'));
  }
  return Buffer.from(bytes).toString('utf8');
}

function syncThumbs(log) {
  const dir = path.join(OUT, 'thumbs');
  const standin = fs.readFileSync(path.join(HERE, 'standins', 'CustomizeStandin.cpp'), 'utf8');
  const names = new Set([...standin.matchAll(/^\s*\{\s*"((?:[^"\\]|\\.)*)",\s*"/gm)].map((m) => cString(m[1])));
  const catalog = fs.readFileSync(path.join(FILMMAKER, 'Cosmetics', 'CosmeticsCatalog.inc'), 'utf8');
  const index = {};
  for (const m of catalog.matchAll(/\["((?:[^"\\]|\\.)*)","(?:[^"\\]|\\.)*",\{[^}]*?"img":"([^"]+)"/g)) {
    const name = JSON.parse(`"${m[1]}"`);
    if (!names.has(name) || index[name]) continue;
    index[name] = (m[2].startsWith('econ/characters/') ? 'agent:' : '') + m[2];
  }
  // The Skybox tiles ask for "sky:<material>": the Look stand-in's skies.
  const look = fs.readFileSync(path.join(HERE, 'standins', 'LookStandin.cpp'), 'utf8');
  const skies = [...new Set([...look.matchAll(/"(materials\/skybox\/[^"]+\.vmat)"/g)].map((m) => m[1]))];
  const keys = [...new Set(Object.values(index))];
  const file = (k) => path.join(dir, k.replace(/[/:]/g, '_') + '.rgba');
  fs.mkdirSync(dir, { recursive: true });
  writeIfChanged(path.join(dir, 'index.json'), JSON.stringify(index));
  writeIfChanged(path.join(dir, 'images.json'), JSON.stringify([...keys, ...skies.map((s) => `sky:${s}`)]));
  const run = (command, missing, what) => {
    if (!missing.length) return;
    const tool = findMapDataTool();
    if (!tool) { log(`${what}: MapDataTool not found, ${missing.length} tiles show placeholders`); return; }
    const list = path.join(dir, `${command}.txt`);
    fs.writeFileSync(list, missing.join('\n'));
    try {
      const out = execFileSync(tool, [command, list, '--out', dir], { encoding: 'utf8', windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] });
      log(`${what}: ${out.trim()}`);
    } catch (e) {
      log(`${what}: ${String(e.stderr || e.message).trim().split('\n')[0]}`);
    }
  };
  run('thumbs', keys.filter((k) => !fs.existsSync(file(k))), 'Customize thumbnails');
  // MapDataTool names a sky's file after its material alone; the page asks for the "sky:" key's name.
  const skyMissing = skies.filter((s) => !fs.existsSync(file(`sky:${s}`)));
  run('skythumbs', skyMissing, 'Skybox thumbnails');
  for (const s of skyMissing) {
    const made = file(s);
    if (fs.existsSync(made)) fs.renameSync(made, file(`sky:${s}`));
  }
}

// The page and the files it fetches sit beside the WebAssembly, so build/ui-mockup-native/ is the
// whole site (served by preview.mjs and by the capture script).
function syncStatic(log) {
  fs.mkdirSync(OUT, { recursive: true });
  copyIfChanged(path.join(HERE, 'index.html'), path.join(OUT, 'index.html'));
  writeIfChanged(path.join(OUT, 'languages.json'), languagesJson());
  const backdrop = findBackdrop();
  if (backdrop) copyIfChanged(backdrop, path.join(OUT, 'backdrop.jpg'));
  syncThumbs(log);
  return backdrop;
}

export async function build({ log = console.log, force = false } = {}) {
  const started = Date.now();
  const emxx = findEmscripten();
  const obj = path.join(OUT, 'obj');
  fs.mkdirSync(obj, { recursive: true });
  const backdrop = syncStatic(log);

  // A change of flags rebuilds everything.
  const flagsStamp = JSON.stringify(COMPILE_FLAGS);
  const flagsFile = path.join(obj, 'flags.stamp');
  const flagsChanged = force || !fs.existsSync(flagsFile) || fs.readFileSync(flagsFile, 'utf8') !== flagsStamp;
  if (flagsChanged) for (const f of fs.readdirSync(obj)) if (f.endsWith('.o')) fs.rmSync(path.join(obj, f));

  const sources = [
    ...['imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp'].map((f) => path.join(IMGUI, f)),
    ...listCpp(UI), ...listCpp(path.join(UI, 'Sections')), ...listCpp(path.join(UI, 'Huds')),
    path.join(HERE, 'mockup-host.cpp'), path.join(HERE, 'mockup-render.cpp'), ...listCpp(path.join(HERE, 'standins')),
  ];
  const objectOf = (src) => path.join(obj, path.relative(ROOT, src).replace(/[\\/]/g, '__').replace(/\.cpp$/, '.o'));
  const stale = sources.filter((src) => !upToDate(objectOf(src), objectOf(src).replace(/\.o$/, '.d')));
  const workers = Math.max(1, os.cpus().length - 1);
  // Compile everything that is stale and report every failure at once, not only the first.
  const failures = [];
  await pool(stale, workers, async (src) => {
    const o = objectOf(src);
    try {
      await run(emxx, [...COMPILE_FLAGS, '-MMD', '-MF', o.replace(/\.o$/, '.d'), '-c', src, '-o', o], path.relative(ROOT, src));
    } catch (e) {
      try { fs.rmSync(o); } catch { /* never built */ }
      failures.push(e.message);
    }
  });
  fs.writeFileSync(flagsFile, flagsStamp);
  if (failures.length) throw new Error(`${failures.length} file(s) failed to compile:\n\n${failures.join('\n')}`);

  // Link only when something was compiled, or an output is missing, or the packed files changed.
  const fontsDir = findCs2Fonts();
  const fonts = fontsDir ? FONTS.filter((f) => fs.existsSync(path.join(fontsDir, f))) : [];
  if (!fontsDir) log('CS2 install not found: the mockup falls back to ImGui\'s font. Set SOURCEMVM_CS2_DIR.');
  else if (fonts.length < FONTS.length) log(`Missing from ${fontsDir}: ${FONTS.filter((f) => !fonts.includes(f)).join(', ')}`);
  const packStamp = JSON.stringify({ fonts: fonts.map((f) => [f, fs.statSync(path.join(fontsDir, f)).mtimeMs]),
    lang: fs.readdirSync(LANG).map((f) => [f, fs.statSync(path.join(LANG, f)).mtimeMs]) });
  const packFile = path.join(obj, 'pack.stamp');
  const packChanged = !fs.existsSync(packFile) || fs.readFileSync(packFile, 'utf8') !== packStamp;
  const outputs = ['mockup.js', 'mockup.wasm', 'mockup.data'].map((f) => path.join(OUT, f));
  const linkNeeded = stale.length > 0 || packChanged || outputs.some((f) => !fs.existsSync(f));
  if (linkNeeded) {
    const host = fs.readFileSync(path.join(HERE, 'mockup-host.cpp'), 'utf8');
    const exportsList = ['_main', '_malloc', '_free', ...new Set([...host.matchAll(/\b(mockup_[a-z_]+)\s*\(/g)].map((m) => `_${m[1]}`))];
    await run(emxx, [...sources.map(objectOf), '-O2', '-sMIN_WEBGL_VERSION=2', '-sMAX_WEBGL_VERSION=2', '-sALLOW_MEMORY_GROWTH=1',
      '-sENVIRONMENT=web', '-sSTACK_SIZE=2097152', `-sEXPORTED_FUNCTIONS=${exportsList.join(',')}`,
      '-sEXPORTED_RUNTIME_METHODS=ccall,cwrap,UTF8ToString,HEAPU8',
      ...fonts.flatMap((f) => ['--preload-file', `${path.join(fontsDir, f)}@/fonts/${f}`]),
      '--preload-file', `${LANG}@/lang`,
      '-o', path.join(OUT, 'mockup.js')], 'link');
    fs.writeFileSync(packFile, packStamp);
  }

  const stamp = { built: new Date().toISOString(), ms: Date.now() - started, compiled: stale.length, fonts: fonts.length, backdrop: !!backdrop };
  fs.writeFileSync(path.join(OUT, 'stamp.json'), JSON.stringify(stamp));
  log(`Native UI mockup built in ${(stamp.ms / 1000).toFixed(1)} s (${stale.length} of ${sources.length} files compiled${linkNeeded ? ', linked' : ''}).`);
  return stamp;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  build({ force: process.argv.includes('--force') }).catch((e) => { console.error(e.message); process.exitCode = 1; });
}
