# Film craft

How to film a CS2 moment so it feels like a movie. The camera numbers were measured on 130 montage camera
paths (47 of them on Nuke). The pacing rules come from studied After Effects edits. The MCP server's
`film_guide` tool serves this page, and [shotplan.py](../../Python/cinematics/shotplan.py) holds the
same values as styles.

## Workflow

1. Find the moment: `demo_kills`, then `demo_track` for about 300 ticks around it.
2. Say what the shot is about in one sentence: who, what they do, and which tick is the peak.
3. `shot_scout` for clear positions, then `shot_plan`. Fix every wall, occlusion and jerk it reports.
4. `shot_still` on the first, peak and last tick. Judge the picture, not the numbers.
5. `shot_render` or `before_after`, then `take_frames`.

Numbers find faults. They never say that a shot is good; look at the frames.

## Lens and roll

| | Slowest quarter | Median | Fastest quarter |
| --- | --- | --- | --- |
| FOV, Nuke paths | 51 | 65 | 74 |
| FOV, all paths | 45 | 54 | 90 |
| Held roll, Nuke paths | 0° | 12° | 18° |
| Held roll, all paths | 0° | 5° | 16° |

- Pick one FOV and keep it for the whole beat. At least three quarters of the paths never zoom.
- Pick one roll and hold it. Three quarters of the paths never animate roll. A roll that drifts reads as
  a mistake; a roll that is held reads as a choice.
- Use a level horizon for slow, wide or symmetrical shots. Use 10–18° for action.
- A longer lens from farther away makes the background large and fast. A wide lens close up makes the
  subject large and distorts hands and guns.

## Speed and length

| | 10% | 25% | Median | 75% | 90% |
| --- | --- | --- | --- | --- | --- |
| Length, Nuke paths (s) | 0.7 | 1.2 | 1.6 | 3.1 | 6.9 |
| Length, all paths (s) | 0.6 | 0.8 | 1.4 | 5.2 | 7.9 |
| Typical speed, Nuke (units/s) | 75 | 99 | 202 | 232 | 294 |
| Peak speed, Nuke (units/s) | 114 | 134 | 295 | 380 | 494 |
| Typical turn, Nuke (°/s) | 9 | 21 | 25 | 82 | 135 |
| Peak turn, Nuke (°/s) | 13 | 30 | 50 | 127 | 266 |

- Place a key every 0.2–0.3 s and let the spacing set the speed. The paths use no per-key easing.
- Never let the camera stop. A quiet shot still has a slow push.
- Whips are rare: a tenth of the paths turn faster than about 600 °/s. End a whip on the subject.

## Framing

- Put the subject's eye line on a third (±0.33 of the half frame) or a golden line (±0.236).
- Leave room in front of the way the subject moves or aims. `lead: "auto"` does this.
- Keep the whole gun and both hands in the frame, or frame from the head to the waist. Do not cut a limb
  at the joint.
- Get the target into the background when the shot allows it, so that the kill has a cause and a result.
- Center the subject only for a symmetrical set or at the end of a whip.

## Ramps

- Record at real speed. Slow motion is made in the edit from the extra frames, never by slowing the replay.
- Crawl, snap, crawl: slow into the peak, full speed on the hit, and slow after it. One ramp per clip.
- Put the peak tick on the beat.
- Capture 180–240 fps for a ramp to a quarter of real speed. The studied montage paths capture at 500 fps.
  Do not interpolate missing frames.

## Cuts

- Cut at the fastest point. The outgoing shot accelerates into the cut, and the incoming shot slows down
  out of it, moving the same way on the screen.
- A fast section holds a shot for 0.7–1.0 s. Leave a nearly still second before the busiest part.
- A hit rises in 1–3 frames and falls back over 14–20 frames, with no bounce.
- Use at most three full-frame flashes in a second.

## Before and After

- Both sides use the same replay, tick range, path, frame rate and size. `before_after` renders both and
  fails when the cameras differ.
- Before is stock CS2: every SOURCE:MVM effect off. Placed props stay in the scene, so use a replay
  without any.
- Change what the look changes and nothing else. A different time, angle or crop makes the wipe jump.
- Pick a view where the effect fills a good part of the frame: wet ground needs ground, a new sky needs sky.
- Wipe or cut while the camera moves. Movement hides the seam and shows that both sides are one shot.
- A pair on another map (`after_map`) has the same camera and players but new surroundings. Use a whip or a flash for
  that join, not a slow wipe.
