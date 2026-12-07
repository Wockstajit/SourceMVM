#!/usr/bin/env node
// Screenshots the native UI mockup through headless Chrome (DevTools protocol over the WebSocket
// that ships with Node; no npm packages). It serves build/ui-mockup-native itself, opens the page at
// the wanted viewport size, sets layout, section and language through the page's exports, lets the
// UI settle for N frames, and writes one PNG per view.
//
//   node UiMockupNative/capture.mjs                                   Studio and Viewfinder, camera.path, 1920x1080 and 2560x1369
//   node UiMockupNative/capture.mjs --layout studio --section config.camera --size 1920x1080
//   node UiMockupNative/capture.mjs --language german --frames 60 --out some/dir
//   node UiMockupNative/capture.mjs --run "mirv_filmmaker camtl select 1"   (queued before the shot, repeatable)
//   node UiMockupNative/capture.mjs --flag look.sky=1 --tag sky        open a group or card (PanelCtx flag, repeatable)
//   node UiMockupNative/capture.mjs --value config.effects.card=2      set a PanelCtx value, e.g. the selected card (repeatable)
//   node UiMockupNative/capture.mjs --run "mirv_filmmaker mockup live on" --section config.bots --tag live
//                                                                     an offline private match: the test layout
//   node UiMockupNative/capture.mjs --list-flags                       print the flag and value ids each section drew
//   node UiMockupNative/capture.mjs --build                           build (incrementally) first
//
// Output: build/ui-mockup-native/captures/<layout>-<section>-<WxH>[-<language>][-<tag>].png
// Chrome is found through CHROME_EXE or the usual install folders (Edge works too).
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';
import { createServer } from 'node:http';
import { spawn } from 'node:child_process';
import { build, OUT } from './build-mockup.mjs';

const TYPES = { '.html': 'text/html', '.js': 'text/javascript', '.json': 'application/json', '.jpg': 'image/jpeg',
  '.png': 'image/png', '.wasm': 'application/wasm' };

function arg(name, fallback) {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 ? process.argv[i + 1] : fallback;
}
function args(name) {
  const out = [];
  process.argv.forEach((a, i) => { if (a === `--${name}`) out.push(process.argv[i + 1]); });
  return out;
}

function findChrome() {
  const candidates = [process.env.CHROME_EXE,
    'C:/Program Files/Google/Chrome/Application/chrome.exe',
    'C:/Program Files (x86)/Google/Chrome/Application/chrome.exe',
    path.join(os.homedir(), 'AppData/Local/Google/Chrome/Application/chrome.exe'),
    'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',
    'C:/Program Files/Microsoft/Edge/Application/msedge.exe'].filter(Boolean);
  const found = candidates.find((c) => fs.existsSync(c));
  if (!found) throw new Error('No Chrome or Edge found. Set CHROME_EXE to a browser executable.');
  return found;
}

function serve(root) {
  return new Promise((resolve) => {
    const server = createServer((req, res) => {
      const rel = decodeURIComponent(req.url.split('?')[0]).replace(/^\/+/, '') || 'index.html';
      const file = path.resolve(root, rel);
      if (path.relative(root, file).startsWith('..') || !fs.existsSync(file) || !fs.statSync(file).isFile()) { res.writeHead(404).end(); return; }
      res.writeHead(200, { 'Content-Type': TYPES[path.extname(file)] || 'application/octet-stream', 'Cache-Control': 'no-store' });
      fs.createReadStream(file).pipe(res);
    });
    server.listen(0, '127.0.0.1', () => resolve(server));
  });
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function waitForJson(url, tries = 100) {
  for (let i = 0; i < tries; i++) {
    try { const r = await fetch(url); if (r.ok) return await r.json(); } catch { /* not up yet */ }
    await sleep(100);
  }
  throw new Error(`Chrome did not answer at ${url}`);
}

class Cdp {
  constructor(ws) {
    this.ws = ws; this.id = 0; this.pending = new Map();
    ws.addEventListener('message', (e) => {
      const m = JSON.parse(e.data);
      if (m.id && this.pending.has(m.id)) {
        const { resolve, reject } = this.pending.get(m.id);
        this.pending.delete(m.id);
        if (m.error) reject(new Error(`${m.error.message}`)); else resolve(m.result);
      }
    });
  }
  send(method, params = {}) {
    const id = ++this.id;
    this.ws.send(JSON.stringify({ id, method, params }));
    return new Promise((resolve, reject) => this.pending.set(id, { resolve, reject }));
  }
  async eval(expression) {
    const r = await this.send('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true });
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
    return r.result.value;
  }
}

const SIZES = (arg('size') ? [arg('size')] : ['1920x1080', '2560x1369']);
const LAYOUTS = (arg('layout') ? [arg('layout')] : ['studio', 'viewfinder']);
const SECTIONS = (args('section').length ? args('section') : ['camera.path']);
const LANGUAGE = arg('language', 'english');
const FRAMES = Number(arg('frames', 45));
const RUNS = args('run');
const split = (s) => [s.slice(0, s.lastIndexOf('=')), s.slice(s.lastIndexOf('=') + 1)];
const FLAGS = args('flag').map(split).map(([id, v]) => [id, v !== '0' && v !== 'false' && v !== 'off']);
const VALUES = args('value').map(split).map(([id, v]) => [id, Number(v)]);
const TAG = arg('tag', '');
const LIST_FLAGS = process.argv.includes('--list-flags');
const OUT_DIR = path.resolve(arg('out', path.join(OUT, 'captures')));

if (process.argv.includes('--build')) await build();
if (!fs.existsSync(path.join(OUT, 'mockup.js'))) throw new Error('The mockup is not built. Run: node UiMockupNative/build-mockup.mjs');
fs.mkdirSync(OUT_DIR, { recursive: true });

const server = await serve(OUT);
const baseUrl = `http://127.0.0.1:${server.address().port}/index.html`;
const port = 9300 + Math.floor(Math.random() * 500);
const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'native-mockup-chrome-'));
const chrome = spawn(findChrome(), [`--remote-debugging-port=${port}`, `--user-data-dir=${profile}`, '--headless=new', '--no-first-run',
  '--no-default-browser-check', '--hide-scrollbars', '--disable-gpu-vsync', '--use-angle=swiftshader', '--enable-unsafe-swiftshader',
  '--ignore-gpu-blocklist', '--force-color-profile=srgb', 'about:blank'], { stdio: 'ignore', windowsHide: true });

const written = [];
try {
  const targets = await waitForJson(`http://127.0.0.1:${port}/json/list`);
  const page = targets.find((t) => t.type === 'page');
  const ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => { ws.addEventListener('open', resolve); ws.addEventListener('error', reject); });
  const cdp = new Cdp(ws);
  await cdp.send('Page.enable');
  await cdp.send('Runtime.enable');

  for (const size of SIZES) {
    const [w, h] = size.split('x').map(Number);
    await cdp.send('Emulation.setDeviceMetricsOverride', { width: w, height: h, deviceScaleFactor: 1, mobile: false });
    await cdp.send('Page.navigate', { url: `${baseUrl}?capture=1&w=${w}&h=${h}` });
    for (let i = 0; i < 300; i++) {
      if (await cdp.eval('!!(window.nativeMockup && window.nativeMockup.ready && window.nativeMockup.loaded)')) break;
      await sleep(100);
    }
    if (!(await cdp.eval('!!(window.nativeMockup && window.nativeMockup.ready)'))) throw new Error('The mockup did not start.');
    // The free-running loop stops: frames are driven by step(), so the software renderer idles between shots.
    await cdp.eval(`window.nativeMockup.auto(false); window.nativeMockup.language(${JSON.stringify(LANGUAGE)}); window.nativeMockup.resize(${w}, ${h}); window.nativeMockup.step(4, 16.667);`);
    for (const layout of LAYOUTS) {
      for (const section of SECTIONS) {
        const ok = await cdp.eval(`window.nativeMockup.layout(${JSON.stringify(layout)}); window.nativeMockup.open(${JSON.stringify(section)})`);
        if (!ok) console.warn(`Section ${section} is not registered; the shot shows whatever is up.`);
        for (const line of RUNS) await cdp.eval(`window.nativeMockup.run(${JSON.stringify(line)})`);
        for (const [id, on] of FLAGS) await cdp.eval(`window.nativeMockup.flag(${JSON.stringify(id)}, ${on})`);
        for (const [id, v] of VALUES) await cdp.eval(`window.nativeMockup.value(${JSON.stringify(id)}, ${v})`);
        await cdp.eval(`window.nativeMockup.step(${FRAMES}, 16.667)`);
        if (LIST_FLAGS) {
          console.log(`${layout} ${section} flags: ${JSON.stringify(await cdp.eval('window.nativeMockup.flags()'))}`);
          console.log(`${layout} ${section} values: ${JSON.stringify(await cdp.eval('window.nativeMockup.values()'))}`);
        }
        // The canvas's own pixels (the context keeps its drawing buffer), read back in 1 MB slices: a
        // reply of more than about 5 MB (a busy 2560x1369 PNG, whether from Page.captureScreenshot or
        // in one piece) never arrives over the DevTools socket.
        const length = await cdp.eval('(window.__shot = document.getElementById("canvas").toDataURL("image/png")).length');
        let dataUrl = '';
        for (let at = 0; at < length; at += 1 << 20) dataUrl += await cdp.eval(`window.__shot.slice(${at}, ${at + (1 << 20)})`);
        await cdp.eval('window.__shot = null');
        const name = `${layout}-${section}-${w}x${h}${LANGUAGE === 'english' ? '' : `-${LANGUAGE}`}${TAG ? `-${TAG}` : ''}.png`;
        const file = path.join(OUT_DIR, name);
        fs.writeFileSync(file, Buffer.from(dataUrl.slice(dataUrl.indexOf(',') + 1), 'base64'));
        written.push(file);
        const log = await cdp.eval('JSON.stringify(window.nativeMockup.log().filter(function (e) { return !e.by; }).map(function (e) { return e.line; }))');
        console.log(`${file}${JSON.parse(log).length ? `\n  unhandled lines: ${JSON.parse(log).join(' | ')}` : ''}`);
      }
    }
  }
  ws.close();
} finally {
  const exited = chrome.exitCode !== null ? Promise.resolve() : new Promise((r) => chrome.once('exit', r));
  chrome.kill();
  server.close();
  await Promise.race([exited, sleep(5000)]);
  // Chrome's helper processes can hold the profile a moment longer; a leftover temp folder is harmless.
  try { fs.rmSync(profile, { recursive: true, force: true, maxRetries: 10, retryDelay: 300 }); }
  catch { console.warn(`Could not remove the temporary Chrome profile ${profile}.`); }
}
console.log(`${written.length} capture(s) in ${OUT_DIR}`);
