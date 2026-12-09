#include "auction/auction.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>

namespace nse::auction {

std::optional<Equilibrium> find_equilibrium(const std::vector<Order>& orders, Price prev_close) {
    Qty market_buy = 0;
    Qty market_sell = 0;
    std::map<Price, Qty> buys;  // limit quantity per price
    std::map<Price, Qty> sells;
    for (const Order& o : orders) {
        if (o.qty <= 0) {
            continue;
        }
        if (o.market) {
            (o.side == Side::Buy ? market_buy : market_sell) += o.qty;
        } else {
            (o.side == Side::Buy ? buys : sells)[o.price] += o.qty;
        }
    }

    std::vector<Price> prices;
    for (const auto& [p, q] : buys) {
        prices.push_back(p);
    }
    for (const auto& [p, q] : sells) {
        prices.push_back(p);
    }
    std::sort(prices.begin(), prices.end());
    prices.erase(std::unique(prices.begin(), prices.end()), prices.end());

    if (prices.empty()) {
        if (market_buy > 0 && market_sell > 0) {
            Equilibrium e;
            e.price = prev_close;
            e.volume = std::min(market_buy, market_sell);
            e.imbalance = std::abs(market_buy - market_sell);
            e.only_market_orders = true;
            return e;
        }
        return std::nullopt;
    }

    // Demand at p: everything bidding >= p. Supply at p: everything offering <= p.
    // Walk prices upwards; supply grows, demand shrinks.
    Qty demand = market_buy;
    for (const auto& [p, q] : buys) {
        demand += q;
    }
    Qty supply = market_sell;
    auto next_buy = buys.begin();
    auto next_sell = sells.begin();

    struct Candidate {
        Price price;
        Qty volume;
        Qty imbalance;
    };
    std::vector<Candidate> all;
    all.reserve(prices.size());
    for (const Price p : prices) {
        while (next_sell != sells.end() && next_sell->first <= p) {
            supply += next_sell->second;
            ++next_sell;
        }
        while (next_buy != buys.end() && next_buy->first < p) {
            demand -= next_buy->second;
            ++next_buy;
        }
        all.push_back({p, std::min(demand, supply), std::abs(demand - supply)});
    }

    Qty best_volume = 0;
    for (const Candidate& c : all) {
        best_volume = std::max(best_volume, c.volume);
    }
    if (best_volume == 0) {
        return std::nullopt;
    }
    Qty best_imbalance = -1;
    std::size_t max_volume_tied = 0;
    for (const Candidate& c : all) {
        if (c.volume == best_volume) {
            ++max_volume_tied;
            if (best_imbalance < 0 || c.imbalance < best_imbalance) {
                best_imbalance = c.imbalance;
            }
        }
    }
    std::vector<Price> tied;
    for (const Candidate& c : all) {
        if (c.volume == best_volume && c.imbalance == best_imbalance) {
            tied.push_back(c.price);
        }
    }

    Equilibrium e;
    e.volume = best_volume;
    e.imbalance = best_imbalance;
    e.max_volume_tied = max_volume_tied;
    e.candidates_tied = tied.size();
    e.price = tied.front();
    Price best_distance = std::abs(tied.front() - prev_close);
    bool midway = false;
    for (std::size_t i = 1; i < tied.size(); ++i) {
        const Price d = std::abs(tied[i] - prev_close);
        if (d < best_distance) {
            best_distance = d;
            e.price = tied[i];
            midway = false;
        } else if (d == best_distance) {
            midway = true; // one below and one above the previous close, equally far
        }
    }
    if (midway) {
        e.price = prev_close;
        e.prev_close_midway = true;
    }
    return e;
}

std::vector<Fill> allocate(const std::vector<Order>& orders, Price price, Qty volume,
                           MarketPriority market) {
    std::vector<Order> buys;
    std::vector<Order> sells;
    for (const Order& o : orders) {
        if (o.qty <= 0) {
            continue;
        }
        if (o.side == Side::Buy && (o.market || o.price >= price)) {
            buys.push_back(o);
        } else if (o.side == Side::Sell && (o.market || o.price <= price)) {
            sells.push_back(o);
        }
    }
    const auto priority = [market, price](bool buy_side) {
        return [buy_side, market, price](const Order& a, const Order& b) {
            if (market == MarketPriority::AtPrice) {
                const Price pa = a.market ? price : a.price;
                const Price pb = b.market ? price : b.price;
                if (pa != pb) {
                    return buy_side ? pa > pb : pa < pb;
                }
                if (a.time != b.time) {
                    return a.time < b.time;
                }
                return a.id < b.id;
            }
            if (a.market != b.market) {
                return market == MarketPriority::First ? a.market : b.market;
            }
            if (!a.market && a.price != b.price) {
                return buy_side ? a.price > b.price : a.price < b.price;
            }
            if (a.time != b.time) {
                return a.time < b.time;
            }
            return a.id < b.id;
        };
    };
    std::sort(buys.begin(), buys.end(), priority(true));
    std::sort(sells.begin(), sells.end(), priority(false));

    std::vector<Fill> fills;
    std::size_t b = 0;
    std::size_t s = 0;
    Qty left = volume;
    while (left > 0 && b < buys.size() && s < sells.size()) {
        const Qty q = std::min({buys[b].qty, sells[s].qty, left});
        fills.push_back({buys[b].id, sells[s].id, q});
        buys[b].qty -= q;
        sells[s].qty -= q;
        left -= q;
        if (buys[b].qty == 0) {
            ++b;
        }
        if (sells[s].qty == 0) {
            ++s;
        }
    }
    return fills;
}

} // namespace nse::auction
