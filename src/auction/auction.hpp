#pragma once

// The pre-open call auction (plan section 10.3): one price for the whole book, chosen
// to trade the most shares, and the fills at that price.
//
// Equilibrium price, as NSE's pre-open FAQ describes it:
//   1. the price with the largest tradable quantity, min(demand, supply), where demand at
//      p = market buys + limit buys priced >= p, and supply = market sells + limit sells <= p;
//   2. tie: the smallest unmatched quantity |demand - supply|;
//   3. tie: the price closest to the previous close; if the previous close lies exactly
//      midway between two such prices, the previous close itself.
// Candidates are the book's limit prices.
//
// Allocation: each side is queued in priority order and fills pair the two queues in
// order, like two zipped lists. Limit orders go by price (best first), then time. Where
// market orders go is the open question; Mode A measures each choice against NSE's
// auction trades (docs/rules/auction-allocation.md).

#include "core/types.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace nse::auction {

struct Order {
    OrderId id = 0;
    Side side = Side::Buy;
    bool market = false;
    Price price = 0; // ignored for market orders
    Qty qty = 0;
    Jiffies time = 0; // priority time
};

struct Equilibrium {
    Price price = 0;
    Qty volume = 0;    // shares that trade
    Qty imbalance = 0; // |demand - supply| at that price
    std::size_t max_volume_tied = 1; // prices sharing the largest volume (rule 1)
    std::size_t candidates_tied = 1; // prices still tied after rule 2
    bool prev_close_midway = false;  // rule 3 picked the previous close itself
    bool only_market_orders = false; // no limit price on either side could set it
};

// nullopt when nothing can trade.
std::optional<Equilibrium> find_equilibrium(const std::vector<Order>& orders, Price prev_close);

struct Fill {
    OrderId buy = 0;
    OrderId sell = 0;
    Qty qty = 0;
};

enum class MarketPriority : std::uint8_t {
    First,      // market orders ahead of every limit order (by time among themselves)
    Last,       // behind every limit order that accepts the price
    AtPrice,    // as limit orders at the equilibrium price, by time
};

// Fills `volume` shares at `price` between orders that accept it, in priority order.
std::vector<Fill> allocate(const std::vector<Order>& orders, Price price, Qty volume,
                           MarketPriority market = MarketPriority::Last);

} // namespace nse::auction
