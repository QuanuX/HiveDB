# HiveDB storage placement and core scaling

QuanuX · 11 December 2026 · Linux x86-64 and ARM64

**For eight backlogged streams on four cores, assigning one NVMe device to each pair of cores gave the highest throughput in every round on both hosts.** With this layout, moving from two cores to four increased throughput by 1.96× on Intel and 1.90× on Graviton. Each stream kept its own ordered writer.

## Eight streams with a full backlog

Each run wrote 12,582,912 synthetic ticks across eight streams as fast as the writers could commit them. The workload stayed fixed when the core count changed. Rates are in millions of durable ticks per second. Latency runs from batch submission to durable completion.

| Host | NVMe layout | 2 cores, M ticks/s | 4 cores, M ticks/s | 4-core p99 |
|---|---|---:|---:|---:|
| Intel | A only | 20.83 | 34.84 | 37.77 ms |
| Intel | B only | 24.98 | 33.90 | 42.32 ms |
| Intel | RAID 0 | 22.47 | 36.72 | 38.01 ms |
| Intel | Separate drives | 22.85 | **44.82** | **27.94 ms** |
| Graviton | A only | 35.88 | 64.76 | 24.29 ms |
| Graviton | B only | 36.06 | 65.47 | 23.74 ms |
| Graviton | RAID 0 | 35.36 | 65.22 | 25.25 ms |
| Graviton | Separate drives | 37.06 | **70.16** | **20.60 ms** |

With separate drives, each core used one device in the two-core runs and each pair shared one device in the four-core runs. At two cores, Intel's B-only layout led the field. The benefit of splitting streams across devices depended on concurrency.

## Four streams at a scheduled 40 million ticks per second

Four cores each handled one stream offering 10 million ticks per second for 157.2864 ms. Each trial offered 6,291,456 ticks. The rate includes the time to finish writing any batches still pending when the offer ended. Here the latency clock starts at the scheduled arrival of each batch, including any delay before submission.

| Host | NVMe layout | M ticks/s through final write | Durable by end of offer | p99 |
|---|---|---:|---:|---:|
| Intel | RAID 0 | 35.921 | 93.10% | 15.638 ms |
| Intel | Separate drives | **39.020** | **99.14%** | **3.454 ms** |
| Graviton | RAID 0 | 39.911 | 99.74% | 1.017 ms |
| Graviton | Separate drives | **39.912** | 99.67% | **0.789 ms** |

On Graviton the two layouts delivered almost identical throughput. Separate drives reduced p99 latency by about 22%. The 0.789 ms result applies to this paced workload. The eight-stream backlog used a different submission schedule and latency clock.

## How QuanuX measured the results

- **Hosts.** Each Linux guest had two local instance-store NVMe devices. The Intel `i7ie.2xlarge` allowed up to four batches per group commit and the Graviton `i9g.4xlarge` allowed 32. Hardware and grouping differed, so the clearest comparisons are between layouts on the same host.
- **Build.** The Clang 18 release builds enabled BLAKE3 1.8.2 acceleration for x86-64 and ARM64. The measurements cover the complete write path, including integrity checks.
- **Placement.** Each device had its own ext4 filesystem. A second partition on each device provided a shared ext4 filesystem over Linux RAID 0 with a 256 KiB stripe chunk. Each trial used one layout. Separate drives also have separate filesystem journals.
- **Writers.** One native process pinned each stream's producer, writer and file preparation helper to the same guest core. Each stream allowed up to 64 outstanding batches of 2,048 fixed-width ticks.
- **Timing.** Throughput divides all verified ticks by the interval from a common start to the last successful durable write across all streams. Timing excludes shutdown, final receipt collection and replay.
- **Statistics.** Each host ran four rounds of 35 cases, including single-core controls and additional paced loads. Each table cell is the median of four runs. For p99, each run combined batch latencies across streams before taking the 99th percentile. Scaling uses the median of the four within-round throughput ratios.

## Replay and integrity

Across **280 trials**, the test harness reopened the captures and compared all **1,547,698,176 ticks** with the expected values and order. It checked **755,712 batch receipts** against the reopened commit histories and matched each segment's final root to its last receipt. Across 7,872 segment observations, logical digests agreed for all **256 distinct combinations** of input seed, stream and segment index. The writers refused **zero** submissions. The limit on outstanding batches could still cause producers to wait.

These results cover short, unreplicated capture workloads. Continuous intake, wide records and mirrored writes require separate measurements. The guests exposed NVMe storage but did not establish the physical PCIe link generation.

[Engine performance](../../README.md#engine-performance) · [Durable bursts](durable-bursts.md) · [Host recovery](host-loss.md)
