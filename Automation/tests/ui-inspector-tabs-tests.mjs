// The native UI's inspector sub-tabs (Ui/UiSection.h). A tab names its groups by id, and a group no
// tab names is not drawn, so a typo or a forgotten group hides settings without any error.

import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const uiDir = path.join(root, 'AfxHookSource2/Filmmaker/Ui');
const sectionDir = path.join(uiDir, 'Sections');

// Comments out, string literals untouched.
const code = (text) => text.replace(/("(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*')|\/\/[^\n]*|\/\*[\s\S]*?\*\//g,
  (all, literal) => literal ?? '');

const files = new Map(fs.readdirSync(sectionDir).filter((name) => name.endsWith('.cpp'))
  .map((name) => [name, code(fs.readFileSync(path.join(sectionDir, name), 'utf8'))]));
const all = [...files.values()].join('\n');

// From the bracket at `open`: the index of its partner and the top-level comma-separated parts inside.
function bracket(text, open) {
  const parts = [];
  let depth = 0, from = open + 1;
  for (let i = open; i < text.length; ++i) {
    const c = text[i];
    if (c === '"' || c === "'") {
      for (++i; text[i] !== c; ++i) if (text[i] === '\\') ++i;
    } else if ('([{'.includes(c)) ++depth;
    else if (')]}'.includes(c)) {
      if (--depth === 0) {
        parts.push(text.slice(from, i).trim());
        return { end: i, parts: parts.filter((p) => p !== '') };
      }
    } else if (c === ',' && depth === 1) {
      parts.push(text.slice(from, i).trim());
      from = i + 1;
    }
  }
  throw new Error(`unclosed bracket: ${text.slice(open, open + 80)}`);
}

const literals = (text) => [...text.matchAll(/"((?:\\.|[^"\\])*)"/g)].map((m) => m[1]);

// Every InspectorTab table: { file, name, tabs: [{ label, groups: [], find: [] }] }. A two-dimensional
// table gives one entry per row, since only one row shows at a time.
const tables = [];
for (const [file, text] of files) {
  for (const m of text.matchAll(/static const InspectorTab (\w+)((?:\[\d*\])+)\s*=\s*\{/g)) {
    const [, name, dims] = m;
    const outer = bracket(text, m.index + m[0].length - 1).parts;
    const rows = dims.split('[').length > 2 ? outer.map((row) => bracket(row, 0).parts) : [outer];
    rows.forEach((row, r) => tables.push({
      file,
      name: rows.length > 1 ? `${name}[${r}]` : name,
      tabs: row.map((entry) => {
        const [label, groups, find] = bracket(entry, 0).parts;
        return { label, groups: literals(groups ?? '').join('').split(' ').filter(Boolean),
          find: literals(find ?? '').join('').split(';').filter(Boolean) };
      }),
    }));
  }
}

// The group ids some Group(c, col, id, ...) call draws.
function drawnGroups() {
  const ids = new Set();
  const weather = /kWeatherGroups\[5\]\s*=\s*\{/.exec(all);
  const weatherIds = literals(bracket(all, weather.index + weather[0].length - 1).parts.join(','));
  for (const m of all.matchAll(/(?<![\w.>:])Group\(/g)) {
    const args = bracket(all, m.index + m[0].length - 1).parts;
    if (args[0] !== 'c') continue; // the declaration, or another function of the same name
    const id = args[2];
    const indexed = /^kWeatherGroups\[(\d+)\]$/.exec(id);
    if (indexed) ids.add(weatherIds[Number(indexed[1])]);
    else if (id === 'groupId') {
      // PivotGroup passes the id its caller gives it.
      for (const call of all.matchAll(/(?<![\w.>:])PivotGroup\(/g)) {
        const passed = bracket(all, call.index + call[0].length - 1).parts;
        if (passed[0] === 'c') literals(passed[3]).forEach((v) => ids.add(v));
      }
    } else {
      const found = literals(id);
      assert.ok(found.length, `Group() id this test cannot read: ${id}`);
      found.forEach((v) => ids.add(v));
    }
  }
  return ids;
}

const drawn = drawnGroups();
const named = new Set(tables.flatMap((t) => t.tabs.flatMap((tab) => tab.groups)));
const card = (id) => id.slice(0, id.lastIndexOf('.'));

// What a section's Key() answers. Customize is in Camera and in Config, so it has two.
function sectionKeys(file) {
  const text = files.get(file);
  const returned = /Key\(\) const override\s*\{\s*return ([^;]+);/.exec(text)[1];
  if (returned === 'kKey')
    return literals(/kKey\s*=\s*("[^"]*")/.exec(fs.readFileSync(path.join(sectionDir, 'SceneUi.h'), 'utf8'))[1]);
  if (returned === 'm_key')
    return [...text.matchAll(/static \w+Section s\(Workspace::\w+, "([^"]+)"\)/g)].map((m) => m[1]);
  return literals(returned);
}

test('every Tabs() is read', () => {
  for (const [file, text] of files) {
    if (!/\bint Tabs\(/.test(text)) continue;
    assert.ok(tables.some((t) => t.file === file), `${file}: Tabs() without a table this test can read`);
  }
  for (const t of tables) {
    assert.ok(t.tabs.length >= 2, `${t.file} ${t.name}: fewer than two tabs draw no strip`);
    for (const tab of t.tabs) assert.ok(tab.groups.length, `${t.file} ${t.name} ${tab.label}: no groups`);
  }
});

test('every group a tab names is drawn', () => {
  for (const t of tables)
    for (const tab of t.tabs)
      for (const id of tab.groups) assert.ok(drawn.has(id), `${t.file} ${t.name}: no Group() draws "${id}"`);
});

test('every group of a tabbed card is on a tab', () => {
  const cards = new Set([...named].map(card));
  const lost = [...drawn].filter((id) => cards.has(card(id)) && !named.has(id));
  assert.deepEqual(lost, [], 'these groups would never be drawn');
});

test('no table names a group twice', () => {
  for (const t of tables) {
    const ids = t.tabs.flatMap((tab) => tab.groups);
    assert.deepEqual(ids.filter((id, i) => ids.indexOf(id) !== i), [], `${t.file} ${t.name}`);
  }
});

test('tab labels are marked for translation', () => {
  for (const t of tables)
    for (const tab of t.tabs) assert.match(tab.label, /^TX\("(?:\\.|[^"\\])+"\)$/, `${t.file} ${t.name}`);
});

test('a tab opened by its key exists', () => {
  const keys = [...all.matchAll(/values\["tab\.([\w.]+)\.(\d+)"\]\s*=\s*(\d+)/g)];
  assert.ok(keys.length, 'no tab is opened by key: drop this test');
  for (const [, group, count, index] of keys) {
    const table = tables.find((t) => t.tabs[0].groups[0] === group && t.tabs.length === Number(count));
    assert.ok(table && Number(index) < table.tabs.length, `no tabs start with "${group}" and number ${count}`);
  }
});

test("a tab's find words are search words of its section", () => {
  const shell = code(fs.readFileSync(path.join(uiDir, 'UiShell.cpp'), 'utf8'));
  const start = /kSearchWords\[\]\s*=\s*\{/.exec(shell);
  const words = new Map(bracket(shell, start.index + start[0].length - 1).parts.map((entry) => {
    const [key, list] = bracket(entry, 0).parts;
    return [literals(key)[0], new Set(literals(list))];
  }));
  for (const t of tables) {
    const find = t.tabs.flatMap((tab) => tab.find);
    if (!find.length) continue;
    const keys = sectionKeys(t.file);
    assert.ok(keys.length, `${t.file}: no section key with search words`);
    for (const key of keys)
      for (const word of find)
        assert.ok(words.get(key).has(word), `${t.file} ${t.name}: "${word}" is not in kSearchWords for ${key}`);
  }
});
