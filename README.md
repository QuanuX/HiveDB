<h1 align="center">
  <a href="https://quanux.org/HiveDB">
    <picture>
      <source media="(prefers-reduced-motion: reduce)" srcset=".github/assets/hivedb.webp">
      <img src=".github/assets/hivedb.svg" width="100%" alt="HiveDB by QuanuX — Capture every tick. Reconstruct every trade.">
    </picture>
  </a>
</h1>

<p align="center"><strong>Embedded C++26 storage for trading systems · Public beta 0.1.0</strong></p>

<p align="center">
  <a href="#install-with-conda">Install HiveDB</a> &nbsp; · &nbsp;
  <a href="https://quanux.org/HiveDB#replay">Trace a trade</a> &nbsp; · &nbsp;
  <a href="#engine-performance">Benchmarks</a> &nbsp; · &nbsp;
  <a href="#build-and-run-from-source">Build from source</a>
</p>

HiveDB records the path from a market update to a trading decision, an order and its execution. Embed the library in your application to capture events as they happen. Use the same files for research, replay, execution analysis and compliance review.

A quote can arrive after an order even though the exchange timestamp puts it first. HiveDB preserves **both exchange time and arrival order**. You can reconstruct the market as the strategy saw it at the moment of decision, then replay the complete session to see what arrived later.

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

Look for `records=4 generation=4` and the same root digest in both outputs.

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

Your application supplies the events and their relationships. For each decision, save the last visible arrival in each input stream along with its file ID. Use the decision ID on the order and the order ID on each execution. [Follow the links from a fill to its quote](https://quanux.org/HiveDB#replay) and inspect the sparse fields for each event.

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

QuanuX measured the following results in separate Linux x86-64 engine trials using synthetic ticks and local NVMe. Ingestion counts durable writes through the last completed write.

| Workload | Result | Configuration |
|---|---:|---|
| Single-core bursts | **9.979 million ticks/s** | Median across 12 burst windows of 287–428 ms at 10 million offered ticks/s on Intel I4i |
| Parallel capture | **44.82 million ticks/s** | Median over four rounds with eight ordered streams, four cores, two NVMe devices and a full backlog on Intel I7ie |
| Primary host loss | **Zero acknowledged ticks lost** | Three externally coordinated EC2 trials with a batch in flight and independent receipt verification |

The throughput figures describe the fixed-width tick path. Measure your own event sizes, batch policy, storage and replication configuration before sizing a deployment.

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
