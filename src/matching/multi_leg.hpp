#pragma once

// A multi-leg order: one order over several books (NSE's 2-leg and 3-leg F&O orders,
// docs/rules/multi-leg-orders.md). Each leg names its own book, side, limit price and
// quantity. The order is `units` equal units; one unit is qty / units of every leg, so
// the legs keep their quantity ratio (1:1, 1:2:1, ...).
//
// The rule: the order trades the largest whole number of units that EVERY leg can fill
// completely at its limit price right now, the same number on every leg, and cancels
// the rest of every leg. Nothing rests. With units = 1 that is all-or-none.
//
// It needs no new matching code: each book is asked, read-only, how much the leg could
// fill (fillable), then each leg is executed as an IOC order capped at its share
// (add_leg). Book is OrderBook or ReferenceBook, so the differential fuzz checks both.

#include "matching/api.hpp"

#include <algorithm>
#include <cstddef>
#include <span>

namespace nse {

template <class Book>
struct Leg {
    Book* book = nullptr;
    NewOrder order; // this leg's whole quantity; the type is ignored (legs are IOC)
};

// The units every leg can fill completely, at most `units`. 0 when the legs don't
// divide into `units` units, or when two legs share a book (each book is asked about
// one leg; a second leg in it would see the book before the first leg traded).
template <class Book>
Qty multi_leg_units(std::span<const Leg<Book>> legs, Qty units) {
    if (units <= 0 || legs.empty()) {
        return 0;
    }
    Qty can = units;
    for (std::size_t i = 0; i < legs.size(); ++i) {
        const Leg<Book>& leg = legs[i];
        if (leg.order.qty <= 0 || leg.order.qty % units != 0) {
            return 0;
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (legs[j].book == leg.book) {
                return 0;
            }
        }
        NewOrder o = leg.order;
        o.type = OrderType::Ioc;
        can = std::min(can, leg.book->fillable(o) / (o.qty / units));
    }
    return can;
}

// Executes the order by the rule above, legs in the order given. Returns the units
// traded. Every leg reports accepted, its trades, then the cancel of what is left.
template <class Book>
Qty execute_multi_leg(std::span<const Leg<Book>> legs, Qty units) {
    const Qty done = multi_leg_units(legs, units);
    for (const Leg<Book>& leg : legs) {
        NewOrder o = leg.order;
        o.type = OrderType::Ioc;
        const Qty unit = units > 0 ? o.qty / units : 0;
        leg.book->add_leg(o, done * unit);
    }
    return done;
}

} // namespace nse
