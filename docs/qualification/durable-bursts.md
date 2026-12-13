# Durable writes during short market data bursts

QuanuX · 11 December 2026 · Linux · Synthetic fixed-width ticks

**One Intel I4i core handled 9.979 million durable ticks/s during bursts offered at 10 million ticks/s.** The burst p99 was 1.625 ms. On Graviton2 I4g, moving the producer to its own core raised the rate from 7.919 to 9.452 million ticks/s and reduced burst p99 from 92.91 to 24.77 ms.

## Results by thread placement

Each row summarizes six schedules with two peaks apiece. Pending payload measures the largest amount of tick data waiting for or undergoing publication in any of the six runs. It excludes other process memory.

| Host | Placement | Peak service (million ticks/s) | Burst p99 (ms) | Peak pending payload (MB) |
|---|---|---:|---:|---:|
| Intel I4i | One core | 9.979 | 1.625 | 0.66 |
| Intel I4i | Two cores | 9.979 | 1.566 | 0.59 |
| Intel I4i | Adaptive | 9.979 | 1.660 | 0.66 |
| Graviton2 I4g | One core | 7.919 | 92.91 | 31.98 |
| Graviton2 I4g | Two cores | 9.452 | 24.77 | 9.24 |
| Graviton2 I4g | Adaptive | 7.856 | 94.84 | 31.92 |

Intel delivered nearly the same throughput in all three placements. Graviton2 accumulated a larger backlog while the producer shared a core with the writer. The split placement gave Graviton2 the shortest tail latency and smallest backlog. Both hosts had ample room under the 500 MB payload limit.

## Reading the measurements

Each schedule offered ticks at 0.25, 10, 1, 4, 0.25, 10, 4 and 0.25 million ticks/s in sequence. The two peak phases used packets of 4,096 ticks and lasted 287–428 ms each. Quieter intervals allowed the queue to drain.

- **Peak service** counts ticks whose durable writes completed inside each peak window, divided by that window’s duration. The table shows the median of 12 rates per placement.
- **Burst p99** measures each 256-tick group from its packet’s scheduled arrival to durable publication, including scheduling and queue delays. For each schedule, the study took the higher of the two peak p99 values, then the median of those six results. Groups that finished after their peak window still count toward its latency.
- **Full-run timing** starts when the feed begins and stops when the writer completes its final durable append. Final receipt collection, shutdown and replay fall outside that interval.

## Test conditions and verification

One Intel x86-64 `i4i.xlarge` and one ARM64 Graviton2 `i4g.xlarge` ran Ubuntu 24.04 on local EC2 instance-store NVMe with ext4. The Clang 18 benchmark builds enabled BLAKE3 acceleration through x86 SIMD on Intel and NEON on Graviton2.

The benchmark used one ordered C++ writer per active file. In the one-core case, the producer, writer and file preparation helper shared a core. The two-core case moved only the producer. Adaptive placement moved the producer according to observed intake and backlog.

The runs reported above allowed up to four ready requests per publication on Intel and 32 on Graviton2. Eight separate calibration runs on Graviton2 tested caps of 4, 8, 16 and 32 before the six evaluation schedules were scored.

Each host ran the same six schedules under three placements for both the baseline and the tuned build. All 72 comparison runs replayed their stored segments in order, covering **764,092,416 ticks**. Logical digests matched for identical inputs. No run needed an enqueue retry or waited for a prepared successor file.

These results describe short bursts on a single local device per host. Continuous intake, replicated writes and other processor generations require separate measurements.

[Engine performance](../../README.md#engine-performance) · [Storage placement](storage.md) · [Host recovery](host-loss.md)
