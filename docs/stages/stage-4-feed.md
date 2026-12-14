# Stage 4: the feed on the network

Tagged `v1.0`. Until v1.1 this was the Stage 4 section of the [README](../../README.md); it was moved here unchanged apart from link paths.

The engine's run on the sample is published the way NSE publishes its market: as an MTBT
feed (NSE's multicast tick-by-tick format, from its published spec), carried over UDP
multicast on two lines. A feed handler rebuilds the book from it. Everything runs on one
machine over the loopback interface.

```
engine (Mode M) ──> mtbt_encode ──> feed.mtbt ──> mtbt_sender ══ line A ══╗
                                                  │           ══ line B ══╬══> mtbt_receiver ──> book
                                                  └─ recovery server (TCP) <──── gaps, snapshots
```

| Part | What it does | Where |
| --- | --- | --- |
| Encoder | Turns every order the engine accepted and every trade it made into MTBT messages, on 4 streams | [docs/nse-format.md](../nse-format.md) |
| Sender | Pacing (full speed, fixed rate, or the exchange's own timing); line B 200 µs behind A; heartbeats; seeded fault injection (drops, bursts, duplicates, reordering) | [docs/network.md](../network.md) |
| Receiver | Takes the first copy from either line, puts packets back in order in a fixed ring, applies them to its book. Version A: one thread. Version B: a receiving thread and an applying thread joined by a lock-free SPSC ring | [docs/network.md](../network.md) |
| Recovery | A message lost on both lines is asked for again over TCP, within the spec's limits (300,000 messages per request, 10 ms between requests). A stream too far behind loads a snapshot instead | [docs/recovery.md](../recovery.md) |

The spec leaves some cases open: icebergs, market-order remainders, and a timestamp field
listed as 4 bytes that must be 8. Each one is a written assumption in
[docs/nse-format.md](../nse-format.md), not presented as NSE's behaviour.

**The feed is right** ([results/stage4-encoder-check.txt](../../results/stage4-encoder-check.txt)).
The feed has 281,825 messages: 189,471 new orders, 61,634 modifies, 15,390 cancels and
15,330 trades. Decoded from disk alone:

- the receiver's book equals the engine's after every one of the 139,797 events;
- the 09:15 opening books of all 607 instruments equal the engine's, and their order counts equal the golden file from Stage 2;
- the books at the end of the sample are all equal too.

**It survives the network.** In every run below, the receiver's book is checked against the
feed file after **every message** (all 281,825 states), and then instrument by instrument.

- [results/stage4-udp-run.txt](../../results/stage4-udp-run.txt): 11 scenarios, all pass. They include:
  - line A silent (B carries everything);
  - 5% drops, bursts of 16, duplicates and reordering on *both* lines;
  - a receiver that joins 2 s late and starts from snapshots;
  - both lines losing 1% with recovery switched off: it stops at the first gap it cannot fill, with nothing applied wrongly.
- [results/stage4-loss-sweep.txt](../../results/stage4-loss-sweep.txt): **54 of 54 runs** complete and verified, from 0 to 50% loss per line (independently on each line, plus duplicates and reordering), at 100K messages a second with the sender on schedule in every run, 3 seeds each.

**Where it breaks.** On this sample, completion never fails: the whole feed fits in one
recovery request. Latency breaks, between 1% and 5% loss per line
([docs/recovery.md](../recovery.md)):

| loss per line | recovery | median send → applied | p99 | resent |
| --- | --- | --- | --- | --- |
| 1% | ticks | 4.4 µs | 3.8 ms | 0.1% of the feed |
| 5% | ticks | 8.5 ms | 671 ms | 54.7% |
| 5% | ticks + snapshots | 6.4 ms | 176 ms | 39.3% |
| 50% | ticks | 314.6 ms | 2.08 s | 99.5% |
| 50% | ticks + snapshots | 14.4 ms | 696 ms | 40.4% |

The arithmetic explains it. Messages lost on both lines open holes at p² × 100,000 a
second, and the 10 ms rule allows about 100 requests a second. The two meet near 3.2%:
above it, the receiver must ask for wide spans and gets most of them back as duplicates.
Medians of 3 seeds, with heavy apps closed.

**Latency, and what each way of reading the sockets costs**
([docs/network.md](../network.md#results-quiet-machine),
[results/stage4-latency-2026-12-13-1bdedf416359.txt](../../results/stage4-latency-2026-12-13-1bdedf416359.txt)).
One-way, from the moment a packet left the sender to the moment its message was applied to the
book, over loopback on this laptop. The real feed at a steady 25K messages a second, medians of
3 repetitions in rotated order, all 84 runs verified message by message:

| receiver | median | p99 | CPU used |
| --- | --- | --- | --- |
| Version A (one thread), busy-polling | **4.0 µs** | 70.7 µs | 1.06 cores |
| Version A, blocking in `epoll_wait` | 33.3 µs | 92.2 µs | 0.29 cores |
| Version B (two threads + SPSC ring), busy-polling | 5.8 µs | 64.5 µs | 2.18 cores |
| Version B, blocking | 30.0 µs | 124.9 µs | 1.30 cores |

- **The noise floor:** the same configuration measured twice per repetition differed by 0.4 µs (9%) at the median and 17% at p99.
- **Busy-polling buys about 29 µs** of median for three quarters of a core: with a packet every 40 µs, a blocking receiver wakes up for nearly every message.
- **`recvmmsg`** (up to 32 datagrams per system call) did not lower the median at these rates; packets rarely queue. It halves the system calls of a blocking receiver (0.91 per datagram against 1.91).
- **Version B** costs 1.8 µs at the median when nothing is lost, and its value is under loss: in the heavy-loss scenario it dropped nothing in the kernel where Version A dropped 435.
- **At full speed, the sender is the limit** (106–127K packets per line per second over loopback). The only kernel drops in 18 full-speed runs were 88 packets in one run with the default 212,992-byte buffer cap; with a 32 MB cap, none.

**Tested like the engine.** Every part has unit tests, and the feed runs end to end over
loopback multicast in CI. The SPSC ring and Version B also run under ThreadSanitizer.
`scripts/mutation_check_stage4.sh` plants 107 bugs in the encoder, the book builder and
the network code, one at a time, and every one must make a test fail. Five are threading
bugs that x86 hides from ordinary tests: four weakened memory orderings, and a ring slot
freed before it is read. Those five are built under ThreadSanitizer.

```bash
scripts/encoder_check.sh    # build the feed, check it from its bytes alone
scripts/feed_run.sh         # the 11 network scenarios
scripts/loss_sweep.sh       # 0-50% loss per line
scripts/latency_run.sh      # the latency harness (quiet machine)
```
