"""Binance public history (data.binance.vision), screening period only: 2020-01 to 2023-12.

Later months are refused here: 2024 onwards is kept for a final test. Every USDT perpetual that ever had data is
listed, delisted ones included. Files are checked against the published SHA-256.

    .venv/Scripts/python -I scripts/vision_download.py
"""
import hashlib
import re
import time
import urllib.parse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import requests

OUT = Path(__file__).resolve().parents[1] / "data/vision"
LIST, GET = "https://s3-ap-northeast-1.amazonaws.com/data.binance.vision", "https://data.binance.vision/"
LAST = "2023-12"
S = requests.Session()
S.mount("https://", requests.adapters.HTTPAdapter(pool_maxsize=32, max_retries=3))


def ls(prefix, delim=""):
    keys, marker = [], ""
    while True:
        r = S.get(LIST, params={"prefix": prefix, "delimiter": delim, "marker": marker}, timeout=60)
        r.raise_for_status()
        k = re.findall(r"<Prefix>([^<]+/)</Prefix>" if delim else r"<Key>([^<]+)</Key>", r.text)
        k = [x for x in k if x != prefix]
        keys += k
        if "<IsTruncated>true" not in r.text or not k:
            return keys
        m = re.search(r"<NextMarker>([^<]+)<", r.text)
        marker = m.group(1) if m else k[-1]


def get(key):
    p = OUT / key.removeprefix("data/futures/um/monthly/")
    if p.exists():
        return 0
    for k in range(4):
        try:
            r = S.get(GET + urllib.parse.quote(key), timeout=60)
            r.raise_for_status()
            c = S.get(GET + urllib.parse.quote(key) + ".CHECKSUM", timeout=60)
            c.raise_for_status()
            assert hashlib.sha256(r.content).hexdigest() == c.text.split()[0]
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(r.content)
            return len(r.content)
        except Exception as e:
            err = e
            time.sleep(2 ** k)
    print("failed", key, err)
    return -1


def main():
    base = "data/futures/um/monthly/"
    syms = sorted(x.split("/")[-2] for x in ls(base + "klines/", "/"))
    syms = [s for s in syms if re.fullmatch(r"[^_]+USDT(_?SETTLED)*", s)]
    want = [f"{base}klines/{s}/1h/" for s in syms] + [f"{base}fundingRate/{s}/" for s in syms]
    want += [f"{base}klines/{s}/1m/" for s in ("BTCUSDT", "ETHUSDT")]
    with ThreadPoolExecutor(24) as ex:
        keys = [k for ks in ex.map(ls, want) for k in ks if k.endswith(".zip") and k[-11:-4] <= LAST]
        print(len(syms), "symbols,", len(keys), "files")
        n = list(ex.map(get, keys))
    print("bytes", sum(x for x in n if x > 0), "failed", sum(x < 0 for x in n))
    if min(n) < 0:
        raise SystemExit("incomplete: run again")


if __name__ == "__main__":
    main()
