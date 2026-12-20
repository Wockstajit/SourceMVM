// The fake per-frame state feed.
//
// In game, C++ serialises this object and pushes it onto the root panel before calling render().
// Here the mockup owns it instead, so every panel populates exactly as it would mid-demo. Field
// names are the real contract -- they were lifted from the `st.*` reads across all the extracted
// scripts and from the C++ builders (ConfigHud::BuildStateJson, CameraTimelineHud::BuildStateJson,
// CameraEditorHud::BuildStateJson) -- so a rename on the C++ side shows up here as a dead control
// rather than as a silently wrong mockup.

(function (global) {
  'use strict';

  var TICK_RATE = 64;
  var LENS_RAIN_DEFAULTS = {
    'rain.amount': 26, 'rain.size': 0.7, 'rain.slide': 1, 'rain.trails': 0.3,
    'rain.impact': 0.35, 'rain.refraction': 0.75, 'rain.blur': 0.48, 'rain.visibility': 1
  };

  // The five camera keys every surface shares. Declared up front because the graph editor needs
  // the SAME keys expressed as per-channel curves, and two independent copies would drift.
  var MARKERS = [
    { tick: 41900, x: -410.2, y: 1200.5, z: 128.0, pitch: 4.5, yaw: 91.2, roll: 0, fov: 90, ease: 2, speedMul: 1.0 },
    { tick: 42250, x: -260.8, y: 1310.1, z: 141.5, pitch: 2.0, yaw: 74.6, roll: -1.5, fov: 86, ease: 2, speedMul: 1.0 },
    { tick: 42600, x: -95.4, y: 1402.7, z: 155.2, pitch: -1.2, yaw: 58.9, roll: -2.0, fov: 82, ease: 2, speedMul: 1.0 },
    { tick: 43100, x: 140.6, y: 1488.3, z: 168.9, pitch: -3.4, yaw: 41.0, roll: 0, fov: 78, ease: 3, speedMul: 1.25 },
    { tick: 43700, x: 402.1, y: 1550.0, z: 172.4, pitch: -2.1, yaw: 25.7, roll: 0, fov: 75, ease: 1, speedMul: 1.0 }
  ];

  // Graph-editor model: one entry per curve, each carrying its own value range and its keys as
  // {id, t, v, sel}. Built from MARKERS so the graph and the timeline always agree.
  // Channel ids are NUMERIC (0..6) — GraphEditorJs looks them up with chById(c), matching C++.
  var CHANNEL_NAMES = ['Pos X', 'Pos Y', 'Pos Z', 'Pitch', 'Yaw', 'Roll', 'FOV'];
  var CHANNEL_COLORS = ['#ff8885', '#80d680', '#69a7ff', '#fd96d7', '#c89cff', '#25c8ff', '#ff9a5a'];
  var CHANNEL_KEYS = ['x', 'y', 'z', 'pitch', 'yaw', 'roll', 'fov'];
  var CHANNEL_RANGE = {
    x: [-600, 600], y: [1100, 1650], z: [80, 220],
    pitch: [-45, 45], yaw: [0, 180], roll: [-30, 30], fov: [40, 120]
  };
  function makeChannels(selectedIndex, markers) {
    markers = markers || MARKERS;
    return CHANNEL_KEYS.map(function (name, idx) {
      return {
        ch: idx, name: CHANNEL_NAMES[idx], color: CHANNEL_COLORS[idx],
        vis: true, solo: false, edit: true,
        min: CHANNEL_RANGE[name][0], max: CHANNEL_RANGE[name][1],
        keys: markers.map(function (m, i) {
          return { id: i, t: m.tick, v: m[name], sel: i === selectedIndex };
        })
      };
    });
  }

  var SCENE_CATALOG = global.MvmSceneCatalog;
  var SCENE_BASELINE = global.MvmSceneKeys.baseline();
  function rebuildSceneDerived(sk) { global.MvmSceneKeys.sync(sk, sk.tick || 0); }
  function syncSceneResolved(sk,tick) { sk.tick=tick;global.MvmSceneKeys.sync(sk,tick); }
  function makeSceneKeys() { return global.MvmSceneKeys.create(); }

  function clone(o) { return JSON.parse(JSON.stringify(o)); }

  // A ten-player roster for Customize Player: donk is spectated, two players are dead (one with a
  // last-seen loadout, one with nothing but their body's gloves and agent), and one name is long
  // enough to make the player list wrap.
  function makeCustomize() {
    function w(entityIndex, defIndex, paintKit, wear) {
      return { entityIndex: entityIndex, defIndex: defIndex, paintKit: paintKit, wear: wear, pickup: false, ownerSteamId: '', ownerName: '' };
    }
    function loadout(pawn, ctrl, steam, name, team, active, primary, secondary, knife, gloves, agent) {
      return {
        pawnIndex: pawn, controllerIndex: ctrl, key: 'steam:' + steam, steamId: steam, name: name, team: team,
        activeWeaponIndex: primary ? primary.entityIndex : -1, activeWeaponDefIndex: active,
        activeWeaponOwnerSteamId: '', activeWeaponOwnerName: '', activeWeaponPickup: false,
        weapons: { primary: primary, secondary: secondary, knife: knife, gloves: gloves }, agentModel: agent
      };
    }
    var T_AGENT = 'agents/models/tm_phoenix/tm_phoenix.vmdl', CT_AGENT = 'agents/models/ctm_sas/ctm_sas.vmdl';
    var rows = [
      [12, 3, '76561199063068840', 'donk', 2, true, false, 7, w(214, 7, 675, 0.06), w(215, 61, 38, 0.02), w(216, 42, 0, 0), { defIndex: 5027, paintKit: 10037, wear: 0.15 }, T_AGENT],
      [13, 4, '76561198034202275', 'sh1ro', 2, true, false, 9, w(220, 9, 344, 0.03), w(221, 4, 0, 0), w(222, 507, 409, 0.01), null, T_AGENT],
      [15, 6, '76561198146734573', 'zont1x', 2, false, true, 7, w(230, 7, 180, 0.12), w(231, 4, 0, 0), w(232, 42, 0, 0), null, T_AGENT],
      [16, 7, '76561198995880877', 'xX_FlickGod_Supreme_2026_Xx', 2, true, false, 7, w(240, 7, 0, 0), w(241, 4, 0, 0), w(242, 42, 0, 0), null, T_AGENT],
      [17, 8, '76561198119236104', 'magixx', 2, true, false, 32, null, w(251, 32, 0, 0), w(252, 42, 0, 0), null, T_AGENT],
      [14, 5, '76561198386265483', 'm0NESY', 3, true, false, 9, w(233, 9, 344, 0.11), w(234, 1, 0, 0), w(235, 42, 0, 0), { defIndex: 5030, paintKit: 10047, wear: 0.22 }, CT_AGENT],
      [18, 9, '76561198068422762', 'NiKo', 3, true, false, 7, w(260, 16, 309, 0.07), w(261, 61, 0, 0), w(262, 500, 0, 0), null, CT_AGENT],
      [19, 10, '76561197991348083', 'huNter-', 3, false, false, 0, null, null, null, { defIndex: 5030, paintKit: 10048, wear: 0.31 }, CT_AGENT],
      [20, 11, '76561198012872053', 'kyxsan', 3, true, false, 61, null, w(281, 61, 504, 0.04), w(282, 500, 0, 0), null, CT_AGENT],
      [21, 2, '76561198176878303', 'Snax', 3, true, false, 9, w(290, 9, 0, 0), w(291, 61, 0, 0), w(292, 500, 0, 0), null, CT_AGENT]
    ];
    var players = rows.map(function (r) {
      return {
        controller: r[0], pawn: r[1], alive: r[5], team: r[4], slot: r[0] - 12, name: r[3],
        key: 'steam:' + r[2], steamId: r[2], lastSeen: r[6],
        loadout: loadout(r[1], r[0], r[2], r[3], r[4], r[7], r[8], r[9], r[10], r[11], r[12])
      };
    });
    players.sort(function (a, b) { return (a.team - b.team) || (a.name.toLowerCase() < b.name.toLowerCase() ? -1 : 1); });
    return { target: 12, source: 'spectated', spectated: 12, players: players };
  }

  function makeState() {
    var st = {
      // ---- navigation truth ---------------------------------------------------
      // The HUD drivers do not share one feed: ConfigHud, CameraEditorHud, GraphExp and
      // FxDebugHud each publish their own `enabled`, MovieHud and CameraTimeline both have a
      // `visible`/`open`, MovieHud and MarkerHud both have a `mode`. One flat model cannot hold
      // both meanings of a key, so the colliding ones live under the owner they belong to and
      // app.js projects them back out per script (stateFor). Everything else stays flat because
      // it means the same thing to every reader.
      //
      // `nav` is what the engine keeps in the HUD objects' m_enabled flags plus Render_IsModalOpen
      // and HudBlackout_Active: which workspace is up. The mockup boots CLOSED, like the game
      // after a demo loads.
      nav: {
        context: 'ingame',      // ingame | menu-demos | menu-video (which Panorama context is up)
        configOpen: false,      // ConfigHud::m_enabled
        editorOpen: false,      // CameraEditorHud::m_enabled
        renderOpen: false,      // Render_IsModalOpen (a modal ON the editor)
        customizeOpen: false,   // the Customize Player modal was asked for
        customizeOverConfig: false, // ...over CONFIG ('config customize'), the editor workspace closed
        blackout: false,        // HudBlackout_Active (F8)
        forceDeathNotices: 0,   // cl_drawhud_force_deathnotices: 1 keeps the kill feed through F8 / Hide All
        forceRadar: 0           // cl_drawhud_force_radar: 1 keeps the radar the same way
      },
      // Movie/TimelineDock.cpp: the tab is remembered across closes; host/hosted/visible are what
      // Claim/Release/Apply write into CameraTimelineHud and GraphEditorExperimentHud.
      dock: {
        tab: 'native',          // native | timeline  (TimelineDock g_tab)
        host: 'none',           // none | editor | config   (TimelineDock g_host)
        hosted: false,          // CameraTimelineHud::m_editorHosted
        tlVisible: false,       // CameraTimelineHud::m_visible (the docked camera timeline)
        graphEnabled: false     // GraphEditorExperimentHud::m_enabled
      },
      // MovieHud: the F8-era director card. Visible by default (MovieHud.h), hidden by the
      // workspaces while they are open and restored on exit.
      movie: { visible: true, mode: 'First person', prev: null },
      // MarkerHud: editing | reposition | previewArmed | previewPlaying, plus its card and notice.
      marker: { mode: 'editing', menuOpen: true, notice: '' },
      // AimCrosshairHud. Off at rest, like the game; values are the C++ defaults
      // (AimCrosshairHud.h: size 7, gap 4, thickness 2, rgb 0,255,120, dot on, centre off).
      aim: { on: false, valid: true, front: true, sx: 0.5, sy: 0.5, size: 7, gap: 4, thick: 2,
             col: 'rgba(0,255,120,1)', dot: true, centre: false, view: 0, debugbg: false },
      // FxDebugHud: `mirv_filmmaker fx debughud on` -- a diagnostic, off until asked for.
      fxdbg: { enabled: false, litMuzzle: 0, litTracer: 0, litOnSmoke: 0, litModSmoke: 0 },
      // EasterEggs_BuildOverlayJson: modes, the cursor feed, and one-shot event ids.
      eggs: { hidden: false, egirl: false, cx: 0.5, cy: 0.5, cvis: true, click: 0,
              hint: { id: 0 }, vegas: 0, clippy: { id: 0, show: false },
              disco: false, bay: 0, wes: { on: false, chapter: 0, title: '' } },
      // Onboarding.cpp's OnboardingState: off until `mvm_onboarding` opens it.
      onboarding: { on: false, closed: false, voice: true, route: '', step: 0, rev: 0, px: -1, py: -1 },

      // ---- session / context ------------------------------------------------
      demo: true,              // demo playback (not a live mvm_test map)
      cursor: true,            // UI owns the mouse
      cursorForced: false,
      mvmDebug: false,
      hudView: 'full',
      hudScale: 1.0,
      // The inspector column's width, as InspectorWidth.h publishes it every frame. The panels
      // each keep a live copy for the drag and sync back to this number, so it has to be in the
      // feed from the first frame or they disagree about where the column's edge is.
      inspW: 640,
      winW: 1920, winH: 1080,
      previewHudHidden: false,
      previewRect: [0, 0, 1, 1],

      // ---- mouse pipe (drives shift-drag on every slider) --------------------
      mx: 0, my: 0, lmb: false, rmb: false, shift: false, mseq: 0,

      // ---- demo clock -------------------------------------------------------
      tick: 42350, tickMin: 0, tickMax: 115200,
      demoStartTick: 0, demoEndTick: 115200,
      playing: false, scrubbing: false, scrubTick: 42350,
      timescale: 1.0, time: 661.7,
      // constSpeed is a MULTIPLIER the marker card formats with toFixed(1), not a flag.
      speedMode: 'Manual', speedMul: 1.0, constSpeed: 1.0, autoSnap: true,
      interp: true, interpDegraded: false,

      // ---- playback loop ----------------------------------------------------
      loopOn: true, loopReady: true, loopIn: 41800, loopOut: 43900,

      // ---- camera path / timeline ------------------------------------------
      pathLive: false,
      graphDrive: false,
      canUndo: true, canRedo: false,
      // `count` is the camera-key total the timeline header and the marker card both read;
      // `selCount` is the same number under the name the inspectors use.
      count: 5, selected: 2, selCount: 5,
      selEase: 2, selSpeedMul: 1.0, selIsLast: false,
      // The key editor reads the selected key's full transform off `sel` (x/y/z + pitch/yaw/roll),
      // not just its tick and lens, so mirror the whole marker rather than a subset.
      sel: Object.assign({}, MARKERS[2], { isLast: false }),
      markers: clone(MARKERS),
      // Every camera key's tick, in order: the Path rail lists the cameras with their ticks.
      keyTicks: MARKERS.map(function (m) { return m.tick; }),
      keys: MARKERS.map(function (m) { return { t: m.tick, fov: m.fov != null ? m.fov : 90, roll: m.roll != null ? m.roll : 0, ease: m.ease || 0 }; }),
      tickRate: TICK_RATE,
      // CameraTracks_StateJson: one camera until `camtracks add`; the shim keeps it current.
      tracks: { active: 0, follow: true, program: false, first: -1, last: -1,
        list: [{ name: 'Cam A', keys: MARKERS.length, first: MARKERS[0].tick, last: MARKERS[MARKERS.length - 1].tick }], cuts: [] },
      // Per-keyframe shake is an ARRAY of {i, s} (marker index + style key), not a map -- the
      // timeline builds its "has a shake" dots by mapping over it.
      shakes: [{ i: 3, s: 'handheld' }],

      // Live camera readout on the Movie HUD director card.
      ox: -95.4, oy: 1402.7, oz: 155.2, pitch: -1.2, yaw: 58.9, roll: -2.0, fov: 82,
      // CameraPath::TimingName(): 'Live' | 'Freeze' (the timeline's Live / Freeze pair).
      timing: 'Live',

      // ---- follow / attach --------------------------------------------------
      // FollowCamera::BuildStateJson. A player is selected so the Attached mode's Mount row and its
      // Pick button (the Bone Picker, shim/commands.js followCommand) have something to work on.
      follow: {
        enabled: false, hasCamera: false, singleCamera: true, repositioning: false,
        type: 0, typeName: 'Player', mode: 0, weaponSource: 0, weaponPlayerIndex: -1, weaponFilterPlayer: -1,
        targetIndex: 3, targetHandle: 3145731, targetValid: true, targetDead: false, deathElapsed: 0,
        targetName: 'donk', targetDistance: 412, distanceLevel: 0,
        offset: [0, 0, 0], rotation: [0, 0, 0], fov: 90, look: 0.1, position: 0.04, prediction: 0,
        deadzone: 0, maxTurn: 720, autoDead: true, deathHold: 3, switchWeapon: false, switchBomb: false,
        holdLast: true, attachment: 'head', levelAim: false, clearance: true, picker: { open: false },
        attachPoints: [
          { id: 'head', label: 'Head', kind: 'attachment', valid: true },
          { id: 'eyes', label: 'Eyes', kind: 'view', valid: true },
          { id: 'chest', label: 'Chest', kind: 'attachment', valid: true },
          { id: 'pelvis', label: 'Pelvis', kind: 'attachment', valid: true },
          { id: 'weapon_hand_R', label: 'Right hand', kind: 'attachment', valid: true }
        ],
        candidates: [
          { index: 3, handle: 3145731, name: 'donk', team: 'T', alive: true, distance: 412, distanceLevel: 0 },
          { index: 5, handle: 5242885, name: 'ZywOo', team: 'CT', alive: true, distance: 980, distanceLevel: 0 }
        ],
        players: [{ index: 3, name: 'donk', team: 'T', alive: true }, { index: 5, name: 'ZywOo', team: 'CT', alive: true }],
        message: '', events: [], eventStatus: 0, debug: false, attachDebug: { active: false }
      },
      obsTarget: 'donk',

      // ---- surface visibility gates ----------------------------------------
      // captureHide blanks every Source MVM panel while a render job is capturing, so it must be
      // false here or the editor, marker card and timeline all build and then vanish. The
      // per-owner gates (dock open, movie card visible, marker mode) live under nav/dock/movie/
      // marker above.
      captureHide: false,
      hudHidden: false,
      editorPlay: false,

      // ---- render -----------------------------------------------------------
      // render.out is the OUTPUT SETTINGS OBJECT the workspace reads field by field (fps, codec,
      // resolution, folder...), not a path string.
      render: {
        // `avail` is what each range option is allowed to offer, not a boolean; `resOk` plus
        // resStart/resEnd are what make "Full Demo" and "Current Round" selectable instead of
        // reading "Demo bounds unavailable".
        avail: { pathKeys: 5, pathSel: 2, followReady: true },
        resOk: true, resStart: 0, resEnd: 115200,
        // Indices, as RenderCommand.cpp Render_BuildStateJson writes them: rangeMode is
        // RenderRangeMode, cameraSource RenderCameraSource, extension CameraPathExtension.
        // The game opens on Full Demo (0), resolved from the demo header.
        rangeMode: 0, tab: 0,
        startTick: 0, endTickExclusive: 115200, demoStart: 0, demoEnd: 115200,
        cameraSource: 4, extension: 0,
        sessionState: 0, prog: {}, warnCount: 0, fatalCount: 0, firstFatal: '',
        captureHide: false, jobActive: false, open: false,
        // The header's SOUND chip and OUTPUT > WHEN THE RENDER ENDS (RenderDoneSound.h).
        sound: { on: true, volume: 60 },
        // PREVIOUS RENDERS (RenderTakeHistory.cpp): this demo's earlier takes, newest first.
        // Render/RenderQueue.cpp and Movie/KillFeed.cpp (RenderQueue_AppendStateJson, KillFeed_AppendStateJson).
        queue: { running: false, current: -1, items: [
          { camera: 'pov', player: 'ropz', keys: 0, start: 41200, end: 41520, fps: 60, format: 'mp4', passes: 1, status: 'queued', note: '' },
          { camera: 'path', player: '', keys: 14, start: 41300, end: 41492, fps: 60, format: 'mp4', passes: 2, status: 'queued', note: '' }
        ] },
        killFeed: { only: 0, watched: 'ropz', players: [['ropz', ''], ['ZywOo', 'the GOAT'], ['donk', ''], ['m0NESY', ''], ['frozen', '']] },
        takes: [
          { name: 'match730_de_mirage_r12_2026-10-24_11-17-15', when: '2026-10-24T11:17:16', status: 'completed',
            start: 41800, end: 43900, fps: 60, frames: 1969, format: 'mp4', camera: 'path',
            passes: [['beauty', 'all'], ['key', 'gun'], ['depth', 'gun']] },
          { name: 'match730_de_mirage_r12_2026-10-24_10-54-33', when: '2026-10-24T10:54:35', status: 'canceled',
            start: 34800, end: 34832, fps: 30, frames: 9, format: 'tga', camera: 'pov',
            passes: [['beauty', 'all']] }
        ],
        pass: {
          hud: 0, cameraData: true, aeScale: 1, aeOrigin: true, blood: true, key: [0, 255, 0], depthNear: 8, depthFar: 4096, preview: 'all',
          list: [{ type: 'beauty', elements: 'all', stream: 'beauty' }], rendersPerFrame: 1
        },
        out: {
          folder: 'C:/Users/ExampleUser/Videos/SourceMVM', folderPending: false,
          project: 'match730_de_mirage_r12',
          format: 'mp4', formatName: 'MP4 (H.264)', formatOk: true, formatNote: '',
          // encoder RenderEncoder (0 CPU, 1 GPU, 2 Auto), speed RenderEncodeSpeed, nvenc the
          // RenderEncoderDetect state (2 = proven working, 3 = unavailable).
          encoder: 2, nvenc: 2, nvencNote: 'NVIDIA NVENC available',
          fps: 60, captureFps: 60, speed: 0, timescale: 1,
          width: 1920, height: 1080,
          crf: 18, bitrateKbps: 0,
          length: 32.8, drops: 0, join: true, push: false
        }
      },
      renderJobActive: false,
      renderRangeActive: true, renderRangeMode: 'loop',
      renderInTick: 41800, renderOutTickExclusive: 43900,

      // ---- Smooth View ------------------------------------------------------
      svOn: true,
      svBreathX: 0.24, svBreathY: 0.17, svStandAmp: 0.35, svWalkAmp: 0.6, svRunAmp: 0.9,
      svTiltEnabled: true, svTilt: 40, svTiltSpeed: 6.0, svTiltInv: false,
      svFalling: true, svJumping: true, svHealthSway: false,
      smoothViewDefault: false,
      fisheye: false,
      swayPct: 45, deadzonePct: 30, dzXhair: false, floatTight: 55, floatAmt: 40,

      // ---- Handheld ---------------------------------------------------------
      handheldOn: true, handheldDefault: false,
      hhSpeed: 55, hhIdle: 40, hhWalk: 65, hhRun: 85, hhDrift: 30, hhDriftDir: 0,
      hhPeriod: 2.4, hhVariance: 35, hhTilt: 25, hhCurve: 2, hhRegrip: 18,
      hhCenterLock: 40, hhCenterLockOn: true, hhVmDecoupled: true,

      // ---- Weapon Recoil ----------------------------------------------------
      wrOn: true, weaponRecoilDefault: false,
      wrAmount: 62, wrPunch: 48, wrRecovery: 55, wrSnap: 35,
      wrRot: 40, wrCamRot: 30, wrCamPos: 25, wrCamRoll: 15,
      wrPivot: 'grip', wrPivotOrb: false, wrStyle: 'style3',
      wrScope: 'type', wrScopeKey: 'rifle', wrScopeOwn: true, wrScopeCovers: true,
      wrLive: 'weapon_ak47', wrLiveSlot: 'primary', wrLiveType: 'rifle',
      wrOverrides: [
        { scope: 'weapon', key: 'weapon_ak47' },
        { scope: 'type', key: 'sniper' },
        { scope: 'slot', key: 'secondary' }
      ],

      // ---- Particle FX ------------------------------------------------------
      fxOn: true, fxReady: true, fxMoneyshot: false, fxMollyLights: false, fxHeLights: false, fxFlashLights: false,
      fx_impacts: 'on', fx_tracers: 'modern', fx_weaponfx: 'modern',
      fx_explosions: 'less', fx_bombfx: 'on', fx_molotov: 'on',
      fxKeep: true, keepCamera: true, keepRagdolls: false,
      camFovOn: true, camFov: 100,
      vmPerPlayer: true, vmFov: 68, vmX: 0, vmY: 0, vmZ: 0, vmLeftHanded: false,
      viewmodelDefault: true,

      // ---- Ragdolls ---------------------------------------------------------
      ragdollOn: true,
      rp_gravity: 100, rp_friction: 55, rp_collide: true, rp_limit: 12, rp_minage: 2,

      // ---- Lighting ---------------------------------------------------------
      exposure: -1,            // -1 = engine auto-exposure
      lightOk: true, lightUniform: true, lightRotationOk: true,
      lightR: 255, lightG: 240, lightB: 214, lightAmount: 65,
      engineLights: true, bakedLighting: true, bakedLightingOk: true,
      shadows: true, shadowsOk: true, bakedShadows: true, dynamicShadows: true,
      shaderShadows: false, shaderShadowSteps: 16, shaderShadowStepPixels: 4,
      shaderShadowStrength: 70, shaderShadowThickness: 30, customShadowStub: false,
      mod_world: '#8fa4b8', mod_world_on: false, mod_strength: 45,

      // ---- Atmosphere -------------------------------------------------------
      smokeT: 'default', smokeCT: 'default',
      smokeAppearance: false, smokeAppearanceReady: true,
      smoke_density: 0.85, smoke_wispy: 0, smoke_noise: 0.8, smoke_speed: 1.5,
      smoke_scale_low: 3, smoke_scale_high: 7, smoke_strength_low: 0.5, smoke_strength_high: 0.35,
      smoke_boil: -0.3, smoke_ray_step: 6,
      smoke_spread: 1, smoke_resolution: 32, smoke_voxel_size: 20, smoke_voxel_count: 32768,

      // ---- Weather & Sky ----------------------------------------------------
      skyCurrent: 'sky_dust2_02',
      skyList: [
        { name: 'sky_dust2_02', label: 'Dust II Day', image: '', rotation: 0, flipped: false, editable: false, builtin: true },
        { name: 'sky_cs15_daylight02_hdr', label: 'Daylight Clear', image: '', rotation: 0, flipped: false, editable: false, builtin: true },
        { name: 'sky_vertigoblue_hdr', label: 'Vertigo Blue', image: '', rotation: 15, flipped: false, editable: false, builtin: true },
        { name: 'mvm_dusk_custom', label: 'Dusk (custom)', image: '', rotation: 40, flipped: true, editable: true, builtin: false }
      ],
      skyEnts: 2, skyMirror: false, skyMoveSky: true, skyMoveFog: true,
      skyOrientOk: true, skyYaw: 40, skyPitch: 0,
      skyBuildState: 'idle', skyBuildBusy: false, skyBuildCan: true, skyBuildMsg: '',
      cloudMats: 3, cloudDensity: 55, cloudBright: 70, cloudDrift: 25, cloudSize: 60,
      sunVisible: true, sunYaw: 210, sunPitch: 32, sunGlowSize: 45,

      // ---- Environment (the added renderer) ---------------------------------
      // Mirrors EnvironmentDocument.cpp SerializeScene(): `climate` carries one field per entry in
      // ClimateSpecs(), so a key added there and not here shows up as a dead tile rather than as a
      // silently plausible mockup.
      envMap: 'de_dust2', envSelected: 0, envEditing: 0, envDragging: false, envEditRevision: 0, envGizmo: null,
      envOcclusionReady: true,
      envOcclusionPreparing: false,
      envBuildBusy: false,
      envBuildStatus: '',
      envOcclusionStatus: 'Map shadow geometry ready (de_dust2, 184k triangles).',
      envRender: 'Compositing 6 passes at half resolution',
      envSaved: 'Dusk storm', envDirty: true, envMessage: '',
      envAssets: ['barrel', 'crate_stack'],
      envTextures: ['concrete_albedo', 'concrete_normal'],
      envPresets: ['Dusk storm', 'Overcast morning'],
      // FilmmakerSettingsStore.cpp FilmmakerSettings_AppendPresetJson: the PRESETS chip's list.
      configPresets: ['Night match', 'Rainy B site'], configPreset: 'Night match',
      // Filmmaker/AltEnvironment: AltEnvironment.cpp AppendStateJson. The mock demo is on de_dust2; the
      // maps list mirrors a real install's mix of official maps and Workshop items (titles as published).
      altenv: { demo: true, demoMap: 'de_dust2', demoTitle: 'Dust2', pick: '', pickTitle: '', pickAddon: '',
        enabled: false, copy: false, applied: '', appliedTitle: '', draft: { x: 0, y: 0, z: 0, yaw: 0 },
        saved: { x: 0, y: 0, z: 0, yaw: 0 }, dirty: false, view: false, building: false, progress: 0, auto: false,
        autoProgress: 0, status: '', error: '', picStatus: '', feetStatus: '', feet: 0, mapsBusy: false,
        listSort: 'alike', listQuery: '', listTotal: 0, measuring: 0,
        maps: [
          { m: 'ar_shoots_night', t: 'Shoots Night', d: 1794740800 }, { m: 'cs_italy', t: 'Italy', d: 1794136000 }, { m: 'cs_office', t: 'Office', d: 1794481600 },
          { m: 'de_ancient', t: 'Ancient', d: 1793617600 }, { m: 'de_ancient_night', t: 'Ancient Night', d: 1794568000 }, { m: 'de_anubis', t: 'Anubis', d: 1793444800 },
          { m: 'de_inferno', t: 'Inferno', d: 1791976000 }, { m: 'de_mirage', t: 'Mirage', d: 1793617600 }, { m: 'de_nuke', t: 'Nuke', d: 1791889600 },
          { m: 'de_overpass', t: 'Overpass', d: 1794136000 }, { m: 'de_train', t: 'Train', d: 1792148800 }, { m: 'de_vertigo', t: 'Vertigo', d: 1789816000 },
          { m: 'de_dust2_n', t: 'Dust 2 Night', a: '3447707473', l: 96, d: 1792753600 }, { m: 'dust_2_rain', t: 'Rainy Dust 2', a: '3415606747', d: 1790161600 },
          { m: 'de_inferno_night', t: 'Inferno Night', a: '3124567099', d: 1793704000 }, { m: 'de_inferno_rain', t: 'Rainy Inferno', a: '3488478228', d: 1790852800 },
          { m: 'mirage_night', t: 'MIRAGE NIGHT (Ночной мираж)', a: '3654981325', tiny: true, d: 1787656000 },
          { m: 'de_mirage_rain', t: 'Rainy Mirage', a: '3415616810', d: 1791889600 }, { m: 'de_overpass_night', t: 'Overpass Night', a: '3285124923', d: 1788433600 },
          { m: 'anubis_night', t: 'Anubis Night', a: '3558688961', d: 1793272000 }, { m: 'cache_rain', t: 'Nightly Cache', a: '3761056512', d: 1789556800 },
          { m: 'liminal2', t: 'Liminal 2', a: '3246090357', d: 1785496000 }, { m: 'cs_motel_night', t: 'Night Motel', a: '3720109255', d: 1791025600 },
          { m: 'refrag_warmup', t: 'Refrag.gg - Aim, Movement, Crosshair, Prefire!', a: '3416003536', d: 1786705600 }
        ] },
      // Filmmaker/Heatmap: RoundHeatmap.cpp AppendStateJson. players -1 = the grid is still building.
      heatmap: { on: false, radius: 1500, teams: 'all', state: 'off', round: 4, rounds: 18, players: 10, error: '' },
      // Filmmaker/WorldDecals: WorldDecals.cpp AppendStateJson (the fields the Decals & Media page reads).
      decals: { selected: 2, grab: -1, pickerPending: false, items: [
        { id: 1, name: 'Team logo', kind: 'image', enabled: true, render: true, pos: [0, 0, 0], ang: [0, 90, 0], width: 128, height: 128, depth: 48, color: [1, 1, 1, 1], blend: 'alpha', normalFade: 0.3, skipPlayers: true, text: '', fontSize: 64, bold: true, outline: false, mediaPath: 'C:/pics/logo.png', videoSpeed: 1, videoStart: 0, videoLoop: true, arrowHead: 0.35, arrowShaft: 0.3, arrowDashed: false, arrowPulse: 0, routeCount: 0, routeWidth: 16, routeProgress: 1, routeAnimate: true, routeStart: 0, routeSpeed: 1, routeDashed: false, routeArrowCap: true, attachObjectId: -1 },
        { id: 2, name: 'Round 9', kind: 'text', enabled: true, render: true, pos: [0, 0, 0], ang: [0, 90, 0], width: 160, height: 48, depth: 48, color: [1, 1, 1, 1], blend: 'alpha', normalFade: 0.3, skipPlayers: true, text: 'ROUND 9', fontSize: 64, bold: true, outline: true, mediaPath: '', videoSpeed: 1, videoStart: 0, videoLoop: true, arrowHead: 0.35, arrowShaft: 0.3, arrowDashed: false, arrowPulse: 0, routeCount: 0, routeWidth: 16, routeProgress: 1, routeAnimate: true, routeStart: 0, routeSpeed: 1, routeDashed: false, routeArrowCap: true, attachObjectId: -1 },
        { id: 3, name: 'A site push', kind: 'arrow', enabled: true, render: true, pos: [0, 0, 0], ang: [90, 0, 0], width: 96, height: 192, depth: 64, color: [1, 0.8, 0.2, 1], blend: 'alpha', normalFade: 0.3, skipPlayers: true, text: '', fontSize: 64, bold: true, outline: false, mediaPath: '', videoSpeed: 1, videoStart: 0, videoLoop: true, arrowHead: 0.35, arrowShaft: 0.3, arrowDashed: false, arrowPulse: 0, routeCount: 0, routeWidth: 16, routeProgress: 1, routeAnimate: true, routeStart: 0, routeSpeed: 1, routeDashed: false, routeArrowCap: true, attachObjectId: -1 },
        { id: 4, name: 'Intro clip', kind: 'video', enabled: false, render: true, pos: [0, 0, 0], ang: [0, 90, 0], width: 192, height: 108, depth: 48, color: [1, 1, 1, 1], blend: 'alpha', normalFade: 0.3, skipPlayers: true, text: '', fontSize: 64, bold: true, outline: false, mediaPath: 'C:/clips/intro.mp4', videoSpeed: 1, videoStart: 0, videoLoop: true, arrowHead: 0.35, arrowShaft: 0.3, arrowDashed: false, arrowPulse: 0, routeCount: 0, routeWidth: 16, routeProgress: 1, routeAnimate: true, routeStart: 0, routeSpeed: 1, routeDashed: false, routeArrowCap: true, attachObjectId: -1 }
      ] },
      // Filmmaker/Props: Props_AppendStateJson. total -1 = catalog not loaded until the first search.
      props: { revision: 0, map: 'de_dust2', message: '', selected: 0, placed: [
        { id: 1, model: 'models/props/de_dust/hr_dust/dust_cart/dust_cart.vmdl', name: 'dust cart', folder: 'props/de_dust/hr_dust/dust_cart', pos: [0, 0, 0], ang: [0, 0, 0], scale: 1, visible: true, live: true, group: 'Market stalls', render: true, locked: false },
        { id: 2, model: 'models/props/de_dust/hr_dust/dust_crates/dust_crate_style_01_32x32x32.vmdl', name: 'dust crate style 01 32x32x32', folder: 'props/de_dust/hr_dust/dust_crates', pos: [0, 0, 0], ang: [0, 0, 0], scale: 1, visible: true, live: true, group: 'Market stalls', render: true, locked: false },
        { id: 3, model: 'models/anubis/foliage/palm_tree_01.vmdl', name: 'palm tree 01', folder: 'anubis/foliage', pos: [0, 0, 0], ang: [0, 0, 0], scale: 1, visible: true, live: true, group: 'Palm row', render: true, locked: true },
        { id: 4, model: 'models/cs_italy/foliage/fern/fern_plant_1.vmdl', name: 'fern plant 1', folder: 'cs_italy/foliage/fern', pos: [0, 0, 0], ang: [0, 0, 0], scale: 2, visible: false, live: false, group: '', render: true, locked: false }],
        // Props_AppendStateJson's icons over the view: `color` is the light's own, `accent` its
        // kind's colour (SceneMarkerMath.h, the in-world markers' palette).
        markers: [
          { id: 2, kind: 'point', name: 'Point light 2', selected: false, color: '#ffc98a', accent: '#ff7d2d', at: [0.34, 0.44, true] },
          { id: 5, kind: 'spot', name: 'Spot light 5', selected: true, color: '#ffffff', accent: '#ff5096', at: [0.5, 0.36, true] },
          { id: 6, kind: 'area', name: 'Area light 6', selected: false, color: '#a0d8ff', accent: '#afeb3c', at: [0.62, 0.52, true] },
          { id: 7, kind: 'camera', name: 'Camera 7', selected: false, color: '#ffffff', accent: '#28e1af', at: [0.44, 0.6, true] },
          { id: 1, kind: 'mesh', name: 'box', selected: false, color: '#ccc7b8', at: [0.27, 0.62, true] }
        ],
        query: '', category: 'all', offset: 0, total: -1, results: [] },
      environment: {
        version: 14, enabled: true, map: 'de_dust2',
        exposure: 1.1, ambient: 0.6,
        fogColor: [0.45, 0.5, 0.6], tint: [1, 0.98, 0.94],
        climate: {
          sky: 1, clouds: 1, coverage: 0.45, density: 1, cloudBase: 2400, cloudDepth: 2600,
          cloudScale: 0.0018, windSpeed: 40, timeOfDay: 15.25, sunPath: 68.68, sunHeight: 60, hideMapClouds: 0, sunAzimuth: 135, sunElevation: 34.82, sunPower: 3,
          useSkybox: 0, skyboxBlend: 1, skyboxFadeAtDusk: 0, skySunDisk: 1,
          haze: 0.6, stars: 0.5,
          moon: 1, moonAzimuth: 315, moonElevation: -30, moonPhase: 0.5, moonSize: 1.5,
          moonColorR: 0.75, moonColorG: 0.85, moonColorB: 1, cloudRain: 1, autoExposure: 1, exposureBias: 0, sunColorR: 1, sunColorG: 1, sunColorB: 1,
          stormRadius: 1600, stormX: 0, stormY: 0, stormZ: 0, stormSeed: 13,
          fogDensity: 0.35, fogStart: 400, fogHeight: 600, fogBase: 0, fogNoise: 0.4, fogRange: 4000,
          scatter: 0.4, lightShafts: 1, localFogRadius: 0, fogX: 0, fogY: 0, fogZ: 0,
          groundFogColorR: 0.93, groundFogColorG: 0.91, groundFogColorB: 0.87,
          groundFog: 1, groundFogCoverage: 0.85, groundFogHeight: 56, groundFogDetail: 0.6, groundFogFlow: 1, groundFogRecovery: 8,
          groundFogSwirl: 0.8, groundFogWind: 12, groundFogWindAngle: 30,
          groundFogSoftness: 0.35, groundFogWisps: 0, groundFogWispSize: 36, groundFogStreak: 0.2,
          groundFogBillowSize: 220, groundFogChurn: 1, groundFogSun: 1, groundFogShade: 1,
          groundFogShadeR: 1, groundFogShadeG: 1, groundFogShadeB: 1, groundFogPushSize: 0.55, groundFogShadows: 1, rainTexture: 1, fillLights: 1,
          snow: 0.35, snowDepth: 0.5, snowProps: 1, sand: 0, sandDepth: 0.5, sandProps: 1, sandStyle: 0, sandHarmonize: 1, sandColorR: 0.62, sandColorG: 0.51, sandColorB: 0.34, tumbleweeds: 0, wet: 0.5, puddles: 0.4, puddleHeight: 0, puddleDepth: 40,
          surfaceRadius: 0, surfaceX: 0, surfaceY: 0, maskScale: 0.02, ripple: 0.5,
          reflectionRoughness: 0.3,
          relight: 0.35, ambient: 0.6, sunRelight: 1, bakedSuppressed: 0, bakedFill: 0.6, contactShadows: 1,
          relighting: 1, shadowBias: 2, shadowRange: 3000,
          mapLightPower: 1, playerFill: 1.8, sunAngle: 0.53, lampAngle: 1, shadowSoftness: 1, ao: 1, skyOcclusion: 1,
          particleDetail: 0.5, turbulence: 1.5, gusts: 0.5, gustDensity: 1, gustHeight: 1, gustWisps: 1, gustFloor: 1, particleOpacity: 0.7, softness: 8,
          streak: 12, particleLight: 1,
          bloom: 0.35, bloomThreshold: 1.2, saturation: 1.05, contrast: 1.1, vignette: 0.2,
          grain: 0.012, chromatic: 0,
          enabled: 1, storm: 0, stormStrength: 2, stormInterval: 9, stormHold: 0, puddleNative: 0,
          ssr: 0, ssrRange: 1800, ssrThickness: 12, gi: 0, giRange: 200,
          worldGi: 1, bounce: 1, bounceSteps: 1, bounceSize: 2048, bounceX: 0, bounceY: 0, bounceZ: 0,
          bounceAlbedo: 0.4, sceneReflections: 0.5
        },
        weather: {
          type: 2, count: 1800, seed: 7, radius: 1200, height: 1400, speed: 420, size: 1.5,
          windX: 60, windY: 0, follow: true, shelter: true,
          center: [0, 0, 0], color: [0.65, 0.75, 0.9]
        },
        objects: [
          { id: 1, kind: 'box', asset: '', enabled: true, position: [512.0, -220.5, 64.0],
            angles: [0, 35, 0], scale: [48, 48, 96], color: [0.8, 0.78, 0.72],
            intensity: 1, range: 512, cone: 45, width: 64, height: 64, sourceRadius: 4,
            shadows: 1, pattern: 0, profile: 0, patternScale: 1, cue: 0, rate: 1, amount: 0.5,
            phase: 0, materialEnabled: true, cameraVisible: true,
            roughness: 0.6, metallic: 0, coat: 0, coatRoughness: 0.2, anisotropy: 0,
            emission: 0, normalStrength: 1, uvScale: 1,
            albedoTexture: 'concrete_albedo', normalTexture: '', roughnessTexture: '' },
          { id: 2, kind: 'point', asset: '', enabled: true, position: [180.0, 420.0, 260.0],
            angles: [-38, 120, 0], scale: [1, 1, 1], color: [1, 0.86, 0.62],
            intensity: 4.5, range: 1400, cone: 55, width: 64, height: 64, sourceRadius: 6,
            shadows: 1, pattern: 1, profile: 1, patternScale: 4, cue: 0, rate: 1, amount: 0.5,
            phase: 0, materialEnabled: false, cameraVisible: true,
            roughness: 0.5, metallic: 0, coat: 0, coatRoughness: 0.2, anisotropy: 0,
            emission: 0, normalStrength: 1, uvScale: 1,
            albedoTexture: '', normalTexture: '', roughnessTexture: '' }
        ]
      },

      // ---- Customize Player -------------------------------------------------
      // Cosmetics/CustomizeTarget.cpp CustomizeTarget_StateJson: the target controller, where it
      // came from, the spectated controller, and every T/CT player -- alive or dead -- with the
      // loadout the modal shows (CosmeticUiQueries.cpp BuildCustomizeTargetJson; a dead player's is
      // the last one read while alive). The death animation picker lists these players too
      // (shim/commands.js deathAnimPlayers). customizeHost / customizeLayout are CameraEditorHud's.
      customize: makeCustomize(),
      customizeHost: 'editor',
      customizeLayout: '',

      // ---- persisted UI state (tabs + collapsible cards) --------------------
      // Bot takes (Filmmaker/Takes/Takes.cpp AppendStateJson), for the BOTS tab.
      takes: {
        available: true, phase: 'idle', recording: false, recSeconds: 0, sceneSeconds: 0, lengthSeconds: 12.4,
        loop: false, follow: 'auto', noSpread: false, recoilRandom: 100, demoRecording: false,
        solidNew: false, solidCount: 1, message: 'Take 2 kept: 8.3 seconds. Press Play to see it.',
        tracks: [
          { name: 'Take 1', team: 3, seconds: 12.4, enabled: true, holdFire: false, delay: 0,
            agent: 'agents/models/ctm_fbi/ctm_fbi.vmdl', hasBot: true, maxDrift: 0.02, deaths: 3,
            weapons: ['weapon_ak47', 'weapon_hkp2000'], swaps: [['weapon_hkp2000', 'weapon_deagle']] },
          { name: 'Take 2', team: 2, seconds: 8.3, enabled: true, holdFire: true, delay: 1.5, agent: '',
            hasBot: true, maxDrift: 0.00, deaths: 0, weapons: ['weapon_glock'], swaps: [] }
        ]
      },
      uiConfigTab: 'camera',
      uiConfigFxTab: 'vfx',
      uiConfigSmoothTab: 'breathing',
      uiConfigSmoothOpen: true,
      uiConfigHandheldOpen: true,
      // The engine hydrates the editor to PATH CAMERA, so the mockup must too -- opening on
      // FOLLOW made every follow-only panel report a live rect where the game reports none, and
      // the whole Path inspector was missing from a like-for-like screenshot.
      uiEditorInspector: 'path',
      uiEditorAdvanced: false,
      ui: {
        'fx.gunfire': '1', 'fx.damage': '1', 'fx.explosives': '1', 'fx.world': '1',
        'config.section.smoothview': '1', 'config.section.handheld': '1',
        'config.section.recoil': '1', 'config.section.stepbob': '0',
        'config.section.lighting': '1', 'config.section.atmosphere': '1',
        'config.section.weather': '1', 'config.section.ragdolls': '1'
      },

      // ---- Lens: depth of field and lens flare ---------------------------------------------
      // The CAMERA tab's DEPTH OF FIELD and LENS FLARE cards read st.lens (Lens/LensFx.cpp,
      // LensFx_AppendStateJson). Without this block the cards render unsynced (every slider at its own
      // minimum). Defaults are the parameter table's in Lens/LensFxMath.h; both effects ship OFF.
      // dofDefault / flareDefault dim each card's Reset.
      lens: Object.assign({
        'dof.on': 0, 'dof.mode': 0, 'dof.auto': 0, 'dof.focusSpeed': 6, 'dof.focus': 400, 'dof.fstop': 2, 'dof.range': 0,
        'dof.followFov': 0, 'dof.focalLength': 50, 'dof.foreground': 100, 'dof.maxBlur': 40,
        'dof.nearStart': 60, 'dof.nearEnd': 180, 'dof.farStart': 600, 'dof.farEnd': 2400,
        'dof.shape': 0, 'dof.blades': 6, 'dof.rotation': 0, 'dof.roundness': 0.12, 'dof.squeeze': 1,
        'dof.edge': 0, 'dof.gamma': 6, 'dof.quality': 1, 'dof.weapon': 0, 'dof.debug': 0,
        'flare.on': 0, 'flare.intensity': 1, 'flare.threshold': 0.85, 'flare.ghosts': 5, 'flare.halo': 0.5,
        'flare.streak': 0.8, 'flare.streakLen': 0.6, 'flare.star': 0.5, 'flare.blades': 6, 'flare.glow': 0.5, 'flare.sun': 1,
        'flare.dirt': 0.2, 'flare.tint': 0, 'flare.streakTint': 0, 'flare.debug': 0, 'flare.sunOnly': 0,
        'rain.on': 0, rainPreview: false,
        dofDefault: true, flareDefault: true, rainDefault: true, irisMask: 'diamond', dirtLoaded: false, status: 'Off', frames: 0,
        // The view and focal length of the last lens frame: CS2's default fov 90 on a 16:9 frame.
        hfov: 106.26, focalNow: 13.5
      }, LENS_RAIN_DEFAULTS),

      // ---- misc flags read by the HUD surfaces ------------------------------
      dbg: false, debug: false, debugbg: false, flashToken: 0, valid: true,
      // Graph editor: per-channel curves plus the index of the selected channel (a NUMBER --
      // the graph indexes into `channels` with it, it is not a channel name).
      channels: makeChannels(2),
      cameraChannels: null,
      selCh: 1, playhead: 42350, viewT0: 41700, viewT1: 44100,
      // The graph's overview navigator maps the WHOLE demo, so the feed carries the demo bounds
      // as the domain (C++ reads Render_GetDemoBounds). Wheel modifiers are mirrored so
      // Ctrl/Shift+wheel over the dock can be exercised in the browser.
      domainT0: 0, domainT1: 115200, ctrl: false, shift: false, alt: false, viewEpoch: 0,
      // Time snap (editor.graph.snap): "off" | "auto" | a tick count. One shared value.
      snap: 'off',
      // SCENE KEYS state: the timeline feed publishes it under "scene" next to the camera channels.
      sceneKeys: makeSceneKeys()
    };
    st.cameraChannels = st.channels;
    return st;
  }

  // Advance the fake demo clock. One render frame at 60fps moves the tick by 64/60 when playing,
  // and the loop range wraps exactly the way PlaybackLoop does in game.
  function advance(st, dtSeconds) {
    // `playing` is not one field in the engine: MovieHud publishes playing=true to mean a demo is
    // LOADED (it sends paused=true in the same breath) while CamTimeline publishes playing=false
    // to mean the clock is stopped. Merging the roots into one model let MovieHud's meaning win,
    // so a captured-paused demo ran anyway. `paused` says only one thing, so it decides.
    if (st.sceneKeys) syncSceneResolved(st.sceneKeys, st.tick);
    // Mirrors CameraPath::InterpDegraded: the cubic needs three keys to bend at all, so a
    // two-key Smooth path only eases its timing and the Smooth label dims.
    st.interpDegraded = !!st.interp && (st.count || 0) < 3;
    if (!st.playing || st.paused) return;
    st.tick += TICK_RATE * dtSeconds * (st.timescale || 1);
    if (st.loopOn && st.loopReady && st.tick >= st.loopOut) st.tick = st.loopIn;
    // Wrap on the DEMO's bounds. tickMin/tickMax are the camera path's first and last key
    // (17660..17857 in a 138839-tick demo), so wrapping on them yanked the playhead inside the
    // path the moment the demo tick sat outside it -- which is exactly where it normally sits,
    // and it left the graph editor reading its channel values at the wrong tick.
    var lo = isFinite(st.demoStartTick) ? st.demoStartTick : st.tickMin;
    var hi = isFinite(st.demoEndTick) ? st.demoEndTick : st.tickMax;
    if (st.tick > hi) st.tick = lo;
    st.tick = Math.round(st.tick);
    st.scrubTick = st.tick;
    st.playhead = st.tick;
    st.time = st.tick / TICK_RATE;
    if (st.sceneKeys) syncSceneResolved(st.sceneKeys, st.tick);
  }

  global.MvmState = {
    make: makeState,
    advance: advance,
    TICK_RATE: TICK_RATE,
    LENS_RAIN_DEFAULTS: LENS_RAIN_DEFAULTS,
    rebuildSceneDerived: rebuildSceneDerived,
    syncSceneResolved: syncSceneResolved,
    sceneFieldMeta: global.MvmSceneKeys.meta,
    makeCameraChannels: makeChannels,
    SCENE_CATALOG: SCENE_CATALOG,
    SCENE_BASELINE: SCENE_BASELINE
  };
})(window);
