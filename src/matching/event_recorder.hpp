#pragma once

// Records every event as a plain value, so tests can compare two event streams
// exactly (the differential tester) or against an expected list (unit tests).

#include "matching/api.hpp"

#include <iosfwd>
#include <string>
#include <vector>

namespace nse {

struct Event {
    enum class Kind : std::uint8_t { Accepted, Rejected, Trade, Cancelled, Modified };

    Kind kind = Kind::Accepted;
    OrderId id = 0;       // the order the event is about (the aggressor, for trades)
    OrderId other_id = 0; // the resting order, for trades
    Price price = 0;
    Qty qty = 0;
    std::uint8_t detail = 0; // reject/cancel reason, aggressor side, or kept_priority

    friend bool operator==(const Event&, const Event&) = default;

    static Event accepted(OrderId id);
    static Event rejected(OrderId id, RejectReason reason);
    static Event trade(OrderId aggressor, OrderId resting, Side aggressor_side, Price price,
                       Qty qty);
    static Event cancelled(OrderId id, Qty remaining, CancelReason reason);
    static Event modified(OrderId id, Price price, Qty qty, bool kept_priority);
};

std::string to_string(const Event& event);
std::ostream& operator<<(std::ostream& out, const Event& event);

std::string to_string(Side side);
std::string to_string(const RestingOrder& order);
std::ostream& operator<<(std::ostream& out, const RestingOrder& order);

class EventRecorder final : public Listener {
public:
    std::vector<Event> events;

    void on_accepted(OrderId id) override;
    void on_rejected(OrderId id, RejectReason reason) override;
    void on_trade(const Trade& trade) override;
    void on_cancelled(OrderId id, Qty remaining, CancelReason reason) override;
    void on_modified(OrderId id, Price price, Qty qty, bool kept_priority) override;
};

} // namespace nse
