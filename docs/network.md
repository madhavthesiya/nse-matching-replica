# The feed on the network (Stage 4)

`mtbt_sender` puts the feed file from `mtbt_encode` on UDP multicast in NSE's MTBT format.
`mtbt_receiver` rebuilds the book from it. Both run on one machine and talk over the
loopback interface. This page describes how they work and how they are checked. The wire
format itself is in [nse-format.md](nse-format.md).

## Addresses

Every stream goes out on two lines, A and B, each its own multicast group (spec section 8).

| | group | port |
|---|---|---|
| line A, stream *s* | 239.10.1.*s* | 31000 + *s* |
| line B, stream *s* | 239.10.2.*s* | 32000 + *s* |

The interface is 127.0.0.1, with `IP_MULTICAST_LOOP` on and TTL 0, so nothing leaves the
machine. Each receiving socket binds to its group's address, not to `INADDR_ANY`. That way
a socket gets only its own group, even when two feeds share a port (spec 11.6).

On WSL2 this works without root. Only raising `net.core.rmem_max` (see below) needs `sudo`.

## Sender (`src/net/sender.hpp`)

- **Pacing** (`src/net/pacer.hpp`):
  - `max`: as fast as the socket takes packets.
  - `rate:N`: N messages a second.
  - `realtime:SPEED`: follows the exchange timestamps. Quiet gaps longer than `--max-gap-ms` are cut, so a run does not sit through the sample's idle minutes.
- **Line B trails line A.** Each packet goes out on B a fixed delay (200 µs by default) after A *actually* sent it, not after it was due.
  - The first version used "due time + delay". At full speed every packet is due at once, so B only started once A had sent the whole feed: a 0.6 s lag, not 200 µs. The full-speed scenario caught this.
- **Faults** (`src/net/faults.hpp`), per line, on data packets only:
  - kinds: single drops, bursts of N, duplicates, and reordering (a packet held back until N later packets have passed it);
  - decisions come from a seeded generator, so a run can be repeated exactly;
  - `--fault-log` writes every fault, one line per packet.
- **Heartbeats.** A stream that has been quiet for 100 ms gets a heartbeat on both lines, carrying its last sequence number.
  - After the last packet, every stream gets a few more ("linger" heartbeats). Without them, a receiver could not tell that the tail of a stream was lost.
- **Send times.** Just before sending a packet on line A, the sender writes the `CLOCK_MONOTONIC` time into a shared table (`src/net/send_times.hpp`, in `/dev/shm`).
  - The receiver reads it back to measure one-way latency. Both processes use the same clock, so no clock sync is needed.
  - The table is built under a temporary name and renamed into place, so a receiver still holding last run's table never sees it truncated.

## Receiver, Version A (`src/net/receiver.hpp`)

One thread does everything:

1. joins both lines of every stream (8 sockets for 4 streams);
2. reads them without blocking: by default it busy-polls with one `recv` per datagram (the other ways are under [Reading the sockets](#reading-the-sockets));
3. decodes each packet strictly;
4. passes each stream's packets through a **sequencer** (`src/net/sequencer.hpp`);
5. applies messages in order to a `BookBuilder` (the receiver's order-id book from PR 4.2).

The sequencer is the arbitration between the two lines:

| arriving seq | meaning | action |
|---|---|---|
| < expected | the other line's copy, or a repeat | dropped (duplicate) |
| = expected | the next message | applied, then held successors drain |
| expected < seq < expected + ring | early: a gap before it | held in the ring |
| ≥ expected + ring | too far ahead | dropped, counted |

- **The ring:**
  - a power-of-two array of packet-sized slots, indexed by `seq & (ring - 1)`;
  - allocated once, so holding and draining packets never allocates;
  - 65,536 slots per stream by default.
- **Gaps:**
  - A *gap* is open while something beyond `expected` is known to exist: a held packet, or a heartbeat that announced a higher sequence number.
  - The receiver counts gaps and times how long each stays open.
  - A message lost on *both* lines needs tick recovery over TCP ([recovery.md](recovery.md)). Without a recovery server, the stream stays stuck at that gap; the receiver says so and still applies nothing wrongly.

### What "latency" means here

| measure | from | to |
|---|---|---|
| send → first copy received | the sender taking the packet off its schedule | the receiver's `recv` (or `recvmmsg`: one time for the whole batch) returning the first copy, from either line |
| send → applied to the book | same | the message applied to the `BookBuilder` |

"Off its schedule" is when the packet actually left, not when it was due. A sender running
behind schedule therefore does not show up as latency (the coordinated-omission problem,
on the sending side). The sender reports its own lateness, and the latency harness prints it
beside every row.

The two differ when a packet arrives early and has to wait in the ring for a gap to fill.
That is **head-of-line blocking**, and it is the main cost of line-A loss:

- When A loses a packet, every later A packet on that stream waits for B's copy of the lost one, which comes ~200 µs later.
- With 5% loss on A, the median "applied" latency went from ~2.6 µs to ~48 µs, while the median "first copy" latency stayed at ~2.5 µs.
- The fix in real feed handlers is the same as here: keep B's delay small, and recover fast.

### Kernel drops

If the receiver falls behind, the kernel drops datagrams when a socket's receive buffer is
full. The receiver reads those drops from `/proc/net/udp`, matched by the socket's inode.

- The buffer asked for is 8 MB, but the kernel caps it at `net.core.rmem_max` (212,992 bytes by default; the kernel doubles it, so 425,984 is granted).
- At full speed (~260K packets/s per line, a single-threaded receiver on a shared laptop), whether the buffer overflows depends on what else the machine is doing. The recorded run lost none; an earlier trial lost 130 (12 on A, 118 on B), one of them on both lines, which left Version A stuck.
- Raising the cap needs root: `sudo sysctl -w net.core.rmem_max=33554432`. PR 4.8 measures both settings.

## Receiver, Version B: two threads and an SPSC ring

`mtbt_receiver --pipeline [--rx-cpu N --apply-cpu M]`. Version A does everything on one
thread, so a slow apply (a burst of held packets draining, a snapshot loading) is time the
sockets are not being read, and the kernel buffer fills. Version B splits the work:

| thread | does | owns |
|---|---|---|
| receiving | `recv` on every socket, stamps the time, pushes `{socket, length, time, bytes}` | the sockets' reads |
| applying (the caller) | everything Version A does after `recv`: decode, sequence, apply, recovery, snapshots | the book, the sequencers, the report |

They share only the ring (`src/net/spsc_ring.hpp`), so the book and the sequencers need no
locks: one thread owns them.

**The ring.**

- **Slots:** 64 bytes, one cache line each. A datagram is at most 45 bytes, and the slot keeps the time, socket and length beside it.
- **Indices:** each side writes only its own index, on its own cache line. Plain loads and stores suffice, with no compare-and-swap.
- **Memory ordering:**
  - The producer writes the slot, then publishes it with a *release* store of `tail`.
  - The consumer reads `tail` with *acquire* before reading the slot.
  - The consumer frees the slot the same way, through `head`.
- **Cached indices:** each side keeps a private copy of the other's index and re-reads the real one only when the ring looks full (producer) or empty (consumer), so the other side's line is touched rarely.
- **Zero copy:** the applying thread reads the datagram in place and frees the slot only after it has been applied. A held packet is copied into the sequencer's own ring, as in Version A.

**When the ring is full,** the receiving thread waits (counted as `ring_full`) and does not
drop. The kernel's receive buffer takes the burst, as it does in Version A. Dropping in user
space would only hide a loss that the kernel would otherwise have counted.

**Pinning.** `--rx-cpu` pins the receiving thread; `--apply-cpu` pins the calling thread for
the run and puts its old CPU set back afterwards (tested). The caller is pinned only after
the receiving thread has started: a new thread inherits its creator's CPU set, so pinning
first would put an unpinned receiving thread on the applying thread's CPU (tested, with a
mutant that pins too early). On this laptop the CPUs are
WSL2 vCPUs on a hybrid P/E-core chip, so which physical core a vCPU is changes nothing
here; the quiet-machine runs in PR 4.8 compare pinned and floating threads.

**Checked how.**

- The same end-to-end tests as Version A, run with a ring of only 8 slots, verify every state.
- Recovery and snapshots run on the applying thread, over lossy lines.
- A CPU that does not exist is refused, and no thread is left behind.
- The ring is tested single-threaded (full, empty, wrap-around) and with two threads hammering small rings in every layout.
- All of it, plus the recovery server's thread, runs under **ThreadSanitizer** in CI (`tsan` preset). TSan needs `setarch -R` on recent kernels: their address randomisation does not fit its fixed memory layout.
- **Memory-ordering mutants:** on x86 the hardware keeps stores in order, so a `release` weakened to `relaxed` passes every ordinary test. The mutation check builds those mutants under TSan, which reports the unsynchronised slot access as a data race.

**On the real feed** (`results/stage4-udp-run.txt`, one run each on the shared laptop):

| scenario | kernel drops | median send→applied | p99 send→first copy |
|---|---|---|---|
| heavy loss + snapshots, Version A (9) | 435 | 10.2 ms | 13.2 ms |
| the same, Version B (10) | **0** | 10.1 ms | 0.96 ms |
| lossless, full speed, Version A (7) | 0 | 9.1 µs | 291 µs |
| the same, Version B (11) | 0 | 13.8 µs | 533 µs |

- **Under heavy loss, B lost nothing in the kernel.** The receiving thread kept reading while the applying thread was busy with recovery and snapshots, and its first-copy p99 stayed under 1 ms. Under loss the median is set by recovery, not by the threads.
- **Lossless, B costs a few microseconds at the median:** the cross-core hand-off between two WSL2 vCPUs.
- Neither full-speed run reached full speed: the senders managed 44–65K packets/s per line on the busy laptop. PR 4.8 measures A against B on a quiet machine.

**The layout, measured** (`bench/bench_spsc.cpp`, `results/stage4-spsc-smoke.txt`: a smoke
run on the shared laptop, load average 5–8, medians of 3 repetitions; the controlled numbers
come in PR 4.8):

| layout | throughput, floating | pinned to vCPUs 2 and 4 | round trip, floating | round trip, pinned |
|---|---|---|---|---|
| both indices on one line, uncached | 20.3M items/s | 23.8M | 1.40 µs | 0.76 µs |
| one line, cached copies | 12.4M | 14.0M | — | — |
| 64-byte lines, uncached | 19.0M | 19.5M | — | — |
| 64-byte lines, cached (the default) | 48.9M | 53.7M | 0.82 µs | 0.78 µs |
| 128-byte (two lines), cached | 38.7M | 47.9M | 0.86 µs | 0.71 µs |

- **Throughput:** separate lines *and* cached copies are both needed. Separate lines alone: 19.0–19.5M items/s, no better than neither (20.3–23.8M). Cached copies alone: 12.4–14.0M, the slowest, because on a shared line they are extra writes to the contended line. Both together: 48.9–53.7M, 2.6–2.8× separate lines alone.
- **Round trip:** with the threads floating, the shared line was 1.7× slower. Pinned, the three layouts were within each other's noise (coefficient of variation 6–14%). One value in flight at a time does not contend much; throughput is where the layout shows.
- 64 against 128 bytes: no clear difference in this run. The quiet-machine runs in PR 4.8 decide it.

## Reading the sockets

`src/net/socket_reader.hpp`, used by Version A and by Version B's receiving thread alike.
Two independent choices, `mtbt_receiver --read recv|recvmmsg[:BATCH] --wait busy|block`:

| | how | costs |
|---|---|---|
| `recv` (default) | one system call per datagram, plus one that finds the socket empty | a system call per packet |
| `recvmmsg` | up to 32 datagrams per call (one time stamp for the batch) | a batch shares one time; fewer calls when packets queue up |
| busy-poll (default) | every pass tries every socket; never sleeps | a whole core, always; most calls find nothing |
| block | `epoll_wait` until a socket is readable, then reads only those | a wake-up through the scheduler on every quiet-to-busy change |

- **Blocking applies to the thread that reads the sockets.** Version B's applying thread still spins on the ring: blocking it too would need a second wake-up (an `eventfd`) on every hand-off.
- **A blocked receiver wakes at least every millisecond**, to run tick recovery and to notice that the run is over. The recovery connection is not in the `epoll` set, so an answer from the recovery server can wait up to 1 ms.
- **When `recvmmsg` returns less than a full batch, the socket is empty**, so the reader does not ask it again in that pass. That saves the empty call `recv` always needs.
- **The reader counts** its system calls, the empty ones, `epoll_wait` calls and their timeouts. The receiver also reports the process's CPU time from the first packet to the end, because a busy-poller's latency is paid for in cores.
- A datagram longer than 48 bytes is not an MTBT packet: it is counted as a decode error and skipped (`MSG_TRUNC`), in every mode.

**Checked how** (`tests/unit/test_net_reader.cpp`, tag `[reader]`):

- **Unit tests on plain UDP sockets:** in all four combinations, every datagram from every socket arrives exactly once, and one pass empties every socket. The test does not expect them in order: UDP promises no order, and an early version of the test saw datagrams arrive out of order on loopback. Restoring order is the sequencer's job. Blocking reads only the sockets that are readable and sleeps when none is. Oversize datagrams are skipped and counted; zero-length ones are passed on.
- **End to end:** both versions run over loopback multicast with `recvmmsg` and with blocking, with a faulty line A, and every state is verified.
- **Mutants:** 11 new ones. Among them: a reader that takes one datagram or one batch per pass, reads the wrong ready socket, never sleeps, or passes a truncated datagram on, and a receiver that ignores `--wait`.

**The harness** (`scripts/latency_run.sh`) runs every combination on the real feed, for
both versions, pinned and floating:

- **Loads:** a steady 25K msgs/s, and the sample's own timing (the opening burst, then 12 s of trading).
- **Order:** each repetition runs every configuration once, rotated, with an A/A pair for the noise floor, the method of Stage 3's `bench_compare.sh`.
- **Full speed:** the kernel's default receive buffer against a 32 MB one, for kernel drops.
- **Checks:** every run is verified message by message.
- **Why not 100K msgs/s:** the sender cannot hold it here. Every `sendto` on loopback also runs the receive side's softirq on the sender's CPU, for both lines. In the committed smoke run ([results/stage4-latency-smoke-2026-12-13-1b150c99f374.txt](../results/stage4-latency-smoke-2026-12-13-1b150c99f374.txt), one repetition on the shared laptop), the pinned sender reached 110–163K packets per line per second at full speed. On a 100K schedule its worst lateness was 0.41–2.70 s across the 11 configurations, so the tail would measure a saturated sender. At 25K it was 4.0–12.6 ms.

## How it is checked

- **Message by message.** With `--verify feed.mtbt`, the receiver records each stream's book hash after every message it applies. `src/net/verify.hpp` replays the feed file through a fresh `BookBuilder` and compares, message by message:
  - every one of the 281,825 states;
  - then every instrument's final book (hash and order count).
  
  A stream's hash depends only on that stream's messages, so the comparison holds even though the receiver interleaves the streams in its own arrival order.
- **`scripts/feed_run.sh`**: eleven scenarios on the real feed, written to `results/stage4-udp-run.txt`. Tick recovery is on in all but scenario 4:
  1. lossless;
  2. line A faulty (5% drops, bursts of 16, 2% duplicates, 2% reordering), B clean;
  3. line A silent;
  4. both lines losing 1% with no recovery, which must get stuck with nothing applied wrongly;
  5. both lines losing 1%, with recovery;
  6. heavy loss on both lines, with recovery;
  7. full speed, reported only;
  8. a late join: the receiver starts 2 s after the sender and starts each stream from a snapshot;
  9. scenario 6 again, with a snapshot when a stream falls 2,000 messages behind;
  10. scenario 9 on Version B, with the threads pinned to CPUs 2 and 4;
  11. full speed on Version B, reported only.
- **Unit tests** (`tests/unit/test_net_parts.cpp`, tag `[net]`):
  - the sequencer: every row of the table above, plus two lossy, reordering lines merged over 5 seeds;
  - fault rates and repeatability;
  - the pacer, the feed-file index, the send-time table, and the verifier itself.
- **Loopback tests** (`tests/unit/test_net_loopback.cpp`, tag `[loopback]`): a real sender and receiver in one process, on their own groups and ports. One test has a faulty line A that B repairs; the other loses on both lines and must get stuck. If the machine has no loopback multicast, the tests are skipped with a message.
- **Mutation check** (`scripts/mutation_check_stage4.sh`): 69 mutants in `src/net` (22 for the lines, 12 for tick recovery, 11 for snapshots, 14 for the SPSC ring and Version B, 5 of those built under ThreadSanitizer, and 10 for reading the sockets).
  - Left out on purpose: mutants that line B's copies would hide from every test, such as a sender that never releases reordered packets, or a receiver that ignores heartbeats. `feed_run.sh` is the check for those.

## Limits

- **Loopback is not a network card.** There is no wire, no switch and no NIC interrupt coalescing, and the "network" shares CPUs with both programs. The latencies are this machine's loopback path and say nothing about a colocated feed handler.
- **Shared laptop.** The latencies in `stage4-udp-run.txt` and `stage4-loss-sweep.txt` include scheduler noise on a shared WSL2 laptop; their tails (p99.9 in the milliseconds) say little. The controlled runs are the latency harness's (`results/stage4-latency-*.txt`).
- **No kernel time stamps.** The receive time is taken in user space after the read returns, so "first copy" includes the wake-up and the system call. Kernel receive stamps (`SO_TIMESTAMPNS`) would split the kernel's share from the receiver's, but they use another clock (`CLOCK_REALTIME`); not done.
- **No kernel bypass.** A colocated feed handler would read the NIC directly (DPDK, ef_vi, or `AF_XDP`) and use the NIC's hardware time stamps. Loopback has no NIC, so none of that can be measured here.
