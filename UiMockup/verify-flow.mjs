#!/usr/bin/env node
// Drives the mockup the way a person would -- click a tile, press a button that opens a popup -- and
// asserts what the game would show. Headless, so it runs without a browser pane and can gate a change
// to the shim or the router.
//
//   node UiMockup/verify-flow.mjs
//
// Each case is a URL for compare.js (?cmd= sends console commands through the real router,
// ?click= presses controls, ?act= presses sidebar buttons) plus an assertion over the settled DOM
// and state that compare.js parks in the page. The mockup only holds what Panorama still draws
// (the main menu and its settings), so every case here is a menu flow.
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { readFile, rm, mkdir, writeFile } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const MIME = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json',
  '.png': 'image/png', '.jpg': 'image/jpeg', '.svg': 'image/svg+xml', '.webm': 'video/webm', '.woff2': 'font/woff2', '.ttf': 'font/ttf', '.otf': 'font/otf' };

function findChrome() {
  for (const p of [process.env.CHROME_EXE, 'C:/Program Files/Google/Chrome/Application/chrome.exe',
    'C:/Program Files (x86)/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe']) {
    if (p && existsSync(p)) return p;
  }
  throw new Error('No Chrome/Edge found. Set CHROME_EXE.');
}

function serve(port) {
  const srv = createServer(async (req, res) => {
    const rel = decodeURIComponent(new URL(req.url, 'http://x').pathname).replace(/^\/+/, '') || 'index.html';
    const file = path.join(HERE, rel);
    if (!file.startsWith(HERE)) { res.writeHead(403).end(); return; }
    if (process.argv.includes('--without-menu') && rel === 'shim/native-menu.js') {
      res.writeHead(200, { 'content-type': MIME['.js'] }).end('window.MvmNativeMenu={ready:async()=>{},tick:()=>{},commands:()=>[],model:()=>null};'); return;
    }
    if (process.argv.includes('--default-menu') && rel === 'generated/menu-fixture.json') { res.writeHead(404).end(); return; }
    let buf; try { buf = await readFile(file); } catch { res.writeHead(404).end(); return; }
    res.writeHead(200, { 'content-type': MIME[path.extname(file).toLowerCase()] || 'application/octet-stream', 'cache-control': 'no-store' });
    res.end(buf);
  });
  return new Promise((ok, bad) => { srv.on('error', bad); srv.listen(port, '127.0.0.1', () => ok(srv)); });
}

function dumpDom(chrome, url) {
  const profile = path.join(os.tmpdir(), 'mvm-flow-' + Math.random().toString(36).slice(2));
  return new Promise((ok) => {
    const p = spawn(chrome, ['--headless=new', '--disable-gpu', '--hide-scrollbars', '--window-size=1920,1080', '--dump-dom',
      '--virtual-time-budget=24000', '--user-data-dir=' + profile, '--no-first-run', url], { stdio: ['ignore', 'pipe', 'pipe'] });
    let out = ''; p.stdout.on('data', (d) => { out += d; });
    p.on('close', () => { rm(profile, { recursive: true, force: true }).catch(() => {}); ok(out); });
  });
}

function unescapeHtml(s) { return s.replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&amp;/g, '&'); }
function parsePre(html, id) {
  const m = new RegExp('<pre id="' + id + '"[^>]*>([\\s\\S]*?)<\\/pre>').exec(html);
  if (!m) return null;
  try { return JSON.parse(unescapeHtml(m[1])); } catch { return null; }
}
// A control's rendered text. A button's caption lives on a child Label, not on the button panel,
// so this gathers the whole subtree: the dump is a pre-order walk, so the subtree is the run of
// following rows with a greater depth.
function textOf(geom, pid) {
  for (const rows of Object.values(geom.roots || {})) {
    if (!rows) continue;
    const i = rows.findIndex((x) => x.id === pid);
    if (i < 0) continue;
    let t = rows[i].t || '';
    for (let k = i + 1; k < rows.length && rows[k].d > rows[i].d; k++) t += rows[k].t || '';
    return t.trim();
  }
  return null;
}

// A panel's visibility from the geometry dump: present, not display:none, and laid out.
function shown(geom, pid) {
  for (const rows of Object.values(geom.roots || {})) {
    if (!rows) continue;
    const r = rows.find((x) => x.id === pid);
    if (r) return r.v === 1 && r.w > 0 && r.h > 0;
  }
  return false;
}

const CASES = [];

const chrome = findChrome();
const menuFixturePath = path.join(HERE, 'generated/menu-fixture.json');
const menuFixture = JSON.parse(await readFile(!process.argv.includes('--default-menu') && existsSync(menuFixturePath) ? menuFixturePath : path.join(HERE, 'fixtures/menu-default.json'), 'utf8'));
const menuPlayer = menuFixture.demos.demos.find(d => d.index === 1).players.filter(p => p.team === 0).sort((a,b) => b.score-a.score)[1].name;
const menuMap = menuFixture.maps.find(m => menuFixture.tiles.some(t => String(t.id) === String(m.workshop_id) && t.modes.includes('deathmatch'))).name;
CASES.push(
  { name: 'menu: selecting a downloaded demo fills its native scoreboard', q: 'surface=filmmakergui&aspect=1440&click=pid:fm-tile-1', check: (g,s) => shown(g,'players-table-CT') && s.ui.menu.demos.demos.some(d=>d.index===1 && /anubis/.test(d.map)) && s.apis.includes('Filmmaker') },
  { name: 'menu: clicking a player updates the round performance title', q: 'surface=filmmakergui&click=pid:fm-tile-1|label:' + encodeURIComponent(menuPlayer), check: (g,s) => textOf(g,'id-mi-player-stats-title').includes(menuPlayer) },
  { name: 'menu: delete confirms and removes only one fixture demo', q: 'surface=filmmakergui&click=pid:fm-tile-1|pid:id-mi-delete|pid:NativeMenuConfirmOkay', check: (g,s) => s.ui.menuCommands.includes('hide 1') && !s.ui.menu.demos.demos.some(d=>d.index===1) },
  { name: 'menu: clear all confirms and displays the empty state', q: 'surface=filmmakergui&click=pid:FmClearAllBtn|pid:NativeMenuConfirmOkay', check: (g,s) => s.ui.menu.demos.demos.length===0 && shown(g,'FmEmptyMsg') },
  { name: 'menu: cancel keeps fixture demos', q: 'surface=filmmakergui&click=pid:FmClearAllBtn|pid:NativeMenuConfirmCancel', check: (g,s) => s.ui.menu.demos.demos.length>0 && !s.ui.menuCommands.includes('clearall') },
  { name: 'menu: hide-training control reaches the simulated host', q: 'surface=workshop&click=pid:MvmWsHide', check: (g,s) => s.ui.menuCommands.some(c=>/^ws hide [01]$/.test(c)) && shown(g,'MvmWorkshopFilters') },
  { name: 'menu: Workshop GO offers native game mode choices', q: 'surface=workshop&click=label:' + encodeURIComponent(menuMap) + '|pid:WorkshopGo', check: (g,s) => shown(g,'WorkshopModePopup') && shown(g,'WorkshopMode-deathmatch') && shown(g,'CancelButton') }
);
const port = Number(process.env.MVM_PORT || 8905);
const srv = await serve(port);
let failed = 0;
const selectedCases = process.argv[2] ? CASES.filter(c => c.name.includes(process.argv[2])) : CASES;
for (const c of selectedCases) {
  const html = await dumpDom(chrome, `http://127.0.0.1:${port}/index.html?bare=1&geom=1&watch=0&${c.q}`);
  const geom = parsePre(html, 'mvm-geom'), st = parsePre(html, 'mvm-state');
  let ok = false, why = '';
  if (!geom || !st) why = 'page never signalled ready';
  else { try { ok = !!c.check(geom, st); } catch (e) { why = String(e); } }
  if (!ok && !why) why = `surface=${st && st.surface} speed=${st && st.state.speed} log=${st && JSON.stringify(st.log)}`;
  if (!ok) {
    failed++;
    const dir = path.resolve(HERE, '../Automation/output/ui-flow'); await mkdir(dir, {recursive:true});
    await writeFile(path.join(dir,c.name.replace(/[^a-z0-9]+/gi,'-')+'.html'),html);
  }
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${c.name}${ok ? '' : '\n       ' + why}`);
}
srv.close();
console.log(failed ? `\n${failed} of ${selectedCases.length} failed` : `\nall ${selectedCases.length} flows behave like the game`);
process.exit(failed ? 1 : 0);
