'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { promisify } = require('node:util');
const run = promisify(require('node:child_process').execFile);

// Workshop items store playable maps as maps/<name>.vpk alongside shared resources.
// Read just the directory tree. Split archives index all chunks in the _dir file.
function mapNames(file) {
  const fd = fs.openSync(file, 'r');
  try {
    const header = Buffer.alloc(12);
    if (fs.readSync(fd, header) !== 12 || header.readUInt32LE(0) !== 0x55aa1234) return [];
    const version = header.readUInt32LE(4);
    const size = header.readUInt32LE(8);
    if (![1, 2].includes(version) || size > 16 * 1024 * 1024) return [];
    const tree = Buffer.alloc(size);
    if (fs.readSync(fd, tree, 0, size, version === 1 ? 12 : 28) !== size) return [];
    let cursor = 0;
    function readName() {
      const end = tree.indexOf(0, cursor);
      if (end === -1) throw new Error('Incomplete VPK index');
      const name = tree.toString('utf8', cursor, end);
      cursor = end + 1;
      return name;
    }
    for (let ext = readName(); ext; ext = readName()) {
      const names = [];
      for (let folder = readName(); folder; folder = readName()) {
        for (let name = readName(); name; name = readName()) {
          if (tree.readUInt16LE(cursor + 16) !== 0xffff) return [];
          cursor += 18 + tree.readUInt16LE(cursor + 4);
          if (ext === 'vpk' && folder === 'maps' && /^[a-z0-9_-]+$/i.test(name)
              && !/_(skybox|preview|dir|\d{3})$/i.test(name)) names.push(name);
        }
      }
      if (ext === 'vpk') return names;
    }
    return [];
  } finally { fs.closeSync(fd); }
}

function workshopMaps(install) {
  const root = path.resolve(install, '..', '..', 'workshop', 'content', '730');
  const maps = new Map();
  let items;
  try { items = fs.readdirSync(root, { withFileTypes: true }); } catch { return maps; }
  for (const item of items) {
    const id = item.name;
    if (!item.isDirectory() || !/^\d+$/.test(id)) continue;
    for (const suffix of ['.vpk', '_dir.vpk']) {
      const file = path.join(root, id, id + suffix);
      try {
        if (!fs.lstatSync(file).isFile()) continue;
        for (const name of mapNames(file)) maps.set('Workshop · ' + name + ' (' + id + ')', { id, name, file });
      } catch { /* Ignore partial downloads. */ }
    }
  }
  return maps;
}

async function prepareWorkshop(map, install, converter, cache, progress, canceled) {
  const { file, name, id } = map;
  const info = fs.statSync(file);
  const folder = path.join(cache, 'Workshop', id + '-' + Math.floor(info.mtimeMs) + '-' + info.size);
  const nested = path.join(folder, 'maps', name + '.vpk');
  const gameinfo = path.join(folder, 'gameinfo.gi');
  const assets = path.join(folder, 'assets');
  await fs.promises.mkdir(folder, { recursive: true });
  const extract = async (args, dest) => {
    if (canceled()) throw new Error('Export canceled.');
    await run(converter, ['-i', file, ...args, '-o', dest, '--quiet'], { windowsHide: true });
  };
  progress('Extracting Workshop map ' + name + '…');
  await extract(['-f', 'maps/' + name + '.vpk'], folder);
  if (!fs.existsSync(nested)) throw new Error('The Workshop map package could not be extracted.');
  progress('Reading shared Workshop models and textures…');
  const types = 'vmat_c,vtex_c,vmdl_c,vmesh_c,vagrp_c,vanim_c';
  const listing = await run(converter, ['-i', file, '-l', '-e', types], { windowsHide: true, maxBuffer: 32 * 1024 * 1024 })
    .catch(error => {
      if (/No files matched/.test(error.message)) return { stdout: '' };
      throw error;
    });
  if (/\.(?:vmat|vtex|vmdl|vmesh|vagrp|vanim)_c\b/i.test(listing.stdout)) {
    await fs.promises.mkdir(assets, { recursive: true });
    await extract(['-e', types], assets);
  }
  const folders = [assets, ...['csgo', 'csgo_imported', 'csgo_core', 'core'].map(dir => path.join(install, 'game', dir))];
  const paths = folders.filter(dir => fs.existsSync(dir)).map(dir => 'Game "' + dir.replaceAll('\\', '/') + '"');
  const content = 'GameInfo { game "Workshop export" FileSystem { SteamAppId "730" SearchPaths { ' + paths.join(' ') + ' } } }';
  await fs.promises.writeFile(gameinfo, content);
  if (canceled()) throw new Error('Export canceled.');
  return { nested, gameinfo };
}

module.exports = { workshopMaps, prepareWorkshop };
