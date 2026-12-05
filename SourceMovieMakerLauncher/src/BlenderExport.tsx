import { useEffect, useState } from 'react';
import { FolderOpen } from 'lucide-react';

function fileLabel(path: string) {
  return path.split(/[\\/]/).filter(Boolean).at(-1) || path;
}

function errorMessage(error: unknown) {
  const message = error instanceof Error ? error.message : String(error);
  return message.replace(/^Error invoking remote method '[^']+': Error: /, '');
}

function PathField({ label, path, choose, disabled }: {
  label: string;
  path: string;
  choose: () => void;
  disabled: boolean;
}) {
  return (
    <label className="field">
      <span>{label}</span>
      <span className="field-control">
        <input value={fileLabel(path)} title={path} placeholder="Choose a file or folder" readOnly />
        <button type="button" onClick={choose} disabled={disabled} aria-label={`Choose ${label}`}>
          <FolderOpen size={14} />
        </button>
      </span>
    </label>
  );
}

function TickField({ label, tick, max, change }: {
  label: string;
  tick: number;
  max: number;
  change: (next: number) => void;
}) {
  return (
    <div className="field">
      <label>{label}<input aria-label={label} type="number" min={0} step={1} value={tick}
        onChange={(event) => change(Number(event.currentTarget.value))} /></label>
      <input type="range" aria-label={`Set ${label.toLowerCase()}`} min={0} max={Math.max(max, tick)}
        value={tick} onChange={(event) => change(Number(event.currentTarget.value))} />
    </div>
  );
}

export default function BlenderExport() {
  const api = window.sourceMvm;
  const [demo, setDemo] = useState<BlenderDemo | null>(null);
  const [steamId, setSteamId] = useState('');
  const [inTick, setInTick] = useState(0);
  const [outTick, setOutTick] = useState(0);
  const [blender, setBlender] = useState(() => localStorage.getItem('mvm.blenderExecutable') || '');
  const [vrf, setVrf] = useState(() => localStorage.getItem('mvm.source2ViewerCli') || '');
  const [cache, setCache] = useState(() => localStorage.getItem('mvm.blenderCache') || '');
  const [output, setOutput] = useState('');
  const [fullMap, setFullMap] = useState(false);
  const [busy, setBusy] = useState(false);
  const [message, setMessage] = useState('');
  const [error, setError] = useState('');
  const hasRange = Number.isInteger(inTick) && Number.isInteger(outTick) && inTick >= 0 && outTick > inTick;
  const canExport = demo && steamId && hasRange && blender && vrf && cache && output && !busy;

  useEffect(() => api.onBlenderExportProgress(setMessage), [api]);

  async function chooseDemo() {
    setBusy(true);
    setMessage('Reading demo…');
    setError('');
    try {
      const picked = await api.chooseBlenderDemo();
      if (picked) {
        setDemo(picked);
        setSteamId(picked.players[0].steamId);
        setInTick(0);
        setOutTick(Math.min(picked.endTick, 512));
        setOutput('');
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
    if (!canExport || !demo) return;
    setBusy(true);
    setError('');
    setMessage('Starting the offline replay…');
    try {
      const result = await api.exportBlenderTake({ demo: demo.demo, steamId, inTick, outTick, blender, vrf,
        cache, output, fullMap });
      setMessage(`Saved ${fileLabel(result)}.`);
      setOutput('');
    } catch (failure) {
      setError(errorMessage(failure));
      setMessage('');
    } finally { setBusy(false); }
  }

  return (
    <section id="advanced-panel-blender" className="field-group field-wide blender-export"
      role="tabpanel" aria-labelledby="advanced-tab-blender">
      <h3 className="group-title">Demo to Blender</h3>
      <PathField label="CS2 demo" path={demo?.demo || ''} choose={() => void chooseDemo()} disabled={busy} />
      {demo && <fieldset className="blender-range" disabled={busy}>
        <label className="field">
          <span>Player POV · {demo.map}</span>
          <select value={steamId} onChange={(event) => setSteamId(event.currentTarget.value)}>
            {demo.players.map((player) => <option key={player.steamId} value={player.steamId}>{player.name}</option>)}
          </select>
        </label>
        <div className="blender-ticks">
          <TickField label="Start tick" tick={inTick} max={demo.endTick} change={setInTick} />
          <TickField label="End tick (exclusive)" tick={outTick} max={demo.endTick} change={setOutTick} />
        </div>
        {hasRange && <p className="field-help">{outTick - inTick} ticks · {((outTick - inTick) / 64).toFixed(2)} seconds</p>}
      </fieldset>}
      <details open={!blender || !vrf || !cache ? true : undefined}>
        <summary>Blender and asset paths</summary>
        <div className="blender-paths">
          <PathField label="Blender executable" path={blender} disabled={busy}
            choose={() => void choosePath(() => api.chooseBlenderExecutable('blender'), setBlender, 'mvm.blenderExecutable')} />
          <PathField label="Source 2 Viewer CLI" path={vrf} disabled={busy}
            choose={() => void choosePath(() => api.chooseBlenderExecutable('vrf'), setVrf, 'mvm.source2ViewerCli')} />
          <PathField label="Asset cache" path={cache} disabled={busy}
            choose={() => void choosePath(api.chooseFolder, setCache, 'mvm.blenderCache')} />
        </div>
      </details>
      <PathField label="Save Blender file" path={output} disabled={busy}
        choose={() => void choosePath(api.chooseBlenderOutput, setOutput)} />
      <label className="setting-toggle">
        <input type="checkbox" checked={fullMap} disabled={busy} onChange={(event) => setFullMap(event.currentTarget.checked)} />
        Keep the full map
      </label>
      <button type="button" className="utility-button is-primary blender-submit" disabled={!canExport} onClick={() => void exportTake()}>
        Export Blender file
      </button>
      {message && <p role="status" className="field-help">{message}</p>}
      {error && <p role="alert" className="blender-error">{error}</p>}
    </section>
  );
}
