# Clappy's tour (onboarding)

Clappy is a clapperboard who shows a new user around SOURCE:MVM inside CS2. The tour is an opening,
seven short cards and an ending, about a minute in all. It only points: nothing is locked, no card
waits for the user to do something, and nothing in the user's setup is touched.

Clappy is not the paperclip. The paperclip is an easter egg with the internal id `clippy`
(`mirv_filmmaker egg clippy`) and is described in
[the easter-egg notes](../../Assets/easter-eggs/README.md).

## When it opens

By itself once, at the main menu, on the first launch of release 1.0 or later:

1. The main menu has been up for five seconds. A demo opened from the command line passes through the
   menu faster than that.
2. The What's new popup has been closed, or three minutes have passed without it.
3. `onboarding.seen` in the settings does not hold the tour's version. Nothing older wrote that
   setting, so a user who updates sees the tour once too.

It counts as seen when it is skipped, when its ending is reached, or after ten seconds on screen, so
quitting CS2 in the middle does not bring it back. A build that is not an installed release has no
version and never opens it. To try the first launch in such a build, run `mvm_onboarding reset`
and go to the main menu.

## Leaving

Escape, **Skip the tour**, the close box and **Done** all leave on the first press. Clappy waves, says
how to bring him back and drops out of the picture (2.6 seconds, with nothing clickable and nothing
blocked). Escape stays with whatever else has the keyboard: the console, a text field in the editor,
CS2's menu over a demo, and the F8 blackout. An easter egg on screen takes Escape before the tour.

## The cards

| Card | Points at |
| --- | --- |
| Your demos | The **+** in Movie Making, or the gold film button when that page is not open |
| Press Watch | The demo's **Watch** button, or the gold film button |
| Open the editor | **Open editor** on the demo bar |
| Three workspaces | |
| Your first shot | |
| Find any setting | |
| Direct bots | |

A card names a real control and points at it when it is on screen. When it is not (a menu card during
a demo), the card still reads on its own and there is no spotlight. The editor, Config and Render are the native
UI, which Panorama cannot spotlight, so those cards only describe. Labels in the text have to match
the controls they name, in every language. Keys come from the user's own bindings (`K('marker.place', 'K')`).

## Commands

| Command | Effect |
| --- | --- |
| `mvm_onboarding` | Open the tour, on the card it was left on |
| `mvm_onboarding restart` | Back to the opening |
| `mvm_onboarding off` | End it, as Escape and Skip do |
| `mvm_onboarding chatter on\|off` | Chatter sound while he talks |
| `mvm_onboarding go tour <step>` | Jump to a card, counted from 0. One past the last is the ending |
| `mvm_onboarding pos reset` | Put him back in his own spot after a drag |
| `mvm_onboarding reset` | Open by itself at the main menu again, as on a first launch |
| `mvm_onboarding status` | Print the current state |

`mirv_filmmaker onboarding ...` takes the same arguments. The panel's buttons use that form, and the
panel also sends `finished` (the ending was reached), `pos <x> <y>` (a drag ended) and `asst ...`
(where Clappy is on screen).

## Behaviour

- Text types out quickly. The clapper top opens and shuts on the syllables, and the chatter plays
  CS2's `UIPanorama.rename_teletype` sound on the same beats. Clicking the text shows the whole line,
  or replays a finished one.
- The bubble is anchored at its bottom edge and reserves the full line's height, so the buttons stay
  put while a line types.
- With nothing spotlit, resting the cursor just outside him for half a second moves him to the other
  spot on the left. Holding the mouse on anything else fades him until about a second after release.
  He also fades slightly in a demo while there is no cursor.
- Drag the bubble's header row to move him anywhere. The spot is kept as screen fractions in C++, so it
  survives the switch from the menu to a demo.
- Poking him three times quickly makes him fall over with heart eyes. So does the ending.
- Only Clappy, his bubble and its buttons take clicks. A press on him belongs to Panorama alone
  (`Onboarding_ClickOnAssistant`), so a Next button over the game picture does not also grab the
  camera. Every other click reaches what is under it.
- He is hidden while a render or recording takes its frames with the UI in them, and during the F8
  blackout. Easter eggs stay away while the tour is up.

## Drawing him

Panorama has no vector paths and does not anti-alias the edges of rotated boxes. The clapper stripes
and the hearts are soft-edged gradients on unrotated squares, and the arms are chains of circles. Every
gradient is a plain `from()` to `to()`: a first draft with about 28 `color-stop()`s crashed CS2 in
`panorama.dll` on the first frame it drew. `Automation/tests/onboarding-easter-egg-tests.mjs` keeps
them out.

## Where it lives

| Part | File |
| --- | --- |
| First launch, state, Escape, the console command | `AfxHookSource2/Filmmaker/Onboarding/Onboarding.cpp` |
| Panel driver (context, cursor, when he is hidden) | `AfxHookSource2/Filmmaker/Panorama/OnboardingHud.cpp` |
| Bubble, buttons, placement, speech timing | `AfxHookSource2/Filmmaker/Panorama/OnboardingJs.h` |
| Clappy's rig and animation | `AfxHookSource2/Filmmaker/Panorama/OnboardingClappyJs.h` |
| The cards | `AfxHookSource2/Filmmaker/Panorama/OnboardingScriptJs.h` |
| The ending and the goodbye | `AfxHookSource2/Filmmaker/Panorama/OnboardingRoutesJs.h` |
| Spotlight | `AfxHookSource2/Filmmaker/Panorama/OnboardingGuideJs.h` |
| Finding the control a card points at | `AfxHookSource2/Filmmaker/Panorama/OnboardingLessonJs.h` |

The state lives in C++ so it survives the switch from the main menu to a demo. The panel is rebuilt in
the new context and says its current line again.

After changing a card, update the translations with `node Automation/i18n/catalog.mjs`. A big rework
that everyone should see again also needs a new `kTourVersion` in `Onboarding.cpp`.

## Checking it

The [browser mockup](../../UiMockup/README.md) shows every card, the ending, the goodbye and the
paperclip: `node UiMockup/capture-mock.mjs <view>` with `tour_opening`, `tour_1_demos` to
`tour_7_bots`, `tour_end`, `tour_goodbye` or `paperclip`. It takes `--lang` for long translations.

`mvm_debug start` logs every state change under `[onboarding]`, the context switches and panel builds.
`perf.ui` lines report the per-frame cost as `onboarding=`.
