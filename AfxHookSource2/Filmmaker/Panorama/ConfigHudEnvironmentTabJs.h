#pragma once

// Weather, scene outliner and focused object inspector. Shared with the browser mock.

R"CFJS(
    function envSelected() {
      var s = envState();
      if (!s) return null;
      for (var i = 0; i < s.objects.length; i++) if (s.objects[i].id === st.envSelected) return s.objects[i];
      return null;
    }

    // ===================== PRECIPITATION ================================
    // The `weather` backend, not a climate value: a particle field with its own type, volume and
    // collision. The Detail page below IS climate, because those keys shade the same particles.
    var WXD = {
      count:  [T('Intensity'), 0, 100, 0, '%', true, T('Amount of rain, snow or other particles.')],
      speed:  [T('Fall speed'), 0, 1500, 0, 'u/s', false, T('How fast they fall.')],
      size:   [T('Particle size'), 0.1, 12, 1, '', false, T('Size of each particle.')],
      windX:  [T('Wind X'), -500, 500, 0, 'u/s', false, T('Sideways drift of the precipitation.')],
      windY:  [T('Wind Y'), -500, 500, 0, 'u/s', false, T('Forward drift of the precipitation.')],
      radius: [T('Field radius'), 64, 4096, 0, 'u', false, T('How wide the precipitation volume is.')],
      height: [T('Field height'), 64, 4096, 0, 'u', false, T('How tall the precipitation volume is.')]
    };
    var WX_DEFAULT = { count: 1800, speed: 600, size: 1, windX: 40, windY: 0, radius: 900, height: 900 };
    var envWeatherControls = [];
    function ws(parent, key) {
      var d = WXD[key];
      var control = sliderRow(parent, {
        label: d[0], min: d[1], max: d[2], decimals: d[3], unit: d[4], offAtZero: d[5], tip: d[6],
        onChange: function (v) { envEnsureEnabled(); envCommand('weather set ' + key + ' ' + (key === 'count' ? Math.round(v * 60) : v)); }
      });
      envWeatherControls.push([control, key]);
      return control;
    }

    var envWeatherResetCmds = ['mirv_filmmaker environment weather clear'];
    for (var wxk in WX_DEFAULT) {
      envWeatherResetCmds.push('mirv_filmmaker environment weather set ' + wxk + ' ' + WX_DEFAULT[wxk]);
    }
    envWeatherResetCmds.push('mirv_filmmaker environment weather set follow 1');
    envWeatherResetCmds.push('mirv_filmmaker environment weather set shelter 1');
    envWeatherResetCmds.push('mirv_filmmaker props wind 0');   // Foliage wind, a control on this card
    // envResetCmds returns a SPEC ({ off, cmds, after }), not a flat array -- a reset goes off
    // before it goes back to defaults. Merge the two rather than concatenating, or the spec
    // object lands in the command list and gets sent as "[object Object]".
    // Lightning lives on this card, so its Reset owns the storm keys too.
    // Surface coatings are part of this card too (rain and wetness are one effect), so its Reset
    // owns their keys as well.
    var ENV_WX_KEYS = ['particleDetail', 'turbulence', 'gusts', 'gustDensity', 'gustHeight', 'gustWisps', 'gustFloor', 'particleOpacity', 'softness', 'streak', 'particleLight',
       'storm', 'stormInterval', 'stormStrength', 'stormRadius', 'stormX', 'stormY', 'stormZ',
       'stormSeed', 'stormHold',
       'snow', 'snowDepth', 'snowProps', 'sand', 'sandDepth', 'sandProps', 'sandStyle', 'sandHarmonize', 'sandColorR', 'sandColorG', 'sandColorB', 'tumbleweeds', 'wet', 'puddles', 'ripple', 'puddleHeight', 'puddleDepth', 'maskScale', 'surfaceRadius',
       'reflectionRoughness', 'puddleNative', 'rainTexture'];
    var envWeatherClimate = envResetCmds(ENV_WX_KEYS);
    var envWeatherReset = envWeatherSec.__headerReset({
      // Weather's own "off" is the Clear type, which the first command already does.
      off: envWeatherClimate.off,
      cmds: envWeatherResetCmds.concat(envWeatherClimate.cmds),
      after: function () {
        envAfterReset(ENV_WX_KEYS, { weatherType: 0 });
        envWeatherMemo = null;
        envWeatherArmed = false;
      }
    }, 'env.wx');

    // Picking a weather brings its air and starts its ground on dry ground: the weather command does
    // both (EnvironmentScene.cpp), so the console and these buttons do the same thing.
    // Picking a type also turns the card to that type's page (UI audit C7, 2026-12): rain settings
    // come up with rain, not under the snow and sand ones. The other pages stay one click away.
    var ENV_WX_PAGE_OF = { clear: 0, ash: 0, rain: 1, snow: 2, sand: 3, sandstorm: 3 };
    function envChooseWeather(k) {
      envEnsureEnabled();
      envCommand('weather ' + k);
      var pg = ENV_WX_PAGE_OF[k];
      if (pg !== undefined && envWeatherSec.__setPage) {
        envWeatherSec.__setPage(pg);
        cmd('mirv_filmmaker settings ui env.wx.page ' + pg);
      }
    }

    // The card's pass switch covers the particles AND the surfaces. Off remembers the running type
    // and the coverages; on puts them back. The FIRST time on, it starts CLEAR with everything off
    // (no rain, dry ground, no lightning): it used to start rain on wet ground, which is why turning
    // Weather on "turned on rain on some maps" -- the first time on each one. `envWeatherArmed`
    // keeps the card on while nothing is chosen yet, so its controls stay live.
    var envWeatherMemo = null;
    var envWeatherArmed = false;
    function envWeatherOn() {
      var s = envState(), c = envClimate();
      if (!s) return false;
      return envWeatherArmed || !!s.weather.type ||
        !!(c && c.enabled && (c.snow > 0 || c.sand > 0 || c.tumbleweeds > 0 || c.wet > 0 || c.puddles > 0 || c.storm > 0));
    }
    var envWeatherPill = envWeatherSec.__headerPill(function () {
      var s = envState(), c = envClimate();
      if (!s || !c) return;
      if (envWeatherOn()) {
        var wasSandstorm = s.weather.type === 7 && c.enabled && c.groundFog > 0.15 && c.fogDensity > 0.35;
        envWeatherMemo = {
          type: wasSandstorm ? 'sandstorm' : (['clear', 'rain', 'snow', 'ash', 'embers', 'motes', 'smoke', 'sand'][s.weather.type] || 'clear'),
          snow: c.snow || 0, sand: c.sand || 0, tumbleweeds: c.tumbleweeds || 0, wet: c.wet || 0, puddles: c.puddles || 0, storm: c.storm || 0
        };
        envWeatherArmed = false;
        // Held by the backend (pass-off), so the weather and its ground come back after a restart too.
        envCommand('pass-off weatherType 0 snow 0 sand 0 tumbleweeds 0 wet 0 puddles 0 storm 0');
        envReleaseIfIdle({ weatherType: 0, snow: 0, sand: 0, tumbleweeds: 0, wet: 0, puddles: 0, storm: 0 });
      } else {
        var m = envWeatherMemo;
        // The backend holds what was running (a demo change, a restart, or this switch's own pass-off).
        // Preferred over the session memo: `weather set type` keeps the tuned count and speed, where
        // re-picking the preset by name would reset them.
        var held = s.held || {};
        if (held.weatherType || held.snow || held.sand || held.tumbleweeds || held.wet || held.puddles || held.storm) {
          envEnsureEnabled();
          // By number, not by name: `weather rain` re-applies the rain preset's count and speed.
          if (held.weatherType) envCommand('weather set type ' + held.weatherType);
          envCommand('climate snow ' + (held.snow || 0)); envCommand('climate sand ' + (held.sand || 0));
          envCommand('climate tumbleweeds ' + (held.tumbleweeds || 0));
          envCommand('climate wet ' + (held.wet || 0));
          envCommand('climate puddles ' + (held.puddles || 0)); envCommand('climate storm ' + (held.storm || 0));
          return;
        }
        if (!m || (m.type === 'clear' && !m.snow && !m.sand && !m.tumbleweeds && !m.wet && !m.puddles && !m.storm)) {
          envWeatherArmed = true; // on, clear: pick a weather or a ground coating from here
          envEnsureEnabled();
          return;
        }
        envEnsureEnabled();
        if (m.type !== 'clear') envCommand('weather ' + m.type);
        envCommand('climate snow ' + m.snow); envCommand('climate sand ' + m.sand);
        envCommand('climate tumbleweeds ' + m.tumbleweeds);
        envCommand('climate wet ' + m.wet);
        envCommand('climate puddles ' + m.puddles); envCommand('climate storm ' + m.storm);
      }
    }, T('Switches the weather and its wet, snowy or sandy ground off together, and puts both back.'));

    // Weather preset bar pinned above the sub-tabs so switching weather stays one click from any tab.
    var envWeatherModes = optionGrid(envWeatherSec, T('Weather'),
      [['clear', T('Clear##weather')], ['rain', T('Rain')], ['snow', T('Snow')],
       ['ash', T('Ash')], ['sand', T('Sand')], ['sandstorm', T('Sandstorm')]], 3,
      T('Pick a weather preset. Rain, Snow, Sand and Sandstorm also set their ground coating; Sandstorm turns height and floor fog dusty yellow. Clear stops everything.'),
      envChooseWeather, 12);

    // Universal controls on General, with dedicated per-weather sub-tabs for deeper control.
    var envWxGeneral = envWeatherSec.__page(T('General'));
    var envWxRain    = envWeatherSec.__page(T('Rain'));
    var envWxSnow    = envWeatherSec.__page(T('Snow'));
    var envWxSand    = envWeatherSec.__page(T('Sand'));
    var envWxStorm   = envWeatherSec.__page(T('Storm'));

    // ---- WEATHER > General (universal controls shared across all weathers) ----
    ws(envWxGeneral, 'count'); ws(envWxGeneral, 'speed');
    var envWindDirection = 0;
    var envWindSpeedControl = sliderRow(envWxGeneral, {
      label: T('Wind speed'), min: 0, max: 500, decimals: 0, unit: 'u/s',
      tip: T('How strongly the wind pushes the weather.'),
      onChange: function (v) {
        envEnsureEnabled();
        envCommand('weather wind ' + v + ' ' + envWindDirection);
        // The same wind sways placed trees and grass (Foliage wind below follows): on Clear there
        // is no precipitation for it to push, and the slider looked like it did nothing.
        cmd('mirv_filmmaker props wind ' + Math.round(Math.min(200, v * 0.4)));
      }
    });
    var envWindDirectionControl = sliderRow(envWxGeneral, {
      label: T('Wind direction'), min: 0, max: 360, decimals: 0, unit: '°',
      tip: T('Compass direction of the wind.'),
      onChange: function (v) {
        var w = envState().weather; envWindDirection = v;
        envEnsureEnabled();
        envCommand('weather wind ' + Math.sqrt(w.windX * w.windX + w.windY * w.windY) + ' ' + v);
      }
    });
    cs(envWxGeneral, 'gusts');
    // Foliage wind: CS2 sways placed trees and grass with the level's wind, and most maps have none,
    // so this adds one (Filmmaker/Props, `props wind`). The trees move while the demo plays.
    var envFoliageWind = sliderRow(envWxGeneral, {
      label: T('Foliage wind'), min: 0, max: 200, decimals: 0, unit: '',
      tip: T('How hard the wind sways placed trees, plants and grass. 0 leaves them to their own gentle sway. They move while the demo plays.'),
      onChange: function (v) { cmd('mirv_filmmaker props wind ' + v); }
    });
    renderHooks.push(function (st) { if (st && st.props) envFoliageWind.sync(st.props.wind || 0); });
    // What the gusts blow along the floor, each row scaling the weather's own look. Picking a
    // weather puts them back to 1.
    subHead(envWxGeneral, T('Ground drift'));
    cs(envWxGeneral, 'gustDensity'); cs(envWxGeneral, 'gustHeight'); cs(envWxGeneral, 'gustWisps'); cs(envWxGeneral, 'gustFloor');
    subHead(envWxGeneral, T('Particles'));
    cs(envWxGeneral, 'particleOpacity'); cs(envWxGeneral, 'turbulence'); cs(envWxGeneral, 'particleLight'); cs(envWxGeneral, 'softness');
    subHead(envWxGeneral, T('Area'));
    cs(envWxGeneral, 'maskScale'); cs(envWxGeneral, 'surfaceRadius');

    // ---- WEATHER > Rain ----
    cs(envWxRain, 'wet'); cs(envWxRain, 'puddles'); cs(envWxRain, 'ripple'); cs(envWxRain, 'reflectionRoughness');
    cs(envWxRain, 'streak');
    // CS2's own water beads, read from the game install: how many, from none (the plain wet film) up.
    cs(envWxRain, 'rainTexture');

    // ---- WEATHER > Snow ----
    cs(envWxSnow, 'snow'); cs(envWxSnow, 'snowDepth'); cs(envWxSnow, 'particleDetail');
    cw(envWxSnow, T('Snow on props'), 'snowProps', T('Coats props like cars, crates and barrels, including subtle accumulation on their sides and edges. Off keeps snow on walkable ground and wall bases.'));

    // ---- WEATHER > Sand ----
    var envSandStyle = optionGrid(envWxSand, T('Sand texture'),
      [['0', T('Dusty Mix')], ['1', T('Cracked Crust')], ['2', T('Pebbly Grit')], ['3', T('Trampled')]], 2,
      T('The sand’s surface. Dusty Mix blends the other three; Cracked Crust is packed sand with a dry, cracked top; Pebbly Grit is gritty sand strewn with small stones; Trampled is soft sand churned with old tracks.'),
      function (k) { envEnsureEnabled(); envCommand('climate sandStyle ' + k); }, 12);
    climateControls.push([envSandStyle, 'sandStyle', 'seg']);
    cs(envWxSand, 'sandHarmonize');
    cs(envWxSand, 'sand'); cs(envWxSand, 'sandDepth'); cs(envWxSand, 'tumbleweeds');
    cw(envWxSand, T('Sand on props'), 'sandProps', T('Coats props like cars, crates and barrels, including subtle wind-blown sand on their sides and edges. Off keeps sand on walkable ground and wall bases.'));
    subHead(envWxSand, T('Sandstorm'));
    actionGroup(envWxSand, T('Sandstorm preset'), [
      [T('Sand breeze'), function () { envChooseWeather('sand'); }],
      [T('Sandstorm'), function () { envChooseWeather('sandstorm'); }]
    ], 2, T('Sandstorm turns both height fog and floor fog dusty yellow with heavy blown sand, gusts and tumbleweeds.'));
    var envSandFog = sliderRow(envWxSand, {
      label: T('Sandstorm fog'), min: 0, max: 6, decimals: 2, unit: '', offAtZero: true,
      tip: T('Density of the regular height fog during a sandstorm. Shared with the Fog card.'),
      onChange: function (v) { envEnsureEnabled(); envCommand('climate fogDensity ' + v); }
    });
    climateControls.push([envSandFog, 'fogDensity']);
    var envSandFloorFog = sliderRow(envWxSand, {
      label: T('Floor sand fog'), min: 0, max: 4, decimals: 2, unit: '', offAtZero: true,
      tip: T('Density of the low yellow floor fog during a sandstorm. Shared with Ground fog on the Fog card.'),
      onChange: function (v) { envEnsureEnabled(); envCommand('climate groundFog ' + v); }
    });
    climateControls.push([envSandFloorFog, 'groundFog']);

    // ---- WEATHER > Storm ----
    cw(envWxStorm, T('Lightning'), 'storm', T('Lightning channels, cloud flashes and illuminated surfaces.'));
    cs(envWxStorm, 'stormStrength'); cs(envWxStorm, 'stormInterval'); cs(envWxStorm, 'stormRadius');
    actionGroup(envWxStorm, T('Storm center'), [
      [T('Place at camera'), function () { envEnsureEnabled(); envCommand('storm-center'); }]
    ], 1, T('Centers lightning strikes around the current camera position.'));
)CFJS"
#include "ConfigHudHeatmapJs.h"
#include "ConfigHudAltEnvironmentJs.h"
#include "ConfigHudOutlinerJs.h"
#include "ConfigHudPropsJs.h"
#include "ConfigHudDecalsJs.h"
R"CFJS(
    // MAP LIGHTS, the third page of Scene Objects (moved from the Lighting card, 2026-11): the map's
    // own lamps are objects in the scene, picked by flying to them, like everything else on this card.
    var envMapLightPage = envSceneSec.__page(T('Map lights'));
    var envMapLightGroup = actionGroup(envMapLightPage, T('Pick lights'), [
      [T('Edit lights'), function () { cmd('mirv_relight lighteditor on'); cmd('mirv_filmmaker config close'); }],
      [T('Turn all back on'), function () { cmd('mirv_relight lights reset'); }]
    ], 2, null);
    attachTip(envMapLightGroup.btns[0], T('Edit lights shows a marker on every map light. Fly to a light, aim at it and press F to switch it off or back on; Esc finishes. Your choices are saved for this map.'));
    attachTip(envMapLightGroup.row, T('Map lights light rooms whatever the ambient light is. Their overall strength is Map light power on the Lighting card.'));
    var lightPickStatus = envNote(envMapLightPage, '');
    // The light and mesh inspectors live in the Outliner's selected-object card (olLightHost,
    // olMeshHost). The old Lights page and its LIT BY cards are gone: the tree's footer line says
    // what draws the lights, and the add-light row sits above the card's tabs.
    var envObjectLists = {}, envInspectors = {}, envObjectControls = {};

    // Explanations live on hover (Docs/panorama/panorama_ui_guide.md), so every tile in the inspector carries one.
    // Keyed by the object field rather than repeated at ~35 call sites.
    var OBJ_TIPS = {
      pitch: T('Rotation about the object’s side axis.'),
      yaw: T('Rotation about the object’s vertical axis.'),
      roll: T('Rotation about the object’s forward axis.'),
      sx: T('Half-width of the prop along X, before rotation.'),
      sy: T('Half-depth of the prop along Y, before rotation.'),
      sz: T('Half-height of the prop along Z, before rotation.'),
      roughness: T('How diffuse the surface is. 0 is a mirror, 1 is fully matte.'),
      metallic: T('Blends between a dielectric and a metal response.'),
      coat: T('Strength of a clear lacquer layer over the base material.'),
      coatRoughness: T('How sharp the clear coat’s own reflections are.'),
      anisotropy: T('Stretches the highlight, as on brushed metal. Negative flips the direction.'),
      emission: T('How much light the prop gives off. Emissive props feed the bounce volume.'),
      normalStrength: T('How strongly the normal map perturbs the surface.'),
      uvScale: T('How many times the texture repeats across the prop.'),
      intensity: T('Brightness of the light.'),
      range: T('How far the light reaches before it falls off to nothing.'),
      cone: T('Spot and area lights: the full angle of the beam.'),
      width: T('Area lights: width of the emitting rectangle.'),
      height: T('Area lights: height of the emitting rectangle.'),
      sourceRadius: T('Softens the light’s shadow. Large values can soften fine blockers away.'),
      patternScale: T('Size of the projected pattern on the surfaces it falls on.'),
      rate: T('How fast the cue repeats, or how fast caustics travel.'),
      amount: T('How far the cue swings from the light’s base intensity.'),
      phase: T('Offsets the cue in time, so two lights do not pulse together.'),
      r: T('Red channel of the object’s colour.'),
      g: T('Green channel of the object’s colour.'),
      b: T('Blue channel of the object’s colour.')
    };

    // ===================== SCENE OBJECTS > SELECTED =====================
    // One inspector per class of object, in the Outliner's card; only the one matching the
    // selection is visible. Every control is wrapped in its own host panel because the render hook
    // shows and hides them one at a time by object kind -- a point light has no direction, only an
    // area light has a width. One slider per row, the card's actions last.
    ['props', 'lights'].forEach(function (group) {
      var inspector = mk('Panel', group === 'lights' ? olLightHost : olMeshHost);
      inspector.style.width = '100%'; inspector.style.flowChildren = 'down'; inspector.style.marginTop = '6px';
      envInspectors[group] = inspector; envObjectControls[group] = [];
      inspector.__controlRows = [];
      var controlParent = inspector;
      function control(label, key, min, max, decimals, unit, tip) {
        var host = mk('Panel', controlParent);
        host.style.width = '100%'; host.style.flowChildren = 'down';
        var c = sliderRow(host, {
          label: label, min: min, max: max, decimals: decimals || 0, unit: unit || '',
          tip: tip || OBJ_TIPS[key],
          onChange: function (v) {
            var o = envSelected();
            if (!o) return;
            if (group === 'props'
                && ['roughness', 'metallic', 'coat', 'coatRoughness', 'anisotropy', 'emission',
                    'normalStrength', 'uvScale'].indexOf(key) >= 0 && !o.materialEnabled) return;
            envCommand('object ' + o.id + ' ' + key + ' ' + v);
          }
        });
        envObjectControls[group].push([c, key, host]);
        return c;
      }
      control(T('Pitch'), 'pitch', -180, 180, 0, '°');
      control(T('Yaw'), 'yaw', -180, 180, 0, '°');
      control(T('Roll'), 'roll', -180, 180, 0, '°');
)CFJS"
R"CFJS(
      if (group === 'props') {
        control(T('Half width'), 'sx', 0.1, 512, 1, 'u');
        control(T('Half depth'), 'sy', 0.1, 512, 1, 'u');
        control(T('Half height'), 'sz', 0.1, 512, 1, 'u');

        var cameraVisibility = mk('Panel', inspector);
        cameraVisibility.style.width = '100%'; cameraVisibility.style.flowChildren = 'down';
        inspector.__cameraVisibilitySection = cameraVisibility;
        inspector.__cameraVisible = modeRow(cameraVisibility, T('Seen by the camera'),
          [['1', T('Visible')], ['0', T('Blocker only')]], '236px', function (k) {
            var o = envSelected(); if (o) envCommand('object ' + o.id + ' cameraVisible ' + k);
          }, T('A blocker-only prop still blocks and bounces added light without being drawn.'), 13);

        // A GLB's animations (st.envClips[id]): which one plays, and how fast. Shown only for a
        // mesh that has clips; the buttons are rebuilt when the selected mesh's clips change.
        var animSection = mk('Panel', inspector);
        animSection.style.width = '100%'; animSection.style.flowChildren = 'down';
        inspector.__animSection = animSection;
        subHead(animSection, T('ANIMATION'));
        inspector.__animNote = envNote(animSection, '');
        inspector.__animButtons = mk('Panel', animSection);
        inspector.__animButtons.style.width = '100%'; inspector.__animButtons.style.flowChildren = 'down';
        inspector.__animSig = '';
        inspector.__animSpeed = sliderRow(animSection, {
          label: T('Speed'), min: -4, max: 4, decimals: 2, unit: '\u00d7',
          tip: T('How fast the clip plays: 1 is as authored, negative plays it backwards. It follows the demo clock, so renders and scrubbing pose it the same way.'),
          onChange: function (v) { var o = envSelected(); if (o) envCommand('object ' + o.id + ' clipSpeed ' + v); }
        });

        controlParent = mk('Panel', inspector);
        controlParent.style.width = '100%'; controlParent.style.flowChildren = 'down';
        inspector.__materialSection = controlParent;
        subHead(controlParent, T('MATERIAL'));
        inspector.__materialEnabled = modeRow(controlParent, T('Shading'),
          [['0', T('Simple')], ['1', T('Material')]], '236px', function (k) {
            var o = envSelected(); if (o) envCommand('object ' + o.id + ' materialEnabled ' + k);
          }, T('Material shading unlocks roughness, metallic, emission and textures.'), 13);
        control(T('Roughness'), 'roughness', 0.05, 1, 2);
        control(T('Metallic'), 'metallic', 0, 1, 2);
        control(T('Emission'), 'emission', 0, 16, 2);
        inspector.__textureChannel = 'albedo';
        inspector.__textureNote = envNote(controlParent, '');
        inspector.__textureSlots = modeRow(controlParent, T('Texture slot'),
          [['albedo', T('Color')], ['normal', T('Normal')], ['roughness', T('Roughness')]], '236px',
          function (k) { inspector.__textureChannel = k; inspector.__textureSlots.sync(k); },
          T('Color is sRGB; normal and roughness are linear. Normal maps use the +Y tangent convention.'), 12);
        inspector.__textureSlots.sync('albedo');
        actionGroup(controlParent, T('Selected slot'), [
          [T('Clear texture'), function () {
            var o = envSelected();
            if (o) envCommand('texture ' + o.id + ' ' + inspector.__textureChannel + ' -');
          }]
        ], 3);
        inspector.__textureList = mk('Panel', controlParent);
        inspector.__textureList.style.width = '100%';
        inspector.__textureList.style.flowChildren = 'down';
        inspector.__textureSig = '';
        controlParent = inspector;
      } else {
        control(T('Brightness'), 'intensity', 0, 8, 2);
        control(T('Range'), 'range', 16, 4096, 0, 'u');
        control(T('Beam angle'), 'cone', 5, 170, 0, '°');
        control(T('Emitter width'), 'width', 1, 1024, 0, 'u');
        control(T('Emitter height'), 'height', 1, 1024, 0, 'u');
        control(T('Source radius'), 'sourceRadius', 0, 64, 1, 'u',
          T('Filters world shadows. Large values can soften fine blockers away.'));

        inspector.__shadows = modeRow(inspector, T('Dynamic shadows'), [['0', T('Off')], ['1', T('On')]], '236px',
          function (k) { var o = envSelected(); if (o) envCommand('object ' + o.id + ' shadows ' + k); },
          T('Blocks this light with map geometry and added props. Up to four added lights cast at once.'), 13);
      }
      controlParent = mk('Panel', inspector);
      controlParent.style.width = '100%'; controlParent.style.flowChildren = 'down'; controlParent.style.marginTop = '4px';
      colorField(controlParent, group === 'lights' ? T('Light color') : T('Object color'), function () { var o=envSelected(); return o && {id:o.id,rgb:o.color}; }, function (rgb) {
        var o=envSelected(); if (!o) return;
        ['r','g','b'].forEach(function (key,i) { envCommand('object '+o.id+' '+key+' '+rgb[i]); });
      });
      // The actions: move it (with its arrows in the view), copy it, or remove it.
      var acts = actionRowEnd(inspector, 10);
      acts.style.flowChildren = 'right-wrap';
      inspector.__place = actionBtn(acts, T('Edit position'), function () {
        var o = envSelected(); if (!o) return;
        if (st && st.envEditing) envCommand('edit stop'); else envCommand('edit start ' + o.id);
      });
      actionBtn(acts, T('Duplicate'), function () { var o = envSelected(); if (o) envCommand('duplicate ' + o.id); });
      olDanger(actionBtn(acts, T('Remove'), function () { var o = envSelected(); if (o) envCommand('remove ' + o.id); }));
    });

)CFJS"
#include "ConfigHudRigJs.h"
#include "ConfigHudEnvironmentStateJs.h"
#include "ConfigHudEnvironmentGizmoJs.h"
#include "ConfigHudPropsGizmoJs.h"
