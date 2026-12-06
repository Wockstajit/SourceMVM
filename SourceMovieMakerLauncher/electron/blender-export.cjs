'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { execFile, spawn } = require('node:child_process');
const { promisify } = require('node:util');

const runFile = promisify(execFile);

function fileExists(file) {
  try { return fs.statSync(file).isFile(); } catch { return false; }
}

function exportTools(repo, runtimeBin = '', host = '', fxAssets = '') {
  const automation = path.join(repo, 'Automation');
  const bin = path.join(runtimeBin || path.join(repo, 'build', 'source2-release', 'bin'), 'x64');
  return {
    script: path.join(automation, 'cinematics', 'export-blender-take.ps1'),
    demoInfo: path.join(bin, 'FilmmakerDemoInfo', 'FilmmakerDemoInfo.exe'),
    hook: path.join(bin, 'AfxHookSource2.dll'),
    injector: path.join(bin, 'injector.exe'),
    mapData: runtimeBin ? path.join(bin, 'MapDataTool.exe')
      : path.join(repo, 'build', 'x64-source2-release', 'AfxHookSource2', 'Release', 'MapDataTool.exe'),
    runtimeBin,
    host,
    fxAssets,
  };
}

function checkFile(file, extension, label) {
  if (typeof file !== 'string' || !path.isAbsolute(file) || path.extname(file).toLowerCase() !== extension || !fileExists(file)) {
    throw new Error(`Choose an existing ${label}.`);
  }
}

async function inspectDemo(demoInfo, demo) {
  checkFile(demo, '.dem', 'CS2 demo');
  const { stdout } = await runFile(demoInfo, [demo], { windowsHide: true, maxBuffer: 16 * 1024 * 1024, timeout: 180000 });
  const metadata = JSON.parse(stdout);
  const players = (metadata.players || [])
    .filter((player) => typeof player.steamId === 'string' && /^\d{17}$/.test(player.steamId))
    .map(({ steamId, name }) => ({ steamId, name }));
  const endTick = Number.isSafeInteger(metadata.durationTicks) && metadata.durationTicks > 0
    ? metadata.durationTicks : Math.ceil(metadata.durationSeconds * 64);
  if (!metadata.ok || !players.length || !Number.isSafeInteger(endTick) || endTick <= 0) {
    throw new Error('This demo does not report a playable range and player POV.');
  }
  return { map: metadata.map, players, endTick };
}

function startExport(repo, tools, install, request, onProgress) {
  checkFile(request.demo, '.dem', 'CS2 demo');
  checkFile(request.blender, '.exe', 'Blender executable');
  checkFile(request.vrf, '.exe', 'Source 2 Viewer CLI executable');
  const { steamId, inTick, outTick, output, cache } = request;
  if (typeof steamId !== 'string' || !/^\d{17}$/.test(steamId) || !Number.isSafeInteger(inTick) || !Number.isSafeInteger(outTick)
    || inTick < 0 || inTick >= outTick || outTick > 2147483647) {
    throw new Error('Choose a player and an end tick after the start tick.');
  }
  if (typeof output !== 'string' || !path.isAbsolute(output) || path.extname(output).toLowerCase() !== '.blend'
    || fs.existsSync(output)) {
    throw new Error('Choose a new Blender file.');
  }
  if (typeof cache !== 'string' || !path.isAbsolute(cache) || !fs.statSync(cache, { throwIfNoEntry: false })?.isDirectory()) {
    throw new Error('Choose an existing asset cache folder.');
  }
  const args = ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', tools.script,
    '-Cs2Dir', install, '-Demo', request.demo, '-SteamId', steamId, '-InTick', String(inTick),
    '-OutTick', String(outTick), '-Output', output, '-Cache', cache, '-Blender', request.blender,
    '-Vrf', request.vrf];
  if (fileExists(tools.mapData)) args.push('-MapDataTool', tools.mapData);
  if (tools.runtimeBin) args.push('-RuntimeBinOverride', tools.runtimeBin);
  if (tools.host) args.push('-NativeHostOverride', tools.host);
  if (tools.fxAssets) args.push('-FxAssetsGameDir', tools.fxAssets);
  if (request.width) args.push('-Width', String(request.width), '-Height', String(request.height));
  if (request.fullMap === true) args.push('-FullMap');
  return new Promise((resolve, reject) => {
    const child = spawn('powershell.exe', args, { cwd: repo, windowsHide: true });
    let tail = '';
    child.stdout.on('data', (chunk) => {
      const lines = String(chunk).trimEnd().split(/\r?\n/);
      const line = lines.reverse().find((message) => /^(Launching CS2|Demo ready|SourceMVM:)/.test(message));
      if (line) onProgress(line.startsWith('Demo ready') ? 'Recording the selected range…' : line);
    });
    child.stderr.on('data', (chunk) => { tail = (tail + String(chunk)).slice(-4000); });
    child.on('error', reject);
    child.on('close', (code) => {
      if (code === 0 && fileExists(output)) resolve(output);
      else reject(new Error(tail.trim() || `CS2 to Blender export stopped with exit code ${code}.`));
    });
  });
}

module.exports = { exportTools, fileExists, inspectDemo, startExport };
