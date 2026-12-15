"""Development-day study of defensive signal use (alpha = 0, beta > 0) at 1 s, 5 s and 30 s horizons.

beta widens only the side the forecast threatens; the other quote is not moved. A large beta in
effect withdraws that side. The alpha = beta = 0 baseline is reused from the first-look study at
the same settings and with the same binary. d3 was used for early stopping, so d4 is the only
fully held-out development day. Resumable.

    PYTHONPATH=python python scripts/defensive_ml_study.py <first-look-dir> <out-dir> [--wait-pid PID]
"""
import argparse, csv, json, shutil, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNS = ROOT / "results/dev_runs"
STUDY = json.loads((RUNS / "20261215T133048Z_tune-as1/study.json").read_text())
DAYS = {20250301: "test", 20250201: "val"}  # fold names; both are development days
HORIZONS, WIDTHS, BETAS = ("1s", "5s", "30s"), (1.0, 2.0, 3.0), (2.0, 10.0, 50.0)
GAMMA_BP, WORKERS = 0.1, 4
COLS = ["symbol", "date", "horizon", "extra_bps", "beta", "net", "fills", "spread_capture", "inventory",
        "maker_fees", "adverse_1s", "run_dir"]

ap = argparse.ArgumentParser()
ap.add_argument("first_look", type=Path)
ap.add_argument("out", type=Path)
ap.add_argument("--wait-pid", type=int)
A = ap.parse_args()
OUT = A.out.resolve()

def log(m):
    print(time.strftime("%H:%M:%S"), m, flush=True)

def alive(pid):
    r = subprocess.run(["tasklist", "/FI", f"PID eq {pid}"], capture_output=True, text=True)
    return str(pid) in r.stdout

def ml_run(h):
    found = sorted(p for p in RUNS.glob(f"*_dev-lgbm-{h}") if (p / "metrics.json").exists())
    if not found:
        log(f"training {h}")
        subprocess.run([sys.executable, "-m", "mmml.ml.walkforward", "--symbols", "BTCUSDT", "ETHUSDT",
                        "--horizon", h, "--model", "lgbm", "--exp-id", f"dev-lgbm-{h}", "--feature-dir",
                        "data/features_dev", "--runs-dir", "results/dev_runs", "--ledger",
                        "results/dev_ledger.jsonl", "--min-test-index", "4", "--num-threads", "8",
                        "--tradable-latency", "6ms"], cwd=ROOT, check=True)
        found = sorted(p for p in RUNS.glob(f"*_dev-lgbm-{h}") if (p / "metrics.json").exists())
    d = found[-1]
    if not (d / "sig_v2/manifest.json").exists():
        subprocess.run([sys.executable, "-m", "mmml.ml.sigio", "from-run", str(d)], cwd=ROOT, check=True)
    return d

def run(cell):
    sym, day, h, x, b = cell
    tpb = STUDY["mid_ticks"][f"{sym}_{day}"] * 1e-4
    name = f"{sym[:3]}{day}_h{h}_x{x:g}_b{b:g}"
    cmd = [str(OUT / "mmsim.exe"), str(OUT / "config.json"), str(ROOT / f"data/bin/{sym}_{day}.evt"),
           "--out", str(OUT / "runs"), "--name", name, "--sig",
           str(SIGS[h] / "sig_v2" / sym / "fold_20250301" / f"{sym}_{day}.{DAYS[day]}.sig"),
           "--set", f"/as/extra_half_spread_ticks={x * tpb:.6f}", "--set", f"/as/gamma={GAMMA_BP / tpb!r}",
           "--set", "/as/alpha=0.0", "--set", f"/as/beta={b}"]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT)
    if r.returncode:
        return cell, None, (r.stderr or r.stdout)[-300:]
    d = max((OUT / "runs").glob(f"*_{name}_*"), key=lambda p: p.name)
    j = json.loads((d / "summary.json").read_text())
    p = j["pnl"]
    return cell, [*cell, p["net"], j["fills"], p["spread_capture"], p["inventory"], p["maker_fees"],
                  p["adverse_selection_1s"], d.name], ""

OUT.mkdir(parents=True, exist_ok=True)
if not (OUT / "mmsim.exe").exists():
    shutil.copy2(A.first_look / "mmsim.exe", OUT / "mmsim.exe")
    shutil.copy2(ROOT / "configs/as_default.json", OUT / "config.json")
while A.wait_pid and alive(A.wait_pid):
    time.sleep(20)
log("started")
SIGS = {h: ml_run(h) for h in HORIZONS}
(OUT / "study.json").write_text(json.dumps({"first_look": str(A.first_look), "signals": {h: p.name for h, p in SIGS.items()},
    "widths_bp": WIDTHS, "betas": BETAS, "gamma_bp": GAMMA_BP}, indent=1))
f = OUT / "results.csv"
done = set()
if f.exists():
    done = {(r["symbol"], int(r["date"]), r["horizon"], float(r["extra_bps"]), float(r["beta"])) for r in csv.DictReader(f.open())}
cells = [(s, d, h, x, b) for d in DAYS for x in WIDTHS for b in BETAS for h in HORIZONS for s in ("BTCUSDT", "ETHUSDT")]
cells = [c for c in cells if c not in done]
failed = 0
with f.open("a", newline="") as fh, ThreadPoolExecutor(WORKERS) as ex:
    w = csv.writer(fh)
    if not done:
        w.writerow(COLS)
        fh.flush()
    for cell, row, err in ex.map(run, cells):
        if row is None:
            failed += 1
            log(f"FAILED {cell} {err}")
        else:
            w.writerow(row)
            fh.flush()
log(f"finished {len(cells) - failed} failed {failed}")
