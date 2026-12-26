'use strict';

const fs = require('node:fs');
const os = require('node:os');
const { workshopMaps, prepareWorkshop } = require('./blender-workshop.cjs');
const path = require('node:path');
const { execFile, spawn } = require('node:child_process');
const { promisify } = require('node:util');

const runFile = promisify(execFile);
// RenderJob::warmupTicks reserves the first second for the pre-roll seek.
const firstCaptureTick = 64;

// In-memory + persistent metadata cache keyed by normalized path + size:mtimeMs.
// Avoids spawning FilmmakerDemoInfo.exe repeatedly when reopening or switching demos (<5 ms cached).
const demoMetaMemCache = new Map();
const mapListMemCache = new Map();

function demoCacheFilePath() {
  const base = process.env.APPDATA || os.tmpdir();
  return path.join(base, 'HLAE', 'source_mvm', 'blender-demo-cache.json');
}

function readDemoDiskCache() {
  try {
    const raw = fs.readFileSync(demoCacheFilePath(), 'utf8');
    const parsed = JSON.parse(raw);
    return parsed && typeof parsed === 'object' ? parsed : {};
  } catch {
    return {};
  }
}

function writeDemoDiskCache(entries) {
  try {
    const target = demoCacheFilePath();
    fs.mkdirSync(path.dirname(target), { recursive: true });
    // Keep cache bounded to the most recent 256 demos.
    const keys = Object.keys(entries);
    if (keys.length > 256) {
      keys.sort((a, b) => (entries[a].cachedAt || 0) - (entries[b].cachedAt || 0));
      for (const k of keys.slice(0, keys.length - 256)) delete entries[k];
    }
    const tmp = target + '.tmp';
    fs.writeFileSync(tmp, JSON.stringify(entries), 'utf8');
    fs.renameSync(tmp, target);
  } catch {
    // Cache persistence is best-effort; never fail demo inspection on read-only paths.
  }
}

function demoStamp(filePath) {
  const st = fs.statSync(filePath);
  return `${st.size}:${Math.trunc(st.mtimeMs)}`;
}

function fileExists(file) {
  try { return fs.statSync(file).isFile(); } catch { return false; }
}

function exportTools(repo, runtimeBin = '', host = '', fxAssets = '') {
  const automation = path.join(repo, 'Automation');
  const bin = path.join(runtimeBin || path.join(repo, 'build', 'source2-release', 'bin'), 'x64');
  return {
    importer: path.join(repo, 'Python', 'blender', 'blender_take.py'),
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
  const normKey = path.resolve(demo).toLowerCase();
  const stamp = demoStamp(demo);
  const mem = demoMetaMemCache.get(normKey);
  if (mem && mem.stamp === stamp) {
    return { ...mem.value };
  }
  const disk = readDemoDiskCache();
  const cached = disk[normKey];
  if (cached && cached.stamp === stamp && cached.value && Array.isArray(cached.value.players) && cached.value.players.length) {
    demoMetaMemCache.set(normKey, { stamp, value: cached.value });
    return { ...cached.value };
  }

  const header = Buffer.alloc(8);
  const file = await fs.promises.open(demo, 'r');
  try { await file.read(header); } finally { await file.close(); }
  if (header.toString('ascii', 0, 7) === 'HL2DEMO') {
    throw new Error('This is a CS:GO demo. Use the CS:GO port picker to choose a CS2 map, then select the converted replay.');
  }

  // Fast metadata path (<70 ms on 350 MB demos) reads header, fileinfo offset, and first full packet userinfo.
  let metadata = null;
  try {
    const { stdout } = await runFile(demoInfo, [demo, '-fast'], { windowsHide: true, maxBuffer: 8 * 1024 * 1024, timeout: 30000 });
    const parsed = JSON.parse(stdout);
    if (parsed && parsed.ok && Array.isArray(parsed.players) && parsed.players.length > 0) {
      metadata = parsed;
    }
  } catch {
    // Older helper binary without -fast or unreadable fast path: fall back to full scan below.
  }

  if (!metadata) {
    const { stdout } = await runFile(demoInfo, [demo], { windowsHide: true, maxBuffer: 16 * 1024 * 1024, timeout: 180000 });
    metadata = JSON.parse(stdout);
  }

  const players = (metadata.players || [])
    .filter((player) => typeof player.steamId === 'string' && /^\d{17}$/.test(player.steamId))
    .map(({ steamId, name }) => ({ steamId, name }));
  const endTick = Number.isSafeInteger(metadata.durationTicks) && metadata.durationTicks > 0
    ? metadata.durationTicks + 1 : Math.ceil(metadata.durationSeconds * 64);
  if (!metadata.ok || !players.length || !Number.isSafeInteger(endTick) || endTick <= firstCaptureTick) {
    throw new Error('This demo does not report a playable range and player POV.');
  }
  const result = {
    map: metadata.map,
    players,
    firstTick: firstCaptureTick,
    endTick,
    networkProtocol: metadata.networkProtocol || 0,
    buildNum: metadata.buildNum || 0,
    compatibility: metadata.compatibility || 'unknown',
  };
  demoMetaMemCache.set(normKey, { stamp, value: result });
  disk[normKey] = { stamp, value: result, cachedAt: Date.now() };
  writeDemoDiskCache(disk);
  return { ...result };
}

function installedMaps(install) {
  if (!install) return [];
  const folder = path.join(install, 'game', 'csgo', 'maps');
  if (!fs.existsSync(folder)) return [];
  const workshopRoot = path.resolve(install, '..', '..', 'workshop', 'content', '730');
  const folderMtime = fs.statSync(folder).mtimeMs;
  const wsMtime = fs.statSync(workshopRoot, { throwIfNoEntry: false })?.mtimeMs || 0;
  const cacheKey = `${path.resolve(install).toLowerCase()}|${folderMtime}|${wsMtime}`;
  const hit = mapListMemCache.get(cacheKey);
  if (hit) return [...hit];
  const maps = fs.readdirSync(folder, { withFileTypes: true })
    .filter((entry) => entry.isFile() && /^[a-z0-9_]+\.vpk$/i.test(entry.name)
      && !/_(?:dir|skybox|preview|\d{3})\.vpk$/i.test(entry.name))
    .map((entry) => path.parse(entry.name).name).sort().concat([...workshopMaps(install).keys()].sort());
  mapListMemCache.clear();
  mapListMemCache.set(cacheKey, maps);
  return [...maps];
}

function exportCommand(tools, install, request, inspected) {
  checkFile(request.vrf, '.exe', 'Source 2 Viewer CLI executable');
  const { steamId, inTick, outTick, output } = request;
  const gameinfo = path.join(install, 'game', 'csgo', 'gameinfo.gi');
  if (!fileExists(gameinfo)) throw new Error('Choose an installed CS2 game in Game settings.');
  const standalone = request.mode === 'map' || request.mode === 'glb';
  const workshop = standalone && typeof request.map === 'string' && request.map.startsWith('Workshop · ')
    ? workshopMaps(install).get(request.map) : null;
  if (standalone && !workshop && !installedMaps(install).includes(request.map)) throw new Error('Choose an installed CS2 map.');
  const name = workshop ? workshop.name : request.map;
  const packagePath = standalone ? path.join(path.dirname(gameinfo), 'maps', name + '.vpk') : '';
  if (request.mode === 'glb') {
    if (typeof output !== 'string' || !path.isAbsolute(output) || !fs.statSync(output, { throwIfNoEntry: false })?.isDirectory()) {
      throw new Error('Choose a folder for the GLB and textures.');
    }
    // The converter writes external images relative to the GLB. Isolate each export.
    const folder = fs.mkdtempSync(path.join(output, name + '-'));
    const target = path.join(folder, name + '.glb');
    return { executable: request.vrf, target, workshop, args: ['-i', packagePath, '-f', `maps/${name}.vmap_c`,
      '-o', target, '--gltf_export_format', 'glb', '--gltf_textures_adapt', '--game', gameinfo, '--quiet'] };
  }
  checkFile(request.blender, '.exe', 'Blender executable');
  if (typeof output !== 'string' || !path.isAbsolute(output) || path.extname(output).toLowerCase() !== '.blend'
    || fs.existsSync(output)) {
    throw new Error('Choose a new Blender file.');
  }
  const cache = request.cache === '' ? path.join(path.dirname(output), 'SourceMVM Cache') : request.cache;
  if (typeof cache !== 'string' || !path.isAbsolute(cache)
      || ((request.cache || fs.existsSync(cache)) && !fs.statSync(cache, { throwIfNoEntry: false })?.isDirectory())) {
    throw new Error('Choose an existing asset cache folder.');
  }
  if (request.mode === 'map') {
    const args = ['-b', '--factory-startup', '-Y', '--python-exit-code', '1', '--python', tools.importer, '--',
      '--map', packagePath, '--gameinfo', gameinfo,
      '--output', output, '--cache', cache, '--vrf', request.vrf];
    if (request.packTextures !== false) args.push('--pack-textures');
    if (request.engine === 'eevee' || request.engine === 'cycles') args.push('--engine', request.engine);
    if (Number.isSafeInteger(request.maxTexture) && request.maxTexture >= 0) args.push('--max-texture', String(request.maxTexture));
    if (!workshop && fileExists(tools.mapData)) {
      args.push('--map-data-tool', tools.mapData, '--map-sounds');
      if (request.bakedLighting !== false) args.push('--baked-lighting');
    }
    return { executable: request.blender, args, workshop };
  }
  if (request.mode !== 'demo' || !inspected || inspected.demo !== request.demo
      || !inspected.players.some((player) => player.steamId === steamId)
      || !Number.isSafeInteger(inTick) || !Number.isSafeInteger(outTick)
      || inTick < firstCaptureTick || inTick >= outTick || outTick > inspected.endTick || outTick > 2147483647) {
    throw new Error('Choose a player and a tick range within the selected demo.');
  }
  checkFile(request.demo, '.dem', 'CS2 demo');
  const args = ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', tools.script,
    '-Cs2Dir', install, '-Demo', request.demo, '-SteamId', steamId, '-InTick', String(inTick),
    '-OutTick', String(outTick), '-Output', output, '-Cache', cache, '-Blender', request.blender,
    '-Vrf', request.vrf];
  if (request.packTextures !== false) args.push('-PackTextures');
  if (request.engine === 'eevee' || request.engine === 'cycles') args.push('-Engine', request.engine);
  if (Number.isSafeInteger(request.fps) && request.fps > 0) args.push('-Fps', String(request.fps));
  if (Number.isSafeInteger(request.maxTexture) && request.maxTexture >= 0) args.push('-MaxTexture', String(request.maxTexture));
  // powershell.exe -File cannot pass a switch as false; the authored mode turns baked lighting off.
  if (request.bakedLighting === false) args.push('-LightingMode', 'authored');
  // Let recorder startup settle before the edit. Preserve the full pre-roll near tick 64.
  if (inTick >= firstCaptureTick + 32 && request.leadIn !== false) args.push('-LeadInTicks', '32');
  if (fileExists(tools.mapData)) args.push('-MapDataTool', tools.mapData, '-MapSounds');
  if (tools.runtimeBin) args.push('-RuntimeBinOverride', tools.runtimeBin);
  if (tools.host) args.push('-NativeHostOverride', tools.host);
  if (tools.fxAssets) args.push('-FxAssetsGameDir', tools.fxAssets);
  if (request.width) args.push('-Width', String(request.width), '-Height', String(request.height));
  if (request.fullMap === true) args.push('-FullMap');
  else args.push('-VisibleArea', '-PaddingMetres', '4');
  if (request.resume === true) args.push('-ResumeCapture');
  return { executable: 'powershell.exe', args };
}

// A converter can exit successfully after skipping every model. Read only the JSON
// chunk, leaving the much larger binary vertex and index buffers on disk.
async function checkMapGlb(target) {
  const file = await fs.promises.open(target, 'r');
  let document;
  try {
    const header = Buffer.alloc(20);
    const { size } = await file.stat();
    if ((await file.read(header)).bytesRead !== 20 || header.toString('ascii', 0, 4) !== 'glTF'
        || header.readUInt32LE(4) !== 2 || header.readUInt32LE(8) !== size
        || header.toString('ascii', 16, 20) !== 'JSON' || header.readUInt32LE(12) > size - 20) {
      throw new Error('The converter produced an incomplete GLB.');
    }
    const json = Buffer.alloc(header.readUInt32LE(12));
    let offset = 0;
    while (offset < json.length) {
      const { bytesRead } = await file.read(json, offset, json.length - offset);
      if (!bytesRead) throw new Error('The map GLB was truncated.');
      offset += bytesRead;
    }
    document = JSON.parse(json.toString('utf8'));
  } finally { await file.close(); }
  if (!document.meshes?.some((mesh) => mesh.primitives?.length)) {
    throw new Error('The map has no geometry. Check the installed CS2 files and converter.');
  }
  const base = path.dirname(target);
  for (const { uri } of document.images || []) {
    if (!uri || uri.startsWith('data:')) continue;
    const texture = path.resolve(base, decodeURIComponent(uri));
    const relative = path.relative(base, texture);
    if (relative.startsWith('..' + path.sep) || path.isAbsolute(relative) || relative === '..') {
      throw new Error('A map texture points outside the export folder.');
    }
    const info = await fs.promises.stat(texture).catch(() => null);
    if (!info?.isFile() || !info.size) throw new Error(`Missing map texture ${relative}. Check the installed game files.`);
  }
}

async function startExport(repo, tools, install, request, inspected, onProgress, cancelFile = '') {
  const { executable, args, target = request.output, workshop } = exportCommand(tools, install, request, inspected);
  if (workshop) {
    const glb = request.mode === 'glb';
    const cache = glb ? path.join(request.output, 'SourceMVM Cache') : args[args.indexOf('--cache') + 1];
    const { nested, gameinfo } = await prepareWorkshop(workshop, install, request.vrf, cache, onProgress,
      () => cancelFile && fileExists(cancelFile));
    onProgress('Building ' + workshop.name + '…');
    if (glb) {
      args[args.indexOf('-i') + 1] = nested;
      args[args.indexOf('--game') + 1] = gameinfo;
    } else {
      const model = path.join(path.dirname(gameinfo), workshop.name + '.glb');
      await runFile(request.vrf, ['-i', nested, '-f', 'maps/' + workshop.name + '.vmap_c',
        '-o', model, '--gltf_export_format', 'glb', '--gltf_textures_adapt', '--game', gameinfo, '--quiet'],
      { windowsHide: true });
      await checkMapGlb(model);
      if (cancelFile && fileExists(cancelFile)) throw new Error('Export canceled.');
      args[args.indexOf('--map') + 1] = model;
    }
  }
  return new Promise((resolve, reject) => {
    const child = spawn(executable, args, { cwd: repo, windowsHide: true,
      env: { ...process.env, SOURCEMVM_EXPORT_CANCEL: cancelFile } });
    let tail = '';
    let outputTail = '';
    child.stdout.on('data', (chunk) => {
      outputTail = (outputTail + String(chunk)).slice(-2000);
      const lines = String(chunk).trimEnd().split(/\r?\n/);
      const line = lines.reverse().find((message) => /^(Launching CS2|Demo ready|SourceMVM:)/.test(message));
      if (line) onProgress(line.startsWith('Demo ready') ? 'Recording the selected range…' : line);
    });
    child.stderr.on('data', (chunk) => { tail = (tail + String(chunk)).slice(-4000); });
    child.on('error', reject);
    child.on('close', (code) => {
      let saved = false;
      try {
        const info = fs.statSync(target);
        saved = info.isFile() && info.size > 0;
      } catch { /* Converter failed or the destination was removed. */ }
      if (code === 0 && saved) {
        if (request.mode === 'glb') resolve(checkMapGlb(target).then(() => target));
        else resolve(target);
      } else if (cancelFile && fileExists(cancelFile)) {
        reject(new Error('Export canceled. Any recording already completed is available for reuse.'));
      } else reject(new Error(tail.trim() || outputTail.trim() || (code === 0
        ? 'Export finished without writing the selected file.' : `Export stopped with exit code ${code}.`)));
    });
  });
}

module.exports = { exportTools, fileExists, inspectDemo, installedMaps, exportCommand, checkMapGlb, startExport };
