import { useEffect, useState } from 'react';
import { Clapperboard, FolderOpen, Map as MapIcon } from 'lucide-react';
import { errorMessage, failureSummary } from './errorMessage';

function fileLabel(path: string) {
  return path.split(/[\\/]/).filter(Boolean).at(-1) || path;
}

function PathField({ label, path, choose, disabled, placeholder }: {
  label: string;
  path: string;
  choose: () => void;
  disabled: boolean;
  placeholder?: string;
}) {
  return (
    <label className="field">
      <span>{label}</span>
      <span className="field-control">
        <input value={fileLabel(path)} title={path} placeholder={placeholder || 'Choose a file'} readOnly />
        <button type="button" onClick={choose} disabled={disabled} aria-label={`Choose ${label}`}>
          <FolderOpen size={14} />
        </button>
      </span>
    </label>
  );
}

function TickField({ label, tick, min, max, change }: {
  label: string;
  tick: number;
  min: number;
  max: number;
  change: (next: number) => void;
}) {
  return (
    <div className="field">
      <label>{label}<input aria-label={label} type="number" min={min} max={max} step={1} value={tick}
        onChange={(event) => change(Number(event.currentTarget.value))} /></label>
      <input type="range" aria-label={`Set ${label.toLowerCase()}`} min={min} max={max}
        value={tick} onChange={(event) => change(Number(event.currentTarget.value))} />
    </div>
  );
}

export default function BlenderExport({ active }: { active: boolean }) {
  const api = window.sourceMvm;
  const [sources, setSources] = useState<BlenderSources | null>(null);
  const [mode, setMode] = useState<'map' | 'demo'>('map');
  const [useGlb, setUseGlb] = useState(false);
  const glb = mode === 'map' && useGlb;
  const [map, setMap] = useState('');
  const [demo, setDemo] = useState<BlenderDemo | null>(null);
  const [steamId, setSteamId] = useState('');
  const [inTick, setInTick] = useState(0);
  const [outTick, setOutTick] = useState(0);
  const [blender, setBlender] = useState(() => localStorage.getItem('mvm.blenderExecutable') || '');
  const [vrf, setVrf] = useState(() => localStorage.getItem('mvm.source2ViewerCli') || '');
  const [cache, setCache] = useState(() => localStorage.getItem('mvm.blenderCache') || '');
  const [resume, setResume] = useState(false);
  const [leadIn, setLeadIn] = useState(true);
  const [fullMap, setFullMap] = useState(false);
  const [engine, setEngine] = useState<'cycles' | 'eevee'>('cycles');
  const [maxTexture, setMaxTexture] = useState<number>(2048);
  const [fps, setFps] = useState<number>(64);
  const [packTextures, setPackTextures] = useState(true);
  const [bakedLighting, setBakedLighting] = useState(true);
  const [exporting, setExporting] = useState(false);
  const [canceling, setCanceling] = useState(false);
  const [busy, setBusy] = useState(false);
  const [message, setMessage] = useState('');
  const [error, setError] = useState('');
  const hasRange = demo && Number.isInteger(inTick) && Number.isInteger(outTick)
    && inTick >= demo.firstTick && outTick > inTick && outTick <= demo.endTick;
  const canExport = (glb || blender) && vrf && !busy && (mode === 'map' ? map.replace(/^Workshop · (.+) \(\d+\)$/, '$1') : sources?.demoAvailable && steamId && hasRange);

  // What keeps the export button off, in the order the form asks for it.
  const missing = [
    !glb && !blender && 'Blender',
    !vrf && 'Source 2 Viewer CLI',
    mode === 'map' && !map && 'a CS2 map',
    mode === 'demo' && sources && !sources.demoAvailable && 'the CS2 runtime',
    mode === 'demo' && !demo && 'a CS2 demo',
    mode === 'demo' && demo && !hasRange && 'a valid tick range',
  ].filter(Boolean);
  const failure = error ? failureSummary(error) : null;

  useEffect(() => api.onBlenderExportProgress(setMessage), [api]);
  useEffect(() => {
    if (!active) return;
    let current = true;
    void api.blenderSources().then((options) => {
      if (!current) return;
      setSources(options);
      setMap((selected) => options.maps.includes(selected) ? selected : '');
      setBlender((value) => value || options.blender);
      setVrf((value) => value || options.vrf);
    }).catch((failure) => { if (current) setError(errorMessage(failure)); });
    return () => { current = false; };
  }, [active, api]);

  async function chooseDemo() {
    setBusy(true);
    setMessage('Reading demo…');
    setError('');
    try {
      const picked = await api.chooseBlenderDemo();
      if (picked) {
        setDemo(picked);
        setResume(false);
        setSteamId(picked.players[0].steamId);
        setInTick(picked.firstTick);
        setOutTick(Math.min(picked.endTick, picked.firstTick + 640));
      }
    } catch (failure) {
      setError(errorMessage(failure));
    } finally {
      setMessage('');
      setBusy(false);
    }
  }

  async function choosePath(picker: () => Promise<string>, update: (value: string) => void, key?: string) {
    try {
      const picked = await picker();
      if (!picked) return;
      update(picked);
      if (key) localStorage.setItem(key, picked);
    } catch (failure) { setError(errorMessage(failure)); }
  }

  async function exportTake() {
    if (!canExport) return;
    setBusy(true);
    setError('');
    setMessage('');
    try {
      const output = glb ? await api.chooseFolder() : await api.chooseBlenderOutput(mode === 'map' ? map : `${demo?.map}-${inTick}-${outTick}`);
      if (!output) return;
      setExporting(true);
      const common = { blender, vrf, cache, output, engine, maxTexture, packTextures, bakedLighting, fps };
      let result: string;
      if (mode === 'map') {
        setMessage(glb ? `Converting ${map} to GLB…` : `Building ${map} in Blender…`);
        result = await api.exportBlenderTake({ ...common, mode: glb ? 'glb' : 'map', map });
      } else {
        if (!demo) return;
        setMessage(resume ? 'Checking the saved recording…' : 'Starting the offline replay…');
        result = await api.exportBlenderTake({ ...common, mode, demo: demo.demo, steamId, inTick, outTick, fullMap, leadIn, resume });
      }
      setMessage(`Saved ${result}`);
    } catch (failure) {
      setError(errorMessage(failure));
      setMessage('');
    } finally {
      setBusy(false);
      setExporting(false);
      setCanceling(false);
    }
  }

  async function cancelExport() {
    try { setCanceling(await api.cancelBlenderExport()); }
    catch (failure) { setError(errorMessage(failure)); }
  }

  return (
    <section id="advanced-panel-blender" className="field-group field-wide blender-export"
      role="tabpanel" aria-labelledby="advanced-tab-blender">
      <h3 className="group-title">Export a map or demo</h3>
      <div className="field-row blender-modes" role="group" aria-label="Export source">
        {(['map', 'demo'] as const).map((option) => (
          <button key={option} type="button" disabled={busy} aria-pressed={option === mode}
            onClick={() => { setMode(option); setMessage(''); setError(''); }}>
            {option === 'map' ? <><MapIcon size={14} />Installed map</> : <><Clapperboard size={14} />Demo clip</>}
          </button>
        ))}
      </div>
      {mode === 'map' ? <>
        <label className="field">
          <span>CS2 map</span>
          <select value={map} onChange={(event) => { setMap(event.target.value); setMessage(''); setError(''); }}
            disabled={busy || !sources?.maps.length}>
            <option value="">{sources ? sources.maps.length ? 'Choose a map' : 'No maps found' : 'Looking for maps…'}</option>
            {sources?.maps.map((name) => <option key={name} value={name}>{name}</option>)}
          </select>
        </label>
        <label className="setting-toggle">
          <input type="checkbox" checked={useGlb} disabled={busy}
            onChange={(event) => { setUseGlb(event.target.checked); setMessage(''); setError(''); }} />
          <span><strong>Export GLB for other apps</strong><small>Geometry and textures only. Blender stays closed.</small></span>
        </label>
        <p className="field-help">{sources && !sources.maps.length
          ? 'Choose your CS2 installation in Game settings, then return here.'
          : map.startsWith('Workshop · ') ? 'Export Workshop geometry and textures with CS2 closed. Shared files use the asset cache. Baked lighting and ambience are unavailable.'
            : 'Build the entire map from installed files. CS2 stays closed.'}</p>
      </> : <>
      <p className="field-help">{sources?.demoAvailable
        ? 'Supported older CS2 demos convert automatically. The original stays unchanged. CS2 opens offline and closes after capture.'
        : 'Install the CS2 runtime to record demo clips.'}</p>
      <PathField label="CS2 demo" path={demo?.demo || ''} choose={() => void chooseDemo()} disabled={busy || !sources?.demoAvailable} />
      {demo && <fieldset className="blender-range" disabled={busy}>
        <label className="field">
          <span>Player POV · {demo.map}</span>
          <select value={steamId} onChange={(event) => setSteamId(event.currentTarget.value)}>
            {demo.players.map((player) => <option key={player.steamId} value={player.steamId}>{player.name}</option>)}
          </select>
        </label>
        <div className="blender-ticks">
          <TickField label="Start tick" tick={inTick} min={demo.firstTick} max={demo.endTick - 1} change={setInTick} />
          <TickField label="End tick (exclusive)" tick={outTick} min={demo.firstTick + 1} max={demo.endTick} change={setOutTick} />
        </div>
        {hasRange ? <p className="field-help">{outTick - inTick} ticks · {((outTick - inTick) / 64).toFixed(2)} seconds
          {demo.networkProtocol ? ` · protocol ${demo.networkProtocol}` : ''}
          {demo.compatibility === 'upgrade' ? ' (auto-upgrade pre-AG2)' : demo.compatibility === 'check' ? ' (auto-check legacy decals)' : demo.compatibility === 'unsupported' ? ' (protocol unsupported)' : ''}</p>
          : <p role="alert" className="blender-error">Choose a start before the end, within {demo.firstTick}–{demo.endTick}. The first second is reserved for warm-up.</p>}
        <label className="setting-toggle">
          <input type="checkbox" checked={fullMap} onChange={(event) => setFullMap(event.currentTarget.checked)} />
          <span><strong>Keep the full map</strong><small>Demo exports crop around the camera by default. Enable for unrestricted camera moves.</small></span>
        </label>
        {inTick >= demo.firstTick + 32 && <label className="setting-toggle">
          <input type="checkbox" checked={leadIn} onChange={(event) => setLeadIn(event.target.checked)} />
          <span><strong>Record a half-second lead-in</strong><small>Trimmed on import. Turn off for shots starting at respawn.</small></span>
        </label>}
        <label className="setting-toggle">
          <input type="checkbox" checked={resume} onChange={(event) => setResume(event.target.checked)} />
          <span><strong>Reuse a completed capture</strong><small>After an import failure, choose the same output name. CS2 stays closed.</small></span>
        </label>
      </fieldset>}
      </>}
      {!glb && <details>
        <summary>Render engine &amp; quality ({engine === 'eevee' ? 'EEVEE' : 'Cycles GPU'} · {maxTexture ? `${maxTexture}px` : 'Full'})</summary>
        <div className="blender-paths">
          <label className="field">
            <span>Render engine</span>
            <select value={engine} disabled={busy} onChange={(event) => setEngine(event.currentTarget.value as 'cycles' | 'eevee')}>
              <option value="cycles">Cycles GPU (OptiX)</option>
              <option value="eevee">EEVEE (real-time viewport)</option>
            </select>
          </label>
          <label className="field">
            <span>Map texture limit</span>
            <select value={String(maxTexture)} disabled={busy} onChange={(event) => setMaxTexture(Number(event.currentTarget.value))}>
              <option value="1024">Preview (1024px · smallest file)</option>
              <option value="2048">Balanced (2048px · recommended)</option>
              <option value="4096">High (4096px)</option>
              <option value="0">Full original size</option>
            </select>
          </label>
          {mode === 'demo' && <label className="field">
            <span>Frame rate</span>
            <select value={String(fps)} disabled={busy} onChange={(event) => setFps(Number(event.currentTarget.value))}>
              <option value="30">30 FPS</option>
              <option value="60">60 FPS</option>
              <option value="64">64 FPS (native tick rate)</option>
              <option value="120">120 FPS</option>
            </select>
          </label>}
          <label className="setting-toggle">
            <input type="checkbox" checked={bakedLighting} disabled={busy} onChange={(event) => setBakedLighting(event.currentTarget.checked)} />
            <span><strong>Source 2 baked lighting &amp; probes</strong><small>Rebuilds lightmaps, sun shadows, and reflection probes.</small></span>
          </label>
          <label className="setting-toggle">
            <input type="checkbox" checked={packTextures} disabled={busy} onChange={(event) => setPackTextures(event.currentTarget.checked)} />
            <span><strong>Pack textures &amp; audio</strong><small>Embeds dependencies inside the .blend for portability.</small></span>
          </label>
        </div>
      </details>}
      <details open={(!glb && !blender) || !vrf ? true : undefined}>
        <summary>{glb ? 'Converter path' : 'Blender and asset paths'}</summary>
        <div className="blender-paths">
          {!glb && <PathField label="Blender executable" path={blender} disabled={busy}
            choose={() => void choosePath(() => api.chooseBlenderExecutable('blender'), setBlender, 'mvm.blenderExecutable')} />}
          <PathField label="Source 2 Viewer CLI" path={vrf} disabled={busy}
            choose={() => void choosePath(() => api.chooseBlenderExecutable('vrf'), setVrf, 'mvm.source2ViewerCli')} />
          {!glb && <PathField label="Asset cache" path={cache} disabled={busy} placeholder="Next to the Blender file"
            choose={() => void choosePath(api.chooseFolder, setCache, 'mvm.blenderCache')} />}
        </div>
      </details>
      {!glb && sources && !sources.mapData && <p className="field-help">Install MapDataTool with the runtime for map lighting, cables and sounds.</p>}
      <p className="field-help">{glb ? 'Choose a destination. Keep the new folder together so other apps can find the textures.'
        : mode === 'map' ? 'Textures and available sounds are packed into the .blend.'
        : 'Textures and audio are packed. Keep the capture and smoke folders beside the .blend for playback.'}</p>
      <button type="button" className="utility-button is-primary blender-submit" disabled={!canExport} onClick={() => void exportTake()}>
        {glb ? 'Export GLB folder' : 'Export Blender file'}
      </button>
      {!busy && missing.length > 0 && <p className="field-help blender-missing">Still needed: {missing.join(', ')}</p>}
      {!vrf && <p className="field-help">Source 2 Viewer is the free tool that reads CS2&apos;s game files for the export. Choose its CLI program above.</p>}
      {exporting && !glb && <button type="button" className="utility-button" disabled={canceling}
        onClick={() => void cancelExport()}>Cancel export</button>}
      {message && <p role="status" className="field-help">{canceling ? 'Stopping at the next safe point…' : message}</p>}
      {failure && <p role="alert" className="blender-error">{failure.summary}</p>}
      {failure?.detail && <details className="blender-output">
        <summary>Full output</summary>
        <pre>{failure.detail}</pre>
      </details>}
    </section>
  );
}
