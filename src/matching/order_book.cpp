// OrderBook = BasicOrderBook<Listener> (the virtual listener) is compiled once, here.
// The definitions are in order_book_impl.hpp.

#include "matching/order_book_impl.hpp"

namespace nse {

template class BasicOrderBook<Listener>;

} // namespace nse
