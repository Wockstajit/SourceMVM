const {
  app,
  BrowserWindow,
  dialog,
  ipcMain,
  protocol,
  net,
  screen,
  shell,
} = require('electron');
const { autoUpdater } = require('electron-updater');
const fs = require('node:fs');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { execFileSync } = require('node:child_process');
const runtimePayload = require('./runtime-payload.cjs');
const ffmpegTool = require('./ffmpeg-tool.cjs');
const dlssTool = require('./dlss-tool.cjs');
const { createUpdateService } = require('./update-service.cjs');
const { findCs2Processes, installBlocker } = require('./cs2-process.cjs');
const { writeJsonAtomic, plainReason } = require('./download-util.cjs');
const { runLaunchHost } = require('./launch-host.cjs');
const blender = require('./blender-export.cjs');
const { resetSavesIfNeeded, SAVE_EPOCH } = require('./save-reset.cjs');

const APP_NAME = 'SourceMovieMaker';
const STEAM_REGISTRY_KEY = 'HKLM\\SOFTWARE\\WOW6432Node\\Valve\\Steam';

let mainWindow = null;
let settings = null;
let launchedCs2ProcessId = 0;
let startupWatchPending = false;
let launchInProgress = false;
let blenderExporting = false;
let exportCancelFile = '';
let updateService = null;
let cachedSteamInstallPath = null;
// PIDs last confirmed as cs2.exe by findCs2Processes(). Checking a live PID in-process avoids
// spawning tasklist.exe every 5 s while the updater waits for CS2 to exit.
const OBSERVED_PID_REVERIFY_MS = 120000;
let observedCs2Pids = [];
let observedCs2VerifiedAt = 0;
const CS2_WATCH_INTERVAL_MS = 3000;
let cs2WatchTimer = null;
let cs2WatchActive = false;
// What closing the window would cut short, besides a launch or an export: installs the user
// started (installsRunning) and the runtime install a start or update check runs (payloadBusy).
let installsRunning = 0;
let payloadBusy = false;

protocol.registerSchemesAsPrivileged([
  {
    scheme: 'smvm-media',
    privileges: {
      standard: true,
      secure: true,
      supportFetchAPI: true,
      stream: true,
      bypassCSP: true,
    },
  },
]);

app.setAppUserModelId('com.sourcemvm.launcher');
app.setName(APP_NAME);

// ---- Portable build --------------------------------------------------------------------------
// Two ways to run portable. electron-builder's portable target sets PORTABLE_EXECUTABLE_DIR to the
// folder the single-file exe was run from. The portable zip (scripts/build-portable-zip.ps1) is
// the unpacked app plus an empty portable.flag beside the exe. Either way we keep settings and the
// downloaded runtime next to the exe instead of in %APPDATA%, so the whole thing really does
// travel on a USB stick -- which is the only reason to ship a portable build at all.
function portableFolder() {
  if (process.env.PORTABLE_EXECUTABLE_DIR) return process.env.PORTABLE_EXECUTABLE_DIR;
  if (!app.isPackaged) return '';
  const folder = path.dirname(process.execPath);
  return fs.existsSync(path.join(folder, 'portable.flag')) ? folder : '';
}
const portableDir = portableFolder();
const isPortable = Boolean(portableDir);
if (isPortable) {
  // app.setPath is documented to throw for a missing folder, and a fresh zip extraction has none.
  const dataDir = path.join(portableDir, 'SourceMovieMaker-data');
  fs.mkdirSync(dataDir, { recursive: true });
  app.setPath('userData', dataDir);
}

function defaultSettings() {
  return { ...baseSettings(), cs2Exe: detectCs2Exe() || '' };
}

// The defaults without finding cs2.exe, which spawns reg.exe and reads every Steam library. Saving
// runs on every settings change and only needs the keys and their fallbacks.
function baseSettings() {
  return {
    cs2Exe: '',
    runtimeRoot: '',
    hookDllPath: '',
    injectorPath: '',
    mmcfgEnabled: false,
    mmcfg: '',
    devMode: false,
    customLaunchOptions: '-console +sv_lan 1',
    // A manually chosen ffmpeg.exe. Empty means "detect": managed install, PATH, winget, choco.
    ffmpegPath: '',
    // DLSS 5 through ReShade, started from the launcher's private CS2 copy (dlss-tool.cjs). Off
    // means Steam's own cs2.exe, which never has ReShade beside it.
    dlss5Enabled: false,
    // The first-launch "install DLSS 5?" question has been answered (yes or no), so it is not
    // asked again. A self-contained build asks it; the downloadable one has nothing to install.
    dlssPromptAnswered: false,
    // Check the update server on every start (launcher update, runtime hotfix, payload). Off by
    // default: the launcher contacts nothing on its own, and GO works without internet. The
    // UPDATES button still checks once when pressed.
    autoUpdate: false,
  };
}

// ---- Workshop Tools ("dev mode") -------------------------------------------------------------
// Dev mode launches CS2 the way Steam's own "Counter-Strike 2 Workshop Tools" entry does, so the
// tools/asset pipeline is available in the session. Two flags, both load-bearing:
//
//   -tools  what actually starts the toolframework.
//   -dx11   engine2 picks between rendersystemdx11 / rendersystemvulkan / rendersystemempty, and
//           Steam's own tools entry passes -vulkan. Vulkan would bypass EVERY D3D11 hook this
//           project owns, so dev mode pins DX11. Do not "modernise" this to -vulkan.
//
// Kept identical to Automation/launch/launch-cs2-tools.ps1, the agent-facing entry point for the
// same mode. If one changes, change both.
const WORKSHOP_TOOLS_APP_ID = 2279721;

// The DLC installs into the SAME directory as the base game, so there is no separate folder to
// look for -- whether the tool binaries are on disk is the only reliable local check.
function workshopToolsProbePaths(cs2Exe) {
  if (!cs2Exe) return [];
  // cs2.exe lives at <install>/game/bin/win64/cs2.exe
  const installDir = path.resolve(path.dirname(cs2Exe), '..', '..', '..');
  return [
    path.join(installDir, 'game', 'bin', 'win64', 'tools', 'hammer.dll'),
    path.join(installDir, 'game', 'bin', 'win64', 'csgocfg.exe'),
  ];
}

function workshopToolsStatus(cs2Exe) {
  const probes = workshopToolsProbePaths(cs2Exe);
  // No cs2.exe yet: report "not installed" but flag it as unknown, so the UI can say "pick CS2
  // first" instead of accusing the user of missing a DLC we never actually looked for.
  if (probes.length === 0) {
    return { installed: false, unknown: true, missing: [], appId: WORKSHOP_TOOLS_APP_ID };
  }
  const missing = probes.filter((candidate) => !fs.existsSync(candidate));
  return {
    installed: missing.length === 0,
    unknown: false,
    missing,
    appId: WORKSHOP_TOOLS_APP_ID,
  };
}

function isProcessRunning(processId) {
  if (!processId) return false;
  try {
    process.kill(processId, 0);
    return true;
  } catch {
    if (launchedCs2ProcessId === processId) launchedCs2ProcessId = 0;
    return false;
  }
}

function configPath() {
  return path.join(app.getPath('userData'), 'launcher.json');
}

function sanitizeSettings(raw, defaults) {
  const result = { ...defaults };
  if (!raw || typeof raw !== 'object') return result;
  for (const key of Object.keys(defaults)) {
    if (Object.prototype.hasOwnProperty.call(raw, key) && typeof raw[key] === typeof defaults[key]) {
      result[key] = raw[key];
    }
  }
  return result;
}

function loadSettings() {
  const defaults = baseSettings();
  let current;
  try {
    const saved = JSON.parse(fs.readFileSync(configPath(), 'utf8'));
    // Only current keys with matching types survive, so dropped or malformed values never break launch.
    current = sanitizeSettings(saved, defaults);
  } catch {
    current = { ...defaults };
  }
  // A saved path goes stale when the Steam library moves. Keep it only if nothing else is found,
  // so the window can still show which file is missing.
  if (!current.cs2Exe || !fs.existsSync(current.cs2Exe)) current.cs2Exe = detectCs2Exe() || current.cs2Exe;
  return current;
}

function saveSettings(next) {
  const defaults = baseSettings();
  settings = sanitizeSettings(next, defaults);
  if (!(next && Object.prototype.hasOwnProperty.call(next, 'cs2Exe') && typeof next.cs2Exe === 'string')) {
    settings.cs2Exe = detectCs2Exe() || '';
  }
  writeJsonAtomic(configPath(), settings);
  return settings;
}

function readSteamInstallPath() {
  if (cachedSteamInstallPath !== null) return cachedSteamInstallPath;
  const queries = [
    [STEAM_REGISTRY_KEY, 'InstallPath'],
    ['HKCU\\Software\\Valve\\Steam', 'SteamPath'],
  ];
  for (const [key, valueName] of queries) {
    try {
      const output = execFileSync(
        'reg.exe',
        ['query', key, '/v', valueName],
        { encoding: 'utf8', windowsHide: true },
      );
      const match = output.match(new RegExp(`${valueName}\\s+REG_SZ\\s+(.+)`, 'i'));
      if (match) {
        const normalized = match[1].trim().replaceAll('/', '\\');
        if (normalized) {
          cachedSteamInstallPath = normalized;
          return cachedSteamInstallPath;
        }
      }
    } catch {
      // Steam may be installed outside this registry location.
    }
  }
  cachedSteamInstallPath = 'C:\\Program Files (x86)\\Steam';
  return cachedSteamInstallPath;
}

function steamLibraries(steamPath) {
  const result = [steamPath];
  const vdfPath = path.join(steamPath, 'steamapps', 'libraryfolders.vdf');
  try {
    const vdf = fs.readFileSync(vdfPath, 'utf8');
    for (const match of vdf.matchAll(/"path"\s+"([^"]+)"/gi)) {
      const library = match[1].replaceAll('\\\\', '\\');
      if (!result.includes(library)) result.push(library);
    }
  } catch {
    // A missing libraryfolders.vdf is normal on a fresh Steam install.
  }
  return result;
}

function detectCs2Exe() {
  const candidates = [];
  for (const library of steamLibraries(readSteamInstallPath())) {
    candidates.push(path.join(
      library,
      'steamapps',
      'common',
      'Counter-Strike Global Offensive',
      'game',
      'bin',
      'win64',
      'cs2.exe',
    ));
  }
  return candidates.find((candidate) => fs.existsSync(candidate)) || '';
}

// The launcher runs exactly what an end user runs: the runtime CHECK FOR UPDATES installed under
// userData. It never searches a repository build tree. A developer who wants a local build in the
// launcher sets RUNTIME FOLDER explicitly; automation passes --hook/--injector itself.
function runtimeCandidate(relativePath, configuredRoot) {
  const payloadRuntime = runtimePayload.installedRuntimeDir();
  const candidates = [
    ...(configuredRoot ? [path.join(configuredRoot, relativePath)] : []),
    ...(payloadRuntime ? [path.join(payloadRuntime, relativePath)] : []),
  ];
  return candidates.find((candidate) => fs.existsSync(candidate))
    || candidates[0]
    || path.join(runtimePayload.payloadRoot(), 'runtime', relativePath);
}

function startupMountCandidates(current) {
  const candidates = [];
  if (current.mmcfgEnabled && current.mmcfg) candidates.push(current.mmcfg);
  if (current.runtimeRoot) {
    candidates.push(path.resolve(current.runtimeRoot, '..', 'fx', 'source_mvm_fx'));
    candidates.push(path.join(current.runtimeRoot, 'fx', 'source_mvm_fx'));
  }
  // The FX pack installed by CHECK FOR UPDATES.
  const payloadFx = runtimePayload.installedFxDir();
  if (payloadFx) candidates.push(payloadFx);
  return [...new Set(candidates)];
}

function startupMountPath(current) {
  const candidates = startupMountCandidates(current);
  return candidates.find((candidate) => fs.existsSync(candidate)) || '';
}

function hostPath() {
  const candidates = [
    path.join(process.resourcesPath, 'host', 'SourceMovieMakerHost.exe'),
    path.resolve(__dirname, '..', 'host', 'build', 'SourceMovieMakerHost.exe'),
  ];
  return candidates.find((candidate) => fs.existsSync(candidate)) || candidates[0];
}

function introVideoPath() {
  const candidates = [
    path.join(process.resourcesPath, 'media', 'source-mvm-intro.mp4'),
    path.resolve(__dirname, '..', 'public', 'source-mvm-intro.mp4'),
    path.resolve(__dirname, '..', 'renderer-dist', 'source-mvm-intro.mp4'),
  ];
  return candidates.find((candidate) => fs.existsSync(candidate)) || '';
}

function introVideoUrl() {
  return 'smvm-media://intro';
}

function registerMediaProtocol() {
  protocol.handle('smvm-media', async () => {
    const filePath = introVideoPath();
    if (!filePath) {
      return new Response('Intro video missing', { status: 404 });
    }
    return net.fetch(pathToFileURL(filePath).href);
  });
}

function buildCommandLine(current) {
  let commandLine = '-steam -insecure';
  // Dev mode first, so it reads like Steam's own tools entry and so anything the user puts in
  // customLaunchOptions still lands after it (their override wins -- but the launcher itself
  // never chooses Vulkan; see WORKSHOP_TOOLS_APP_ID above for why).
  if (current.devMode) commandLine += ' -tools -dx11';
  if (current.mmcfgEnabled) commandLine += ' -afxDisableSteamStorage';
  if (current.customLaunchOptions) commandLine += ` ${current.customLaunchOptions.trim()}`;
  if (!/(?:^|\s)-netconport(?:\s|$)/i.test(commandLine)) commandLine += ' -netconport 29010';
  return commandLine;
}

function environmentFor(current) {
  const env = { ...process.env };
  const steamPath = readSteamInstallPath();
  env.SteamPath = steamPath;
  env.SteamClientLaunch = '1';
  env.SteamGameId = '730';
  env.SteamAppId = '730';
  env.SteamOverlayGameId = '730';
  const startupMount = startupMountPath(current);
  if (startupMount) env.USRLOCALCSGO = startupMount;
  else delete env.USRLOCALCSGO;
  // The installed hook runs from userData, so it cannot find the bundled Blender scripts by itself.
  if (app.isPackaged && !env.SOURCEMVM_REPO) env.SOURCEMVM_REPO = process.resourcesPath;
  return env;
}

function argValue(argv, ...names) {
  for (let index = 0; index < argv.length; index += 1) {
    if (names.includes(argv[index])) return argv[index + 1] || '';
  }
  return '';
}

function cliSettings(argv) {
  const current = { ...settings };
  const cs2Exe = argValue(argv, '--cs2', '--cs2-exe', '-cs2Exe', '-programPath');
  const hook = argValue(argv, '--hook', '--hook-dll', '-hookDllPath');
  const injector = argValue(argv, '--injector', '-injectorPath');
  const commandLine = argValue(argv, '--cmd-line', '-cmdLine');
  const mmcfg = argValue(argv, '--mmcfg', '-mmcfg');
  const envValues = [];
  for (let index = 0; index < argv.length; index += 1) {
    if (argv[index] === '--env' || argv[index] === '-addEnv') {
      if (argv[index + 1]) envValues.push(argv[index + 1]);
      index += 1;
    }
  }
  // Explicit both ways, so a headless run can force dev mode ON for a tools session or OFF for a
  // normal render without depending on whatever the GUI last saved.
  if (argv.includes('--dev') || argv.includes('--dev-mode')) current.devMode = true;
  if (argv.includes('--no-dev') || argv.includes('--no-dev-mode')) current.devMode = false;
  if (cs2Exe) current.cs2Exe = cs2Exe;
  if (hook) current.hookDllPath = hook;
  if (injector) current.injectorPath = injector;
  if (mmcfg) {
    current.mmcfgEnabled = true;
    current.mmcfg = mmcfg;
  }
  return { current, commandLine, envValues };
}

// ---- Where things actually are -----------------------------------------------------------
// The UI shows "Automatic" for anything not explicitly overridden, which is honest but useless
// when you want to know WHICH file is about to be injected. This reports the path each setting
// really resolves to, so the drawer can show it and offer to open it.

function pathEntry(target, kind, overridden) {
  return {
    path: target || '',
    kind,
    overridden: Boolean(overridden),
    exists: Boolean(target) && fs.existsSync(target),
  };
}

function resolvedPaths(current) {
  const active = current || settings || defaultSettings();
  const hook = active.hookDllPath
    || runtimeCandidate(path.join('x64', 'AfxHookSource2.dll'), active.runtimeRoot);
  const injector = active.injectorPath
    || runtimeCandidate(path.join('x64', 'injector.exe'), active.runtimeRoot);
  // The runtime root is the folder two levels above the hook (<root>/x64/AfxHookSource2.dll),
  // which is what the user would actually want opened.
  const runtimeRoot = active.runtimeRoot
    || (hook ? path.dirname(path.dirname(hook)) : '');

  return {
    cs2Exe: pathEntry(active.cs2Exe, 'file', Boolean(active.cs2Exe)),
    runtimeRoot: pathEntry(runtimeRoot, 'directory', Boolean(active.runtimeRoot)),
    hookDll: pathEntry(hook, 'file', Boolean(active.hookDllPath)),
    injector: pathEntry(injector, 'file', Boolean(active.injectorPath)),
    fxPack: pathEntry(startupMountPath(active), 'directory', Boolean(active.mmcfgEnabled && active.mmcfg)),
    installRoot: pathEntry(runtimePayload.payloadRoot(), 'directory', false),
    appData: pathEntry(app.getPath('userData'), 'directory', false),
    data: dataLocations(),
  };
}

// Where the hook saves things. AfxHookSource2 roots all of it at %APPDATA%\HLAE (hlaeFolder.cpp,
// GetHlaeRoamingAppDataFolderW); a portable launcher does not move it, because the hook decides.
function hlaeDataRoot() {
  return path.join(app.getPath('appData'), 'HLAE');
}

const DATA_LOCATIONS = [
  { id: 'hlae', label: 'All MVM data', detail: 'Root of everything below', parts: [], kind: 'directory' },
  { id: 'projects', label: 'Demo projects', detail: 'project.mvm per demo (camera paths, shots), repaired and keyframed demo copies', parts: ['source_mvm', 'demos'], kind: 'directory' },
  { id: 'effects', label: 'Effects settings', detail: 'Particle FX modes and swap rules (filmmaker_fx.json)', parts: ['filmmaker_fx.json'], kind: 'file' },
  { id: 'settings', label: 'Filmmaker settings', detail: 'In-game settings (filmmaker_settings.json)', parts: ['filmmaker_settings.json'], kind: 'file' },
  { id: 'environment', label: 'Environment', detail: 'Environment presets per map; its size includes the map data cache', parts: ['source_mvm', 'environment'], kind: 'directory' },
  { id: 'mapdata', label: 'Map data cache', detail: 'Lighting and shadow geometry, rebuilt automatically', parts: ['source_mvm', 'environment', 'occlusion'], kind: 'directory' },
  { id: 'lights', label: 'Relight lights', detail: 'Lights placed in the light editor', parts: ['source_mvm', 'relight'], kind: 'directory' },
  { id: 'props', label: 'Props', detail: 'Props placed per map', parts: ['source_mvm', 'props'], kind: 'directory' },
  { id: 'skyboxes', label: 'Skyboxes', detail: 'Imported skybox library', parts: ['filmmaker', 'skyboxes'], kind: 'directory' },
  { id: 'shaders', label: 'Shader cache', detail: 'Compiled lighting shaders, rebuilt automatically', parts: ['source_mvm', 'shader-cache'], kind: 'directory' },
  { id: 'logs', label: 'Debug logs', detail: 'mvm_debug logs, safe to delete', parts: ['debuglogs'], kind: 'directory' },
];

function dataLocations() {
  const root = hlaeDataRoot();
  return DATA_LOCATIONS.map(({ id, label, detail, parts, kind }) => ({
    id,
    label,
    detail,
    ...pathEntry(path.join(root, ...parts), kind, false),
  }));
}

// Bytes on disk under `target`. Async and best effort: an unreadable entry counts as zero.
async function pathSize(target, measured) {
  let stat;
  try { stat = await fs.promises.stat(target); } catch { return 0; }
  if (!stat.isDirectory()) return stat.size;
  let total = 0;
  const pending = [target];
  const filesToStat = [];
  const flushStats = async () => {
    if (!filesToStat.length) return;
    const batch = filesToStat.splice(0, filesToStat.length);
    const sizes = await Promise.all(batch.map(async (file) => {
      try { return (await fs.promises.stat(file)).size; } catch { return 0; }
    }));
    for (const size of sizes) total += size;
  };
  while (pending.length) {
    const directory = pending.pop();
    let entries = [];
    try { entries = await fs.promises.readdir(directory, { withFileTypes: true }); } catch { continue; }
    for (const entry of entries) {
      // A requested junction can be measured directly, but links never contribute to its parent's total.
      if (!entry.isDirectory() && !entry.isFile()) continue;
      const full = path.join(directory, entry.name);
      if (measured.has(full)) total += measured.get(full);
      else if (entry.isDirectory()) pending.push(full);
      else {
        filesToStat.push(full);
        if (filesToStat.length >= 32) await flushStats();
      }
    }
  }
  await flushStats();
  return total;
}

// Only paths the launcher itself reports may be measured; the renderer cannot walk arbitrary disks.
async function pathSizes(targets) {
  const allowed = new Set([
    ...dataLocations().map((entry) => entry.path),
    runtimePayload.payloadRoot(),
    app.getPath('userData'),
  ]);
  const locations = new Map();
  for (const target of new Set(Array.isArray(targets) ? targets : [])) {
    if (!allowed.has(target)) continue;
    // Use the spelling on disk so a renamed folder or an explicit junction shares its traversal.
    const canonical = await fs.promises.realpath(target).catch(() => target);
    locations.set(target, canonical);
  }
  const measured = new Map();
  // Descendants have longer absolute paths. Finish their rows first so parents reuse their totals.
  for (const target of [...new Set(locations.values())].sort((a, b) => b.length - a.length)) {
    measured.set(target, await pathSize(target, measured));
  }
  return Object.fromEntries(Array.from(locations, ([row, target]) => [row, measured.get(target)]));
}

async function revealPath(target) {
  if (!target) return { ok: false, message: 'Nothing to open yet.' };
  try {
    if (fs.existsSync(target)) {
      if (fs.statSync(target).isDirectory()) {
        const failure = await shell.openPath(target);
        return failure ? { ok: false, message: failure } : { ok: true };
      }
      shell.showItemInFolder(target);
      return { ok: true };
    }
    // Not there yet -- the runtime folder before the first download, say. Open the nearest
    // ancestor that does exist rather than failing outright, so the button still goes somewhere.
    let ancestor = path.dirname(target);
    while (!fs.existsSync(ancestor) && path.dirname(ancestor) !== ancestor) {
      ancestor = path.dirname(ancestor);
    }
    if (!fs.existsSync(ancestor)) return { ok: false, message: 'That path does not exist yet.' };
    const failure = await shell.openPath(ancestor);
    return failure ? { ok: false, message: failure } : { ok: true, fellBack: true };
  } catch (error) {
    return { ok: false, message: error.message };
  }
}

// ---- Advanced drawer sizing ----------------------------------------------------------------
// The launch strip is intentionally a 600x300 window, which leaves the drawer about 250px of
// body -- not enough for the settings without scrolling through them. Grow the window while the
// drawer is open and put it back afterwards.
const DRAWER_HEIGHT = 600;
let boundsBeforeDrawer = null;
let appliedDrawerHeight = 0;

function setDrawerOpen(open) {
  if (!mainWindow || mainWindow.isDestroyed()) return;
  if (open) {
    const bounds = mainWindow.getBounds();
    if (bounds.height >= DRAWER_HEIGHT) return;
    const { workArea } = screen.getDisplayMatching(bounds);
    const height = Math.min(DRAWER_HEIGHT, workArea.height);
    // Keep the grown window on-screen: without this it grows straight off the bottom edge when
    // the strip is sitting low.
    const y = Math.max(workArea.y, Math.min(bounds.y, workArea.y + workArea.height - height));
    boundsBeforeDrawer = bounds;
    appliedDrawerHeight = height;
    mainWindow.setBounds({ ...bounds, y, height }, true);
    return;
  }
  if (!boundsBeforeDrawer) return;
  // Only undo our own change. If the user resized the window while the drawer was open, that is
  // the size they chose and we leave it alone.
  if (Math.abs(mainWindow.getBounds().height - appliedDrawerHeight) < 2) {
    mainWindow.setBounds(boundsBeforeDrawer, true);
  }
  boundsBeforeDrawer = null;
  appliedDrawerHeight = 0;
}

function sendToWindow(channel, payload) {
  if (mainWindow && !mainWindow.isDestroyed()) {
    mainWindow.webContents.send(channel, payload);
  }
}

function showOpenDialog(options) {
  return mainWindow && !mainWindow.isDestroyed()
    ? dialog.showOpenDialog(mainWindow, options)
    : dialog.showOpenDialog(options);
}

function liveObservedCs2Pids() {
  const alive = [];
  if (isProcessRunning(launchedCs2ProcessId)) alive.push(launchedCs2ProcessId);
  for (const pid of observedCs2Pids) {
    if (pid && !alive.includes(pid) && isProcessRunning(pid)) alive.push(pid);
  }
  observedCs2Pids = alive.filter((pid) => pid !== launchedCs2ProcessId);
  return alive;
}

async function probeCs2Processes({ useCache = false } = {}) {
  if (useCache) {
    if (isProcessRunning(launchedCs2ProcessId)) return { ids: [launchedCs2ProcessId] };
    if (observedCs2Pids.length && Date.now() - observedCs2VerifiedAt < OBSERVED_PID_REVERIFY_MS) {
      const alive = liveObservedCs2Pids();
      if (alive.length) return { ids: alive };
    }
  }
  const found = await findCs2Processes();
  if (Array.isArray(found.ids)) {
    observedCs2Pids = [...new Set(found.ids.filter((pid) => Number.isInteger(pid) && pid > 0))];
    observedCs2VerifiedAt = Date.now();
  }
  return found;
}

async function checkCs2InstallBlocker() {
  const launchedPid = isProcessRunning(launchedCs2ProcessId) ? launchedCs2ProcessId : 0;
  if (launchInProgress || launchedPid) {
    return installBlocker({ launching: launchInProgress, launchedPid, found: {} });
  }
  return installBlocker({
    launching: false,
    launchedPid: 0,
    found: await probeCs2Processes(),
  });
}

async function assertCs2Closed(action) {
  const blocker = await checkCs2InstallBlocker();
  if (blocker !== true) {
    throw new Error(action ? `Cannot ${action}: ${blocker}` : blocker);
  }
}

function sendUpdateStatus(payload) {
  // These states mean the runtime work of this check is over, however it ended.
  if (['ready', 'error', 'waiting'].includes(payload.state)) payloadBusy = false;
  sendToWindow('update-status', payload);
}

function sendPayloadStatus(payload) {
  payloadBusy = payload.state === 'downloading' || payload.state === 'installing';
  sendToWindow('payload-status', payload);
}

// Why closing now needs a question, or '' when nothing would be cut short.
function closeWarning() {
  const update = updateService ? updateService.getStatus().state : '';
  // The updater closes the window itself to install.
  if (update === 'installing') return '';
  if (blenderExporting) {
    return exportCancelFile
      ? 'A Blender export is still running. Closing cancels it.'
      : 'A GLB export is still running. It may carry on in the background.';
  }
  if (launchInProgress) return 'CS2 is still starting. Closing now can leave it running without SOURCE:MVM.';
  if (installsRunning > 0 || payloadBusy || ['available', 'downloading', 'downloaded'].includes(update)) {
    return 'An install or download is still running. Closing stops it.';
  }
  return '';
}

function cancelExportOnExit() {
  if (!exportCancelFile) return;
  try {
    fs.writeFileSync(exportCancelFile, 'cancel');
  } catch {
    // Quitting anyway; nothing else can tell the export to stop.
  }
}

function guardWindowClose(window) {
  let asking = false;
  let confirmed = false;
  window.on('close', (event) => {
    const warning = confirmed ? '' : closeWarning();
    if (!warning) return;
    event.preventDefault();
    if (asking) return;
    asking = true;
    void dialog.showMessageBox(window, {
      type: 'warning',
      title: 'SOURCE:MVM',
      message: 'Close SOURCE:MVM?',
      detail: warning,
      buttons: ['Keep open', 'Close anyway'],
      defaultId: 0,
      cancelId: 0,
      noLink: true,
    }).then(({ response }) => {
      asking = false;
      if (response !== 1) return;
      confirmed = true;
      cancelExportOnExit();
      app.quit();
    });
  });
  // Windows is shutting down or signing out: never hold it up with a question.
  window.on('session-end', () => {
    confirmed = true;
    cancelExportOnExit();
  });
}

// The window only ever shows the launcher. Links leave through shell.openExternal in the main
// process, so nothing needs to navigate or open a window, and a dropped file must not replace the UI.
function lockNavigation(contents) {
  contents.on('will-navigate', (event, url) => {
    // Vite reloads the live preview by navigating to the page it is already on.
    if (url !== contents.getURL()) event.preventDefault();
  });
  contents.setWindowOpenHandler(() => ({ action: 'deny' }));
}

function sendFfmpegStatus(payload) {
  sendToWindow('ffmpeg-status', payload);
}

/**
 * Point the installed runtime at whatever ffmpeg this machine has.
 *
 * Sequenced here rather than inside either module: runtime-payload owns the hook, ffmpeg-tool
 * owns ffmpeg, and neither should have to know the other exists. Must run after EVERY runtime
 * install -- that replaces <runtime> wholesale, deleting the ini with it.
 */
async function linkFfmpegToRuntime() {
  const runtimeDir = runtimePayload.installedRuntimeDir();
  if (!runtimeDir) return { ok: false, message: 'No runtime installed yet.' };
  const found = await ffmpegTool.detect(settings?.ffmpegPath || '', { force: true });
  if (!found.found) return { ok: false, message: 'No FFmpeg found to link.' };
  return ffmpegTool.writeIniFor(runtimeDir, found.path);
}

function configureUpdater() {
  autoUpdater.autoDownload = false;
  // Install only through the guarded restart; closing during a failed update must not bypass it.
  autoUpdater.autoInstallOnAppQuit = false;
  autoUpdater.allowPrerelease = true;
  autoUpdater.allowDowngrade = false;
  autoUpdater.setFeedURL({ provider: 'github', owner: runtimePayload.RELEASE_OWNER,
    repo: runtimePayload.RELEASE_REPO });
  autoUpdater.on('download-progress', progress => updateService.progress(progress.percent));
  autoUpdater.on('error', error => updateService.fail(error));
  updateService = createUpdateService({
    updater: autoUpdater,
    packaged: app.isPackaged,
    portable: isPortable,
    report: sendUpdateStatus,
    automaticUpdates: () => Boolean(settings && settings.autoUpdate),
    log: message => console.warn(message),
    canInstall: checkCs2InstallBlocker,
    isGameRunning: async () => ((await probeCs2Processes({ useCache: true })).ids?.length || 0) > 0,
    loadReleases: async () => {
      const url = `https://api.github.com/repos/${runtimePayload.RELEASE_OWNER}/${runtimePayload.RELEASE_REPO}/releases?per_page=20`;
      const response = await net.fetch(url, { signal: AbortSignal.timeout(15000), headers: {
        Accept: 'application/vnd.github+json', 'User-Agent': `SourceMovieMaker/${app.getVersion()}`,
      } });
      if (!response.ok) throw new Error(`Update server responded ${response.status}.`);
      return response.json();
    },
    // online is false when automatic updates are off or the update server could not be reached:
    // then only local work happens (the bundle the installer carries, the FFmpeg link).
    prepareRuntime: async ({ online }) => {
      // A save epoch older than this release: delete SOURCE:MVM's saved state once (save-reset.cjs).
      // Runs under the same CS2-closed guard as the runtime install.
      const saves = await resetSavesIfNeeded(hlaeDataRoot());
      if (saves.reset) console.log(`SOURCE:MVM saves reset (epoch ${SAVE_EPOCH}): ${saves.removed.join(', ') || 'nothing to remove'}`);
      // A runtime or FX update the launcher closed part way through is put right first, bundled
      // or thin and online or not, so the checks below see the install that is really there.
      await runtimePayload.recoverInterruptedInstalls();
      let downloadError = null;
      if (runtimePayload.isBundled()) {
        await runtimePayload.installBundled(sendPayloadStatus);
        // Hook-only fixes ship as a runtime hotfix on this version's release, not a new installer.
        // Never fatal: without it the installed runtime still works.
        if (online) {
          try {
            await runtimePayload.applyRuntimeHotfix(sendPayloadStatus);
          } catch (error) {
            console.warn('runtime hotfix check failed:', error);
            sendPayloadStatus({ state: 'hotfix-failed', message: `Runtime hotfix not installed: ${error.message}` });
          }
        }
      } else if (online) {
        // A thin installer downloads its runtime. Offline with one already installed, that one
        // is used; with none, the check below names the button that downloads it.
        try {
          const check = await runtimePayload.checkForPayload();
          if (check.state === 'outdated') await runtimePayload.installPayload(sendPayloadStatus);
        } catch (error) {
          console.warn('runtime payload check failed:', error);
          downloadError = error;
        }
      }
      await linkFfmpegToRuntime();
      const hook = settings.hookDllPath
        || runtimeCandidate(path.join('x64', 'AfxHookSource2.dll'), settings.runtimeRoot);
      const injector = settings.injectorPath
        || runtimeCandidate(path.join('x64', 'injector.exe'), settings.runtimeRoot);
      if (!fs.existsSync(hook) || !fs.existsSync(injector)) {
        const missing = new Error(downloadError
          ? `No runtime is installed yet, and the download failed: ${plainReason(downloadError)}.`
          : 'No runtime is installed yet. Press INSTALL RUNTIME to download it (internet needed), or install the complete setup exe.');
        // Nothing was tried: the update service adds why, if its check could not reach the server.
        missing.needsDownload = !downloadError;
        throw missing;
      }
    },
  });
}
// How long the host keeps watching CS2 after the launch has already been reported as started.
// Startup to the main menu fits well inside this; a later exit is the user quitting.
const STARTUP_WATCH_MS = 30000;

function stopCs2Watch() {
  cs2WatchActive = false;
  if (cs2WatchTimer !== null) {
    clearTimeout(cs2WatchTimer);
    cs2WatchTimer = null;
  }
}

function scheduleCs2Watch() {
  if (!cs2WatchActive || cs2WatchTimer !== null) return;
  cs2WatchTimer = setTimeout(() => {
    cs2WatchTimer = null;
    checkLaunchedCs2State();
  }, CS2_WATCH_INTERVAL_MS);
  if (typeof cs2WatchTimer.unref === 'function') cs2WatchTimer.unref();
}

function checkLaunchedCs2State() {
  if (!cs2WatchActive) return;
  if (startupWatchPending || isProcessRunning(launchedCs2ProcessId)) {
    if (!startupWatchPending) scheduleCs2Watch();
    return;
  }
  stopCs2Watch();
  sendToWindow('cs2:state-changed', { running: false });
}

function startCs2Watch() {
  stopCs2Watch();
  if (!launchedCs2ProcessId && !startupWatchPending) return;
  cs2WatchActive = true;
  // Wait for hostExited before starting the periodic check: startupWatchPending keeps the running
  // state alive until the startup watch finishes anyway.
  if (!startupWatchPending) scheduleCs2Watch();
}

function refreshCs2WatchNow() {
  if (!cs2WatchActive) return;
  if (cs2WatchTimer !== null) {
    clearTimeout(cs2WatchTimer);
    cs2WatchTimer = null;
  }
  checkLaunchedCs2State();
}

function reportStartupExit(message, processId) {
  if (launchedCs2ProcessId === processId) launchedCs2ProcessId = 0;
  stopCs2Watch();
  sendToWindow('cs2-startup-exit', { message });
}

// watchStartup: keep the host watching for an early exit and report it to the window.
async function launchWithSettings(current, commandLineOverride, extraEnv = [], watchStartup = false) {
  if (!current.cs2Exe || !fs.existsSync(current.cs2Exe)) {
    throw new Error('Select a valid cs2.exe before launching.');
  }

  const hook = current.hookDllPath
    || runtimeCandidate(path.join('x64', 'AfxHookSource2.dll'), current.runtimeRoot);
  const injector = current.injectorPath
    || runtimeCandidate(path.join('x64', 'injector.exe'), current.runtimeRoot);
  const host = hostPath();
  // The hook and injector arrive as a downloaded payload, not in the installer, so "missing" is
  // the normal state on a fresh install rather than a broken one. Say what to press.
  if (!fs.existsSync(hook) || !fs.existsSync(injector)) {
    // A self-contained build installs its own payload; make sure that has happened.
    if (runtimePayload.isBundled()) await runtimePayload.installBundled(sendPayloadStatus);
    const local = runtimePayload.localStatus();
    if (!local.components.runtime.present) {
      throw new Error(
        'The SOURCE:MVM runtime is not installed yet.\n'
        + 'Press INSTALL RUNTIME (or UPDATES) to download the hook and FX pack.',
      );
    }
  }
  for (const required of [
    ['launcher host', host],
    ['AfxHookSource2.dll', hook],
    ['x64 injector', injector],
  ]) {
    if (!fs.existsSync(required[1])) {
      throw new Error(`${required[0]} was not found:\n${required[1]}`);
    }
  }

  // Dev mode without the DLC starts CS2 and then fails somewhere far less legible, so it is
  // caught here with the name of the thing to install. Checked at LAUNCH, not only in the UI:
  // the headless/CLI path never sees the toggle's warning.
  if (current.devMode) {
    const tools = workshopToolsStatus(current.cs2Exe);
    if (!tools.installed) {
      throw new Error(
        'Dev mode needs the Counter-Strike 2 Workshop Tools, which are not installed.\n'
        + 'In Steam: Library > Counter-Strike 2 > Manage > Properties > DLC,\n'
        + `or open  steam://install/${tools.appId}\n\n`
        + `Missing: ${tools.missing.join('\n         ')}`,
      );
    }
  }

  // DLSS 5 starts the private copy (ReShade beside it); everything else starts Steam's cs2.exe,
  // which never has ReShade beside it. The private binaries are re-synced from Steam first, so a
  // CS2 update never leaves them a build behind the shared assets.
  const cs2Exe = current.dlss5Enabled ? dlssTool.prepareLaunch(current.cs2Exe) : current.cs2Exe;

  const args = [
    '--cs2',
    cs2Exe,
    '--hook',
    hook,
    '--injector',
    injector,
    // REQUIRED by the host: it validates the Steam directory before it will create the process,
    // and refuses with "Steam install directory was not found:" (with nothing after the colon)
    // when this is missing. The host has taken this argument since babc126b -- the commit that
    // added the Steam launch contract -- but the launcher was never given the matching line, so
    // every launch through the app failed while the PowerShell launchers, which do not use the
    // host at all, kept working. Passing it here is what makes launch.bat work again.
    '--steam-path',
    readSteamInstallPath(),
    '--cmd-line',
    commandLineOverride || buildCommandLine(current),
  ];
  if (watchStartup) args.push('--watch-startup-ms', String(STARTUP_WATCH_MS));
  const env = environmentFor(current);
  for (const entry of extraEnv) {
    const separator = entry.indexOf('=');
    if (separator > 0) {
      env[entry.slice(0, separator)] = entry.slice(separator + 1);
    }
  }

  const result = await runLaunchHost({
    host, args, cwd: path.dirname(cs2Exe), env,
    logPath: path.join(app.getPath('userData'), 'launch.log'),
    onStartupExit: reportStartupExit,
  });
  launchedCs2ProcessId = result.processId;
  // CS2 stops answering as "running" while it tears down, before the host's wait returns its exit
  // code. Holding the running state until then keeps READY from flashing ahead of the error.
  startupWatchPending = true;
  if (watchStartup && typeof startCs2Watch === 'function') startCs2Watch();
  result.hostExited.then(() => {
    startupWatchPending = false;
    if (typeof checkLaunchedCs2State === 'function') checkLaunchedCs2State();
  });
  return { ok: result.ok, output: result.output, processId: result.processId };
}

function createWindow() {
  mainWindow = new BrowserWindow({
    width: 600,
    height: 300,
    minWidth: 560,
    minHeight: 280,
    frame: false,
    resizable: true,
    backgroundColor: '#0c0e12',
    title: 'SOURCE:MVM',
    // Unpackaged only. A packaged build takes its taskbar/Alt-Tab icon from the .ico
    // electron-builder compiles into the exe, and build-resources is not inside the asar --
    // pointing at it there just logs "Failed to load image from path".
    ...(app.isPackaged ? {} : { icon: path.resolve(__dirname, '..', 'build-resources', 'icon.png') }),
    autoHideMenuBar: true,
    webPreferences: {
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true,
      preload: path.join(__dirname, 'preload.cjs'),
    },
  });

  // A development override (live-preview.bat). A packaged launcher always shows its own files, so
  // an environment variable cannot point the installed app at some other page.
  const rendererUrl = app.isPackaged ? '' : process.env.SMVM_RENDERER_URL;
  if (rendererUrl) {
    mainWindow.loadURL(rendererUrl);
  } else {
    mainWindow.loadFile(path.join(__dirname, '..', 'renderer-dist', 'index.html'));
  }
  mainWindow.on('focus', refreshCs2WatchNow);
  mainWindow.on('restore', refreshCs2WatchNow);
  mainWindow.on('show', refreshCs2WatchNow);
  mainWindow.on('closed', () => {
    stopCs2Watch();
    mainWindow = null;
  });
  guardWindowClose(mainWindow);
  lockNavigation(mainWindow.webContents);
}

// One launcher window at a time: a second start (double-click, Start menu) brings the open one to
// the front instead of a second copy racing it over settings, downloads and the CS2 launch.
// Headless runs (automation, -autoStart) are separate jobs and skip the lock.
const startsHeadless = process.argv.includes('--headless')
  || process.argv.includes('-noGui')
  || process.argv.includes('-autoStart');
const ownsInstance = startsHeadless || app.requestSingleInstanceLock();
if (!ownsInstance) {
  app.quit();
} else if (!startsHeadless) {
  app.on('second-instance', () => {
    if (!mainWindow) return;
    if (mainWindow.isMinimized()) mainWindow.restore();
    mainWindow.show();
    mainWindow.focus();
  });
}

function registerIpc() {
  ipcMain.on('window:minimize', () => mainWindow?.minimize());
  ipcMain.on('window:close', () => mainWindow?.close());
  ipcMain.on('window:advanced', (_event, open) => setDrawerOpen(Boolean(open)));
  ipcMain.handle('paths:resolved', (_event, candidate) => resolvedPaths(candidate));
  ipcMain.handle('paths:sizes', (_event, targets) => pathSizes(targets));
  ipcMain.handle('path:reveal', (_event, target) => revealPath(target));
  // Fixed path: selects launch.log, or opens the data folder before the first launch attempt.
  ipcMain.handle('log:reveal', () => revealPath(path.join(app.getPath('userData'), 'launch.log')));
  // Fixed URL: the renderer never supplies one.
  ipcMain.handle('link:hctracker', () => shell.openExternal('https://www.hctracker.com/'));
  ipcMain.handle('settings:get', () => settings);
  ipcMain.handle('settings:save', (_event, next) => {
    const wasAutomatic = Boolean(settings && settings.autoUpdate);
    const saved = saveSettings(next);
    // Turning automatic updates on runs the usual startup check right away.
    if (saved.autoUpdate && !wasAutomatic) void updateService.check();
    return saved;
  });
  ipcMain.handle('cs2:detect', () => detectCs2Exe());
  ipcMain.handle('cs2:running', () => startupWatchPending || isProcessRunning(launchedCs2ProcessId));
  const sourceRepo = app.isPackaged ? process.resourcesPath : path.resolve(__dirname, '..', '..');
  const blenderTools = () => app.isPackaged
    ? blender.exportTools(sourceRepo, path.dirname(path.dirname(runtimeCandidate('x64/AfxHookSource2.dll', settings.runtimeRoot))),
      hostPath(), startupMountCandidates(settings).find((candidate) => fs.existsSync(path.join(candidate, 'particles'))) || '')
    : blender.exportTools(sourceRepo);
  const demoAvailable = () => {
    const { script, demoInfo, hook, injector, host } = blenderTools();
    return [script, demoInfo, hook, injector, ...(host ? [host] : [])].every(blender.fileExists);
  };
  const cs2Install = () => {
    const exe = settings.cs2Exe || detectCs2Exe();
    return exe ? path.resolve(path.dirname(exe), '..', '..', '..') : '';
  };
  let inspectedDemo = null;
  ipcMain.handle('blender:available', () => blender.fileExists(blenderTools().importer));
  ipcMain.handle('blender:sources', () => {
    const libraries = steamLibraries(readSteamInstallPath());
    const detected = libraries.map((root) => path.join(root, 'steamapps', 'common', 'Blender', 'blender.exe'));
    const vrf = process.env.SOURCEMVM_VRF_CLI;
    return {
      maps: blender.installedMaps(cs2Install()),
      demoAvailable: demoAvailable(),
      mapData: blender.fileExists(blenderTools().mapData),
      blender: detected.find(blender.fileExists) || '',
      vrf: vrf && blender.fileExists(vrf) ? vrf : '',
    };
  });
  ipcMain.handle('blender:demo', async () => {
    if (!demoAvailable()) throw new Error('Install the CS2 runtime to record a demo clip.');
    const picked = await showOpenDialog({ title: 'Choose a CS2 demo', properties: ['openFile'],
      filters: [{ name: 'CS2 demo', extensions: ['dem'] }] });
    if (picked.canceled) return null;
    const demo = picked.filePaths[0];
    inspectedDemo = { demo, ...await blender.inspectDemo(blenderTools().demoInfo, demo) };
    return inspectedDemo;
  });
  ipcMain.handle('blender:choose-executable', async (_event, kind) => {
    const label = kind === 'blender' ? 'Blender' : 'Source 2 Viewer CLI';
    const picked = await showOpenDialog({ title: `Choose the ${label} executable`, properties: ['openFile'],
      filters: [{ name: label, extensions: ['exe'] }] });
    return picked.canceled ? '' : picked.filePaths[0];
  });
  ipcMain.handle('blender:choose-output', async (_event, name) => {
    const base = typeof name === 'string' && /^[a-z0-9_-]+$/i.test(name) ? name : 'Replay take';
    const options = { title: 'Save Blender file', defaultPath: base + '.blend',
      filters: [{ name: 'Blender scene', extensions: ['blend'] }] };
    const picked = await (mainWindow ? dialog.showSaveDialog(mainWindow, options) : dialog.showSaveDialog(options));
    return picked.canceled ? '' : picked.filePath;
  });
  ipcMain.handle('blender:cancel', () => {
    if (!exportCancelFile) return false;
    fs.writeFileSync(exportCancelFile, 'cancel');
    return true;
  });
  ipcMain.handle('blender:export', async (event, request) => {
    if (blenderExporting || launchInProgress) throw new Error('SourceMVM is already launching or exporting.');
    const install = cs2Install();
    if (!install) throw new Error('Choose the CS2 executable in Game settings.');
    blenderExporting = launchInProgress = true;
    try {
      if (request.mode === 'demo') {
        if (!demoAvailable()) throw new Error('Install the CS2 runtime to record a demo clip.');
        if (request.resume !== true) {
          const found = await findCs2Processes();
          if (found.error || found.ids.length) throw new Error('Close CS2 before starting this offline export.');
        }
      }
      if (request.mode !== 'glb') {
        exportCancelFile = path.join(app.getPath('temp'), 'mvm-export-' + require('node:crypto').randomUUID());
      }
      return await blender.startExport(sourceRepo, blenderTools(), install, { ...request, width: 1920, height: 1080 }, inspectedDemo, (message) => {
        if (!event.sender.isDestroyed()) event.sender.send('blender:progress', message);
      }, exportCancelFile);
    } finally {
      const marker = exportCancelFile;
      exportCancelFile = '';
      blenderExporting = launchInProgress = false;
      if (marker) fs.rmSync(marker, { force: true });
    }
  });
  ipcMain.handle('cs2:workshop-tools', (_event, cs2Exe) => (
    workshopToolsStatus(cs2Exe || (settings && settings.cs2Exe) || '')
  ));
  ipcMain.handle('cs2:install-workshop-tools', async () => {
    // Hand off to Steam rather than trying to install anything ourselves.
    await shell.openExternal(`steam://install/${WORKSHOP_TOOLS_APP_ID}`);
    return { ok: true, appId: WORKSHOP_TOOLS_APP_ID };
  });
  ipcMain.handle('cs2:validate', (_event, candidate) => {
    if (!candidate || path.basename(candidate).toLowerCase() !== 'cs2.exe') return false;
    try {
      return fs.statSync(candidate).isFile();
    } catch {
      return false;
    }
  });
  ipcMain.handle('intro:video-url', () => introVideoUrl());
  ipcMain.handle('file:choose', async (_event, kind = 'game') => {
    const result = await showOpenDialog({
      properties: ['openFile'],
      filters: kind === 'hook'
        ? [{ name: 'SOURCE:MVM hook', extensions: ['dll'] }]
        : [{ name: 'Counter-Strike 2', extensions: ['exe'] }],
    });
    return result.canceled ? '' : result.filePaths[0];
  });
  ipcMain.handle('folder:choose', async () => {
    const result = await showOpenDialog({
      properties: ['openDirectory', 'createDirectory'],
    });
    return result.canceled ? '' : result.filePaths[0];
  });
  ipcMain.handle('dlss:status', (_event, options) => dlssTool.status(settings && settings.cs2Exe, options));
  // The GPU and the runtime it gets (RTX 50 -> NVIDIA original, RTX 20/30/40 -> compatible).
  ipcMain.handle('dlss:detect', () => dlssTool.detectVariant());
  ipcMain.handle('dlss:choose-payload', async () => {
    const result = await showOpenDialog({
      title: 'Choose the "dlss 5" folder (streamline, addons and the runtime folders)',
      properties: ['openDirectory'],
    });
    return result.canceled ? '' : result.filePaths[0];
  });
  ipcMain.handle('dlss:choose-reshade', async () => {
    const result = await showOpenDialog({
      title: 'Choose ReShade64.dll or the ReShade setup with add-on support',
      properties: ['openFile'],
      filters: [{ name: 'ReShade', extensions: ['dll', 'exe'] }],
    });
    return result.canceled ? '' : result.filePaths[0];
  });
  ipcMain.handle('dlss:install', async (_event, options) => {
    installsRunning++;
    try {
      await assertCs2Closed('install DLSS 5');
      return await dlssTool.install({
        cs2Exe: settings.cs2Exe,
        payloadDir: options && options.payloadDir,
        reshadePath: options && options.reshadePath,
        // Empty = read it off the GPU (dlssTool.detectVariant).
        variant: (options && options.variant) || '',
        onProgress: (message) => sendToWindow('dlss-status', { message }),
      });
    } catch (error) {
      return { error: error.message, code: error.code || '' };
    } finally {
      installsRunning--;
    }
  });
  ipcMain.handle('dlss:uninstall', async () => {
    await assertCs2Closed('uninstall DLSS 5');
    dlssTool.uninstall();
    settings = saveSettings({ ...settings, dlss5Enabled: false });
    return dlssTool.status(settings.cs2Exe);
  });
  ipcMain.handle('dlss:open-reshade-folder', async () => {
    const info = dlssTool.reshadeInfo();
    const failure = await shell.openPath(info.folder);
    if (failure) throw new Error(failure);
    return info.folder;
  });
  ipcMain.handle('dlss:import-reshade', async () => {
    await assertCs2Closed('import into ReShade');
    const picked = await showOpenDialog({
      title: 'Choose the folder with your ReShade preset and reshade-shaders',
      properties: ['openDirectory'],
    });
    if (picked.canceled || !picked.filePaths[0]) return null;
    const result = dlssTool.importReShade(picked.filePaths[0]);
    return { ...result, status: dlssTool.status(settings && settings.cs2Exe) };
  });
  ipcMain.handle('dlss:clean-steam', () => {
    const result = dlssTool.cleanSteam(settings.cs2Exe);
    return { ...result, status: dlssTool.status(settings.cs2Exe) };
  });
  ipcMain.handle('cs2:launch', async (_event, next) => {
    if (blenderExporting) throw new Error('A Blender take is being exported.');
    updateService.assertCanLaunch();
    launchInProgress = true;
    try {
      settings = saveSettings(next);
      // A CS2 started some other way has no hook, and Steam runs only one. A failed process
      // listing does not block the launch.
      if ((await findCs2Processes()).ids?.length) throw new Error('CS2 is already running. Close it, then press GO.');
      return await launchWithSettings(settings, undefined, [], true);
    } finally { launchInProgress = false; }
  });
  ipcMain.handle('update:status', () => updateService.getStatus());
  // The UPDATES button: one check now, whatever the automatic-updates setting says.
  ipcMain.handle('update:check', () => updateService.check({ manual: true }));
  // The user said yes to a pending update: download it, install it and restart.
  ipcMain.handle('update:download', () => updateService.install());
  ipcMain.handle('update:install', () => updateService.install());

  // FFmpeg. Its own lifecycle: the render pipeline cannot encode without it, but it is a
  // third-party binary the user may already have, so it is detected before it is ever downloaded.
  ipcMain.handle('ffmpeg:detect', () => ffmpegTool.detect(settings?.ffmpegPath || ''));
  // Point the launcher at an ffmpeg.exe the user already has, wherever it is. Validated by
  // actually running it -- a picked file that does not execute is refused, not stored.
  ipcMain.handle('ffmpeg:choose', async () => {
    const result = await showOpenDialog({
      properties: ['openFile'],
      filters: [{ name: 'FFmpeg', extensions: ['exe'] }],
    });
    if (result.canceled || !result.filePaths[0]) return { ok: false, canceled: true };
    const chosen = result.filePaths[0];
    const version = await ffmpegTool.probeVersion(chosen);
    if (!version) {
      return { ok: false, message: `${path.basename(chosen)} did not run as FFmpeg. Pick ffmpeg.exe itself.` };
    }
    saveSettings({ ...settings, ffmpegPath: chosen });
    ffmpegTool.invalidateDetectCache();
    await linkFfmpegToRuntime();
    return { ok: true, path: chosen, version };
  });
  ipcMain.handle('ffmpeg:install', async (_event, options) => {
    installsRunning++;
    try {
      const result = await ffmpegTool.install(sendFfmpegStatus);
      await linkFfmpegToRuntime();
      if (options && options.addToPath) {
        const added = await ffmpegTool.addToUserPath(path.dirname(result.path));
        return { ...result, pathAdded: added.ok, pathAlready: added.already };
      }
      return result;
    } catch (error) {
      sendFfmpegStatus({ state: 'error', message: error.message });
      return { ok: false, message: error.message };
    } finally {
      installsRunning--;
    }
  });
  // Adopt an ffmpeg the user installed themselves: re-detect and point the hook at it.
  ipcMain.handle('ffmpeg:relink', async () => {
    ffmpegTool.invalidateDetectCache();
    const found = await ffmpegTool.detect(settings?.ffmpegPath || '', { force: true });
    if (!found.found) return { ok: false, message: 'Still no FFmpeg found.' };
    await linkFfmpegToRuntime();
    return { ok: true, path: found.path, version: found.version, source: found.source };
  });

  // Runtime payload (hook DLL + injector + FX pack). Separate from the app updater above: the
  // app and the game-side runtime version independently and are downloaded separately.
  ipcMain.handle('payload:status', () => runtimePayload.localStatus());
  ipcMain.handle('payload:check', async () => {
    try {
      return await runtimePayload.checkForPayload();
    } catch (error) {
      return { state: 'error', message: error.message, local: runtimePayload.localStatus() };
    }
  });
  ipcMain.handle('payload:install', async (_event, only) => {
    installsRunning++;
    try {
      await assertCs2Closed('install the runtime');
      const result = await runtimePayload.installPayload(sendPayloadStatus, only);
      // Installing the runtime replaces <runtime> wholesale, which deletes ffmpeg.ini along with
      // it. Without this the hook silently loses ffmpeg after every hook update.
      await linkFfmpegToRuntime();
      return result;
    } catch (error) {
      sendPayloadStatus({ state: 'error', message: error.message });
      return { state: 'error', message: error.message, local: runtimePayload.localStatus() };
    } finally {
      installsRunning--;
    }
  });
}

async function runHeadless(argv) {
  const { current, commandLine, envValues } = cliSettings(argv);
  try {
    // A check only reports a pending update; nobody is there to say yes, so automation launches
    // the installed app. The installer owns exit/restart. Do not exit this process before its
    // quit callback runs.
    const update = await updateService.check();
    if (update.state === 'installing') return;
    updateService.assertCanLaunch();
    await launchWithSettings(current, commandLine, envValues);
    process.exit(0);
  } catch (error) {
    process.stderr.write(`${error.message}\n`);
    process.exit(1);
  }
}

app.whenReady().then(async () => {
  if (!ownsInstance) return;
  registerMediaProtocol();
  settings = loadSettings();
  dlssTool.init(app.getPath('userData'));
  registerIpc();
  configureUpdater();
  if (startsHeadless) {
    await runHeadless(process.argv.slice(1));
    return;
  }
  createWindow();
  // Startup checks and installs are owned by the main process, including complete builds. With
  // automatic updates off (the default) this touches no network and only readies the runtime.
  void updateService.check();
  // The install/launch counter is gone; its state file is left over from older launchers.
  fs.rm(path.join(app.getPath('userData'), 'usage-ping.json'), { force: true }, () => {});
  // The runtime may have arrived without an install pass having run -- a pre-seeded bundle, or a
  // hand-copied payload -- in which case nothing ever wrote ffmpeg.ini and renders silently have
  // no encoder even though ffmpeg is on the machine. Packaged builds already run this inside
  // updateService.check() -> prepareRuntime(), so only unpackaged dev builds need it here.
  if (!app.isPackaged) {
    linkFfmpegToRuntime().catch(() => {});
  }
});

app.on('window-all-closed', () => {
  if (process.platform !== 'darwin') app.quit();
});
