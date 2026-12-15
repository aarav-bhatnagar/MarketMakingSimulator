"""The site export: publication rules, accounting and agreement with results/summary."""
import csv
import json
import re
from pathlib import Path

import pytest

from mmml import export_site as es
from mmml.tune import MIN_FILLS_PER_DAY

REPO = Path(__file__).resolve().parents[2]
FIXTURE = REPO / "site" / "scripts" / "fixtures" / "data"
COLS = ["cell", "symbol", "date", "extra_bps", "gamma_bp", "requote_bps", "max_age_ms", "mid_ticks", "status", "run_id",
        "net", "fills", "spread_capture", "inventory", "maker_fees", "eod_exit"]


def make_study(root: Path, dates=(20241201, 20250101), test_day=False, status="ok", csv_net=None) -> Path:
    """A small invented study: one setting on BTCUSDT, 25 scored minutes a day."""
    d = root / "20990101T000000Z_tune-x"
    rows = []
    for k, date in enumerate(dates):
        run = d / "runs" / f"r{date}"
        run.mkdir(parents=True)
        (run / "meta.json").write_text(json.dumps({"test_day": test_day}))
        (run / "config.json").write_text(json.dumps({"exec": {"maker_bps": 2.0, "taker_bps": 5.0, "entry_latency_us": 5000}}))
        net = 25.0 + k
        t0 = 1_733_013_060_000_000
        lines = ["ts_us,equity_mid,equity_liq,position_lots,fees"]
        lines += [f"{t0 + m * 60_000_000},{m}.0,0,0,0" for m in range(25)]
        lines.append(f"{t0 + 25 * 60_000_000 - 40_000},{net},0,0,0")
        (run / "pnl_1min.csv").write_text("\n".join(lines) + "\n")
        rows.append(dict(zip(COLS, ["c", "BTCUSDT", date, 2, 0.1, 0.0, 5000, 966841.5, status, run.name,
                                    net if csv_net is None else csv_net, 100 + k, 40.0, net - 34.0, 5.0, 1.0])))
    (d / "study.json").write_text(json.dumps({"git": {"commit": "abc", "dirty": False}}))
    with (d / "results.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, COLS)
        w.writeheader()
        w.writerows(rows)
    return d


def test_study_values_and_ten_minute_series(tmp_path):
    entry, files = es.export_study("x", make_study(tmp_path), "development")
    c = entry["cells"][0]
    assert c["days"] == [{"date": "2024-12-01", "net": 25.0, "fills": 100}, {"date": "2025-01-01", "net": 26.0, "fills": 101}]
    assert c["mean"] == {"net": 25.5, "spread_capture": 40.0, "inventory": -8.5, "maker_fees": 5.0, "eod_exit": 1.0, "fills": 100.5}
    assert c["min_fills"] == 100
    s = files["series/x_BTCUSDT.json"]
    # 20 min is left out: it is less than 10 minutes before the end of the day.
    assert s["days"][0] == {"date": "2024-12-01", "t_min": [0, 10, 25]}
    assert s["cum_pnl"] == {"c": [[0.0, 10.0, 25.0], [0.0, 10.0, 26.0]]}
    assert "966841" not in json.dumps([entry, files])  # the price stays out


@pytest.mark.parametrize("kw, stage, match", [
    ({}, "test", "does not belong"),
    ({"dates": (20250401,)}, "development", "does not belong"),
    ({"test_day": True}, "development", "test_day"),
    ({"status": "failed"}, "development", "failed runs"),
    ({"csv_net": 30.0}, "development", "does not add up"),
])
def test_refusals(tmp_path, kw, stage, match):
    with pytest.raises(ValueError, match=match):
        es.export_study("x", make_study(tmp_path, **kw), stage)


def test_fragments(tmp_path):
    (tmp_path / "summary").mkdir()
    p = tmp_path / "summary" / "site_final.json"
    item = {"run_id": "20990101T000000Z_x", "stage": "test", "days": [{"symbol": "BTCUSDT", "date": "2025-04-01"}]}
    p.write_text(json.dumps({"comparisons": [item]}))
    assert es.build(tmp_path, [])["results.json"]["comparisons"] == [item]
    for bad in ({"other": []}, {"comparisons": [item | {"run_id": ""}]}, {"ablations": [{"run_id": "r"}]},
                {"comparisons": [item | {"stage": "development"}]}):
        p.write_text(json.dumps(bad))
        with pytest.raises(ValueError):
            es.build(tmp_path, [])


def test_same_schema_version_and_floor_everywhere():
    for f in ("site/src/data/types.ts", "site/scripts/check-results.mjs"):
        m = re.search(r"RESULTS_SCHEMA_VERSION = (\d+)", (REPO / f).read_text(encoding="utf-8"))
        assert int(m[1]) == es.SCHEMA_VERSION, f
    assert es.FILL_FLOOR == MIN_FILLS_PER_DAY


def test_committed_data_match_the_summary():
    """Every row of both tables in results/summary/dev_tuning_as.md equals the published setting."""
    study = next(s for s in json.loads((FIXTURE / "results.json").read_text(encoding="utf-8"))["studies"] if s["id"] == "as1")
    cells = {(c["symbol"], c["width_bps"], c["gamma_per_bp"], c["requote_bps"], c["max_age_s"]): c for c in study["cells"]}
    num = lambda s: float(s.replace(",", ""))  # noqa: E731
    symbol, seen = None, 0
    for line in (REPO / "results" / "summary" / "dev_tuning_as.md").read_text(encoding="utf-8").splitlines():
        if line.startswith("#"):
            symbol = line[4:] if line in ("### BTCUSDT", "### ETHUSDT") else None
        v = [x.strip() for x in line.strip("|").split("|")]
        if symbol is None or len(v) != 13 or not re.match(r"[\d.]+$", v[0]):
            continue
        c = cells[symbol, num(v[0]), num(v[1]), 0.0 if v[2] == "1 tick" else num(v[2]), num(v[3])]
        m, days = c["mean"], [d["net"] for d in c["days"]]
        assert [f"{m[k]:,.1f}" for k in ("net", "spread_capture", "inventory", "maker_fees")] == [v[4], v[8], v[10], v[11]]
        assert f"{min(days):,.0f} to {max(days):,.0f}" == v[5]
        assert f"{sum(d > 0 for d in days)}/4" == v[6]
        assert f"{m['fills']:,.0f} ({c['min_fills']:,})" == v[7]
        seen += 1
    assert seen == len(cells) == 66
