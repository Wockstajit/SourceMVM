import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import blender from '../../SourceMovieMakerLauncher/electron/blender-export.cjs';

function fixture(t) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'launcher blender '));
  t.after(() => fs.rmSync(root, { recursive: true, force: true }));
  const file = (name) => {
    const target = path.join(root, name);
    fs.mkdirSync(path.dirname(target), { recursive: true });
    fs.writeFileSync(target, '');
    return target;
  };
  file('game/csgo/gameinfo.gi');
  const tools = blender.exportTools(root);
  const common = { blender: file('blender.exe'), vrf: file('Source2Viewer-CLI.exe'),
    cache: '', output: path.join(root, 'shot.blend') };
  return { root, file, tools, common };
}

test('installed maps use background Blender without a demo, injector or game process', (t) => {
  const { root, file, tools, common } = fixture(t);
  const map = file('game/csgo/maps/de_cache.vpk');
  for (const extra of ['de_cache_skybox.vpk', 'pak01_dir.vpk', 'pak01_001.vpk', 'readme.txt']) {
    file('game/csgo/maps/' + extra);
  }
  assert.deepEqual(blender.installedMaps(root), ['de_cache']);
  const run = (name) => blender.exportCommand(tools, root, { ...common, mode: 'map', map: name });
  const { executable, args } = run('de_cache');
  assert.equal(executable, common.blender);
  assert.equal(args[args.indexOf('--map') + 1], map);
  assert.equal(args[args.indexOf('--cache') + 1], path.join(root, 'SourceMVM Cache'));
  assert.ok(args.includes('-b') && args.includes('--pack-textures') && !args.includes('--take'));
  assert.ok(!args.includes('--map-sounds'));
  tools.mapData = file('MapDataTool.exe');
  assert.ok(run('de_cache').args.includes('--map-sounds'));
  assert.throws(() => run('../de_cache'), /installed CS2 map/);
  file('shot.blend');
  assert.throws(() => run('de_cache'), /new Blender file/);
});

test('demo exports crop the map by default and pack assets, with a bounded exclusive tick range', (t) => {
  const { root, file, tools, common } = fixture(t);
  const steamId = '76561198000000001';
  const inspected = { demo: file('test.dem'), endTick: 127, players: [{ steamId }] };
  tools.mapData = file('MapDataTool.exe');
  const run = (override = {}) => blender.exportCommand(tools, root, {
    ...common, mode: 'demo', demo: inspected.demo, steamId, inTick: 126, outTick: 127, ...override,
  }, inspected);
  const { executable, args } = run();
  assert.equal(executable, 'powershell.exe');
  assert.equal(args[args.indexOf('-OutTick') + 1], '127');
  for (const flag of ['-PackTextures', '-MapSounds']) assert.ok(args.includes(flag));
  assert.ok(!args.includes('-FullMap'));
  assert.equal(args[args.indexOf('-PaddingMetres') + 1], '4');
  assert.ok(args.includes('-VisibleArea'));
  assert.ok(!run({ fullMap: false }).args.includes('-FullMap'));
  const full = run({ fullMap: true }).args;
  assert.ok(full.includes('-FullMap') && !full.includes('-VisibleArea'));
  assert.equal(args[args.indexOf('-LeadInTicks') + 1], '32');
  assert.ok(!run({ inTick: 64 }).args.includes('-LeadInTicks'));
  assert.ok(!run({ leadIn: false }).args.includes('-LeadInTicks'));
  assert.ok(run({ resume: true }).args.includes('-ResumeCapture'));
  assert.ok(!args.includes('-ResumeCapture'));
  for (const invalid of [{ inTick: 127 }, { inTick: 63 }, { outTick: 128 }, { inTick: 64.5 },
    { steamId: '76561198000000002' }, { demo: file('other.dem') }]) {
    assert.throws(() => run(invalid), /tick range/);
  }
});

test('GLB maps only require the converter and use an isolated texture folder on each run', (t) => {
  const { root, file, tools, common } = fixture(t);
  const map = file('game/csgo/maps/de_cache.vpk');
  const run = (override = {}) => blender.exportCommand(tools, root, {
    mode: 'glb', map: 'de_cache', vrf: common.vrf, output: root, ...override,
  });
  const { executable, target, args } = run();
  assert.equal(executable, common.vrf);
  assert.equal(path.dirname(path.dirname(target)), root);
  assert.equal(path.basename(target), 'de_cache.glb');
  assert.ok(fs.statSync(path.dirname(target)).isDirectory());
  assert.equal(args[args.indexOf('-o') + 1], target);
  assert.equal(args[args.indexOf('-i') + 1], map);
  assert.equal(args[args.indexOf('-f') + 1], 'maps/de_cache.vmap_c');
  assert.ok(args.includes('--gltf_textures_adapt'));
  assert.notEqual(run().target, target);
  assert.throws(() => run({ map: '../de_cache' }), /installed CS2 map/);
  assert.throws(() => run({ output: map }), /folder/);
});

test('GLB validation rejects empty geometry, missing textures and incomplete files', async (t) => {
  const { file } = fixture(t);
  const target = file('map.glb');
  const write = (scene) => {
    const data = Buffer.from(JSON.stringify(scene));
    const header = Buffer.alloc(20);
    header.write('glTF');
    header.writeUInt32LE(2, 4);
    header.writeUInt32LE(20 + data.length, 8);
    header.writeUInt32LE(data.length, 12);
    header.write('JSON', 16);
    fs.writeFileSync(target, Buffer.concat([header, data]));
  };
  await assert.rejects(blender.checkMapGlb(target), /incomplete/);
  write({ scenes: [{}] });
  await assert.rejects(blender.checkMapGlb(target), /no geometry/);
  const meshes = [{ primitives: [{}] }];
  write({ meshes, images: [{ uri: '../outside.png' }] });
  await assert.rejects(blender.checkMapGlb(target), /outside/);
  write({ meshes, images: [{ uri: 'stone%20tile.png' }, { bufferView: 1 }] });
  await assert.rejects(blender.checkMapGlb(target), /Missing map texture/);
  fs.writeFileSync(file('stone tile.png'), 'fixture');
  await blender.checkMapGlb(target);
});

test('CS:GO demos get port instructions before the CS2 parser runs', async (t) => {
  const { file } = fixture(t);
  const demo = file('legacy.dem');
  fs.writeFileSync(demo, 'HL2DEMO\0');
  await assert.rejects(blender.inspectDemo('no-need-for-parser', demo), /CS:GO port picker/);
});

test('packaged Blender replay includes its conversion helper and launch scripts', () => {
  const manifest = new URL('../../SourceMovieMakerLauncher/package.json', import.meta.url);
  const resources = JSON.parse(fs.readFileSync(manifest, 'utf8')).build.extraResources;
  const scripts = resources.find((entry) => entry.to === 'Automation').filter;
  for (const file of ['launch/launch-demo.ps1', 'lib/DemoPlayback.ps1', 'cinematics/export-blender-take.ps1']) {
    assert.ok(scripts.includes(file), file);
    assert.ok(fs.existsSync(new URL('../' + file, import.meta.url)), file);
  }
});

test('Workshop discovery handles split packages, preloaded bytes and duplicate map names', (t) => {
  const { root, file, common, tools } = fixture(t);
  const install = path.join(root, 'steamapps/common/CS2');
  file('steamapps/common/CS2/game/csgo/gameinfo.gi');
  file('steamapps/common/CS2/game/csgo/maps/de_stock.vpk');
  const entry = Buffer.alloc(20);
  entry.writeUInt16LE(2, 4);
  entry.writeUInt16LE(0xffff, 16);
  const tree = Buffer.concat([Buffer.from('vpk\0maps/prefabs\0sky\0'), entry,
    Buffer.from('\0maps\0de_test\0'), entry, Buffer.from('../bad\0'), entry, Buffer.alloc(3)]);
  const header = Buffer.alloc(28);
  header.writeUInt32LE(0x55aa1234);
  header.writeUInt32LE(2, 4);
  header.writeUInt32LE(tree.length, 8);
  for (const name of ['111/111_dir.vpk', '222/222.vpk']) {
    fs.writeFileSync(file('steamapps/workshop/content/730/' + name), Buffer.concat([header, tree]));
  }
  fs.writeFileSync(file('steamapps/workshop/content/730/333/333.vpk'), header);
  const maps = blender.installedMaps(install);
  assert.deepEqual(maps, ['de_stock', 'Workshop · de_test (111)', 'Workshop · de_test (222)']);
  const task = blender.exportCommand(tools, install, { ...common, mode: 'map', map: maps[1] });
  assert.equal(task.workshop.name, 'de_test');
  assert.equal(task.workshop.id, '111');
  assert.ok(!task.args.includes('--baked-lighting'));
  assert.throws(() => blender.exportCommand(tools, install,
    { ...common, mode: 'map', map: 'Workshop · de_test (444)' }), /installed CS2 map/);
});

test('render engine, quality, fps, lighting and asset packing options propagate cleanly', (t) => {
  const { root, file, tools, common } = fixture(t);
  file('game/csgo/maps/de_mirage.vpk');
  tools.mapData = file('MapDataTool.exe');
  const mapTask = blender.exportCommand(tools, root, {
    ...common, mode: 'map', map: 'de_mirage', engine: 'eevee', maxTexture: 1024, packTextures: false, bakedLighting: false,
  });
  assert.equal(mapTask.args[mapTask.args.indexOf('--engine') + 1], 'eevee');
  assert.equal(mapTask.args[mapTask.args.indexOf('--max-texture') + 1], '1024');
  assert.ok(!mapTask.args.includes('--pack-textures'));
  assert.ok(!mapTask.args.includes('--baked-lighting'));

  const steamId = '76561198000000001';
  const inspected = { demo: file('test.dem'), endTick: 200, players: [{ steamId }] };
  const demoTask = blender.exportCommand(tools, root, {
    ...common, mode: 'demo', demo: inspected.demo, steamId, inTick: 100, outTick: 164,
    engine: 'eevee', maxTexture: 1024, fps: 60, packTextures: false, bakedLighting: false,
  }, inspected);
  assert.equal(demoTask.args[demoTask.args.indexOf('-Engine') + 1], 'eevee');
  assert.equal(demoTask.args[demoTask.args.indexOf('-MaxTexture') + 1], '1024');
  assert.equal(demoTask.args[demoTask.args.indexOf('-Fps') + 1], '60');
  assert.ok(!demoTask.args.includes('-PackTextures'));
  assert.equal(demoTask.args[demoTask.args.indexOf('-LightingMode') + 1], 'authored');
  assert.ok(!demoTask.args.some((arg) => String(arg).includes('$false')), 'powershell -File cannot bind $false');
});
