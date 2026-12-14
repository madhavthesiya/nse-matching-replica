#include "testkit/differential.hpp"

#include "matching/event_recorder.hpp"
#include "matching/multi_leg.hpp"
#include "matching/order_book.hpp"
#include "matching/reference_book.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <vector>

namespace nse::testkit {

namespace {

std::string price_text(const std::optional<Price>& p) {
    return p ? std::to_string(*p) : "none";
}

template <class T>
std::string list_text(const std::vector<T>& items) {
    std::ostringstream out;
    for (const T& item : items) {
        out << "    " << item << '\n';
    }
    if (items.empty()) {
        out << "    (none)\n";
    }
    return out.str();
}

void count(const std::vector<Event>& events, DiffStats& stats) {
    for (const Event& e : events) {
        switch (e.kind) {
        case Event::Kind::Trade:
            ++stats.trades;
            break;
        case Event::Kind::Rejected:
            ++stats.rejects;
            break;
        case Event::Kind::Cancelled:
            ++stats.cancels;
            break;
        case Event::Kind::Modified:
            ++stats.modifies;
            break;
        case Event::Kind::Accepted:
            break;
        }
    }
}

// A 2-leg or 3-leg order across distinct books (matching/multi_leg.hpp).
struct MultiLegCommand {
    std::vector<std::size_t> books;
    std::vector<NewOrder> legs;
    Qty units = 0;
};

std::string to_string(const MultiLegCommand& m) {
    std::string s = "multi-leg, " + std::to_string(m.units) + " units:";
    for (std::size_t i = 0; i < m.legs.size(); ++i) {
        s += " [book " + std::to_string(m.books[i]) + ": " + to_string(m.legs[i].side) + " " +
             std::to_string(m.legs[i].qty) + "@" + std::to_string(m.legs[i].price) + "]";
    }
    return s;
}

template <class Book>
Qty execute(std::vector<std::unique_ptr<Book>>& books, const MultiLegCommand& m) {
    std::vector<Leg<Book>> legs;
    for (std::size_t i = 0; i < m.legs.size(); ++i) {
        legs.push_back(Leg<Book>{books[m.books[i]].get(), m.legs[i]});
    }
    return execute_multi_leg<Book>(std::span<const Leg<Book>>(legs), m.units);
}

} // namespace

DiffResult run_differential(const DiffConfig& cfg) {
    DiffResult result;
    EventRecorder fast_events;
    EventRecorder ref_events;
    const std::size_t n_books = std::clamp<std::size_t>(cfg.books, 1, 8);
    std::vector<std::unique_ptr<OrderBook>> fast;
    std::vector<std::unique_ptr<ReferenceBook>> ref;
    std::vector<OrderGenerator> gens;
    for (std::size_t b = 0; b < n_books; ++b) {
        fast.push_back(std::make_unique<OrderBook>(fast_events, cfg.generator.tick));
        ref.push_back(std::make_unique<ReferenceBook>(ref_events, cfg.generator.tick));
        // Book 0 uses the seed itself, so a one-book run is exactly the run of before.
        gens.emplace_back(cfg.seed + b * 0x9E3779B97F4A7C15ULL, cfg.generator);
    }
    // Picks the book and the multi-leg orders; never drawn from in a one-book run.
    Rng pick(cfg.seed ^ 0xD1B54A32D192ED03ULL);
    const bool multi = n_books >= 3 && cfg.multi_leg_pct > 0;
    constexpr OrderId kLegIds = OrderId{1} << 40; // never used by the generators

    std::string what_ran;
    const auto fail = [&](std::uint64_t n, const std::string& what) {
        result.ok = false;
        result.message = "seed " + std::to_string(cfg.seed) + ", command #" + std::to_string(n) +
                         " (" + what_ran + "): " + what;
        return result;
    };

    for (std::uint64_t n = 1; n <= cfg.commands; ++n) {
        if (multi && pick.percent(cfg.multi_leg_pct)) {
            MultiLegCommand m;
            const std::size_t legs = pick.percent(50) ? 2 : 3;
            while (m.books.size() < legs) {
                const auto b = static_cast<std::size_t>(pick.below(n_books));
                if (std::find(m.books.begin(), m.books.end(), b) == m.books.end()) {
                    m.books.push_back(b);
                }
            }
            // Quantities in a ratio (1:1, 1:2:1, 2:1, ...), several units of a random size.
            m.units = pick.between(1, 4);
            const Qty base = pick.between(1, 60);
            for (const std::size_t b : m.books) {
                m.legs.push_back(gens[b].leg(kLegIds + n, pick.between(1, 2) * base * m.units));
            }
            what_ran = to_string(m);
            const Qty fast_units = execute(fast, m);
            const Qty ref_units = execute(ref, m);
            if (fast_units != ref_units) {
                return fail(n, "units traded differ: " + std::to_string(fast_units) + " vs " +
                                   std::to_string(ref_units));
            }
            ++result.stats.multi_leg_orders;
            result.stats.multi_leg_full += ref_units == m.units;
            result.stats.multi_leg_partial += ref_units > 0 && ref_units < m.units;
        } else {
            const auto b = n_books == 1 ? std::size_t{0} : static_cast<std::size_t>(pick.below(n_books));
            const Command c = gens[b].next(ref[b]->order_count());
            what_ran = (n_books == 1 ? "" : "book " + std::to_string(b) + ": ") + to_string(c);
            apply(*fast[b], c);
            apply(*ref[b], c);
        }
        result.stats.commands = n;

        if (fast_events.events != ref_events.events) {
            return fail(n, "events differ\n  OrderBook:\n" + list_text(fast_events.events) +
                               "  ReferenceBook:\n" + list_text(ref_events.events));
        }
        count(ref_events.events, result.stats);
        fast_events.events.clear();
        ref_events.events.clear();

        for (std::size_t b = 0; b < n_books; ++b) {
            const OrderBook& f = *fast[b];
            const ReferenceBook& r = *ref[b];
            const std::string where = n_books == 1 ? "" : " (book " + std::to_string(b) + ")";
            if (f.best_bid() != r.best_bid() || f.best_ask() != r.best_ask()) {
                return fail(n, "best prices differ" + where + ": OrderBook " + price_text(f.best_bid()) +
                                   " / " + price_text(f.best_ask()) + ", ReferenceBook " +
                                   price_text(r.best_bid()) + " / " + price_text(r.best_ask()));
            }
            if (f.order_count() != r.order_count()) {
                return fail(n, "order counts differ" + where + ": " + std::to_string(f.order_count()) +
                                   " vs " + std::to_string(r.order_count()));
            }
            if (cfg.full_book_every != 0 && n % cfg.full_book_every == 0) {
                const std::vector<RestingOrder> book = r.snapshot();
                if (f.snapshot() != book) {
                    return fail(n, "books differ" + where + "\n  OrderBook:\n" + list_text(f.snapshot()) +
                                       "  ReferenceBook:\n" + list_text(book));
                }
                for (const RestingOrder& o : book) {
                    if (f.shown(o.id) != r.shown(o.id)) {
                        return fail(n, "order " + std::to_string(o.id) + where + " shows " +
                                           std::to_string(f.shown(o.id)) + " in OrderBook, " +
                                           std::to_string(r.shown(o.id)) + " in ReferenceBook");
                    }
                }
            }
            if (cfg.check_invariants) {
                std::string why;
                if (!f.check_invariants(&why)) {
                    return fail(n, "OrderBook invariant violated" + where + ": " + why);
                }
            }
            result.stats.max_book_size = std::max(result.stats.max_book_size, r.order_count());
        }

        if (n % 64 == 0) {
            // contains is O(1) on OrderBook; the books were just shown to agree.
            for (std::size_t b = 0; b < n_books; ++b) {
                gens[b].prune([&f = *fast[b]](OrderId id) { return f.contains(id); });
            }
        }
    }

    // Always finish with a full comparison, whatever full_book_every was.
    for (std::size_t b = 0; b < n_books; ++b) {
        if (fast[b]->snapshot() != ref[b]->snapshot()) {
            result.ok = false;
            result.message = "seed " + std::to_string(cfg.seed) + ": final books differ (book " +
                             std::to_string(b) + ")";
        }
    }
    return result;
}

} // namespace nse::testkit
