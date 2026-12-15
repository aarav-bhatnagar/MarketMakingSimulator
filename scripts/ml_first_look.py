"""Development-day comparison of AS and AS+ML at matched settings (d3, d4 only).

The signal comes from one walk-forward fold: trained on d1-d2, early-stopped on d3, so d4 is
the only fully held-out development day. Usage (PYTHONPATH=python):
    python scripts/ml_first_look.py results/dev_runs/<ml-run> results/dev_runs/<out-dir>
Resumable: finished cells are skipped.
"""
import csv, json, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SIG = Path(sys.argv[1]).resolve() / "sig_v2"
OUT = Path(sys.argv[2]).resolve()
STUDY = json.loads((ROOT / "results/dev_runs/20261215T133048Z_tune-as1/study.json").read_text())
DAYS = {20250201: "val", 20250301: "test"}  # "test" of the fold is dev day d4, not a test day
GAMMA_BP, WORKERS = 0.1, 4
COLS = ["symbol", "date", "extra_bps", "alpha", "net", "fills", "spread_capture", "inventory",
        "maker_fees", "adverse_1s", "fees_total", "run_dir"]

def mid_ticks(sym, day):
    m = STUDY["mid_ticks"]
    for k in (f"{sym}_{day}", f"{sym}:{day}", f"{sym} {day}"):
        if k in m:
            return m[k]
    raise KeyError(f"{sym} {day}: keys look like {list(m)[:2]}")

def run(cell):
    sym, day, x, a = cell
    tpb = mid_ticks(sym, day) * 1e-4
    name = f"{sym[:3]}{day}_x{x:g}_a{a:g}"
    cmd = [str(OUT / "mmsim.exe"), str(ROOT / "configs/as_default.json"), str(ROOT / f"data/bin/{sym}_{day}.evt"),
           "--out", str(OUT / "runs"), "--name", name,
           "--set", f"/as/extra_half_spread_ticks={x * tpb:.6f}", "--set", f"/as/gamma={GAMMA_BP / tpb!r}",
           "--set", f"/as/alpha={a}"]
    if a:
        cmd += ["--sig", str(SIG / sym / "fold_20250301" / f"{sym}_{day}.{DAYS[day]}.sig")]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT)
    if r.returncode:
        return cell, None, (r.stderr or r.stdout)[-300:]
    d = max((OUT / "runs").glob(f"*_{name}_*"), key=lambda p: p.name)
    j = json.loads((d / "summary.json").read_text())
    p = j["pnl"]
    return cell, [sym, day, x, a, p["net"], j["fills"], p["spread_capture"], p["inventory"], p["maker_fees"],
                  p["adverse_selection_1s"], p["fees_total"], d.name], ""

def main():
    (OUT / "runs").mkdir(parents=True, exist_ok=True)
    if not (OUT / "mmsim.exe").exists():
        shutil.copy2(ROOT / "bin/release/mmsim.exe", OUT / "mmsim.exe")
    f = OUT / "results.csv"
    done = set()
    if f.exists():
        done = {(r["symbol"], int(r["date"]), float(r["extra_bps"]), float(r["alpha"])) for r in csv.DictReader(f.open())}
    cells = [(s, d, x, a) for d in (20250301, 20250201) for x in (2.0, 3.0, 1.0, 5.0, 0.0)
             for a in (0.0, 1.0, 2.0, 0.5, 4.0) for s in ("BTCUSDT", "ETHUSDT")]
    cells = [c for c in cells if c not in done]
    failed = 0
    with f.open("a", newline="") as h, ThreadPoolExecutor(WORKERS) as ex:
        w = csv.writer(h)
        if not done:
            w.writerow(COLS)
            h.flush()
        for cell, row, err in ex.map(run, cells):
            if row is None:
                failed += 1
                print("FAILED", cell, err)
            else:
                w.writerow(row)
                h.flush()
    print(f"finished {len(cells) - failed}, failed {failed}: {f}")

main()
