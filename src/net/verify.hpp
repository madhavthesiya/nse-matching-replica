#pragma once

// Checks a receiver's run against the feed it was sent (Stage 4). A reference BookBuilder
// applies the feed file in order; after every message, the receiver's recorded hash for
// that stream must equal the reference's. Then, at the end, every instrument's book (hash
// and order count) must match. Messages the receiver never applied count as missing.
//
// Per-stream hashes can be compared even though the receiver interleaves streams in its own
// order: a stream's hash depends only on that stream's messages.
//
// Messages a snapshot covered were never applied one by one: they count as skipped, and
// the state checked for them is the one at the snapshot's last sequence number.

#include "feed/book_builder.hpp"
#include "net/feed_file.hpp"
#include "net/receiver.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nse::net {

struct VerifyResult {
    std::size_t states_checked = 0;
    std::size_t state_mismatches = 0;
    std::size_t states_missing = 0; // the receiver never applied these messages
    std::size_t states_skipped = 0; // covered by a snapshot
    std::int16_t first_bad_stream = 0;
    std::int32_t first_bad_seq = 0;
    std::size_t tokens_checked = 0;
    std::size_t token_mismatches = 0;
    std::size_t reference_orders = 0;
    std::size_t receiver_orders = 0;

    bool ok() const noexcept {
        return state_mismatches == 0 && states_missing == 0 && token_mismatches == 0 &&
               reference_orders == receiver_orders;
    }
};

// `report` must come from a run with record_states on.
VerifyResult verify_run(const FeedFile& feed, const std::vector<std::int16_t>& stream_of_token,
                        const ReceiverReport& report, const feed::BookBuilder& receiver_book);

} // namespace nse::net
