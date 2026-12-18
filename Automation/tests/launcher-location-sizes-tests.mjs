import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import vm from 'node:vm';

const main = fs.readFileSync(new URL('../../SourceMovieMakerLauncher/electron/main.cjs', import.meta.url), 'utf8');
const locations = main.slice(main.indexOf('function pathEntry('), main.indexOf('async function revealPath('));

async function fixture(overrides = {}) {
  const temporary = await fs.promises.mkdtemp(path.join(os.tmpdir(), 'mvm-locations-'));
  const root = await fs.promises.realpath(temporary);
  const hlae = path.join(root, 'HLAE');
  const appData = path.join(root, 'launcher');
  const payload = path.join(appData, 'payload');
  const environment = path.join(hlae, 'source_mvm', 'environment');
  const cache = path.join(environment, 'occlusion');
  const settings = path.join(hlae, 'filmmaker_settings.json');
  const reads = { stat: [], readdir: [], realpath: [] };
  const promises = {};
  for (const method of Object.keys(reads)) {
    promises[method] = (file, ...args) => {
      reads[method].push(file);
      return (overrides[method] || fs.promises[method])(file, ...args);
    };
  }
  const context = vm.createContext({
    path, fs: { existsSync: fs.existsSync, promises },
    app: { getPath: name => name === 'appData' ? root : appData },
    runtimePayload: { payloadRoot: () => payload },
  });
  vm.runInContext(locations, context);
  return { root, hlae, environment, cache, settings, appData, payload, reads, measure: context.pathSizes };
}

test('Locations measures each file and directory once for nested, duplicate and disjoint rows', async t => {
  const f = await fixture();
  t.after(() => fs.promises.rm(f.root, { recursive: true, force: true }));
  await fs.promises.mkdir(f.cache, { recursive: true });
  await fs.promises.mkdir(f.payload, { recursive: true });
  await fs.promises.writeFile(path.join(f.cache, 'map.bin'), '12345');
  await fs.promises.writeFile(path.join(f.environment, 'look'), '12');
  await fs.promises.writeFile(f.settings, '123');
  await fs.promises.writeFile(path.join(f.payload, 'runtime'), '1234');
  const missing = path.join(f.hlae, 'debuglogs');
  const forbidden = path.join(f.root, 'unrelated');
  const targets = [f.hlae, f.settings, f.appData, f.environment, f.cache, f.payload, f.cache, missing, forbidden, null];
  assert.deepEqual({ ...await f.measure(targets) }, {
    [f.hlae]: 10, [f.environment]: 7, [f.cache]: 5, [f.settings]: 3, [f.payload]: 4, [f.appData]: 4, [missing]: 0,
  });
  for (const calls of Object.values(f.reads)) {
    assert.equal(calls.length, new Set(calls).size, 'repeated read: ' + calls.join(', '));
    assert.ok(!calls.includes(forbidden));
  }
  assert.deepEqual({ ...await f.measure('invalid') }, {});
});

test('a requested junction has its own size and is skipped when measuring its parent', async t => {
  const f = await fixture();
  // Remove the link itself before cleaning up the fixture.
  let linked = false;
  t.after(async () => {
    if (linked) await fs.promises.unlink(f.cache);
    await fs.promises.rm(f.root, { recursive: true, force: true });
  });
  await fs.promises.mkdir(f.environment, { recursive: true });
  await fs.promises.mkdir(f.payload, { recursive: true });
  await fs.promises.writeFile(path.join(f.payload, 'map'), '12345');
  try { await fs.promises.symlink(f.payload, f.cache, 'junction'); }
  catch (error) {
    if (!['EPERM', 'EACCES'].includes(error.code)) throw error;
    t.skip('Creating a directory junction is restricted in this environment');
    return;
  }
  linked = true;
  assert.deepEqual({ ...await f.measure([f.hlae, f.cache, f.payload, f.appData]) }, {
    [f.hlae]: 0, [f.cache]: 5, [f.payload]: 5, [f.appData]: 5,
  });
  assert.equal(f.reads.stat.filter(file => file === path.join(f.payload, 'map')).length, 1);
  assert.equal(f.reads.readdir.filter(file => file === f.payload).length, 1);
});

test('inaccessible folders do not prevent measuring a separately requested descendant', async t => {
  const f = await fixture({
    readdir(directory, ...args) {
      if (directory === f.environment) throw new Error('cannot list');
      return fs.promises.readdir(directory, ...args);
    },
    stat(file) {
      if (file === f.settings) throw new Error('cannot stat');
      return fs.promises.stat(file);
    },
  });
  t.after(() => fs.promises.rm(f.root, { recursive: true, force: true }));
  await fs.promises.mkdir(f.cache, { recursive: true });
  await fs.promises.writeFile(path.join(f.cache, 'map'), '12345');
  await fs.promises.writeFile(f.settings, '123');
  assert.deepEqual({ ...await f.measure([f.hlae, f.environment, f.cache, f.settings]) }, {
    [f.hlae]: 0, [f.environment]: 0, [f.cache]: 5, [f.settings]: 0,
  });
});
