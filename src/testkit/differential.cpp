#include "testkit/differential.hpp"

#include "matching/event_recorder.hpp"
#include "matching/order_book.hpp"
#include "matching/reference_book.hpp"

#include <algorithm>
#include <optional>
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

} // namespace

DiffResult run_differential(const DiffConfig& cfg) {
    DiffResult result;
    EventRecorder fast_events;
    EventRecorder ref_events;
    OrderBook fast(fast_events, cfg.generator.tick);
    ReferenceBook ref(ref_events, cfg.generator.tick);
    OrderGenerator gen(cfg.seed, cfg.generator);

    const auto fail = [&](std::uint64_t n, const Command& c, const std::string& what) {
        result.ok = false;
        result.message = "seed " + std::to_string(cfg.seed) + ", command #" + std::to_string(n) +
                         " (" + to_string(c) + "): " + what;
        return result;
    };

    for (std::uint64_t n = 1; n <= cfg.commands; ++n) {
        const Command c = gen.next(ref.order_count());
        apply(fast, c);
        apply(ref, c);
        result.stats.commands = n;

        if (fast_events.events != ref_events.events) {
            return fail(n, c,
                        "events differ\n  OrderBook:\n" + list_text(fast_events.events) +
                            "  ReferenceBook:\n" + list_text(ref_events.events));
        }
        count(ref_events.events, result.stats);
        fast_events.events.clear();
        ref_events.events.clear();

        if (fast.best_bid() != ref.best_bid() || fast.best_ask() != ref.best_ask()) {
            return fail(n, c,
                        "best prices differ: OrderBook " + price_text(fast.best_bid()) + " / " +
                            price_text(fast.best_ask()) + ", ReferenceBook " +
                            price_text(ref.best_bid()) + " / " + price_text(ref.best_ask()));
        }
        if (fast.order_count() != ref.order_count()) {
            return fail(n, c,
                        "order counts differ: " + std::to_string(fast.order_count()) + " vs " +
                            std::to_string(ref.order_count()));
        }
        if (cfg.full_book_every != 0 && n % cfg.full_book_every == 0) {
            const std::vector<RestingOrder> book = ref.snapshot();
            if (fast.snapshot() != book) {
                return fail(n, c,
                            "books differ\n  OrderBook:\n" + list_text(fast.snapshot()) +
                                "  ReferenceBook:\n" + list_text(book));
            }
            for (const RestingOrder& o : book) {
                if (fast.shown(o.id) != ref.shown(o.id)) {
                    return fail(n, c,
                                "order " + std::to_string(o.id) + " shows " +
                                    std::to_string(fast.shown(o.id)) + " in OrderBook, " +
                                    std::to_string(ref.shown(o.id)) + " in ReferenceBook");
                }
            }
        }
        if (cfg.check_invariants) {
            std::string why;
            if (!fast.check_invariants(&why)) {
                return fail(n, c, "OrderBook invariant violated: " + why);
            }
        }
        result.stats.max_book_size = std::max(result.stats.max_book_size, ref.order_count());

        if (n % 64 == 0) {
            // fast.contains is O(1); the books were just shown to agree.
            gen.prune([&fast](OrderId id) { return fast.contains(id); });
        }
    }

    // Always finish with a full comparison, whatever full_book_every was.
    if (fast.snapshot() != ref.snapshot()) {
        result.ok = false;
        result.message = "seed " + std::to_string(cfg.seed) + ": final books differ";
    }
    return result;
}

} // namespace nse::testkit
