# NSE tick-by-tick (MTBT) format

Stage 4 streams our engine's output in the format of NSE's real-time tick-by-tick feed. This page
records what we took from NSE's public specifications, where the specifications are silent or
contradict themselves, and what we chose. The code is in `src/mtbt/`.

**What this is and isn't:** NSE's real-time feed is not public. We encode our own replica's
trading in NSE's *published format*. Say "in NSE's MTBT format", never "NSE's live feed".

## Sources

| Document | Version | What we use from it |
| --- | --- | --- |
| [MTBT API Specification, CM and CD](https://nsearchives.nseindia.com//web/mediaattachment/2026-08/Realtime_CM_CD_TBT_ver_6.4.pdf) (NSE Data & Analytics) | 6.4, 9 May 2026 | Data types, packet format, messages, tick recovery, A/B lines, heartbeat, FAQs, tuning |
| [MTBT API Specification](https://nsearchives.nseindia.com//web/mediaattachment/2026-09/MTBT_CM_NNF_PROTOCOL_7.1_20260902170834.pdf) (NSE) | 7.1, Sep 2026 | Snapshot recovery over TCP (chapter 8) |

The PDFs are not copied into this repository; this page summarises them. Section numbers below
refer to v6.4 unless marked v7.1.

## Basics

| Item | Rule |
| --- | --- |
| Byte order | Little endian |
| Packing | Packed, no padding (`#pragma pack(1)`) |
| Sizes | CHAR 1 byte, SHORT 2, INT 4, DOUBLE 8, all signed. LONG: see the contradiction below |
| Transport | UDP multicast, one multicast group per stream (and two lines per stream, below) |
| Packets | Every packet is one 8-byte header plus **one** message. The largest is 45 bytes, far below the 1,472-byte Ethernet limit |
| Sequence numbers | Per stream, starting at 1 each day, +1 per message. Heartbeats and TCP responses carry 0. After a switch to the disaster-recovery site, numbering restarts at 1 (out of scope for us) |
| Prices | INT, paise (divide by 100 for rupees in CM) |
| Time | Nanoseconds since 1 Jan 1980 00:00, the same epoch as the historical files' jiffies |
| Order ids | Sent as a DOUBLE |
| Contracts | Identified only by an INT token; the master file maps tokens to symbols and streams |

### The timestamp contradiction

The data-type table says LONG is 4 bytes, and the timestamp field is a LONG of "nanoseconds since
1 Jan 1980". 4 bytes of nanoseconds overflow after 2.1 seconds, so the timestamp cannot be 4 bytes.
**We use 8 bytes.** The rest of the table is confirmed by the spec's own numbers: the snapshot header
is stated as 16 bytes, which its fields (SHORT + INT + INT + INT + SHORT) add up to only if
SHORT = 2 and INT = 4.

### Order ids as a double

A double holds every integer exactly only up to 2^53 (about 9.007 × 10^15). The encoder refuses a
larger id rather than send a rounded one, and the decoder accepts only whole numbers in that range
(and +0.0, which means "no order"). The sample's 16-digit order numbers are near 10^15, below the
limit; PR 4.2 checks every one of them.

## Packets

Offsets count from the start of the packet. Every packet begins with the header.

**Header (8 bytes)**

| Offset | Type | Field |
| --- | --- | --- |
| 0 | SHORT | Message length: the whole packet, header included |
| 2 | SHORT | Stream id |
| 4 | INT | Sequence number |

**Order message `N` new, `M` modify, `X` cancel (38 bytes)**

| Offset | Type | Field |
| --- | --- | --- |
| 8 | CHAR | Message type |
| 9 | LONG (8) | Timestamp, ns |
| 17 | DOUBLE | Order id |
| 25 | INT | Token |
| 29 | CHAR | Side: `B` buy, `S` sell |
| 30 | INT | Price, paise |
| 34 | INT | Quantity |

**Trade message `T`, and trade cancel `C` (45 bytes)**

| Offset | Type | Field |
| --- | --- | --- |
| 8 | CHAR | Message type |
| 9 | LONG (8) | Timestamp, ns |
| 17 | DOUBLE | Buy order id (0 = none) |
| 25 | DOUBLE | Sell order id (0 = none) |
| 33 | INT | Token |
| 37 | INT | Price, paise |
| 41 | INT | Quantity |

A trade cancel (`C`, CM segment, added in v6.3) has both order ids 0. The sample has none; the
decoder accepts them.

**Heartbeat `Z` (13 bytes), sent when a stream is idle for a few seconds; sequence number 0**

| Offset | Type | Field |
| --- | --- | --- |
| 8 | CHAR | `Z` |
| 9 | INT | Last data sequence number sent on this stream |

The heartbeat is how a receiver notices it lost the *last* messages before a quiet period: no
later message arrives to reveal the gap.

**Spread messages `G`, `H`, `J`, `K`** exist only in the currency-derivatives segment. The decoder
reports them as "unsupported" so a receiver can count and skip them.

## Redundant lines (section 8)

Each stream is sent on **two multicast channels, Source 1 and Source 2, active-active, one
deliberately delayed**. Clients are told to listen to both and use whichever copy of each sequence
number arrives first. Only when both lines lose a message does the client ask the recovery server.

## Tick recovery over TCP (sections 7 and 8)

1. Connect to the recovery server. The request must arrive **within 1 second** of connecting, or
   the server disconnects without answering.
2. Send a request (11 bytes, **no header**):

   | Offset | Type | Field |
   | --- | --- | --- |
   | 0 | CHAR | `R` |
   | 1 | SHORT | Stream id |
   | 3 | INT | First sequence number wanted |
   | 7 | INT | Last sequence number wanted (equal to the first for one message) |

3. The server answers with a response packet (10 bytes, sequence number 0): type `Y` at offset 8,
   status at offset 9, `S` success or `E` error. After `S`, the requested messages follow as normal
   packets. After `E`, the client may try again.

**Limits:**
- At most 300,000 messages per request (FAQ 8).
- At least 10 ms between requests.
- At most 13 connections at once, and 100 connections a second, from one IP address.

**Framing:** TCP is a byte stream, so the client cuts packets out of it using each header's
message length (`next_packet_length`).

## Snapshot recovery over TCP (v7.1 chapter 8)

The snapshot server holds the latest picture of each stream's order book, rebuilt from the feed and
**refreshed every 30 seconds**. It is meant for clients that lost a lot of messages or joined late.

1. Connect and send `O` with the same 11-byte layout as `R`; both sequence fields are 0.
2. The server answers with a response packet of type `B`, status `S` or `E`.
3. After `S`, one buffer follows: a 16-byte header, then one 30-byte record per resting order.

   | Offset | Type | Field |
   | --- | --- | --- |
   | 0 | SHORT | Trans code 10501 |
   | 2 | INT | Size of the whole snapshot, header included |
   | 6 | INT | Number of order records |
   | 10 | INT | Last sequence number included in this snapshot |
   | 14 | SHORT | Stream id |

   Each record is an order message body without a packet header (type `N`; `G` for spreads in
   other segments). Its offsets are the order message's minus 8.
4. The client disconnects. If the server cut the connection because it was refreshing, the
   client tries again.

The snapshot is up to 30 seconds old. After loading it, the client **still recovers every message
after its last sequence number** through tick recovery. Snapshot and tick recovery work together.

## Rules a receiver must follow (sections 6 and 10)

- Track orders by order id only. A modify carries the order's new image (price and quantity); a
  cancel removes the order by id, even if its price or quantity differ from the book's.
- A modify for an unknown id is treated as a new order. A cancel for an unknown id is ignored.
- A trade naming an unknown id is ignored on that side (market orders are never sent). An id of 0
  is also ignored.
- Aggressive orders are sent as `N` too, so a rebuilt book can be crossed for a moment until the
  trades arrive. The spec's check is: after applying each message, best bid ≥ best ask means
  trades are in flight.
- Stop-loss orders are not sent until they become regular orders.
- Disclosed quantity is "handled at the exchange end".
- Pre-open: orders entered in the collection phase are not sent. Trades from the auction are; both
  order ids may be 0 for those. Orders carried into the normal market are sent as new orders when
  pre-open ends.

## Streams and the master file (section 5)

NSE publishes `cm_contract_stream_info.csv` daily. The first line is "generation time (seconds
since 1980), number of contracts". Then there is one line per contract: `C`, stream id, token,
instrument, symbol, expiry, strike, option type. For CM the instrument is `EQUITY`, expiry and
strike are 0, and the option-type column holds the series. **Every field is followed by a comma.**

We don't have NSE's file, and the historical sample has no tokens. So the feed builder writes its
own file in this format: tokens 1, 2, 3, ..., and streams in contiguous blocks of nearly equal size
(`block_streams`), as in the spec's example ("contracts 1-4 on stream 1, 5-8 on stream 2").

## Decoding rules (ours)

The decoder is strict: anything it accepts encodes back to exactly the same bytes, which the fuzz
test checks over 400,000 random and corrupted inputs. Each rejection has a reason:

| Reason | Examples |
| --- | --- |
| Too short | Fewer than 9 bytes |
| Length mismatch | Message length ≠ bytes received, or ≠ the size the message type must have |
| Unknown type | Not an MTBT type; `R` or `O` inside a packet |
| Unsupported | Spread messages (`G` `H` `J` `K`) |
| Bad field | Side not `B`/`S`; status not `S`/`E`; order id not a whole number in [0, 2^53]; a data message with sequence number < 1; a heartbeat or response with sequence number ≠ 0 |

Whether a recovery request's range makes sense is the server's decision, not the decoder's: it
answers `E`.

## What the feed carries: our choices where the spec is silent

These are assumptions, not NSE facts. They were approved in the Stage 4 plan and implemented in
`src/feed/feed_builder.*` and `apps/mtbt_encode.cpp`.

| Question | Choice |
| --- | --- |
| Source of the messages | Our engine's own run: Mode M's engine log (every call its books received) replayed on fresh books, not NSE's records |
| Opening | The feed starts with the 09:15 book: every resting order as `N`, stamped 09:15:00.000 |
| Auction trades | **Not sent** (a change from the plan). Our auction code keeps only counts and hashes of its fills, not the fills themselves, and the spec lets these trades carry order ids of 0, so they would change nothing in a receiver's book |
| Timestamps | Every message caused by one NSE order event carries that event's time |
| Aggressive orders | `N` first, then one `T` per fill, then `X` for an IOC remainder |
| Iceberg (disclosed-quantity) orders | Only the visible slice is ever sent; the hidden size never appears. A refill is sent as `M`; if the receiver had already removed the used-up slice, the spec's "unknown modify = new" rule brings it back |
| Market orders | Not sent (spec), including those Mode M hands to the engine as price-protected IOCs (the program passes their ids from the day). Their fills name an id the receiver doesn't know, which it ignores. A remainder left resting under our 09:15 rule is sent as `N` at its resting price |
| Cancels, IOC remainders, self-trade removals | `X` |
| Stop-loss orders | `N` when triggered (Mode M submits them then) |
| Re-syncs | Mode M sometimes replaces the engine's book for a stock with NSE's. The feed sends `X` for every order the receiver holds for that stock, then `N` for the new book |
| Tokens and streams | Tokens number the instruments alphabetically (unrelated to activity), and 4 streams take contiguous blocks of tokens, as in the spec's example. Numbering by first appearance in the file put the busiest stocks on one stream |
| Snapshot refresh | Every 1 second of exchange time rather than 30: the sample has only 12 seconds of continuous trading. Timed by message timestamps, so runs repeat exactly at any send speed |

**How the feed is kept exact.** Most messages are natural: the order as it arrives, then each fill
as the engine makes it. That is not always enough. An iceberg refills, an aggressive iceberg
fills past the slice it showed, and a market remainder comes to rest. So after every engine
command, the builder compares the orders the command touched in two places: the engine's book,
and the book a receiver would now hold (a `BookBuilder` fed the same messages). It then sends the
`M`, `N` or `X` that closes any gap. After every event it compares the whole book of that stock;
the count of differences must be 0. `mtbt_encode` then decodes the written file into a fresh
`BookBuilder` and checks the 09:15 and final books for every stock. The result is in
`results/stage4-encoder-check.txt`.
