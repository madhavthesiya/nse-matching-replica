#include "feed/feed_builder.hpp"

#include "matching/order_book.hpp"
#include "mtbt/codec.hpp"

#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_set>

namespace nse::feed {

namespace {

using replay::EngineCommand;
using Op = EngineCommand::Op;

std::int32_t to_i32(std::int64_t v, const char* what) {
    if (v < std::numeric_limits<std::int32_t>::min() || v > std::numeric_limits<std::int32_t>::max()) {
        throw std::out_of_range(std::string("feed: ") + what + " does not fit the feed's INT field");
    }
    return static_cast<std::int32_t>(v);
}

class Builder final : public Listener {
public:
    explicit Builder(const FeedInput& in)
        : in_(in),
          shadow_(std::vector<std::int16_t>(in.stream_of_token.begin(), in.stream_of_token.end())) {
        const std::size_t n = in.token_of_symbol.size();
        if (in.ticks.size() != n || in.stream_of_token.size() != n + 1) {
            throw std::invalid_argument("feed: one tick size and one token per instrument, one stream per token");
        }
        for (const std::int32_t t : in.token_of_symbol) {
            if (t < 1 || static_cast<std::size_t>(t) > n) {
                throw std::invalid_argument("feed: tokens are 1..instruments");
            }
        }
        books_.reserve(n);
        for (std::size_t s = 0; s < n; ++s) {
            books_.push_back(std::make_unique<OrderBook>(*this, in.ticks[s]));
        }
        feed_.last_seq.assign(static_cast<std::size_t>(shadow_.stream_count()) + 1, 0);
        feed_.open_hash.assign(n, 0);
        feed_.open_orders.assign(n, 0);
        feed_.final_hash.assign(n, 0);
        feed_.final_orders.assign(n, 0);
    }

    Feed run() {
        for (const EngineCommand& c : in_.commands) {
            if (opening_ && c.op != Op::ResetBook && c.op != Op::InsertResting) {
                finish_opening();
            }
            if (c.op != Op::InsertResting) {
                in_resync_ = c.op == Op::ResetBook && !opening_;
            }
            stamp();
            symbol_ = c.symbol;
            touched_.clear();
            command(c);
            if (c.op != Op::EndEvent && c.op != Op::ResetBook) {
                reconcile();
            }
        }
        if (opening_) {
            finish_opening();
        }
        if (event_ != in_.event_times.size()) {
            throw std::invalid_argument("feed: fewer events in the log than event times");
        }
        for (SymbolId s = 0; s < books_.size(); ++s) {
            feed_.final_hash[s] = engine_hash(s);
            feed_.final_orders[s] = books_[s]->order_count();
        }
        return std::move(feed_);
    }

    // --- Listener: the engine reports fills and cancels while it matches ---------------

    void on_accepted(OrderId) override {}
    void on_rejected(OrderId, RejectReason) override {}
    void on_modified(OrderId, Price, Qty, bool) override {}

    void on_trade(const Trade& t) override {
        mtbt::TradeMsg m;
        m.type = mtbt::MsgType::Trade;
        m.timestamp = now_;
        m.buy_id = t.aggressor_side == Side::Buy ? t.aggressor_id : t.resting_id;
        m.sell_id = t.aggressor_side == Side::Buy ? t.resting_id : t.aggressor_id;
        m.token = token(symbol_);
        m.price = to_i32(t.price, "price");
        m.qty = to_i32(t.qty, "quantity");
        emit(m);
        touched_.push_back(t.aggressor_id);
        touched_.push_back(t.resting_id);
    }

    void on_cancelled(OrderId id, Qty, CancelReason) override {
        touched_.push_back(id);
        if (const auto o = shadow_.find(id)) { // a market remainder was never sent
            emit_order(mtbt::MsgType::CancelOrder, *o);
        }
    }

private:
    std::int32_t token(SymbolId s) const { return in_.token_of_symbol[s]; }

    void stamp() {
        if (opening_) {
            now_ = mtbt::jiffies_to_nanos(in_.open_time);
        } else if (event_ < in_.event_times.size()) {
            now_ = mtbt::jiffies_to_nanos(in_.event_times[event_]);
        } else if (!in_.event_times.empty()) {
            now_ = mtbt::jiffies_to_nanos(in_.event_times.back()); // a re-sync after the last event
        }
    }

    void command(const EngineCommand& c) {
        OrderBook& book = *books_[c.symbol];
        switch (c.op) {
        case Op::ResetBook:
            if (!opening_) {
                ++feed_.stats.resyncs;
                std::vector<BookOrder> held;
                shadow_.for_each_order(shadow_.stream_of(token(c.symbol)), [&](const BookOrder& o) {
                    if (o.token == token(c.symbol)) {
                        held.push_back(o);
                    }
                });
                for (const BookOrder& o : held) {
                    emit_order(mtbt::MsgType::CancelOrder, o);
                    ++feed_.stats.resync_cancels;
                }
            }
            books_[c.symbol] = std::make_unique<OrderBook>(*this, in_.ticks[c.symbol]);
            break;
        case Op::InsertResting: {
            if (book.insert_resting(c.id, c.side, c.price, c.qty, c.disclosed, c.shown) !=
                OrderBook::OracleResult::Ok) {
                throw std::invalid_argument("feed: the engine log inserts an order its book refuses");
            }
            emit_order(mtbt::MsgType::NewOrder, BookOrder{c.id, token(c.symbol), c.side,
                                                          to_i32(c.price, "price"),
                                                          to_i32(book.shown(c.id), "quantity")});
            ++(opening_ ? feed_.stats.opening_orders : in_resync_ ? feed_.stats.resync_orders
                                                                  : feed_.stats.reconcile_new);
            touched_.push_back(c.id);
            break;
        }
        case Op::Add:
            touched_.push_back(c.order.id);
            if (c.order.type == OrderType::Market ||
                std::binary_search(in_.unpublished.begin(), in_.unpublished.end(), c.order.id)) {
                ++feed_.stats.market_orders;
            } else {
                emit_order(mtbt::MsgType::NewOrder,
                           BookOrder{c.order.id, token(c.symbol), c.order.side, to_i32(c.order.price, "price"),
                                     to_i32(iceberg::shown(c.order.disclosed, c.order.qty), "quantity")});
            }
            book.add(c.order);
            break;
        case Op::Modify:
            touched_.push_back(c.id);
            if (const auto r = book.find(c.id)) {
                // Sent before the book acts on it: a modify that crosses trades next.
                emit_order(mtbt::MsgType::ModifyOrder,
                           BookOrder{c.id, token(c.symbol), r->side, to_i32(c.price, "price"),
                                     to_i32(iceberg::shown(c.disclosed, c.qty), "quantity")});
            }
            book.modify(c.id, c.price, c.qty, c.disclosed);
            break;
        case Op::Cancel:
            book.cancel(c.id); // on_cancelled sends the X
            break;
        case Op::AddLeg:
            // Multi-leg orders are F&O's, and the feed is CM-only (Stage-5 plan, section 3).
            throw std::invalid_argument("feed: the engine log has a multi-leg order (F&O)");
        case Op::RemoveResting:
            touched_.push_back(c.id);
            if (const auto o = shadow_.find(c.id)) {
                emit_order(mtbt::MsgType::CancelOrder, *o);
            }
            book.remove_resting(c.id);
            break;
        case Op::EndEvent:
            ++feed_.stats.events;
            if (shadow_.token_hash(token(c.symbol)) != engine_hash(c.symbol) ||
                shadow_.token_orders(token(c.symbol)) != book.order_count()) {
                ++feed_.stats.event_mismatches;
            }
            if (event_ >= in_.event_times.size()) {
                throw std::invalid_argument("feed: more events in the log than event times");
            }
            ++event_;
            break;
        }
    }

    // Closes any gap between the receiver's view and the engine's book for the orders the
    // last command touched.
    void reconcile() {
        std::sort(touched_.begin(), touched_.end());
        touched_.erase(std::unique(touched_.begin(), touched_.end()), touched_.end());
        const OrderBook& book = *books_[symbol_];
        for (const OrderId id : touched_) {
            const auto engine = book.find(id);
            const auto held = shadow_.find(id);
            if (held && held->token != token(symbol_)) {
                continue; // not this stock's order (not expected)
            }
            if (engine) {
                const BookOrder want{id, token(symbol_), engine->side, to_i32(engine->price, "price"),
                                     to_i32(book.shown(id), "quantity")};
                if (held && *held == want) {
                    continue;
                }
                const bool seen = published_.contains(id);
                emit_order(seen ? mtbt::MsgType::ModifyOrder : mtbt::MsgType::NewOrder, want);
                ++(seen ? feed_.stats.reconcile_modify : feed_.stats.reconcile_new);
            } else if (held) {
                emit_order(mtbt::MsgType::CancelOrder, *held);
                ++feed_.stats.reconcile_cancel;
            }
        }
    }

    void finish_opening() {
        opening_ = false;
        feed_.opening_messages = feed_.messages;
        for (SymbolId s = 0; s < books_.size(); ++s) {
            feed_.open_hash[s] = engine_hash(s);
            feed_.open_orders[s] = books_[s]->order_count();
            if (shadow_.token_hash(token(s)) != feed_.open_hash[s]) {
                ++feed_.stats.event_mismatches;
            }
        }
    }

    std::uint64_t engine_hash(SymbolId s) const {
        const OrderBook& book = *books_[s];
        std::uint64_t h = 0;
        for (const RestingOrder& r : book.snapshot()) {
            h += order_hash(BookOrder{r.id, token(s), r.side, to_i32(r.price, "price"),
                                      to_i32(book.shown(r.id), "quantity")});
        }
        return h;
    }

    void emit_order(mtbt::MsgType type, const BookOrder& o) {
        mtbt::OrderMsg m;
        m.type = type;
        m.timestamp = now_;
        m.order_id = o.id;
        m.token = o.token;
        m.side = o.side;
        m.price = o.price;
        m.qty = o.qty;
        emit(m);
        published_.insert(o.id);
    }

    template <class Msg>
    void emit(const Msg& m) {
        const std::int16_t stream = in_.stream_of_token[static_cast<std::size_t>(m.token)];
        const std::int32_t seq = ++feed_.last_seq[static_cast<std::size_t>(stream)];
        if constexpr (std::is_same_v<Msg, mtbt::OrderMsg>) {
            const auto bytes = mtbt::encode_order(stream, seq, m);
            feed_.packets.insert(feed_.packets.end(), bytes.begin(), bytes.end());
            ++(m.type == mtbt::MsgType::NewOrder      ? feed_.stats.new_orders
               : m.type == mtbt::MsgType::ModifyOrder ? feed_.stats.modifies
                                                      : feed_.stats.cancels);
            feed_.stats.max_order_id = std::max(feed_.stats.max_order_id, m.order_id);
        } else {
            const auto bytes = mtbt::encode_trade(stream, seq, m);
            feed_.packets.insert(feed_.packets.end(), bytes.begin(), bytes.end());
            ++feed_.stats.trades;
            feed_.stats.max_order_id = std::max({feed_.stats.max_order_id, m.buy_id, m.sell_id});
        }
        ++feed_.messages;
        shadow_.apply(m);
    }

    const FeedInput& in_;
    BookBuilder shadow_; // what a receiver holds after every message sent so far
    std::vector<std::unique_ptr<OrderBook>> books_;
    Feed feed_;
    std::unordered_set<OrderId> published_;
    std::vector<OrderId> touched_;
    SymbolId symbol_ = 0;
    std::size_t event_ = 0;
    mtbt::Nanos now_ = 0;
    bool opening_ = true;
    bool in_resync_ = false;
};

} // namespace

Feed build_feed(const FeedInput& input) {
    Builder builder(input);
    return builder.run();
}

} // namespace nse::feed
