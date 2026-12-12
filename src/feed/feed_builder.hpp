#pragma once

// Turns the engine's run into an MTBT feed (Stage 4, PR 4.2).
//
// The input is Mode M's engine log: every call the engine's books received, in order.
// Replaying it on fresh books repeats the engine's work exactly (Stage 3 relies on this).
// While replaying, the builder publishes what happened the way NSE's feed would
// (docs/nse-format.md):
//
//   new limit or IOC order   N, before it matches (aggressive orders are sent too)
//   each fill                T: buy id, sell id, price, quantity
//   IOC remainder, cancel    X
//   modify                   M with the new price and visible quantity
//   market order             nothing (the spec never sends them); its fills name an id
//                            the receiver doesn't know, which the receiver ignores. Also
//                            IOCs that were market orders (FeedInput::unpublished)
//   self-trade removal       X
//   opening book (09:15)     N for every resting order
//   re-sync (Mode M copies   X for every order the receiver holds for that stock, then N
//   NSE's book)              for every order of the new book
//
// After each command the builder RECONCILES: for every order the command touched, it
// compares what the receiver would now hold (a BookBuilder fed the same messages) with the
// engine's book, and sends what closes any gap:
//   - M for an order seen before: an iceberg's new slice, or an order that filled past
//     its slice;
//   - N for an order never sent: a market order's remainder left resting;
//   - X for an order the engine no longer has.
// After each event, the receiver's whole book for that stock must equal the engine's.
// That count must be 0; anything else is a bug in this file.
//
// Iceberg orders show only their visible slice, never their hidden size.

#include "core/types.hpp"
#include "feed/book_builder.hpp"
#include "mtbt/messages.hpp"
#include "replay/matching_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace nse::feed {

struct FeedInput {
    std::span<const replay::EngineCommand> commands;
    // The time of each event, one per EndEvent command, in order. A command is stamped
    // with the time of the event it belongs to (the next EndEvent at or after it).
    std::span<const Jiffies> event_times;
    // The opening book (the commands before the first event) is stamped with this time.
    Jiffies open_time = 0;
    std::span<const Price> ticks;                  // per instrument, as the engine used
    std::span<const std::int32_t> token_of_symbol; // per instrument: its token, 1..instruments
    std::span<const std::int16_t> stream_of_token; // the master file: index = token, [0] unused
    // Orders the spec never publishes: market orders. Mode M hands them to the engine as
    // price-protected IOCs, so the log alone can't tell. Sorted. A remainder that rests is
    // published as N, like any resting order.
    std::span<const OrderId> unpublished;
};

struct FeedStats {
    std::size_t new_orders = 0;    // N
    std::size_t modifies = 0;      // M
    std::size_t cancels = 0;       // X
    std::size_t trades = 0;        // T
    std::size_t opening_orders = 0; // N in the opening book
    std::size_t resyncs = 0;       // engine books replaced after a mismatch with NSE
    std::size_t resync_cancels = 0;
    std::size_t resync_orders = 0;
    std::size_t reconcile_modify = 0; // M sent by reconciling (iceberg slices etc.)
    std::size_t reconcile_new = 0;    // N sent by reconciling (market remainders)
    std::size_t reconcile_cancel = 0; // X sent by reconciling
    std::size_t market_orders = 0;    // entered but not published (FeedInput::unpublished)
    std::size_t events = 0;
    std::size_t event_mismatches = 0; // receiver book != engine book after an event: must be 0
    OrderId max_order_id = 0;
};

struct Feed {
    // Every packet in send order, back to back: exactly the bytes that go on the wire.
    std::vector<std::byte> packets;
    std::size_t messages = 0;
    std::size_t opening_messages = 0;   // the first messages: the opening book
    std::vector<std::int32_t> last_seq; // per stream; index 0 unused
    FeedStats stats;
    // The engine's books, hashed the way a BookBuilder hashes (visible quantities).
    std::vector<std::uint64_t> open_hash;    // per instrument, after the opening book
    std::vector<std::size_t> open_orders;    // per instrument, after the opening book
    std::vector<std::uint64_t> final_hash;   // per instrument, at the end
    std::vector<std::size_t> final_orders;   // per instrument, at the end
};

Feed build_feed(const FeedInput& input);

} // namespace nse::feed
