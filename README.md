<div align="center">
  <a href="https://quanux.org/HiveDB"><img src="assets/hivedb-hero-terminal.svg" width="100%" alt="QuanuX HiveDB · Decision replay · What could the strategy have known at 85 ns?"></a>
  <img src="assets/hivedb-pillars-matrix.svg" width="100%" alt="At the decision · Through arrival 3 · No tick at or before 85 ns → Later evidence · Arrival 4 · A tick stamped 80 ns arrives → Reconstruction · Same exchange time · A different answer at cutoff 4">
  <img src="assets/hivedb-formal-specs.svg" width="100%" alt="Native core   /   C++26 · 22 optional components · D02   /   AGPL-3.0-only">
</div>

<div align="center">

# QuanuX HiveDB

**Replay a decision with the evidence available when it was made.**

[Install](#install-with-conda) · [Downloads](#direct-downloads) · [Choose extensions](#choose-a-capability) · [Trace a trade](#verify-a-trading-session) · [Benchmarks](#engine-performance) · [MCP server](#mcp-server) · [White paper](https://quanux.org/HiveDB#paper) · [Build from source](#build-and-run-from-source)

</div>

A market correction arrives after your order. Its exchange timestamp puts it before the order. Tomorrow’s chart will include that correction. **Should your backtest include it at the moment of decision?**

QuanuX HiveDB is an embedded C++26 time-series and event database. It captures exchange time, ingress time and arrival order. Record the last input the strategy processed, link the decision to its inputs, and follow the order to its fills. You can then reconstruct the market the strategy saw and measure how later evidence changed the picture.

That distinction matters wherever a system makes decisions from incomplete information. A routing model may act on a location fix before a delayed correction arrives. A risk engine may reject an order before a new limit takes effect. An investigator can hold the original inputs fixed while comparing a different rule or a later view of the world.

[Replay a decision](https://quanux.org/HiveDB#decision) where the observed quote was `100.05` and a late update revised it to `100.01`. Compare the [decision record and receipts](https://downloads.quanux.org/hivedb/0.2.0rc4/decision.json) with the [technical white paper](https://github.com/QuanuX/HiveDB/releases/download/v0.2.0-rc.4/QuanuX-HiveDB-0.2.0-White-Paper.pdf) ([text edition](https://github.com/QuanuX/HiveDB/releases/download/v0.2.0-rc.4/QuanuX-HiveDB-0.2.0-White-Paper.md)).

**Active beta · 0.2.0 RC4** · [Release files](https://github.com/QuanuX/HiveDB/releases/tag/v0.2.0-rc.4) · [Inspect the 22 plugins](distribution/README.md) · [Report a security issue](SECURITY.md)


## Rolling source compatibility

These changes apply when building the current source. The published RC4 archives retain their original contents.

* On POSIX, snapshot reads and CSV, FIX and wide-record imports accept regular files under an explicit absolute path or the working directory. Use the direct path without symbolic links or `..` components. The reader checks the file it opened before parsing. A service should select its own files and grant access through the [query manifest](query/PROTOCOL.md).
* The C++ mirror constructor now accepts its initial head by const reference and saves a copy. Recompile native mirror callers with the matching header and static library. Existing linked binaries and D02 stores need no conversion.

## Install with Conda

The [rolling distribution](https://anaconda.org/QuanuX/hivedb) pairs the native [0.1.0 beta core](https://github.com/QuanuX/HiveDB/releases/tag/v0.1.0-beta.1) with optional 0.2.0 extensions. [Download HiveDB and review the prerequisites](https://quanux.org/HiveDB#install).

- **Linux x86-64 and ARM64 (glibc 2.38+), macOS Intel and Apple silicon (13+)** include a prebuilt writer, reader and C++ SDK. Choose Linux for primary capture. The optional installer builds selected extensions locally from the bundled sources using CMake 3.31+, a C++26 toolchain and the required development libraries.
- **Windows x64** includes a read-only viewer for personal analysis of closed copies. Use the two Conda commands below and `hive --help` to inspect the installed reader.

### Rolling release

```sh
conda create -n hivedb --override-channels -c QuanuX/label/rolling hivedb
conda activate hivedb
hive --help
```

Update with `conda update -n hivedb --override-channels -c QuanuX/label/rolling hivedb`. Record the installed versions and preserve the original pins for reproducible studies.

### Read records and import exact decimal prices

The separate [rolling query tools](query/) for Linux x86-64 and ARM64 preserve source digits, expose receipt-backed record reads, and support vector and lake queries. This package leaves the frozen RC4 executable in place.

    conda create -n hivedb-tools --override-channels -c QuanuX/label/latest -c conda-forge hivedb-query=0.2.0rc4

### Freeze the RC4 beta

To use the same beta selection in a new environment, run the following commands.

```sh
conda create -n hivedb-beta --override-channels -c QuanuX/label/beta hivedb=0.2.0rc4
conda activate hivedb-beta
hive --help
```

For the original core-only launch, use `hivedb=0.1.0b1` on the beta channel instead.

### Verify a trading session

On Linux or macOS, run the packaged example in an activated environment. It records a synthetic quote, decision, order and fill, then checks the replay.

```sh
session="$(mktemp -d)/session"
hivedb-trading-session "$session"
hive record-verify "$session"
```

The example prints four events. The verification command should report `records=4 generation=4` and the same root digest.

## Direct downloads

Choose a **0.2.0rc4** archive, check it against [SHA256SUMS](https://downloads.quanux.org/hivedb/0.2.0rc4/SHA256SUMS) and extract it into a fresh directory. The Linux and macOS tools are under `bin/`. Windows ships the reader in `Library/bin/`. For a custom installation, use the [command builder](https://quanux.org/HiveDB#install).

| Platform | x86-64 | ARM64 |
|---|---|---|
| Linux | [Intel or AMD](https://downloads.quanux.org/hivedb/0.2.0rc4/HiveDB-0.2.0rc4-linux-64.tar.gz) | [ARM64](https://downloads.quanux.org/hivedb/0.2.0rc4/HiveDB-0.2.0rc4-linux-aarch64.tar.gz) |
| macOS | [Intel](https://downloads.quanux.org/hivedb/0.2.0rc4/HiveDB-0.2.0rc4-osx-64.tar.gz) | [Apple silicon](https://downloads.quanux.org/hivedb/0.2.0rc4/HiveDB-0.2.0rc4-osx-arm64.tar.gz) |
| Windows | [Read-only viewer](https://downloads.quanux.org/hivedb/0.2.0rc4/HiveDB-0.2.0rc4-win-64.zip) | — |

[Download the corresponding sources](https://downloads.quanux.org/hivedb/0.2.0rc4/HiveDB-0.2.0rc4-source.tar.gz) · [Read the package guide](https://downloads.quanux.org/hivedb/0.2.0rc4/README.md)

## Choose a capability

HiveDB is a rolling release. Each extension has its own build and can evolve independently. **RC4 freezes a tested set of 22 components against the 0.1.0 SDK.** The core stores D02 files and receipts. Installing extensions leaves the native writer and format in place.

List the components, preview a selection and verify its sources before building. These commands run in the activated Linux or macOS environment.

```sh
hive-plugins list
hive-plugins plan --suite research
hive-plugins verify --suite research
```

Install one component by ID or a suite by name. Both forms include the required HiveDB dependencies. For vector search alone, use the first example. For the full research suite, use the second.

```sh
hive-plugins install --plugin vectors
export PATH="$CONDA_PREFIX/opt/hivedb/0.2.0rc4/bin:$PATH"
```

```sh
hive-plugins install --suite research
export PATH="$CONDA_PREFIX/opt/hivedb/0.2.0rc4/bin:$PATH"
```

The path above is the RC4 default. For another version or a custom `--prefix`, use the `bin` path printed by the installer. Repeat `--plugin` and `--suite` flags to combine selections. Pass external CMake prefixes as a semicolon-separated list with `--deps`. Use a trusted installation directory and a fresh prefix for a different toolchain. Each installation prints the corresponding `CMAKE_PREFIX_PATH` for consumers.

| Suite | Explicit selections | Where it fits |
|---|---|---|
| `research` | `runtime`, `indexed`, `geometry`, `ohlc`, `vectors` | Rebuild a candle at a decision boundary. Search one snapshot or index windows across file rotations. |
| `lake` | `lake`, `lake_s3` | Pin a dataset version, verify incremental additions and retrieve selected Parquet partitions from object storage. |
| `sql` | `flatfile`, `duckdb`, `postgres` | Map a feed into typed ticks or a SQL script. Project a verified history into local or shared databases with a transactional checkpoint. |
| `resilience` | `fence`, `writer_control`, `recovery`, `quorum` | Fence a previous owner, transfer a writer to a standby or elect a successor across three storage nodes. |
| `all` | All 22 components | Build a complete integration environment. Each host still chooses what to run. |

For a smaller deployment, select any component above or one of these building blocks with `--plugin`.

| Component IDs | Purpose |
|---|---|
| `c`, `plugin_api` | Use the versioned C interface from a C11 or C++17 application, or implement a provider with the C plugin SDK. |
| `arrow`, `parquet`, `pipeline` | Stream bounded Arrow batches, exchange closed captures with Parquet files and coordinate verified SQL transfers. |
| `writer_runtime`, `ordered_ingress`, `parallel` | Change a writer policy between batches, check ingress ordering within a batch or dispatch two mirror copies concurrently. |

For SQL integrations provide Apache Arrow C++, libpq and DuckDB development files. The lake suite uses Arrow, Parquet, libcurl 8.5+, OpenSSL 3 and libxml2. Quorum requires libcurl 7.88+, json-c 0.15+ and OpenSSL 3, plus etcd for deployment.

Five providers load at runtime. A read host can select `indexed`, `ohlc` or `geometry`. Existing leases keep their original provider across a switch. A writer host can select `ordered_ingress` or `parallel`. The rest expose libraries, headers or commands. The application controls activation and any network services.

### Try the late quote with vector search

A strategy looks for an earlier pair of bids at 102 and 103 cents. The exchange cutoff is 120 ns. The fourth bid was stamped 105 ns, yet the strategy had processed only three arrivals.

| Arrival | Received at | Exchange time | Bid |
|---:|---:|---:|---:|
| 1 | 130 ns | 100 ns | 100¢ |
| 2 | 140 ns | 110 ns | 101¢ |
| 3 | 150 ns | 120 ns | 102¢ |
| 4 | 160 ns | 105 ns | 103¢ |

With `vectors` installed, build one index and ask the same question twice. Only the arrival cutoff changes.

```sh
set -eu
work=$(mktemp -d)
mkdir "$work/index"
db="$work/quotes.hive"
printf '1,130,100,100\n2,140,110,101\n3,150,120,102\n4,160,105,103\n' > "$work/rows"
hive create "$db" 1 1 71
ack=$(hive append "$db" 71 empty 1 "$work/rows")
pin=$(hive-vectors extend "$work/index" empty ticks 2 2 "$db" 71 "${ack##*root=}")
hive-vectors verify "$work/index" "$pin"
for cutoff in 3 4
do
  hive-vectors nearest "$work/index" "$pin" euclidean 120 "$cutoff" 1 1=102 2=103
done
```

**Through arrival 3**, the closest pair is 101 and 102 cents, at arrivals 2–3. **Through arrival 4**, arrivals 3–4 match exactly. A study using the complete file without the original cutoff would award the strategy a match it could never have seen. Retain the source identity, index pin, query and both cutoffs to reproduce the distinction.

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

The published **0.1.0** [HiveDB Model Context Protocol (MCP) server](https://github.com/QuanuX/hivedb-mcp) runs locally against one closed capture. Six read-only tools and three skills let an agent replay ticks at an arrival cutoff, inspect linked records and receipts, or [find timestamped points inside a geographic area](https://github.com/QuanuX/hivedb-mcp/blob/v0.1.0/docs/geospatial.md) that crosses the international date line.

[Download the server and skills](https://github.com/QuanuX/hivedb-mcp/releases/tag/v0.1.0) · [Set up Codex, Antigravity, Cursor or Claude](https://github.com/QuanuX/hivedb-mcp/blob/v0.1.0/docs/clients.md)

For a first investigation, run the [trading session example](#verify-a-trading-session). Use the absolute path printed by `echo "$session"` as the server’s `--capture` argument. Ask your agent to use the HiveDB Records skill.

> Trace fill F1 back to its quote. For each of the four records, read field 2 for the ID and field 3 for the source. Report the decision reason from field 7 and check the receipt for request 4 against the snapshot root.

The trace should read **F1 → O1 → D1 → Q1**. The recorded reason is `ask at or below 20.05`. The server cannot submit orders or change the capture. Use a dataset you can share with your agent’s model provider.

## Build and run from source

This repository builds the native engine and its trading example. Install the optional components from the [rolling distribution](#choose-a-capability). Build the core on Linux or macOS with CMake 3.31+, Ninja, a C++26 compiler and a C11 compiler for the digest library.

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

The command prints the path of the synthetic capture. Set `db` to that path and use `./build/hive as-of "$db" 85 4` to reproduce the header lookup. The expected row is `4,1005,80,-5`.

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

### Measurements for selected extensions

Each test below measures a separate workflow. The capture rates above apply to the native writer.

| Workload | Linux x86-64 | Linux ARM64 |
|---|---:|---:|
| Five Euclidean neighbors on a random walk, indexed p50 / p99 | 123.40 / 188.28 µs | 137.41 / 193.12 µs |
| Same nearest-neighbor query by exhaustive search, p50 | 2,422.96 µs | 2,489.20 µs |
| DuckDB projection of 32,768 new ticks, median | 72.880 ms | 66.590 ms |
| PostgreSQL projection of 32,768 new ticks, median | 152.766 ms | 143.056 ms |

The [vector study](https://downloads.quanux.org/hivedb/0.2.0rc4/temporal.csv) reused a verified index over 65,529 eight-tick windows. Across four input cases, **all 448 query pairs per architecture** matched exhaustive search in location, ranking and integer score. The measured speedup depends on the data. An index can still require a full scan.

Each [SQL result](https://downloads.quanux.org/hivedb/0.2.0rc4/sql.csv) spans five local transfers using an open connection, from source verification through commit. Repeating the same source pins inserted zero additional rows. Connection setup, shutdown and remote network costs are outside those timings.

### Automatic promotion with Quorum

The optional `quorum` library serves bounded D02 tick histories. Three nodes each keep a native copy. A dedicated three-voter etcd cluster retains the ordered input and grants the writer lease. Confirmation requires two matching durable votes in the same term. A local file can contain a pending batch, so read through the confirmed head.

In [three x86-64 Linux trials](https://downloads.quanux.org/hivedb/0.2.0rc4/vm-loss.csv), QuanuX killed the primary virtual machine without guest shutdown and deleted its disk. The two survivors elected a writer, preserved all **8,448 confirmed ticks**, recovered **256 pending ticks exactly once** and committed **256 fresh ticks** per trial. Both replayed the same 8,960 ticks and 35 receipts. Disk removal through both verified replays took 3.703–7.653 seconds. These trials used virtual disks. Physical power interruption remains unqualified.

Use a fresh group before reaching 900 commands or one million ticks, with at most 2,048 ticks per proposal. The group requires a surviving voting majority. Use `recovery` when a warm standby can reuse the same surviving storage authority and independent witness.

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
