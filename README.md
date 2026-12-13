<h1 align="center">
  <a href="https://quanux.org/HiveDB">
    <picture>
      <source media="(prefers-reduced-motion: reduce)" srcset=".github/assets/hivedb.webp">
      <img src=".github/assets/hivedb.svg" width="100%" alt="HiveDB by QuanuX — Capture every tick. Reconstruct every trade.">
    </picture>
  </a>
</h1>

<p align="center"><strong>Embedded C++26 storage for trading systems · <a href="https://github.com/QuanuX/HiveDB/releases/tag/v0.1.0-beta.1">Public beta 0.1.0</a></strong></p>

<p align="center">
  <a href="#install-with-conda">Install HiveDB</a> &nbsp; · &nbsp;
  <a href="https://quanux.org/HiveDB#replay">Trace a trade</a> &nbsp; · &nbsp;
  <a href="#engine-performance">Benchmarks</a> &nbsp; · &nbsp;
  <a href="#mcp-server">MCP Server</a> &nbsp; · &nbsp;
  <a href="#build-and-run-from-source">Build from source</a>
</p>

HiveDB records the path from a market update to a trading decision, an order and its execution. Embed the library in your application to capture events as they happen. Use the same files for research, replay, execution analysis and compliance review.

A quote can arrive after an order even though the exchange timestamp puts it first. HiveDB preserves **both exchange time and arrival order**. Record which inputs the strategy processed before each decision. You can then replay those inputs and compare them with the complete session to see what arrived later.

## Install with Conda

In a terminal with Conda initialized, choose one of the two [HiveDB channels on Anaconda](https://anaconda.org/QuanuX/hivedb).

- **Linux** (x86-64 or ARM64, glibc 2.38+) and **macOS** (Intel or Apple silicon, macOS 13+) include the writer, reader and C++ library.
- **Windows x64** includes the read-only viewer.

### Rolling release

Install the latest build in a new environment.

```sh
conda create -n hivedb --override-channels -c QuanuX/label/rolling hivedb
conda activate hivedb
hive --help
```

Update the rolling environment when you want a newer build.

```sh
conda update -n hivedb --override-channels -c QuanuX/label/rolling hivedb
```

### Beta launch

To reproduce the original beta, select version `0.1.0b1` in a separate environment.

```sh
conda create -n hivedb-beta --override-channels -c QuanuX/label/beta hivedb=0.1.0b1
conda activate hivedb-beta
hive --help
```

### Verify a trading session

On Linux or macOS, run the packaged example in either activated environment. It records a synthetic quote, decision, order and fill, then checks the replay.

```sh
session="$(mktemp -d)/session"
hivedb-trading-session "$session"
hive record-verify "$session"
```

The example prints four events. The verification command should report `records=4 generation=4` and the same root digest.

## Where HiveDB fits

| In your trading system | What to record | What you can reconstruct |
|---|---|---|
| Market data handler | Ticks, ingress and exchange timestamps, arrival sequence | The observed market at any recorded decision point |
| Strategy and risk engine | Input references, model version, signal, limits, decision and reason | Which inputs led to an order, a rejection or a decision to wait |
| Order and execution gateway | Order IDs, submissions, amendments, acknowledgements, fills and original FIX messages | The order lifecycle, execution price and timing |
| Research and replay | Verified snapshots, exchange-time ranges and arrival cutoffs | Repeatable inputs for a backtest or an incident review |
| Compliance and operations | Linked events, commit receipts and independently retained file identities and digests | A verifiable record of what the system observed, decided and sent |

### Sparse vectors and event graphs

Give each feature a stable position in a [wide record](include/hivedb/records.hpp). A row can hold up to 1,048,576 populated fields within the 320 MiB encoded batch limit. HiveDB preserves the difference between a missing value and an empty one.

Your application supplies the events and their relationships. For each decision, save the last arrival the strategy processed in each input stream along with its file ID. Use the decision ID on the order and the order ID on each execution. [Follow the links from a fill to its quote](https://quanux.org/HiveDB#replay) and inspect the sparse fields for each event.

## MCP server

The [HiveDB Model Context Protocol (MCP) server](https://github.com/QuanuX/hivedb-mcp) runs locally against one closed capture. Six read-only tools and three skills let an agent replay ticks at an arrival cutoff, inspect linked records and receipts, or [find timestamped points inside a geographic area](https://github.com/QuanuX/hivedb-mcp/blob/v0.1.0/docs/geospatial.md) that crosses the international date line.

[Download the server and skills](https://github.com/QuanuX/hivedb-mcp/releases/tag/v0.1.0) · [Set up Codex, Antigravity, Cursor or Claude](https://github.com/QuanuX/hivedb-mcp/blob/v0.1.0/docs/clients.md)

For a first investigation, run the [trading session example](#verify-a-trading-session). Use the absolute path printed by `echo "$session"` as the server’s `--capture` argument. Ask your agent to use the HiveDB Records skill.

> Trace fill F1 back to its quote. For each of the four records, read field 2 for the ID and field 3 for the source. Report the decision reason from field 7 and check the receipt for request 4 against the snapshot root.

The trace should read **F1 → O1 → D1 → Q1**. The recorded reason is `ask at or below 20.05`. The server cannot submit orders or change the capture. Use a dataset you can share with your agent’s model provider.

## Build and run from source

Build on Linux or macOS with CMake 3.31+, Ninja, a C++26 compiler and a C11 compiler for the digest library.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --no-tests=error --output-on-failure
session="$(mktemp -d)/session"
./build/trading_session "$session"
./build/hive record-verify "$session"
```

The [C++ example](examples/trading_session.cpp) commits four synthetic events as they occur, reopens the capture against its final receipt and verifies every timestamp and payload during replay. It runs locally without a broker connection.

| Arrival | Event | Link | Recorded detail |
|---:|---|---|---|
| 1 | Quote `Q1` | — | 100 shares offered at 20.05 |
| 2 | Decision `D1` | Quote `Q1` | Buy 10 when the ask is at or below 20.05 |
| 3 | Order `O1` | Decision `D1` | Limit buy for 10 at 20.05 |
| 4 | Fill `F1` | Order `O1` | 10 filled at 20.04 |

Read the decision reason directly from field 7 of event 2 and inspect the receipt for the fill.

```sh
./build/hive record-read "$session" 2 7
printf '\n'
./build/hive receipt "$session" 42 4
```

### Replay a late tick

```sh
sh examples/replay.sh ./build/hive
```

The [tick example](examples/replay.sh) writes five ticks, retries a batch and checks that its receipt stays the same. At exchange time 85, the strategy had seen no eligible tick through arrival 3. Through arrival 4 it could see a tick stamped 80. For repeated lookups, open one [snapshot](include/hivedb/reader.hpp) and call `as_of(exchange_ns, known_through)` with each decision's arrival cutoff.

## Storage and recovery

- **Tick streams.** Each file holds one ordered stream for one capture epoch. An [append session](include/hivedb/writer.hpp) holds the writer lock across batches and reuses verified history. A [buffered writer](include/hivedb/buffered_writer.hpp) supports group commit, backpressure, advance preparation of the next file and a default ceiling of 500 MB of queued and in-flight row data. Track file changes across rotations because arrival numbers restart at one.
- **Trading records.** The [record API](include/hivedb/records.hpp) stores sparse fields for application events and preserves [FIX](include/hivedb/fix.hpp) message bytes, including repeated tags. It checks FIX framing, lengths and checksums. Your gateway handles session state and business rules. Archive the complete record directory, including its manifest and data objects.
- **Durable receipts.** Wait for successful publication before counting a queued batch as durable. Keep the original request ID, parent root and input until confirmed. An exact retry recovers the original receipt. Reusing the ID with different data fails. Use `hive status FILE_OR_DIR FILE_ID REQUEST_ID` to reconcile an uncertain write.
- **Mirrored writes.** The [mirrored writer](include/hivedb/mirrored_writer.hpp) checks matching receipts from two stores. The [POSIX recovery API](include/hivedb/mirror_recovery.hpp) can rebuild a replacement and reconcile a pending request. Your coordinator must exclude the old writer and independently preserve the last acknowledged state and pending input.
- **Compliance review.** Keep a trusted copy of the expected file ID, generation and root outside the capture. Verify those values before review and check for a degraded snapshot. For closed tick files, use `decode_exact` and an independently retained whole-file digest. Pair the evidence with your organization's access, retention and archival controls.

## Engine performance

QuanuX tested the native engine on Linux with fixed-width synthetic ticks and local NVMe. These results from the [storage placement study](docs/qualification/storage.md) use four cores and two separate drives. Each figure is the median of four runs.

| Host | Eight streams, full backlog | Four streams, 40M ticks/s offered | Paced p99 |
|---|---:|---:|---:|
| Graviton `i9g.4xlarge` · ARM64 | **70.16M ticks/s** | **39.912M ticks/s** | **0.789 ms** |
| Intel `i7ie.2xlarge` · x86-64 | **44.82M ticks/s** | **39.020M ticks/s** | **3.454 ms** |

The backlog test kept all eight writers busy. The paced test offered 10 million ticks/s per stream for 157 ms. Rates include time through the last durable write. Paced p99 measures the time from a batch’s scheduled arrival to durable completion.

- **Core scaling.** With the same eight streams and two drives, moving from two to four Intel cores raised throughput from 22.85M to 44.82M ticks/s, a **1.96×** gain.
- **Single-core bursts.** One Intel I4i core delivered a median of **9.979M durable ticks/s** across 12 peak windows of 287–428 ms at 10M offered, with **1.625 ms** burst p99. The [burst study](docs/qualification/durable-bursts.md) compares one core, two cores and adaptive placement.
- **Replay verification.** Across 280 storage trials, the writers accepted every submission. QuanuX replayed **1,547,698,176 ticks** in order and verified **755,712 batch receipts**. Segment digests matched across runs for all 256 combinations of input seed, stream and segment number.

These short, single-copy trials used benchmark builds. For deployment sizing, measure sustained intake with your own record widths, batch policy, hardware and replication settings.

### Recovery after primary host loss

**All 2,048 acknowledged ticks survived each of three live EC2 primary terminations.** QuanuX terminated the primary without OS shutdown, losing its local NVMe storage. An external controller promoted the surviving replica, copied it to a warm replacement and retried the pending 256-tick batch with the original input. The final files matched byte for byte and contained that batch exactly once.

In the December 12 trial, mirrored writes resumed **2.072 seconds after EC2 confirmed termination**, or **19.113 seconds from the termination request**. The [host-loss report](docs/qualification/host-loss.md) covers all three trials, the independent receipt checks and the role of the external controller.

## Integrate the library

Install with `cmake --install build --prefix /absolute/path/to/prefix`. Set `CMAKE_PREFIX_PATH` to that prefix in the consuming project.

```cmake
find_package(HiveDB 0.1.0 EXACT CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE HiveDB::hivedb)
```

**Linux is the recommended platform for live capture and primary storage.** Use a separate build with `-DHIVEDB_READER_ONLY=ON` for inspection and replay. Windows defaults to this mode for personal analysis of closed copies. Run `hive --help` for the command list.

The first configuration fetches [BLAKE3 1.8.2](https://github.com/BLAKE3-team/BLAKE3/tree/df610ddc3b93841ffc59a87e3da659a15910eb46). [CMake](cmake/Blake3Source.cmake) verifies the archive, selected sources and license texts against pinned SHA-256 values. For an offline build, set `-DHIVEDB_BLAKE3_ARCHIVE=/absolute/path/to/archive.tar.gz` to a local copy of the [pinned archive](https://codeload.github.com/BLAKE3-team/BLAKE3/tar.gz/df610ddc3b93841ffc59a87e3da659a15910eb46).

During beta, keep an independent source recording while validating your integration. The file format and native API may evolve.

## Ownership and license

**Copyright © 2026 QuanuX.** QuanuX develops and maintains HiveDB and [does not accept outside contributions](CONTRIBUTING.md).

HiveDB is licensed under the [GNU Affero General Public License, version 3 only](LICENSE). See [NOTICE](NOTICE) for the external digest library's attribution.
