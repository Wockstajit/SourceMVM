// Clappy's first-launch tour and the easter eggs: when they may appear, how they leave, and that
// every card points at something that exists.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';

const root = new URL('../../', import.meta.url);
const read = (rel) => fs.readFileSync(new URL(rel, root), 'utf8').replace(/\r\n/g, '\n');
const film = (rel) => read(`AfxHookSource2/Filmmaker/${rel}`);
// Comments may name what the code must not do.
const withoutComments = (src) => src.replace(/\/\/.*$/gm, '');

// A function's body, from its signature to the closing brace in column 0.
const body = (src, signature) => {
  const start = src.indexOf(signature + ' {');
  assert.ok(start >= 0, `${signature} exists`);
  return src.slice(start, src.indexOf('\n}', start));
};
const inOrder = (src, ...parts) => {
  let at = -1;
  for (const part of parts) {
    const next = src.indexOf(part, at + 1);
    assert.ok(next > at, `"${part}" comes after what precedes it`);
    at = next;
  }
};

const onboarding = film('Onboarding/Onboarding.cpp');
const eggs = film('EasterEggs/EasterEggs.cpp');
const snake = film('EasterEggs/EasterEggSnake.cpp');
const osu = film('EasterEggs/Osu/OsuGame.cpp');
const panel = film('Panorama/OnboardingJs.h');

// The cards as the panel sees them. T() gives the text back; K() the default key.
const literal = (rel) => [...film(rel).matchAll(/R"OBJS\(([\s\S]*?)\)OBJS"/g)].map((m) => m[1]).join('');
const tour = new Function('T', 'K', `${literal('Panorama/OnboardingScriptJs.h')}
  ${literal('Panorama/OnboardingRoutesJs.h')}
  return { OPENING, CHOICES, ROUTES, FINALE, BYE_DONE, BYE_SKIPPED, SWOON };`)(
  (text, ...args) => text.replace(/\{(\d)\}/g, (_, i) => args[i]), (_, key) => key);

test('the tour opens by itself once, on release 1.0 or later', () => {
  const first = body(onboarding, 'void FirstLaunch(bool atMainMenu, unsigned long long nowMs)');
  assert.match(first, /seen != kTourVersion && ToolVersion_IsReleaseFrom\(1, 0\)/);
  inOrder(first, 'if (g_autoDone) return;', 'if (!atMainMenu)', 'kMenuSettleMs', 'ToolVersion_WhatsNewPending()', 'Open(true');
  const release = body(film('Community/ToolVersion.cpp'), 'bool ToolVersion_IsReleaseFrom(int major, int minor)');
  assert.match(release, /v\.Valid\(\) &&/, 'a dev build has no version and never opens it');
});

test('leaving the tour or reaching its ending marks it seen, and that is written at once', () => {
  assert.match(body(onboarding, 'void Leave(const char* why)'), /MarkSeen\(\);/);
  inOrder(body(onboarding, 'void MarkSeen()'), 'FilmmakerSettings_SetUi(kSeenKey, kTourVersion)', 'FilmmakerSettings_Flush()');
  assert.match(onboarding, /"finished"\)\) \{[^}]*MarkSeen\(\);/);
  assert.match(panel, /if \(atEnd\) cmd\('finished'\);/);
});

test('the goodbye lasts as long in the panel as in C++', () => {
  const cpp = onboarding.match(/kGoodbyeMs = (\d+);/)[1];
  assert.equal(panel.match(/BYE_MS = (\d+);/)[1], cpp);
});

test('the clapperboard is called Clappy, and the tour never says Clippy', () => {
  assert.equal(tour.OPENING.title, "Hi, I'm Clappy.");
  const dir = 'AfxHookSource2/Filmmaker/Panorama/';
  for (const name of fs.readdirSync(new URL(dir, root)).filter((n) => n.startsWith('Onboarding')))
    assert.ok(!/clippy/i.test(withoutComments(read(dir + name))), name);
  assert.ok(!/clippy/i.test(withoutComments(onboarding)));
});

test('the tour stays short', () => {
  const { steps } = tour.ROUTES.tour;
  assert.ok(steps.length >= 1 && steps.length <= 7, `${steps.length} cards`);
  for (const card of [tour.OPENING, ...steps, tour.FINALE, tour.BYE_SKIPPED]) {
    assert.ok(card.title && card.body.length <= 125, `"${card.title}" is ${card.body.length} characters`);
    assert.doesNotMatch(card.title + card.body, /\{\d\}|undefined|\u2014/, card.title);
  }
});

test('every control a card points at is built by one of our panels', () => {
  const sources = ['DemoOrganizerJs.h', 'FilmmakerGuiJs.h', 'DemoBarButtonsJs.h'].map((n) => film(`Panorama/${n}`)).join('\n');
  const targets = tour.ROUTES.tour.steps.flatMap((s) => s.target ?? []);
  assert.ok(targets.length > 0);
  for (const id of targets.flatMap((t) => t.split('>')))
    assert.ok(sources.includes(`'${id}'`), `${id} is a panel`);
});

test('Escape goes to an egg, then the tour, before CS2 and the native UI see it', () => {
  const input = read('AfxHookSource2/WindowInputHooks.cpp');
  inOrder(input, 'if (wParam == VK_ESCAPE && (uMsg == WM_KEYDOWN || uMsg == WM_KEYUP)) {',
    'Filmmaker::EasterEggs_OnEscape(uMsg, repeat, elsewhere)', 'Filmmaker::Onboarding_OnEscape(uMsg, repeat, elsewhere)',
    'if (IsForeignUiGatedMessage(uMsg)) {', 'Filmmaker::NativeUiInput_OnWindowMessage(');
});

test('the console, a text field, the menu over a demo and the blackout keep Escape', () => {
  const elsewhere = body(eggs, 'bool EasterEggs_KeyboardElsewhere()');
  for (const part of ['AfxConsoleVisible()', 'NativeUi_WantsKeyboard()', 'HudBlackout_Active()', 'UiInputGate_ForeignUiOpen(false)'])
    assert.ok(elsewhere.includes(part), part);
  assert.match(body(eggs, 'bool EasterEggs_OnEscape(unsigned msg, bool repeat, bool elsewhere)'), /g_escapeHeld = !elsewhere &&/);
  assert.match(body(onboarding, 'bool Onboarding_OnEscape(unsigned msg, bool repeat, bool elsewhere)'), /g_escapeHeld = !elsewhere &&/);
});

test('one Escape ends osu! and Snake too, and neither uses it for anything else', () => {
  assert.match(body(eggs, 'bool AnyOverlayEggUp()'), /Osu_Active\(\) \|\| Snake_Active\(\)/);
  const end = body(eggs, 'void EndOverlayEggs(bool dropVegas, const char* why)');
  for (const part of ['Osu_Close();', 'Snake_Close();', 'HideClippy();']) assert.ok(end.includes(part), part);
  assert.match(osu, /if \(vk == VK_ESCAPE\) return false;/);
  assert.doesNotMatch(snake, /VK_ESCAPE/);
});

test('eggs that change the picture stay out of every render and recording', () => {
  assert.match(body(eggs, 'const char* WorldBlockedReason()'), /RenderSessionDriver_IsActive\(\) \|\| AfxStreams_IsRcording\(\)/);
  assert.match(body(eggs, 'void EasterEggs_OnRenderStarted()'), /EndWorldEggs\(/);
  assert.match(film('Render/RenderSessionDriver.cpp'), /EasterEggs_OnRenderStarted\(\);/);
});

test('overlay eggs stay out of captured UI, map loads and the tour', () => {
  const blocked = body(eggs, 'const char* OverlayBlockedReason()');
  for (const part of ['ChromeHidden()', 'Onboarding_State().on', '!WorldReady()']) assert.ok(blocked.includes(part), part);
  assert.match(body(eggs, 'bool EasterEggs_MayPopUp()'), /!OverlayBlockedReason\(\) && !Typing\(\) && !EasterEggs_KeyboardElsewhere\(\)/);
});

test('Snake is still offered in a long render, unless the frames would show it', () => {
  assert.match(snake, /const bool inFrames = RenderSessionDriver_WantsChromeHidden\(\);/);
  assert.match(snake, /if \(!inFrames && !EasterEggs_MayPopUp\(\)\) return;/);
});

test('neither character uses a gradient that crashed CS2', () => {
  for (const name of ['OnboardingClappyJs.h', 'OnboardingJs.h', 'EasterEggClippyJs.h'])
    assert.ok(!withoutComments(film(`Panorama/${name}`)).includes('color-stop('), name);
});

test('the old practice session is gone for good', () => {
  for (const rel of ['Onboarding/PracticeSession.cpp', 'Onboarding/PracticeSession.h', 'Config/PracticeSessionFlag.h'])
    assert.ok(!fs.existsSync(new URL(`AfxHookSource2/Filmmaker/${rel}`, root)), rel);
  assert.doesNotMatch(read('AfxHookSource2/CMakeLists.txt'), /PracticeSession/);
});
