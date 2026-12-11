// What goes into the matching engine and what comes out. Both structs are written to
// disk and compared byte for byte between builds, so every byte is accounted for and
// nothing in them depends on when or where the engine ran.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace me {

enum class Side : uint8_t { Buy, Sell };
enum class OrderType : uint8_t { Limit, Market };
enum class Action : uint8_t { New, Cancel, Modify };

struct Command {
    uint64_t id = 0;
    int64_t price_paise = 0;    // whole paise: exact, unlike a float. Ignored for Market
    int64_t qty = 0;
    int64_t ts_ns = 0;          // supplied by the caller; the engine never reads a clock
    Action action = Action::New;
    Side side = Side::Buy;
    OrderType type = OrderType::Limit;
    uint8_t pad[5] = {};
};
static_assert(sizeof(Command) == 40);

enum class EventKind : uint8_t { Accepted = 1, Trade, Cancelled, Modified, Rejected };
enum class Reason : uint8_t { None, BadQty, BadTick, OutOfBand, DuplicateId, UnknownId, BookFull, Unfilled };

struct Event {
    uint64_t seq = 0;
    uint64_t order_id = 0;      // the order this command was about; for trades, the taker
    uint64_t maker_id = 0;      // trades only
    int64_t price_paise = 0;
    int64_t qty = 0;
    EventKind kind{};
    Side side{};
    Reason reason = Reason::None;
    uint8_t pad[5] = {};
};
static_assert(sizeof(Event) == 48);

}  // namespace me
