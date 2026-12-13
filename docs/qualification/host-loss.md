# Primary host loss and mirrored recovery

**HiveDB preserved all 2,048 acknowledged ticks in each of three live EC2 primary terminations.** Each run also recovered one pending batch of 256 ticks by retrying the original request. The final copies contained that batch exactly once.

QuanuX ran these recovery trials on December 11–12, 2026. Each used one stream of synthetic ticks on three Linux x86-64 EC2 `i4i.xlarge` instances in separate availability zones. The primary, replica and already running replacement each used local NVMe instance storage.

## What happened to the data

1. The primary and replica committed eight batches of 256 ticks. An external controller verified both copies and stored the matching receipts separately.
2. The primary alone committed batch nine. While that request still lacked a two-copy acknowledgement, the controller terminated the running primary through EC2 with OS shutdown disabled. The primary’s local storage was lost.
3. The controller waited for EC2 to confirm termination so the old writer could no longer write. It verified and promoted the survivor, then copied its 565,248-byte snapshot to the empty replacement and checked the copy.
4. The controller retried batch nine with the same request ID, parent root and input. Both peers reproduced the original batch root. Three fresh batches added 768 ticks.

The test could regenerate the exact pending input from its request ID. A live deployment must keep that input or a way to reproduce it outside the failed host until the write is confirmed.

Each copy finished with **3,072 ticks**. The survivor and replacement matched byte for byte, with identical ordered rows, receipts and final root. Independent offline replay reproduced all 36 receipts across the three trials and matched the file hashes before host loss and after recovery.

## Time to resume mirrored writes

Times in seconds start at the termination request, except for the interval from confirmed termination to the retry. Both the retry and the first fresh batch required acknowledgement from two hosts.

| Trial | Termination confirmed | Confirmation to retry | Total to retry | Total to fresh data |
|---|---:|---:|---:|---:|
| Dec 11 · initial | 172.939 | 2.496 | 175.435 | 176.465 |
| Dec 11 · unattended repeat | 25.565 | 2.553 | 28.118 | 29.133 |
| Dec 12 | 17.041 | **2.072** | **19.113** | **20.108** |

In the first trial, the controller paused when EC2 inventory changed during termination. The interval includes an operator intervention. On December 12, the 19.113 seconds from termination request to restored acknowledgement included 17.041 seconds waiting for EC2 and 2.072 seconds to promote the survivor, seed and verify the replacement, and retry the pending write.

These individual timings apply to a small snapshot, external coordination and a warm replacement. The trials did not measure replicated ingestion throughput, autonomous leader election, simultaneous loss of both copies or recovery of the same physical drive after electrical power interruption.

[Engine performance](../../README.md#engine-performance) · [Storage placement](storage.md) · [Durable bursts](durable-bursts.md)
