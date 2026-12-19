"""Measure synchronized SourceMVM render pairs in display RGB and write an offline wipe viewer."""
import argparse
import csv
import json
import shutil
from pathlib import Path

import cv2
import numpy as np


def render_settings(folder):
    path = folder / "render-settings.json"
    return json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}


def results(take, renders, start, end, output, opacity=None, baseline=None):
    manifest = json.loads((take / "manifest.json").read_text(encoding="utf-8-sig"))
    with (take / "frames.csv").open(encoding="utf-8-sig") as src:
        frames = [row for row in csv.DictReader(src) if start <= int(row["demo_tick"]) < end]
    if [int(row["demo_tick"]) for row in frames] != list(range(start, end)):
        raise ValueError("Need one recorded frame per tick for this comparison")
    output.mkdir(exist_ok=True, parents=True)
    if start >= end:
        raise ValueError("Empty comparison interval")
    passes = {(s['type'], s['elements']): cv2.VideoCapture(str(take / s["file"]))
              for s in manifest['streams'] if s.get('file') and (s['type'], s['elements']) in
              {('beauty', 'all'), ('beauty', 'nofx'), ('matte', 'gun')}}
    if len(passes) != 3:
        raise ValueError("Comparison needs Beauty All, Beauty Without Effects and Matte Gun")
    for video in passes.values():
        if not video.isOpened():
            raise ValueError("Cannot open a comparison pass")
        video.set(cv2.CAP_PROP_POS_FRAMES, int(frames[0]['frame_index']))
    variants = ("refined", "capture", "volume", "editable")
    if baseline:
        if not baseline.is_dir() or baseline.resolve() == output.resolve():
            raise ValueError("Expected a separate directory of baseline renders")
        variants = ("editable", "old_editable", "volume", "old_volume", "refined", "capture")
    settings = render_settings(renders)
    percentage = settings.get("percentage", 100)
    engines = {"CYCLES": "Cycles", "BLENDER_EEVEE": "EEVEE"}
    current = engines.get(settings.get("engine"))
    previous = engines.get(render_settings(baseline).get("engine")) if baseline else None
    labels = {}
    if current and previous and current != previous:
        for key, suffix in (("editable", "editable"), ("volume", "captured hands")):
            labels[key] = f"{current} · {suffix}"
            labels["old_" + key] = f"{previous} · {suffix}"
    if not isinstance(percentage, int) or not 1 <= percentage <= 100:
        raise ValueError("Invalid comparison resolution percentage")
    report = []
    pairs = []
    for frame, row in enumerate(frames, 1):
        tick = int(row['demo_tick'])
        images = {key: video.read()[1] for key, video in passes.items()}
        if any(v is None for v in images.values()):
            raise ValueError(f"Missing pass for tick {tick}")
        if percentage < 100:
            # Filter both native passes and the matte before computing coverage.
            # Blender truncates fractional output dimensions.
            for key, image in images.items():
                h, w = image.shape[:2]
                images[key] = cv2.resize(image, (w * percentage // 100, h * percentage // 100),
                                         interpolation=cv2.INTER_AREA)
        beauty = images['beauty', 'all']
        matte = images['matte', 'gun'][:, :, 0] > 127
        change = cv2.absdiff(beauty, images['beauty', 'nofx']).max(axis=2) > 15
        fx = change & ~matte
        metrics = dict(tick=tick, blender_frame=frame, source_index=int(row["frame_index"]),
                       effects_percent=round(100*fx.mean(), 2))
        projected = None
        if opacity:
            image = cv2.imread(str(opacity / f"opacity-{frame:06}.png"), cv2.IMREAD_UNCHANGED)
            if image is None or image.dtype != np.uint16 or image.ndim != 2:
                raise ValueError(f"Expected the 16-bit projected opacity for frame {frame}")
            projected = cv2.resize(image, (beauty.shape[1], beauty.shape[0])) > 32767
            projected &= ~matte
            metrics["projected_percent"] = round(100*projected.mean(), 2)
            metrics["effects_inside_projection_percent"] = round(100*(projected & fx).mean(), 2)
        modes = {}
        for mode in variants:
            path = renders / f"{mode}-{tick}.png"
            if mode.startswith("old_"):
                name = f"{mode[4:]}-{tick}.png"
                if not (renders / name).is_file() or not (baseline / name).is_file():
                    continue
                shutil.copyfile(baseline / name, path)
            if not path.is_file():
                continue
            rendered = cv2.imread(str(path))
            if rendered is None or rendered.shape != beauty.shape:
                raise ValueError(f"Expected {percentage}% resolution at {path}")
            diff = cv2.absdiff(rendered, beauty)
            for key, region in (("all", diff), ("effects", diff[fx]), ("world", diff[~change & ~matte]), ("hands", diff[matte])):
                if region.size:
                    metrics[f"{mode}_{key}"] = round(float(region.mean()), 2)
            if projected is not None and (projected & fx).any():
                metrics[f"{mode}_projected_effects"] = round(float(diff[projected & fx].mean()), 2)
            modes[mode] = dict(src=path.name, error=metrics[mode+"_all"], effects=metrics.get(mode+"_effects"),
                               world=metrics.get(mode+"_world"), hands=metrics.get(mode+"_hands"))
        if modes:
            native = f"cs2-{tick}.png"
            if not cv2.imwrite(str(output / native), beauty):
                raise OSError("Failed to write the native reference")
            pairs.append(dict(tick=tick, frame=frame, native=native, modes=modes,
                              width=beauty.shape[1], coverage=metrics["effects_percent"]))
        report.append(metrics)
    for video in passes.values():
        video.release()
    with (output / "measurements.csv").open('w', newline="") as dest:
        writer = csv.DictWriter(dest, fieldnames=list(dict.fromkeys(k for row in report for k in row)))
        writer.writeheader()
        writer.writerows(report)
    print(f"{len(report)} native ticks, {len(pairs)} paired renders")
    if pairs:
        if renders.resolve() != output.resolve():
            raise ValueError("Place renders and the wipe viewer in the same directory")
        page = PAGE.replace("__DATA__", json.dumps(pairs)).replace("__SCALE__", str(percentage))
        (output / "Compare.html").write_text(page.replace("__LABELS__", json.dumps(labels)), encoding="utf-8")


PAGE = """<!doctype html><html lang=en><meta charset=utf-8>
<title>SourceMVM · Frame comparison</title>
<style>
*{box-sizing:border-box}body{margin:4vh auto;padding:0 20px;max-width:1200px;background:#11151a;color:#edf3f8;font:16px system-ui}h1{font-size:26px;margin:10px 0}header,nav,footer{display:flex;gap:14px;flex-wrap:wrap;align-items:center;justify-content:space-between;margin:16px 0}
strong{color:#ffc34c}button,select{font:inherit;color:inherit;background:#252c33;border:1px solid #47535f;border-radius:5px;padding:6px 12px}button{cursor:pointer}aside{color:#aebcc8;font-size:14px}figure{position:relative;margin:0 auto;touch-action:pan-y;cursor:ew-resize}img{display:block;width:100%}#front{position:absolute;inset:0}#bar{position:absolute;top:0;height:100%;width:2px;background:#ffc34c}#wipe{width:100%;accent-color:#ffc34c}#frames{flex:1;accent-color:#ffc34c}label{display:flex;gap:10px;align-items:center}
figure.side{display:grid;grid-template-columns:1fr 1fr;gap:6px;cursor:auto;touch-action:auto}
figure.side #front{position:static;grid-area:1/1;clip-path:none!important}figure.side #bar{display:none}
figure.side+#wipe{visibility:hidden}figure.side img{min-width:0}
</style><header><h1>CS2 and Blender · Same tick</h1><strong id="tick"></strong></header>
<nav><button id="prev">←</button><input id="frames" type="range" min=0 value=0 aria-label="Sample"><button id="next">→</button><label><input id="side" type="checkbox">Side by side</label><select id="mode" aria-label="Rendering mode"></select></nav>
<figure><img id="base" alt="Blender render"><img id="front" alt="CS2 reference"><div id="bar"></div></figure>
<input type="range" min=0 max=100 value=50 id="wipe" aria-label="Wipe position">
<footer><b>CS2</b><span id="error"></span><b>Blender</b></footer>
<aside>Drag the divider to compare both images at __SCALE__% of capture size. Use the arrow keys to step between sampled ticks. Mean absolute error measures the average difference per RGB channel on a 0–255 scale. The effects region includes all visible changes between the native passes outside the first-person matte.</aside>
<script>
const pairs=__DATA__, el=id=>document.getElementById(id), f=el('frames'), m=el('mode'), w=el('wipe');
const labels={old_editable:'Before · 3D smoke and editable hands',old_volume:'Before · 3D smoke and captured hands',refined:'Final · Captured effects and hands',capture:pairs.some(p=>p.modes.refined)?'Before smoke mask repair':'Captured effects and hands',volume:'3D smoke and captured hands',editable:'3D smoke and editable hands'};
Object.assign(labels,__LABELS__);
f.max=pairs.length-1;
f.value=pairs.reduce((best,p,i)=>Math.abs(p.coverage-50)<Math.abs(pairs[best].coverage-50)?i:best,0);
document.querySelector('figure').style.maxWidth=pairs[0].width+'px';
function show(){const row=pairs[+f.value], mode=m.value; m.replaceChildren(...Object.keys(row.modes).map(k=>new Option(labels[k],k))); if(row.modes[mode])m.value=mode;
const item=row.modes[m.value]; el('tick').textContent='Tick '+row.tick+' · Blender frame '+row.frame;
el('front').src=row.native;el('base').src=item.src;el('error').textContent='Frame '+item.error+' · Effects '+(item.effects??'—')+' · World '+(item.world??'—')+' · Hands '+(item.hands??'—')}
function wipe(){el('front').style.clipPath='inset(0 '+(100-w.value)+'% 0 0)';el('bar').style.left=w.value+'%'}
function step(n){f.value=+f.value+n;show()}
el('prev').onclick=()=>step(-1);el('next').onclick=()=>step(1);f.oninput=show;m.onchange=show;w.oninput=wipe;
const canvas=document.querySelector('figure');canvas.ondragstart=()=>false;
function drag(e){w.value=(e.clientX-canvas.getBoundingClientRect().left)*100/canvas.clientWidth;wipe()}
el('side').onchange=()=>{const side=el('side').checked;canvas.classList.toggle('side',side);
canvas.style.maxWidth=side?'100%':pairs[0].width+'px';w.disabled=side};
canvas.onpointerdown=e=>{if(w.disabled)return;canvas.setPointerCapture(e.pointerId);drag(e)};
canvas.onpointermove=e=>{if(canvas.hasPointerCapture(e.pointerId))drag(e)};
document.onkeydown=e=>{if(e.target.tagName==='INPUT'||e.target.tagName==='SELECT')return;if(e.key==='ArrowLeft')step(-1);if(e.key==='ArrowRight')step(1)};
show();wipe();
</script></html>"""

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--take", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--in-tick", type=int, required=True)
    parser.add_argument("--out-tick", type=int, required=True)
    parser.add_argument("--opacity", type=Path, help="Projected native-opacity directory for this exact range")
    parser.add_argument("--baseline", type=Path, help="Earlier renders with the same camera, ticks and resolution")
    args = parser.parse_args()
    results(args.take, args.output, args.in_tick, args.out_tick, args.output, args.opacity, args.baseline)
