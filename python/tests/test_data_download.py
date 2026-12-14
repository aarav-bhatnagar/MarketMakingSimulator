"""Downloader tests against an in-memory fake server (no network)."""

import pytest
import requests

from mmml.data import download as dl

CONTENT = bytes(range(256)) * 40  # 10240 bytes


class FakeResp:
    def __init__(self, status, body=b"", headers=None, fail_after=None):
        self.status_code = status
        self.headers = headers or {}
        self._body = body
        self._fail_after = fail_after

    def iter_content(self, chunk):
        sent = 0
        for i in range(0, len(self._body), 1000):
            piece = self._body[i:i + 1000]
            if self._fail_after is not None and sent + len(piece) > self._fail_after:
                yield piece[: self._fail_after - sent]
                raise requests.exceptions.ChunkedEncodingError("connection reset")
            sent += len(piece)
            yield piece

    def close(self):
        pass


class FakeServer:
    """Serves CONTENT with Range support. ``plan`` is a list of per-call overrides."""

    def __init__(self, content=CONTENT, plan=None, honour_range=True):
        self.content = content
        self.plan = list(plan or [])
        self.calls = []
        self.honour_range = honour_range

    def get(self, url, headers=None, stream=False, timeout=None):
        headers = headers or {}
        self.calls.append(headers.get("Range"))
        action = self.plan.pop(0) if self.plan else None
        if action == "conn_error":
            raise requests.ConnectionError("boom")
        if isinstance(action, int) and action >= 400:
            return FakeResp(action)
        fail_after = action[1] if isinstance(action, tuple) and action[0] == "cut" else None
        total = len(self.content)
        rng = headers.get("Range")
        if rng and self.honour_range:
            a, b = rng.split("=")[1].split("-")
            a = int(a)
            b = int(b) if b else total - 1
            if a >= total:
                return FakeResp(416, headers={"Content-Range": f"bytes */{total}"})
            body = self.content[a:b + 1]
            return FakeResp(206, body, {"Content-Range": f"bytes {a}-{a + len(body) - 1}/{total}",
                                        "Content-Length": str(len(body))}, fail_after)
        return FakeResp(200, self.content, {"Content-Length": str(total)}, fail_after)


TASK = dl.Task("binance-futures", "trades", "BTCUSDT", 2025, 6)


def make(tmp_path, server, **kw):
    return dl.Downloader(tmp_path, session=server, sleep=lambda s: None, log=lambda s: None, **kw)


def test_paths_and_urls(tmp_path):
    assert TASK.url == "https://datasets.tardis.dev/v1/binance-futures/trades/2025/06/01/BTCUSDT.csv.gz"
    assert TASK.dest(tmp_path) == tmp_path / "binance-futures" / "trades" / "BTCUSDT_2025-06-01.csv.gz"
    assert dl.month_range("2024-12", "2025-02") == [(2024, 12), (2025, 1), (2025, 2)]
    assert len(dl.build_tasks(["BTCUSDT", "ETHUSDT"], "2024-12", "2025-11")) == 48


def test_fresh_download_and_skip(tmp_path):
    srv = FakeServer()
    d = make(tmp_path, srv)
    status, p = d.fetch(TASK)
    assert status == "downloaded" and p.read_bytes() == CONTENT
    assert (p.parent / (p.name + ".size")).read_text() == str(len(CONTENT))
    assert not (p.parent / (p.name + ".part")).exists()
    n = len(srv.calls)
    assert d.fetch(TASK)[0] == "skipped"
    assert len(srv.calls) == n  # no network for a complete file


def test_resume_after_interrupted_stream(tmp_path):
    srv = FakeServer(plan=[("cut", 4321)])
    d = make(tmp_path, srv)
    status, p = d.fetch(TASK)
    assert status == "downloaded" and p.read_bytes() == CONTENT
    assert srv.calls == [None, "bytes=4321-"]


def test_resume_existing_part_file(tmp_path):
    dest = TASK.dest(tmp_path)
    dest.parent.mkdir(parents=True)
    (dest.parent / (dest.name + ".part")).write_bytes(CONTENT[:7000])
    srv = FakeServer()
    status, p = make(tmp_path, srv).fetch(TASK)
    assert status == "downloaded" and p.read_bytes() == CONTENT
    assert srv.calls == ["bytes=7000-"]


def test_complete_part_file_416(tmp_path):
    dest = TASK.dest(tmp_path)
    dest.parent.mkdir(parents=True)
    (dest.parent / (dest.name + ".part")).write_bytes(CONTENT)
    status, p = make(tmp_path, FakeServer()).fetch(TASK)
    assert status == "downloaded" and p.read_bytes() == CONTENT


def test_server_ignores_range_restarts(tmp_path):
    dest = TASK.dest(tmp_path)
    dest.parent.mkdir(parents=True)
    (dest.parent / (dest.name + ".part")).write_bytes(b"garbage")
    status, p = make(tmp_path, FakeServer(honour_range=False)).fetch(TASK)
    assert p.read_bytes() == CONTENT


def test_retries_with_backoff_then_success(tmp_path):
    sleeps = []
    srv = FakeServer(plan=["conn_error", 503, 429])
    d = dl.Downloader(tmp_path, session=srv, sleep=sleeps.append, log=lambda s: None, backoff=1.0)
    assert d.fetch(TASK)[0] == "downloaded"
    assert sleeps == [1.0, 2.0, 4.0]


def test_gives_up_after_retries(tmp_path):
    srv = FakeServer(plan=[503] * 10)
    with pytest.raises(dl.DownloadError, match="giving up after 3"):
        make(tmp_path, srv, retries=3).fetch(TASK)
    assert len(srv.calls) == 3


def test_404_is_not_retried(tmp_path):
    srv = FakeServer(plan=[404])
    with pytest.raises(dl.DownloadError, match="404"):
        make(tmp_path, srv).fetch(TASK)
    assert len(srv.calls) == 1
    assert not TASK.dest(tmp_path).exists()


def test_existing_file_without_sidecar_is_validated_not_redownloaded(tmp_path):
    dest = TASK.dest(tmp_path)
    dest.parent.mkdir(parents=True)
    dest.write_bytes(CONTENT)
    srv = FakeServer()
    assert make(tmp_path, srv).fetch(TASK)[0] == "validated"
    assert srv.calls == ["bytes=0-0"]
    assert (dest.parent / (dest.name + ".size")).exists()


def test_existing_file_with_wrong_size_fails_loudly(tmp_path):
    dest = TASK.dest(tmp_path)
    dest.parent.mkdir(parents=True)
    dest.write_bytes(CONTENT[:100])
    with pytest.raises(dl.DownloadError, match="size 100"):
        make(tmp_path, FakeServer()).fetch(TASK)
    assert dest.read_bytes() == CONTENT[:100]  # never silently overwritten


def test_run_reports_failures(tmp_path, capsys):
    tasks = [TASK, dl.Task("binance-futures", "trades", "ETHUSDT", 2025, 6)]

    class Srv(FakeServer):
        def get(self, url, **kw):
            if "ETHUSDT" in url:
                return FakeResp(404)
            return super().get(url, **kw)

    res = dl.run(tasks, make(tmp_path, Srv()), workers=2)
    assert len(res["downloaded"]) == 1 and len(res["failed"]) == 1
    assert "FAILED" in capsys.readouterr().out
