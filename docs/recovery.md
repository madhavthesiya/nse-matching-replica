# Tick recovery (Stage 4)

Two lines cover most losses: line B repairs what line A drops ([network.md](network.md)).
A message lost on **both** lines needs tick recovery. The receiver asks a TCP server to
resend the missing range, following NSE's rules ([nse-format.md](nse-format.md), "Tick
recovery over TCP").

The server is `src/net/recovery_server.hpp`; it runs as a thread inside `mtbt_sender`. The
receiver's side is `src/net/recovery_client.hpp`.

## The protocol

1. Connect. The request must arrive within 1 second, or the server closes the connection
   without answering.
2. Send 11 bytes, no header: `R`, stream, first seq, last seq.
3. Get a 10-byte response, type `Y`, status `S` or `E`. After `S` come the messages, as normal
   packets back to back. Then the server closes the connection: **one request per connection**.

Recovered packets go through the same sequencer as the multicast lines. So a recovered
message that a line delivered in the meantime is just a duplicate, and an early one waits
in the ring like any other.

## Policy: one row, one test

Every rule below has its own test in `tests/unit/test_net_recovery.cpp` (tag `[recovery]`).

### Server (the exchange's rules)

| rule | value | why | test |
|---|---|---|---|
| one request per connection; close after answering | spec | the end of the answer is the end of the stream | resends exactly the messages asked for, then closes |
| request deadline | 1 s after connecting (spec) | idle connections hold server resources | no request within the deadline means no answer |
| messages per request | at most 300,000 (spec FAQ) | bounds one answer | refuses bad requests (over the limit; exactly the limit is fine) |
| only what the lines carried | `last ≤ published` | the server must not leak the future | refuses bad requests (not sent yet) |
| bad stream, bad range, not `R` | answered `E` | spec: after `E` the client may try again | refuses bad requests |
| spacing between requests | ≥ 10 ms per address (spec) | protects the server from request storms | requests closer than the minimum gap are refused |
| connections at once | ≤ 13 per address (spec) | — | connections over the limits are closed at once |
| connections per second | ≤ 100 per address (spec) | — | same test |
| big answers | sent as the socket takes them, without blocking other clients | one slow client must not stall the rest | a large answer arrives whole (2.3 MB) |

### Client (my choices, within the spec)

| rule | value | why | test |
|---|---|---|---|
| when to ask | a gap open for `gap_timeout` = 1 ms | line B's copy lags by 200 µs; asking sooner would mostly fetch what B is about to deliver | receiver end-to-end (no request before a line could fill the gap) |
| what to ask | one span: from the first missing message to the last missing one known, held packets included | under the 10 ms rule requests are scarce and bytes are cheap: on the heavy-loss scenario, ~1,900 separate holes asked for one at a time would take ~19 s | one request for the whole range; `last_missing` unit test |
| cap | at most `max_messages` = 300,000; the rest next time | the server would refuse more | a range over the cap is asked for in part |
| spacing | ≥ 10 ms since the last request, across all streams | the server's limit is per address, not per stream | requests are spaced, and one per stream at a time |
| in flight | at most one request per stream | a second request would fetch the same gap | same test |
| `E`, refused connection, no answer | counted; asked again later, under the same spacing | `E` is not final, per the spec | refusals and failures are counted, and nothing hangs |
| tail loss | heartbeats announce the last seq; a gap at the end is recovered like any other | without them, a lost tail looks like silence | receiver end-to-end |

## Two things the heavy-loss run taught

- **Requests, not bytes, are the limit.** The first policy asked for one hole per request:
  `[expected, first held − 1]`. With 5% loss and bursts on *both* lines, about 0.7% of
  messages were lost on both, roughly 1,900 separate holes. At one request per 10 ms that is
  19 s of recovery, and the server had stopped long before. Spanning every known hole in one
  request turns that into a handful of requests and some duplicate bytes.
- **A failed attempt is not activity.** After the server stopped, the receiver kept
  retrying every 12 ms, and each failure counted as "something happened", so it never went
  idle. Now only data that arrives counts.

## Results

From `results/stage4-udp-run.txt` (281,825 messages, 100K msg/s, loopback):

| scenario | requests | messages resent | median send→applied | outcome |
|---|---|---|---|---|
| both lines lose 1% | 29 | 218 | 4.5 µs | complete, every state equal |
| both lines: 5% drop, bursts of 16, dup, reorder | 219 | 214,449 | 18 ms | complete, every state equal |
| line A faulty, B clean | 29 | 176 | 60 µs | complete; the requests were for gaps that a laptop scheduling hiccup kept open past the 1 ms timeout before B's copy came |
| line A silent, B clean | 1 | 25 | 205 µs | complete; the kernel dropped 25 packets of line B (receive buffer full), and one request fetched them |
| full speed, no faults | 1 | 263 | 3.8 µs | complete; the kernel dropped 571 packets across both lines, and one request repaired the ones lost on both |

The heavy-loss row is where tick recovery reaches its limit:

- About 0.7% of messages were lost on both lines, so holes appeared at about 680 a second.
- The 10 ms rule allows about 100 requests a second.
- The spec's request is one contiguous range, so the only way to keep up is to ask for wide spans and take most of them as duplicates: 76% of the feed was sent twice.
- The receiver fell behind: the median message waited 18 ms.

This is the case snapshot recovery exists for: when a stream is far behind, load the book's picture and recover only what came after it.

## Snapshot recovery

A snapshot is a stream's whole book at one sequence number: every live order on every
instrument of the stream. The receiver asks for it with `O` (the request format, with both
sequence numbers 0). The answer is a `B` response, then the snapshot: a 16-byte header
(`last_seq`, record count) and one 30-byte record per order ([nse-format.md](nse-format.md)).
NSE runs a separate snapshot server; here the tick-recovery server answers both, so one
port and one set of connection limits cover both.

The server keeps the snapshots in `src/net/snapshot_store.hpp`. The store follows only what
the lines have carried, so a snapshot never shows the future. On each stream it refreshes
at every `--snapshot-interval-ms` of **exchange time** (default 30,000 ms: NSE refreshes every
30 seconds). It takes the
snapshot just before the first message past each boundary, so a snapshot is the book at
the end of an interval. Using exchange time keeps the snapshots the same however fast the
feed is replayed.

Loading one on the receiver (`Receiver::on_snapshot`):

1. If `last_seq` is older than what the lines already delivered, ignore it (counted as
   stale).
2. Otherwise, clear the stream's orders from the book and load the snapshot's.
3. Mark the sequence numbers it covered as skipped, move the sequencer to `last_seq + 1`,
   and apply any held packets after it.
4. The gap left between the snapshot and the line is a normal tick-recovery gap.

The verifier checks the state at `last_seq` against the reference. Messages the snapshot
covered count as skipped, not missing: they were never applied one by one, by design.

### Policy

| rule | value | why | test (`[snapshot]`) |
|---|---|---|---|
| refresh | each `interval` of exchange time, the book just before the first message past it | same snapshots at any replay speed | each snapshot is exactly the book at its last sequence number |
| no snapshot yet | `B` with status `E` | the stream has not reached its first boundary | `O` gets `B` and the latest snapshot; before one exists, `E` |
| when to ask | a stream that joined late (nothing applied yet), or a gap `≥ --snapshot-behind` messages | below that, replaying ticks is cheaper than a whole book | late joiner; a stream that falls far behind (each test isolates one rule) |
| refused or failed | no snapshot for `snapshot_backoff` = 1 s; tick recovery goes on meanwhile | early in the day there is nothing to load yet | after a refusal, waits before asking again |
| stale | a snapshot not newer than what is already applied is ignored | the lines may overtake the answer | a snapshot older than what the lines delivered is ignored (~200 per run) |
| spacing, in flight | the same as tick requests | the server's limits are per address | (shared with tick recovery) |
