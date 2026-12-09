#include "matching/event_recorder.hpp"

#include <ostream>

namespace nse {

namespace {

const char* reject_name(std::uint8_t reason) {
    switch (static_cast<RejectReason>(reason)) {
    case RejectReason::NonPositiveQty:
        return "NonPositiveQty";
    case RejectReason::NonPositivePrice:
        return "NonPositivePrice";
    case RejectReason::OffTick:
        return "OffTick";
    case RejectReason::DuplicateId:
        return "DuplicateId";
    case RejectReason::UnknownId:
        return "UnknownId";
    case RejectReason::NegativeDisclosedQty:
        return "NegativeDisclosedQty";
    }
    return "?";
}

const char* cancel_name(std::uint8_t reason) {
    switch (static_cast<CancelReason>(reason)) {
    case CancelReason::User:
        return "User";
    case CancelReason::IocRemainder:
        return "IocRemainder";
    case CancelReason::MarketRemainder:
        return "MarketRemainder";
    }
    return "?";
}

} // namespace

Event Event::accepted(OrderId id) {
    Event e;
    e.kind = Kind::Accepted;
    e.id = id;
    return e;
}

Event Event::rejected(OrderId id, RejectReason reason) {
    Event e;
    e.kind = Kind::Rejected;
    e.id = id;
    e.detail = static_cast<std::uint8_t>(reason);
    return e;
}

Event Event::trade(OrderId aggressor, OrderId resting, Side aggressor_side, Price price,
                   Qty qty) {
    Event e;
    e.kind = Kind::Trade;
    e.id = aggressor;
    e.other_id = resting;
    e.price = price;
    e.qty = qty;
    e.detail = static_cast<std::uint8_t>(aggressor_side);
    return e;
}

Event Event::cancelled(OrderId id, Qty remaining, CancelReason reason) {
    Event e;
    e.kind = Kind::Cancelled;
    e.id = id;
    e.qty = remaining;
    e.detail = static_cast<std::uint8_t>(reason);
    return e;
}

Event Event::modified(OrderId id, Price price, Qty qty, bool kept_priority) {
    Event e;
    e.kind = Kind::Modified;
    e.id = id;
    e.price = price;
    e.qty = qty;
    e.detail = kept_priority ? 1 : 0;
    return e;
}

std::string to_string(Side side) { return side == Side::Buy ? "buy" : "sell"; }

std::string to_string(const Event& e) {
    const std::string id = std::to_string(e.id);
    switch (e.kind) {
    case Event::Kind::Accepted:
        return "accepted(" + id + ")";
    case Event::Kind::Rejected:
        return "rejected(" + id + ", " + reject_name(e.detail) + ")";
    case Event::Kind::Trade:
        return "trade(aggressor " + id + " " + to_string(static_cast<Side>(e.detail)) +
               ", resting " + std::to_string(e.other_id) + ", " + std::to_string(e.qty) + "@" +
               std::to_string(e.price) + ")";
    case Event::Kind::Cancelled:
        return "cancelled(" + id + ", " + std::to_string(e.qty) + " left, " +
               cancel_name(e.detail) + ")";
    case Event::Kind::Modified:
        return "modified(" + id + ", " + std::to_string(e.qty) + "@" + std::to_string(e.price) +
               (e.detail != 0 ? ", kept priority)" : ", lost priority)");
    }
    return "?";
}

std::ostream& operator<<(std::ostream& out, const Event& event) {
    return out << to_string(event);
}

std::string to_string(const RestingOrder& o) {
    return to_string(o.side) + " " + std::to_string(o.id) + " " + std::to_string(o.qty) + "@" +
           std::to_string(o.price);
}

std::ostream& operator<<(std::ostream& out, const RestingOrder& order) {
    return out << to_string(order);
}

void EventRecorder::on_accepted(OrderId id) { events.push_back(Event::accepted(id)); }

void EventRecorder::on_rejected(OrderId id, RejectReason reason) {
    events.push_back(Event::rejected(id, reason));
}

void EventRecorder::on_trade(const Trade& t) {
    events.push_back(Event::trade(t.aggressor_id, t.resting_id, t.aggressor_side, t.price, t.qty));
}

void EventRecorder::on_cancelled(OrderId id, Qty remaining, CancelReason reason) {
    events.push_back(Event::cancelled(id, remaining, reason));
}

void EventRecorder::on_modified(OrderId id, Price price, Qty qty, bool kept_priority) {
    events.push_back(Event::modified(id, price, qty, kept_priority));
}

} // namespace nse
