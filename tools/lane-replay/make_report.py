#!/usr/bin/env python3
"""Build a self-contained HTML report from a lane-run recording.

Works without Python GUI packages: frames are downscaled and inlined, the lane
panel is rebuilt from the recorded BLE frame with the same masks as the
firmware, and the timeline is a scrubber over the samples.

    python3 tools/lane-replay/make_report.py <run-directory> [--width 360]

Writes <run-directory>/report.html and prints the path.
"""

import base64
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

GROUP_G0_SESSION = 0x01
GROUP_G1_MANEUVER = 0x02
GROUP_G2_LANES = 0x03
GROUP_G12_LANES_V2 = 0x0D
GROUP_G15_LANES_NEXT = 0x10

# Direction bits, straight out of nav_proto_generated.h.
DIRECTIONS = (
    (0x01, "straight"),
    (0x04, "left"),
    (0x10, "uturn"),
    (0x20, "slight_right"),
    (0x40, "right"),
)
KIND_LABEL = {1: "А", 2: "Т", 3: "Тб", 4: "Такси"}
KIND_NAMES = {1: "автобус", 2: "трамвай", 3: "троллейбус", 4: "такси"}


def parse_lanes_v2(value):
    if not value:
        return None
    count = value[0]
    if count < 1 or len(value) != 1 + 3 * count:
        return None
    cells = []
    for n in range(count):
        b = value[1 + 3 * n:4 + 3 * n]
        cells.append({
            "mask": int.from_bytes(b[0:2], "little"),
            "kind": b[2] & 0x0F,
            "recommended": bool(b[2] & 0x80),
        })
    return cells


def parse_lanes_v1(value):
    if not value:
        return None
    count = value[0]
    if count < 1 or len(value) != 1 + count:
        return None
    table = {0x00: 0x01, 0x01: 0x04, 0x02: 0x40, 0x03: 0x20, 0x04: 0x10}
    return [{"mask": table.get(value[1 + n], 0), "kind": 0, "recommended": False}
            for n in range(count)]


def parse_frame(hex_text):
    out = {"lanes": None, "next": None, "maneuver": None, "groups": []}
    try:
        raw = bytes.fromhex(hex_text)
    except (ValueError, TypeError):
        return out
    if len(raw) < 13:
        return out
    i, end = 8, len(raw) - 2
    while i + 2 <= end:
        group, glen = raw[i], raw[i + 1]
        if i + 2 + glen > end:
            break
        value = raw[i + 2:i + 2 + glen]
        out["groups"].append(group)
        if group == GROUP_G12_LANES_V2:
            out["lanes"] = parse_lanes_v2(value)
        elif group == GROUP_G15_LANES_NEXT:
            out["next"] = parse_lanes_v2(value)
        elif group == GROUP_G2_LANES:
            out["lanes"] = parse_lanes_v1(value)
        elif group == GROUP_G1_MANEUVER and glen >= 2:
            out["maneuver"] = value[0]
        i += 2 + glen
    return out


def downscale(frames, width, workdir):
    """Shrinks frames so the report stays a single movable file."""
    if not shutil.which("ffmpeg"):
        return []
    out = []
    for index, path in enumerate(frames):
        target = os.path.join(workdir, "f%04d.jpg" % index)
        subprocess.run(
            ["ffmpeg", "-y", "-loglevel", "error", "-i", path,
             "-vf", "scale=%d:-1" % width, "-q:v", "6", target],
            check=False,
        )
        if os.path.exists(target):
            out.append(target)
    return out


def load(run_dir, width):
    jsonl = os.path.join(run_dir, "lane-run.jsonl")
    if not os.path.exists(jsonl):
        raise SystemExit("lane-run.jsonl not found in " + run_dir)

    samples = []
    with open(jsonl, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            try:
                samples.append(json.loads(line))
            except json.JSONDecodeError:
                continue
    samples.sort(key=lambda r: r.get("t", 0))

    frame_dir = os.path.join(run_dir, "frames")
    frame_files = []
    if os.path.isdir(frame_dir):
        frame_files = sorted(os.path.join(frame_dir, f) for f in os.listdir(frame_dir)
                             if f.lower().endswith((".jpg", ".png")))

    workdir = tempfile.mkdtemp(prefix="lane-report-")
    small = downscale(frame_files, width, workdir)

    encoded = []
    for path in small:
        with open(path, "rb") as handle:
            encoded.append(base64.b64encode(handle.read()).decode("ascii"))
    shutil.rmtree(workdir, ignore_errors=True)

    records = []
    for row in samples:
        parsed = parse_frame(row.get("frame", ""))
        records.append({
            "t": row.get("t", 0),
            "wall": row.get("wall", 0),
            "skipped": row.get("lanesSkip"),
            "hasLanes": bool(row.get("hasLanesGroup")),
            "lanes": parsed["lanes"],
            "next": parsed["next"],
            "groups": parsed["groups"],
            "state": {
                "Lanes": (row.get("state") or {}).get("Lanes"),
                "Maneuver": (row.get("state") or {}).get("Maneuver"),
                "Distance": (row.get("state") or {}).get("NextTurnDistanceMeters"),
                "Road": (row.get("state") or {}).get("Road"),
            },
            "raw": (row.get("raw") or "")[:160],
        })
    return records, encoded, frame_files


HTML = """<!doctype html>
<html lang="ru"><head><meta charset="utf-8">
<title>Полосы: прогон</title>
<style>
 :root { --bg:#0d1117; --panel:#161b22; --line:#30363d; --fg:#e6edf3; --dim:#8b949e;
         --ok:#3fb950; --warn:#d29922; --bad:#f85149; }
 * { box-sizing:border-box; }
 body { margin:0; background:var(--bg); color:var(--fg);
        font:14px/1.4 -apple-system,"Segoe UI",Roboto,sans-serif; }
 header { padding:10px 16px; border-bottom:1px solid var(--line); display:flex;
          gap:16px; align-items:center; flex-wrap:wrap; }
 h1 { font-size:15px; margin:0; font-weight:600; }
 .badge { padding:2px 8px; border-radius:10px; font-size:12px; }
 .on { background:#1a7f37; } .off { background:#484f58; }
 main { display:grid; grid-template-columns:minmax(320px,420px) 1fr; gap:16px; padding:16px;
        align-items:start; }
 @media (max-width: 900px) { main { grid-template-columns:1fr; } }
 .card { background:var(--panel); border:1px solid var(--line); border-radius:8px;
         padding:12px; }
 .card h2 { font-size:12px; text-transform:uppercase; letter-spacing:.06em;
            color:var(--dim); margin:0 0 10px; font-weight:600; }
 #panel { display:flex; gap:8px; justify-content:center; min-height:150px;
          align-items:center; }
 .cell { width:64px; padding:10px 0; text-align:center; border-radius:6px;
         background:#232c33; border:2px solid #3a4750; }
 .cell.rec { background:#1f6f43; border-color:#3ddc84; }
 .cell .glyphs { font-size:22px; line-height:1.1; }
 .cell .kind { font-size:11px; color:#9fd4b4; margin-top:4px; }
 .empty { color:#5b6770; }
 #nextrow { display:flex; gap:6px; justify-content:center; margin-top:12px; }
 #nextrow .cell { width:34px; padding:4px 0; font-size:13px; }
 #screen { width:100%; border-radius:6px; display:block; background:#000; }
 .kv { display:grid; grid-template-columns:140px 1fr; gap:4px 10px; margin-top:10px;
       font-size:13px; }
 .kv dt { color:var(--dim); } .kv dd { margin:0; }
 .ok { color:var(--ok); } .bad { color:var(--bad); } .warn { color:var(--warn); }
 footer { position:sticky; bottom:0; background:var(--bg); border-top:1px solid var(--line);
          padding:10px 16px; }
 input[type=range] { width:100%; }
 .row { display:flex; gap:10px; align-items:center; margin-top:8px; flex-wrap:wrap; }
 button { background:#21262d; color:var(--fg); border:1px solid var(--line);
          border-radius:6px; padding:5px 10px; cursor:pointer; }
 button:hover { background:#30363d; }
 table { width:100%; border-collapse:collapse; font-size:13px; }
 th, td { text-align:left; padding:4px 8px; border-bottom:1px solid var(--line); }
 th { color:var(--dim); font-weight:600; }
 code { font-size:12px; color:#a5d6ff; word-break:break-all; }
</style></head><body>
<header>
  <h1>Полосы: запись прогона</h1>
  <span id="clock" class="badge off">—</span>
  <span id="verdict" class="badge off">—</span>
  <span id="man" style="color:var(--dim)"></span>
</header>
<main>
  <div>
    <div class="card">
      <h2>Что ушло в кадре (панель HUD)</h2>
      <div id="panel"></div>
      <div id="nextrow"></div>
    </div>
    <div class="card" style="margin-top:16px">
      <h2>Данные</h2>
      <dl class="kv">
        <dt>причина</dt><dd id="reason">—</dd>
        <dt>группы в кадре</dt><dd id="groups">—</dd>
        <dt>Lanes (мод)</dt><dd id="lanes">—</dd>
        <dt>манёвр</dt><dd id="man2">—</dd>
        <dt>дистанция</dt><dd id="dist">—</dd>
        <dt>дорога</dt><dd id="road">—</dd>
        <dt>raw</dt><dd><code id="raw">—</code></dd>
      </dl>
    </div>
  </div>
  <div class="card">
    <h2>Экран Навигатора в этот момент</h2>
    <img id="screen" alt="кадр экрана">
  </div>
</main>
<footer>
  <input id="scrub" type="range" min="0" max="0" value="0">
  <div class="row">
    <button onclick="step(-10)">⏮ 10</button>
    <button onclick="step(-1)">◀</button>
    <button id="play" onclick="toggle()">▶ играть</button>
    <button onclick="step(1)">▶</button>
    <button onclick="step(10)">10 ⏭</button>
    <button onclick="jumpChange(1)">→ изменение</button>
    <button onclick="jumpChange(-1)">изменение ←</button>
    <span id="pos" style="color:var(--dim)"></span>
  </div>
</footer>
<script>
const SAMPLES = __SAMPLES__;
const FRAMES = __FRAMES__;
let i = 0, timer = null;

const DIRS = [[0x01,'↑'],[0x04,'←'],[0x10,'⤵'],[0x20,'↗'],[0x40,'→']];
const KINDS = {1:'А',2:'Т',3:'Тб',4:'Такси'};

function glyphs(cell) {
  let s = '';
  for (const [bit, ch] of DIRS) if (cell.mask & bit) s += ch;
  if (!s && cell.kind) s = '↑';
  return s || '·';
}

function cellHtml(cell) {
  const kind = KINDS[cell.kind] || '';
  return `<div class="cell ${cell.recommended ? 'rec' : ''}">
    <div class="glyphs">${glyphs(cell)}</div>
    ${kind ? `<div class="kind">${kind}</div>` : ''}
  </div>`;
}

function render() {
  const s = SAMPLES[i];
  if (!s) return;
  const panel = document.getElementById('panel');
  panel.innerHTML = s.lanes && s.lanes.length
    ? s.lanes.map(cellHtml).join('')
    : '<div class="empty">панели нет в кадре</div>';

  const next = document.getElementById('nextrow');
  next.innerHTML = (s.next && s.next.length)
    ? '<span style="color:var(--dim);align-self:center">следующий:</span>' +
      s.next.map(cellHtml).join('')
    : '';

  const hasLanes = !!(s.lanes && s.lanes.length);
  const reason = s.skipped ? s.skipped : (hasLanes ? 'рисуются' : 'нет полосовой группы');
  document.getElementById('reason').textContent = reason;
  document.getElementById('groups').textContent = s.groups.length ? s.groups.join(', ') : 'нет';
  document.getElementById('lanes').textContent = s.state.Lanes || 'null';
  document.getElementById('man2').textContent = s.state.Maneuver || '—';
  document.getElementById('dist').textContent =
    s.state.Distance != null ? Math.round(s.state.Distance) + ' м' : '—';
  document.getElementById('road').textContent = s.state.Road || '—';
  document.getElementById('raw').textContent = s.raw || '—';

  const v = document.getElementById('verdict');
  v.textContent = hasLanes ? 'полосы есть' : 'полос нет';
  v.className = 'badge ' + (hasLanes ? 'on' : 'off');

  const rel = ((s.t - SAMPLES[0].t) / 1000).toFixed(1);
  document.getElementById('clock').textContent = 't = ' + rel + ' с';
  document.getElementById('pos').textContent =
    'сэмпл ' + (i + 1) + ' из ' + SAMPLES.length;

  const img = document.getElementById('screen');
  if (FRAMES.length) {
    const start = SAMPLES[0].t;
    let idx = Math.round((s.t - start) / 500);
    idx = Math.max(0, Math.min(FRAMES.length - 1, idx));
    img.src = 'data:image/jpeg;base64,' + FRAMES[idx];
    img.style.display = 'block';
  } else {
    img.style.display = 'none';
    img.alt = 'кадров экрана нет';
  }
  document.getElementById('scrub').value = i;
}

function step(d) {
  i = Math.max(0, Math.min(SAMPLES.length - 1, i + d));
  render();
}
function toggle() {
  const b = document.getElementById('play');
  if (timer) { clearInterval(timer); timer = null; b.textContent = '▶ играть'; return; }
  b.textContent = '⏸ пауза';
  timer = setInterval(() => {
    if (i + 1 >= SAMPLES.length) { toggle(); return; }
    i++; render();
  }, 250);
}
function jumpChange(dir) {
  const key = s => (s.lanes && s.lanes.length ? 'L' : '-') + '|' + (s.state.Maneuver || '');
  let k = key(SAMPLES[i]);
  let j = i + dir;
  while (j > 0 && j < SAMPLES.length - 1 && key(SAMPLES[j]) === k) j += dir;
  i = Math.max(0, Math.min(SAMPLES.length - 1, j));
  render();
}
document.getElementById('scrub').max = Math.max(0, SAMPLES.length - 1);
document.getElementById('scrub').addEventListener('input', e => {
  i = Number(e.target.value); render();
});
document.addEventListener('keydown', e => {
  if (e.key === 'ArrowLeft') { step(-1); e.preventDefault(); }
  if (e.key === 'ArrowRight') { step(1); e.preventDefault(); }
});
render();
</script></body></html>
"""


def transitions(records):
    """One row per change of (lanes, maneuver) — the useful part of a run."""
    rows, last = [], None
    for index, rec in enumerate(records):
        key = (bool(rec["lanes"]), rec["state"]["Maneuver"], rec["state"]["Lanes"])
        if key != last:
            rows.append((index, rec))
            last = key
    return rows


def main(argv):
    if len(argv) < 2:
        print("usage: make_report.py <run-directory> [--width N]")
        return 2
    run_dir = argv[1]
    width = 360
    if "--width" in argv:
        width = int(argv[argv.index("--width") + 1])
    if not os.path.isdir(run_dir):
        print("not a directory: " + run_dir, file=sys.stderr)
        return 2

    records, frames, frame_files = load(run_dir, width)
    if not records:
        print("no samples in " + run_dir, file=sys.stderr)
        return 1

    html = (HTML
            .replace("__SAMPLES__", json.dumps(records, ensure_ascii=False))
            .replace("__FRAMES__", json.dumps(frames)))
    target = os.path.join(run_dir, "report.html")
    with open(target, "w", encoding="utf-8") as handle:
        handle.write(html)

    print("report: " + target)
    print("samples: %d, frames: %d" % (len(records), len(frames)))
    print("transitions:")
    for index, rec in transitions(records):
        rel = (rec["t"] - records[0]["t"]) / 1000.0
        print("  %7.1f s  %-10s lanes=%s" % (
            rel, rec["state"]["Maneuver"] or "—",
            rec["state"]["Lanes"] or "null"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
