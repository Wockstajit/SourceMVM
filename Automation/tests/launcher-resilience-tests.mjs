// What the launcher does when something goes wrong: PATH editing, stalled networks, CS2 already
// running, closing during work, a moved cs2.exe and readable errors. Runs the real modules and
// slices of main.cjs without Electron, CS2 or a connection, and never writes the PATH.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { createRequire } from 'node:module';
import { test } from 'node:test';
import vm from 'node:vm';

const require = createRequire(import.meta.url);
const launcher = new URL('../../SourceMovieMakerLauncher/', import.meta.url);
const { downloadToFile, fetchWithTimeout, plainReason } = require('../../SourceMovieMakerLauncher/electron/download-util.cjs');
const { createUpdateService } = require('../../SourceMovieMakerLauncher/electron/update-service.cjs');
const { errorMessage, failureSummary } = await import(new URL('src/errorMessage.ts', launcher));
const mainSource = fs.readFileSync(new URL('electron/main.cjs', launcher), 'utf8');

function slice(from, to) {
  const start = mainSource.indexOf(from);
  const end = mainSource.indexOf(to, start);
  assert.ok(start >= 0 && end > start, `${from} was not found in main.cjs`);
  return mainSource.slice(start, end);
}

function userPathScript(binDir) {
  const source = fs.readFileSync(new URL('electron/ffmpeg-tool.cjs', launcher), 'utf8');
  const context = vm.createContext({
    module: { exports: {} }, process: { env: {} },
    require: (name) => (name === 'electron' || name.startsWith('.') ? {} : require(name)),
  });
  vm.runInContext(source, context);
  return context.module.exports.userPathScript(binDir);
}

test('the PATH script edits the stored value and takes the folder literally', () => {
  const script = userPathScript("C:\\Users\\Ann O'Neil\\$env & \u2019x\\bin");
  assert.match(script, /^\$dir = 'C:\\Users\\Ann O''Neil\\\$env & \u2019\u2019x\\bin'$/m);
  assert.match(script, /GetValue\('Path', '', \[Microsoft\.Win32\.RegistryValueOptions\]::DoNotExpandEnvironmentNames\)/);
  assert.match(script, /\$kind = \[Microsoft\.Win32\.RegistryValueKind\]::ExpandString/);
  assert.match(script, /\$key\.GetValueKind\('Path'\)/);
  assert.match(script, /\$key\.SetValue\('Path', \$next, \$kind\)/);
  assert.match(script, /already-present/);
  // Running programs are told through a call that writes no value of its own.
  assert.match(script, /SetEnvironmentVariable\('SMVM_PATH_REFRESH', \$null, 'User'\)/);
  assert.doesNotMatch(script, /GetEnvironmentVariable\('Path'|SetEnvironmentVariable\('Path'/);
});

const response = (body) => ({ ok: true, headers: { get: () => '0' }, body });

test('a download that goes silent fails with a plain message; a slow one finishes', async () => {
  const folder = fs.mkdtempSync(path.join(os.tmpdir(), 'smvm-stall-'));
  const pause = (ms) => new Promise((done) => setTimeout(done, ms));
  try {
    let aborted = false;
    await assert.rejects(downloadToFile('https://example.invalid/a', path.join(folder, 'a'), {
      stallMs: 40,
      fetch: async (_url, init) => {
        init.signal.addEventListener('abort', () => { aborted = true; });
        return response((async function* stuck() { yield Buffer.from('x'); await new Promise(() => {}); }()));
      },
    }), /The download stopped responding\. Check your internet connection and try again\./);
    assert.equal(aborted, true);
    // No headers at all is the same failure.
    await assert.rejects(downloadToFile('https://example.invalid/b', path.join(folder, 'b'),
      { stallMs: 40, fetch: () => new Promise(() => {}) }), /stopped responding/);
    // Longer in total than the limit, never silent for that long.
    const slow = await downloadToFile('https://example.invalid/c', path.join(folder, 'c'), {
      stallMs: 200,
      fetch: async () => response((async function* trickle() {
        for (let i = 0; i < 5; i += 1) { await pause(60); yield Buffer.from('x'); }
      }())),
    });
    assert.equal(slow.bytes, 5);
  } finally { fs.rmSync(folder, { recursive: true, force: true }); }
});

test('a request whose answer or body never arrives times out', async () => {
  for (const fetch of [() => new Promise(() => {}), async () => ({ json: () => new Promise(() => {}) })]) {
    await assert.rejects(fetchWithTimeout(fetch, 'https://example.invalid', {}, (res) => res.json(), 30),
      /stopped responding/);
  }
  assert.equal(await fetchWithTimeout(async () => 'ok', 'u', {}, async (value) => value, 1000), 'ok');
});

function service(overrides) {
  const polls = [], calls = [];
  const created = createUpdateService({
    packaged: true, portable: false, automaticUpdates: () => false, canInstall: () => true,
    loadReleases: async () => [], prepareRuntime: async () => { calls.push('runtime'); },
    updater: {}, schedule: (fn) => { polls.push(fn); return polls.length; }, ...overrides,
  });
  return { service: created, polls, calls };
}

test('CS2 running: the status says so and the check repeats once it has closed', async () => {
  let running = true;
  const f = service({ canInstall: () => !running, isGameRunning: async () => running });
  const blocked = await f.service.check();
  assert.equal(blocked.state, 'waiting');
  assert.match(blocked.message, /^CS2 IS RUNNING/);
  assert.equal(blocked.launchAllowed, false);
  assert.deepEqual(f.calls, []);
  assert.equal(f.polls.length, 1);
  await f.polls.shift()();
  assert.equal(f.service.getStatus().state, 'waiting');
  assert.equal(f.polls.length, 1);
  running = false;
  await f.polls.shift()();
  await f.service.check();
  assert.equal(f.service.getStatus().state, 'ready');
  assert.equal(f.polls.length, 0);
});

test('a first install with no network says why there is no runtime', async () => {
  const f = service({
    automaticUpdates: () => true,
    loadReleases: async () => { throw new Error('net::ERR_INTERNET_DISCONNECTED'); },
    prepareRuntime: async () => { throw Object.assign(new Error('No runtime.'), { needsDownload: true }); },
  });
  const result = await f.service.check();
  assert.equal(result.state, 'error');
  assert.match(result.message, /could not be downloaded: there is no internet connection\. Retry UPDATES/);
  assert.equal(plainReason(new Error('Disk quota.')), 'Disk quota');
});

function launchHandler(found) {
  const handlers = new Map();
  let launches = 0;
  const context = vm.createContext({
    app: { isPackaged: false }, path: { resolve: (...parts) => parts.join('/') }, __dirname: '.',
    blenderExporting: false, launchInProgress: false, settings: {},
    ipcMain: { on() {}, handle: (name, fn) => handlers.set(name, fn) },
    updateService: { assertCanLaunch() {} }, saveSettings: (next) => next,
    findCs2Processes: async () => found,
    launchWithSettings: async () => { launches += 1; return { ok: true }; },
  });
  vm.runInContext(slice('function registerIpc()', '\nasync function runHeadless') + '\nregisterIpc();', context);
  return { launch: () => handlers.get('cs2:launch')(null, {}), context, launches: () => launches };
}

test('GO refuses while CS2 is already running, and not when the process list fails', async () => {
  const busy = launchHandler({ ids: [42] });
  await assert.rejects(busy.launch(), /CS2 is already running\. Close it, then press GO\./);
  assert.equal(busy.launches(), 0);
  assert.equal(busy.context.launchInProgress, false);
  const unknown = launchHandler({ error: 'tasklist blocked' });
  await unknown.launch();
  assert.equal(unknown.launches(), 1);
});

// closeWarning/guardWindowClose from main.cjs with a stand-in window and message box.
function closing(state, choice = 0) {
  const handlers = {}, writes = [];
  let quits = 0, boxes = 0;
  const context = vm.createContext({
    updateService: { getStatus: () => ({ state: 'ready' }) },
    blenderExporting: false, launchInProgress: false, installsRunning: 0, payloadBusy: false,
    exportCancelFile: '', ...state,
    fs: { writeFileSync: (file) => writes.push(file) },
    app: { quit: () => { quits += 1; } },
    dialog: { showMessageBox: async () => { boxes += 1; return { response: choice }; } },
  });
  vm.runInContext(slice('function closeWarning()', '// The window only ever shows'), context);
  context.guardWindowClose({ on: (name, fn) => { handlers[name] = fn; } });
  const close = async () => {
    let prevented = false;
    handlers.close({ preventDefault: () => { prevented = true; } });
    await new Promise((done) => setImmediate(done));
    return prevented;
  };
  return { close, handlers, writes, quits: () => quits, boxes: () => boxes };
}

test('closing asks only while something is running, and confirming cancels the export', async () => {
  const idle = closing({});
  assert.equal(await idle.close(), false);
  assert.equal(idle.boxes(), 0);

  const keep = closing({ blenderExporting: true, exportCancelFile: 'marker' }, 0);
  assert.equal(await keep.close(), true);
  assert.equal(keep.quits(), 0);
  assert.deepEqual(keep.writes, []);

  const quit = closing({ blenderExporting: true, exportCancelFile: 'marker' }, 1);
  assert.equal(await quit.close(), true);
  assert.equal(quit.quits(), 1);
  assert.deepEqual(quit.writes, ['marker']);
  assert.equal(await quit.close(), false);

  for (const state of [{ launchInProgress: true }, { installsRunning: 1 }, { payloadBusy: true }]) {
    assert.equal(await closing(state).close(), true);
  }
  // The updater closes the window itself.
  const updating = closing({ payloadBusy: true, updateService: { getStatus: () => ({ state: 'installing' }) } });
  assert.equal(await updating.close(), false);
});

test('a Windows shutdown cancels the export without a question', async () => {
  const f = closing({ blenderExporting: true, exportCancelFile: 'marker' });
  f.handlers['session-end']();
  assert.deepEqual(f.writes, ['marker']);
  assert.equal(await f.close(), false);
  assert.equal(f.boxes(), 0);
});

test('the window cannot navigate away or open windows', () => {
  const context = vm.createContext({});
  vm.runInContext(slice('function lockNavigation(contents)', '/**'), context);
  let navigate, open;
  context.lockNavigation({
    on: (_name, fn) => { navigate = fn; }, getURL: () => 'file:///app/index.html',
    setWindowOpenHandler: (fn) => { open = fn; },
  });
  const blocked = (url) => {
    let prevented = false;
    navigate({ preventDefault: () => { prevented = true; } }, url);
    return prevented;
  };
  assert.equal(blocked('file:///C:/dropped.txt'), true);
  assert.equal(blocked('https://example.invalid'), true);
  assert.equal(blocked('file:///app/index.html'), false);
  assert.equal(open({ url: 'https://example.invalid' }).action, 'deny');
});

test('a saved cs2.exe that no longer exists is detected again', () => {
  const folder = fs.mkdtempSync(path.join(os.tmpdir(), 'smvm-cs2-'));
  try {
    const moved = path.join(folder, 'cs2.exe');
    fs.writeFileSync(path.join(folder, 'launcher.json'), JSON.stringify({ cs2Exe: path.join(folder, 'gone', 'cs2.exe') }));
    let detected = moved;
    const context = vm.createContext({
      fs, path, settings: null, detectCs2Exe: () => detected, app: { getPath: () => folder },
    });
    vm.runInContext(slice('function defaultSettings()', '// ---- Workshop Tools')
      + slice('function configPath()', 'function saveSettings('), context);
    assert.equal(context.loadSettings().cs2Exe, moved);
    detected = '';
    assert.equal(context.loadSettings().cs2Exe, path.join(folder, 'gone', 'cs2.exe'));
  } finally { fs.rmSync(folder, { recursive: true, force: true }); }
});

test('errors lose the IPC wrapper, and long tool output gets a one-line summary', () => {
  assert.equal(errorMessage(new Error("Error invoking remote method 'cs2:launch': Error: CS2 is busy")), 'CS2 is busy');
  assert.equal(errorMessage(new Error("Error invoking remote method 'x:y': TypeError: bad")), 'bad');
  assert.deepEqual(failureSummary('Choose a new Blender file.'), { summary: 'Choose a new Blender file.', detail: '' });
  const python = 'Traceback (most recent call last):\n  File "a.py", line 1\nRuntimeError: no map';
  assert.deepEqual(failureSummary(python), { summary: 'RuntimeError: no map', detail: python });
  const shell = 'C:\\x\\export-blender-take.ps1 : CS2 did not start.\nAt C:\\x:1 char:1';
  assert.equal(failureSummary(shell).summary, 'CS2 did not start.');
  // What the export script really prints: Python's own error first, then PowerShell's, wrapped.
  const record = 'At C:\\x\\export.ps1:90 char:3\n+   throw "..."\n    + FullyQualifiedErrorId : Blender failed';
  assert.equal(failureSummary(`${python}\nBlender failed to import C:\\takes\\take0001.\n${record}`).summary, 'RuntimeError: no map');
  assert.equal(failureSummary(`C:\\Blender 4.5\\blender.exe is Blender\n4.5. Install 5.0 or newer.\n${record}`).summary,
    'C:\\Blender 4.5\\blender.exe is Blender 4.5. Install 5.0 or newer.');
});
