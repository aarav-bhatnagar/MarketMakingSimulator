"""Is the maker too slow? Plain AS on development days at different decision intervals and latencies.
Resumable: PYTHONPATH=python python scripts/reaction_speed_study.py <out-dir>"""
import csv, json, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
OUT = Path(sys.argv[1]).resolve()
CELLS = [(s, d, x, dec, lat) for dec, lat in ((100, 5000), (10, 5000), (10, 1000), (100, 1000)) for x in (1.0, 2.0)
         for d in (20250301, 20250201) for s in ("BTCUSDT", "ETHUSDT")]


def run(c):
    s, d, x, dec, lat = c
    name = f"{s[:3]}{d}_x{x:g}_dec{dec}_lat{lat}"
    cfg = json.loads((ROOT / "configs/as_default.json").read_text())
    for k in ("gamma", "requote_ticks", "extra_half_spread_ticks"):
        cfg["as"].pop(k, None)
    cfg["as"].update(gamma_bp=0.1, requote_bps=0.0, extra_half_spread_bps=x, alpha=0.0, beta=0.0)
    cfg["fill_matched"].pop("max_extra_ticks", None)
    cfg["fill_matched"]["max_extra_bps"] = 50
    cfg["decision_ms"] = dec
    cfg["exec"].update(entry_latency_us=lat, cancel_latency_us=lat)
    p = OUT / f"{name}.json"
    p.write_text(json.dumps(cfg, indent=1))
    r = subprocess.run([str(OUT / "mmsim.exe"), str(p), str(ROOT / f"data/bin/{s}_{d}.evt"), "--out", str(OUT / "runs"), "--name", name],
                       capture_output=True, text=True, cwd=ROOT)
    if r.returncode:
        return c, None, (r.stderr or r.stdout)[-300:]
    j = json.loads((max((OUT / "runs").glob(f"*_{name}_*"), key=lambda q: q.name) / "summary.json").read_text())
    q = j["pnl"]
    n = q["maker_fees"] / 2e-4
    return c, [*c, round(q["net"], 2), j["fills"], *(round(v / n * 1e4, 3) for v in (q["net"], q["spread_capture"], q["adverse_selection_1s"], q["inventory"]))], ""


(OUT / "runs").mkdir(parents=True, exist_ok=True)
if not (OUT / "mmsim.exe").exists():
    shutil.copy2(ROOT / "bin/release/mmsim.exe", OUT / "mmsim.exe")
f = OUT / "results.csv"
done = {tuple(r[:5]) for r in csv.reader(f.open())} if f.exists() else set()
with f.open("a", newline="") as h, ThreadPoolExecutor(4) as ex:
    w = csv.writer(h)
    if not done:
        w.writerow(["symbol", "date", "extra_bps", "decision_ms", "latency_us", "net", "fills", "net_bp", "spread_bp", "adverse_1s_bp", "inventory_bp"])
    bad = 0
    for c, row, err in ex.map(run, [c for c in CELLS if tuple(map(str, c)) not in done]):
        if row:
            w.writerow(row); h.flush()
        else:
            bad += 1; print("FAILED", c, err, flush=True)
print("finished, failed", bad)
