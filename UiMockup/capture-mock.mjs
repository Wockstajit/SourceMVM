// Screenshots the mockup at a true 1920x1080 through headless Chrome, one PNG per view, so a shot
// can be laid next to a capture of the real game pixel for pixel.
//
//   node UiMockup/capture-mock.mjs                     # every view in VIEWS
//   node UiMockup/capture-mock.mjs filmmakergui        # only these
//   node UiMockup/capture-mock.mjs --out some/dir --port 8823
//
// It serves ui-mockup itself, so nothing has to be running first. Chrome is found via CHROME_EXE
// or the usual install locations.
//
// This mockup holds the surfaces Panorama still draws: the main menu (Demos tab, Workshop maps,
// custom resolution), the demo bar buttons, the easter eggs and onboarding. The in-demo editor is
// the native UI; review it in UiMockupNative.
import { createServer } from 'node:http';
import { spawn } from 'node:child_process';
import { readFile, mkdir, rm, readdir, stat } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import os from 'node:os';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, '..');

// name -> query string. The name is the PNG stem, which is also how a game capture is matched to it.
// Each entry is one thing worth looking at, not just one surface: the popups and the reported states
// are exactly the parts a static mockup gets wrong, so they each get their own shot.
const VIEWS = {
  demobar:                'surface=demobar',
  eastereggs:             'surface=eastereggs',
  onboarding:             'surface=onboarding',
  filmmakergui:           'surface=filmmakergui',
  downloaded_menu:       'surface=filmmakergui&aspect=1440&zoom=fit&click=pid:fm-tile-1',
  workshop_menu:         'surface=workshop&aspect=1440&zoom=fit',
  videoresolution:        'surface=videoresolution'
};

const MIME = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8', '.png': 'image/png', '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg', '.svg': 'image/svg+xml', '.webm': 'video/webm', '.mp4': 'video/mp4',
  '.woff2': 'font/woff2', '.woff': 'font/woff', '.ttf': 'font/ttf', '.otf': 'font/otf'
};

function findChrome() {
  if (process.env.CHROME_EXE && existsSync(process.env.CHROME_EXE)) return process.env.CHROME_EXE;
  const c = [
    'C:/Program Files/Google/Chrome/Application/chrome.exe',
    'C:/Program Files (x86)/Google/Chrome/Application/chrome.exe',
    'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',
    'C:/Program Files/Microsoft/Edge/Application/msedge.exe'
  ];
  for (const p of c) if (existsSync(p)) return p;
  throw new Error('No Chrome/Edge found. Set CHROME_EXE to a browser executable.');
}

function serve(port) {
  const srv = createServer(async (req, res) => {
    const url = new URL(req.url, 'http://x');
    const rel = decodeURIComponent(url.pathname).replace(/^\/+/, '') || 'index.html';
    const file = path.join(HERE, rel);
    if (!file.startsWith(HERE)) { res.writeHead(403).end(); return; }
    try {
      const buf = await readFile(file);
      const st = await stat(file).catch(() => null);
      res.writeHead(200, { 'content-type': MIME[path.extname(file).toLowerCase()] || 'application/octet-stream', 'cache-control': 'no-store',
        // The mockup polls this to reload a surface whose generated JS changed on disk.
        'last-modified': st ? st.mtime.toUTCString() : new Date(0).toUTCString() });
      res.end(buf);
    } catch { res.writeHead(404).end('not found'); }
  });
  return new Promise((ok, bad) => { srv.on('error', bad); srv.listen(port, '127.0.0.1', () => ok(srv)); });
}

// Chrome's --screenshot takes the shot when the page settles OR the virtual time budget runs out.
// The harness signals readiness through the title; --virtual-time-budget is the ceiling, not the
// plan, so it is set generously and the surfaces that finish early cost nothing.
function shoot(chrome, url, out, budgetMs) {
  const profile = path.join(os.tmpdir(), 'mvm-shot-' + Math.random().toString(36).slice(2));
  const args = [
    '--headless=new', '--disable-gpu', '--force-device-scale-factor=1',
    '--window-size=' + width + ',' + height, '--screenshot=' + out, '--virtual-time-budget=' + budgetMs,
    '--user-data-dir=' + profile, '--no-first-run', '--no-default-browser-check',
    '--autoplay-policy=no-user-gesture-required', '--allow-file-access-from-files',
    '--disable-features=CalculateNativeWinOcclusion', url
  ];
  if (!/[?&]surface=(workshop|filmmakergui)(?:&|$)/.test(url)) args.splice(2, 0, '--hide-scrollbars');
  return new Promise((ok) => {
    const p = spawn(chrome, args, { stdio: ['ignore', 'pipe', 'pipe'] });
    let err = '';
    p.stderr.on('data', (d) => { err += d; });
    p.on('close', (code) => { rm(profile, { recursive: true, force: true }).catch(() => {}); ok({ code, err }); });
  });
}

const argv = process.argv.slice(2);
let outDir = path.join(ROOT, 'Automation/output/ui-compare/mock');
let port = 8899, budget = 9000, width = 1920, height = 1080;
const want = [];
for (let i = 0; i < argv.length; i++) {
  if (argv[i] === '--out') outDir = path.resolve(argv[++i]);
  else if (argv[i] === '--port') port = Number(argv[++i]);
  else if (argv[i] === '--budget') budget = Number(argv[++i]);
  else if (argv[i] === '--width') width = Number(argv[++i]);
  else if (argv[i] === '--height') height = Number(argv[++i]);
  else want.push(argv[i]);
}
const names = want.length ? want.filter((n) => { if (VIEWS[n]) return true; console.error('unknown view: ' + n); return false; }) : Object.keys(VIEWS);

// --serve just holds the no-store static server open, which is what you want when driving the page
// by hand or from a debugger: the plain python -m http.server caches app.js and quietly serves a
// stale copy after an edit.
if (argv.includes('--serve')) {
  await serve(port);
  console.log('serving ui-mockup (no-store) on http://127.0.0.1:' + port + '  ->  open /index.html');
  await new Promise(() => {});
}

const chrome = findChrome();
await mkdir(outDir, { recursive: true });
const srv = await serve(port);
console.log('serving ui-mockup on http://127.0.0.1:' + port + '  ->  ' + outDir);

let bad = 0;
for (const name of names) {
  const url = `http://127.0.0.1:${port}/index.html?bare=1&${VIEWS[name]}`;
  const out = path.join(outDir, name + '.png');
  const t0 = Date.now();
  const r = await shoot(chrome, url, out, budget);
  const ok = existsSync(out);
  if (!ok) bad++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${name.padEnd(24)} ${String(Date.now() - t0).padStart(5)}ms  ${ok ? '' : r.err.split('\n').slice(-3).join(' ')}`);
}
srv.close();
const files = (await readdir(outDir)).filter((f) => f.endsWith('.png'));
console.log(`\n${files.length} PNG in ${outDir}${bad ? `  (${bad} failed)` : ''}`);
process.exit(bad ? 1 : 0);
