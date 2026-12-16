# Final benchmarks

Run `final_20261216T032340Z`, commit `2c7ef50`. AMD Ryzen AI 9 HX 370, Windows 11, MSVC 14.52 `/O2`, balanced power plan, nothing else running. The full-day runs followed the other two benchmarks, never at the same time.

**Order-book replay** (`bench`; one warm-up, median of 5 passes, events already in memory)

| Data | Work | Events/s |
|---|---|---:|
| All 24 days, 2,664,257,228 events | Update the book | **135.2M** |
| All 24 days | Update, and read the best prices and five levels after every batch | 99.6M |
| All 24 days | Update, including the file read (warm cache) | 69.5M |
| BTC and ETH 2025-03-01 | Update the book | 145.5M |
| BTC and ETH 2025-03-01 | `std::map` reference book | 10.4M |

**Matching engine** (`mebench`; order flow rebuilt from the first 30M events of 2025-11-01; one warm-up, median of 5)

| Flow | Engine | Operations/s | Add p50 / p99 | Cancel p50 / p99 | Match p50 / p99 |
|---|---|---:|---:|---:|---:|
| BTC, 29.0M operations | Reference | 2.87M | 381 / 1,533 ns | 291 / 1,753 ns | 40 / 2,545 ns |
| | Optimised | **19.56M** | 40 / 271 ns | 60 / 441 ns | 30 / 501 ns |
| ETH, 32.8M operations | Reference | 2.99M | 361 / 1,483 ns | 271 / 1,683 ns | 40 / 3,146 ns |
| | Optimised | **21.88M** | 40 / 260 ns | 60 / 431 ns | 30 / 591 ns |

The reference is a plain `std::map` and `std::list` engine. Both gave identical results on every operation.

**Full backtest** (`mmsim configs/as_default.json`; median wall time of 6 runs, 4 for the earlier version at commit `704e070`)

| Day | Events | Earlier | Final | Peak memory |
|---|---:|---:|---:|---:|
| BTC 2024-12-01 | 83,432,860 | 49.3 s, 1.69M events/s | 12.2 s, 6.84M events/s | 2,715 to 141 MiB |
| ETH 2025-03-01 | 134,783,300 | 70.2 s, 1.92M events/s | 22.5 s, 5.98M events/s | 4,283 to 144 MiB |

The fills of both versions are byte-identical. These figures replace the preliminary ones measured on a busy machine.
