#pragma once

// Mode A (auction replay, plan section 10.3): rebuild each instrument's pre-open book as
// it stood when NSE ran the auction, compute OUR equilibrium price and fills, and compare
// them with NSE's auction trades:
//   S3  our price = NSE's auction price (and the bhavcopy open); no price where NSE had none
//   S4  each order's filled quantity matches NSE's, then the exact list of fills
// Finally the oracle replay is run again with our fills in place of NSE's, and the 09:15
// book is compared with Mode O's.

#include "nse/day.hpp"
#include "replay/fnv.hpp"
#include "replay/oracle.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nse::replay {

// Our auction result for one instrument. The hash covers our fills in allocation order,
// as (buy, sell, price, quantity).
struct InstrumentAuction {
    Price price = 0; // 0: no price found (or NSE had no auction)
    Qty volume = 0;
    std::size_t fills = 0;
    std::uint64_t fills_hash = kFnvOffset;
};

struct AuctionReport {
    std::size_t instruments_with_orders = 0; // had pre-open orders before their auction
    std::size_t nse_auctions = 0;            // instruments where NSE logged auction trades
    std::size_t our_auctions = 0;            // instruments where we find a price

    // S3: price
    std::size_t price_match = 0;
    std::size_t price_mismatch = 0;
    std::size_t nse_only = 0;  // NSE traded, we found no price
    std::size_t ours_only = 0; // we found a price, NSE didn't trade
    std::size_t bhav_open_checked = 0;
    std::size_t bhav_open_match = 0;
    std::size_t volume_match = 0; // of price_match: same total quantity traded
    std::size_t decided_by_imbalance = 0; // max volume tied, rule 2 decided
    std::size_t decided_by_prev_close = 0; // rule 3 needed
    std::size_t prev_close_midway = 0;
    std::size_t only_market_orders = 0;

    // S4: allocation
    std::size_t orders_filled_nse = 0;
    std::size_t order_qty_match = 0;   // same filled quantity as NSE
    std::size_t order_qty_mismatch = 0; // includes orders only one side filled
    std::size_t fill_lists_exact = 0;  // instruments whose fill list equals NSE's, in order
    std::size_t fill_lists_compared = 0;

    // The same S4 comparison under each candidate rule for market orders (same price).
    struct Trial {
        const char* rule = "";
        std::size_t order_qty_match = 0;
        std::size_t order_qty_mismatch = 0;
        std::size_t fill_lists_exact = 0;
    };
    std::vector<Trial> trials;
    const char* chosen_rule = "";

    // 09:15 book: the oracle run with our auction fills in place of NSE's
    OracleReport oracle;
    std::uint64_t mode_o_hash_at_open = 0;
    bool book_at_open_identical = false;

    std::vector<std::string> problems; // first few mismatches, described
    std::vector<InstrumentAuction> instruments; // indexed by SymbolId

    std::size_t s3_failures() const { return price_mismatch + nse_only + ours_only; }
    std::size_t s4_failures() const { return order_qty_mismatch; }
};

AuctionReport run_auction(const data::Day& day, const std::vector<data::BhavRow>& bhavcopy);

} // namespace nse::replay
