// Audit batch 4: command-line safety and camera-path undo.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';

const read = (rel) => fs.readFileSync(new URL(`../../AfxHookSource2/Filmmaker/${rel}`, import.meta.url), 'utf8');

test('a queued demo-list command is always one line', () => {
  const gui = read('Panorama/FilmmakerGuiJs.h');
  assert.match(gui, /var line = String\(command\)\.replace\(\/\[\\r\\n\]\+\/g, ' '\);/);
  assert.doesNotMatch(gui, /GetAttributeString\('cmd', ''\) \+ command \+/);
});

test('every camera-path keyframe edit can be undone', () => {
  const path = read('Movie/CameraPath.cpp');
  const body = (signature) => {
    const start = path.indexOf(signature);
    assert.ok(start >= 0, signature);
    return path.slice(start, path.indexOf('\n}', start));
  };
  for (const fn of ['void CameraPath::PlaceMarker()', 'int CameraPath::PlaceMarkerAt(', 'void CameraPath::DeleteIndex(',
    'void CameraPath::DeleteAll(', 'void CameraPath::SetEaseIndex(', 'void CameraPath::SetSpeedMulIndex(',
    'void CameraPath::SetSelectedSpeedMul(']) {
    assert.match(body(fn), /PushCurveUndo\(\);/, `${fn} records an undo step`);
  }
  // Re-posing a marker on an occupied tick is an edit too, not only adding a new one.
  assert.match(body('void CameraPath::PlaceMarker()'), /if \(existing\.tick != m\.tick\) continue;\s*PushCurveUndo\(\);/);
});
