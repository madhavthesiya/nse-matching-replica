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
2. busy-polls them with non-blocking `recv`;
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
| send → first copy received | the sender taking the packet off its schedule | the receiver's `recv` returning the first copy, from either line |
| send → applied to the book | same | the message applied to the `BookBuilder` |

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

## How it is checked

- **Message by message.** With `--verify feed.mtbt`, the receiver records each stream's book hash after every message it applies. `src/net/verify.hpp` replays the feed file through a fresh `BookBuilder` and compares, message by message:
  - every one of the 281,825 states;
  - then every instrument's final book (hash and order count).
  
  A stream's hash depends only on that stream's messages, so the comparison holds even though the receiver interleaves the streams in its own arrival order.
- **`scripts/feed_run.sh`**: nine scenarios on the real feed, written to `results/stage4-udp-run.txt`. Tick recovery is on in all but scenario 4:
  1. lossless;
  2. line A faulty (5% drops, bursts of 16, 2% duplicates, 2% reordering), B clean;
  3. line A silent;
  4. both lines losing 1% with no recovery, which must get stuck with nothing applied wrongly;
  5. both lines losing 1%, with recovery;
  6. heavy loss on both lines, with recovery;
  7. full speed, reported only;
  8. a late join: the receiver starts 1 s after the sender and starts each stream from a snapshot;
  9. scenario 6 again, with a snapshot when a stream falls 2,000 messages behind.
- **Unit tests** (`tests/unit/test_net_parts.cpp`, tag `[net]`):
  - the sequencer: every row of the table above, plus two lossy, reordering lines merged over 5 seeds;
  - fault rates and repeatability;
  - the pacer, the feed-file index, the send-time table, and the verifier itself.
- **Loopback tests** (`tests/unit/test_net_loopback.cpp`, tag `[loopback]`): a real sender and receiver in one process, on their own groups and ports. One test has a faulty line A that B repairs; the other loses on both lines and must get stuck. If the machine has no loopback multicast, the tests are skipped with a message.
- **Mutation check** (`scripts/mutation_check_stage4.sh`): 45 mutants in `src/net` (22 for the lines, 12 for tick recovery, 11 for snapshots).
  - Left out on purpose: mutants that line B's copies would hide from every test, such as a sender that never releases reordered packets, or a receiver that ignores heartbeats. `feed_run.sh` is the check for those.

## Limits

- **Loopback is not a network card.** There is no wire, no switch and no NIC interrupt coalescing, and the "network" shares CPUs with both programs. The latencies are this machine's loopback path and say nothing about a colocated feed handler.
- **Shared laptop.** Latency tails (p99.9 in the milliseconds) are scheduler noise on a shared WSL2 laptop. The controlled runs are in PR 4.8.
- **One thread.** Version A does everything on one thread. Version B (PR 4.7) splits receiving from book building across an SPSC ring.
