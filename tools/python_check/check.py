#!/usr/bin/env python3
"""Independent check (plan section 10.5).

A second, deliberately slow and simple implementation of the replication, written from
the rule notes in docs/ rather than from the C++ code. It shares nothing with the C++:
its own file parser, its own auction, its own carry-over, its own order book and matching.
For each chosen instrument it checks:

  1. auction: our price, volume and fill list against NSE's auction trades;
  2. the 09:15 book after carry-over;
  3. continuous trading to the end of the sample, trade by trade, against NSE's trades;

and that each result also equals the C++ engine's, through the golden files in
tests/golden/ (same FNV-1a hashes, computed here independently).

Usage: check.py [--data-dir DIR] [--golden DIR] [--all] [INSTRUMENT ...]
       check.py --segment fo [--data-dir DIR] [--golden DIR] [CONTRACT ...]
INSTRUMENT is SYMBOL-SERIES, e.g. ACC-EQ. --all checks every instrument in the golden
files: every auction, every non-empty 09:15 book, every instrument with NSE trades.
--segment fo replays the whole F&O sample (every contract at once, since a multi-leg order
spans several) and checks every contract's trades and every book at the window's end;
CONTRACT names, if given, limit the contracts whose trades are reported (the books are always
all checked). Standard library only.
"""

import argparse
import csv
import os
import sys
from collections import defaultdict
from math import gcd

BUY, SELL = 0, 1  # the C++ Side enum values, used in the book hash
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
MASK64 = (1 << 64) - 1
STP_WINDOW = 20  # jiffies: NSE cancels a self-trade's resting side within this
NSE_TRADE_LAG = 300  # jiffies: an event's fills come at most this long after it
TRADE_HORIZON = 20  # jiffies past the cut: docs/rules/trade-timestamps.md (first fill <= 6)
PROTECTION_PCT = 3  # docs/rules/market-price-protection.md
PROTECTION_MIN = 50  # paise

DEFAULT_INSTRUMENTS = ["ACC-EQ", "BAJFINANCE-EQ", "CPSEETF-EQ", "BHARTIARTL-EQ", "AXISBANK-EQ"]


def fnv(h, value):
    for i in range(8):
        h ^= (value >> (8 * i)) & 0xFF
        h = (h * FNV_PRIME) & MASK64
    return h


def fnv_all(values_list):
    h = FNV_OFFSET
    for values in values_list:
        for v in values:
            h = fnv(h, v)
    return h


# ----------------------------------------------------------------------------- files
# docs/data-format.md: fixed-width records, offsets from 0.

class Ev:
    __slots__ = ("session", "id", "t", "side", "act", "inst", "dq", "qty", "price", "trig", "mkt", "sl", "ioc")


class Tr:
    __slots__ = ("session", "tid", "t", "inst", "price", "qty", "buy", "sell")


def symbol(raw):
    return raw.lstrip("b")  # padded on the left with 'b'; real symbols are upper case


def load(data_dir):
    cm = os.path.join(data_dir, "raw", "cm", "CM segment")
    orders, trades = [], []
    with open(os.path.join(cm, "CASH_Orders_DDMMYYYY.txt")) as f:
        for line in f:
            if "NSETEST" in line[38:48]:
                continue
            e = Ev()
            e.session = line[0:2]
            e.id = int(line[6:22])
            e.t = int(line[22:36])
            e.side = BUY if line[36] == "B" else SELL
            e.act = line[37]
            e.inst = symbol(line[38:48]) + "-" + line[48:50]
            e.dq = int(line[50:58])
            e.qty = int(line[58:66])
            e.price = int(line[66:74])
            e.trig = int(line[74:82])
            e.mkt = line[82] == "Y"
            e.sl = line[83] == "Y"
            e.ioc = line[84] == "Y"
            orders.append(e)
    with open(os.path.join(cm, "CASH_Trades_DDMMYYYY.txt")) as f:
        for line in f:
            if "NSETEST" in line[36:46]:
                continue
            t = Tr()
            t.session = line[0:2]
            t.tid = int(line[6:22])
            t.t = int(line[22:36])
            t.inst = symbol(line[36:46]) + "-" + line[46:48]
            t.price = int(line[48:56])
            t.qty = int(line[56:64])
            t.buy = int(line[64:80])
            t.sell = int(line[82:98])
            trades.append(t)
    prev_close = {}
    bhav_dir = os.path.join(data_dir, "raw", "bhavcopy")
    for name in os.listdir(bhav_dir):
        if name.endswith(".csv"):
            with open(os.path.join(bhav_dir, name)) as f:
                for row in csv.DictReader(f):
                    prev_close[row["SYMBOL"] + "-" + row["SERIES"]] = round(float(row["PREVCLOSE"]) * 100)
    return orders, trades, prev_close


def read_golden(golden_dir):
    out = {}
    for name in ("auction", "book-0915", "mode-m"):
        path = os.path.join(golden_dir, name + ".csv")
        with open(path) as f:
            out[name] = {row["instrument"]: row for row in csv.DictReader(f)}
    return out


# ----------------------------------------------------------------------------- auction
# docs/rules/auction-allocation.md and the pre-open FAQ's price rule.

def equilibrium(book, prev_close):
    """book: list of dicts with side, market, price, qty. Returns (price, volume) or None."""
    prices = sorted({o["price"] for o in book if not o["market"]})
    best = None
    for p in prices:
        demand = sum(o["qty"] for o in book if o["side"] == BUY and (o["market"] or o["price"] >= p))
        supply = sum(o["qty"] for o in book if o["side"] == SELL and (o["market"] or o["price"] <= p))
        vol = min(demand, supply)
        if vol == 0:
            continue
        key = (vol, -abs(demand - supply))
        if best is None or key > best[0]:
            best = (key, [p])
        elif key == best[0]:
            best[1].append(p)
    if best is None:
        return None
    tied = best[1]
    if len(tied) == 1:
        price = tied[0]
    else:
        dist = min(abs(p - prev_close) for p in tied)
        closest = [p for p in tied if abs(p - prev_close) == dist]
        price = prev_close if len(closest) == 2 else closest[0]  # exactly midway: the previous close
    return price, best[0][0]


def allocate(book, price, volume):
    """Fills (buy, sell, qty): limits by price then time, market orders last (by time)."""
    def queue(side):
        if side == BUY:
            lim = sorted((o for o in book if o["side"] == BUY and not o["market"] and o["price"] >= price),
                         key=lambda o: (-o["price"], o["prio"]))
        else:
            lim = sorted((o for o in book if o["side"] == SELL and not o["market"] and o["price"] <= price),
                         key=lambda o: (o["price"], o["prio"]))
        mkt = sorted((o for o in book if o["side"] == side and o["market"]), key=lambda o: o["prio"])
        return [[o["id"], o["qty"]] for o in lim + mkt]

    buys, sells = queue(BUY), queue(SELL)
    fills, left, i, j = [], volume, 0, 0
    while left > 0:
        q = min(buys[i][1], sells[j][1], left)
        fills.append((buys[i][0], sells[j][0], q))
        buys[i][1] -= q
        sells[j][1] -= q
        left -= q
        if buys[i][1] == 0:
            i += 1
        if sells[j][1] == 0:
            j += 1
    return fills


# ----------------------------------------------------------------------------- book
# docs/matching-rules.md (price-time priority) and docs/rules/disclosed-quantity.md.

def shown_of(slice_, remaining):
    return slice_ if 0 < slice_ < remaining else remaining


def is_iceberg(dq, qty):
    return 0 < dq < qty


class Order:
    __slots__ = ("id", "side", "price", "qty", "dq", "shown")

    def __init__(self, id_, side, price, qty, dq, shown):
        self.id, self.side, self.price, self.qty, self.dq, self.shown = id_, side, price, qty, dq, shown


class Book:
    def __init__(self):
        self.levels = (defaultdict(list), defaultdict(list))  # side -> price -> FIFO list
        self.orders = {}

    def prices(self, side):
        return sorted(self.levels[side], reverse=(side == BUY))

    def best(self, side):
        lv = self.levels[side]
        return (max(lv) if side == BUY else min(lv)) if lv else None

    def rest(self, o):
        self.levels[o.side][o.price].append(o)
        self.orders[o.id] = o

    def remove(self, id_):
        o = self.orders.pop(id_)
        level = self.levels[o.side][o.price]
        level.remove(o)
        if not level:
            del self.levels[o.side][o.price]
        return o

    def in_priority(self, side):
        for p in self.prices(side):
            yield from list(self.levels[side][p])

    def match(self, side, limit, qty, dq, slice_):
        """An incoming order; limit None = no limit. Returns (fills, qty left, slice left)."""
        fills = []
        opp = 1 - side
        while qty > 0:
            p = self.best(opp)
            if p is None or (limit is not None and (p > limit if side == BUY else p < limit)):
                break
            level = self.levels[opp][p]
            r = level[0]
            avail = r.qty if len(level) == 1 else r.shown  # alone at its price: all of it
            fill = min(qty, avail)
            fills.append((r.id, fill, p))
            qty -= fill
            r.qty -= fill
            if dq:
                slice_ = dq if fill >= slice_ else slice_ - fill
            if r.qty == 0:
                self.remove(r.id)
            elif fill >= r.shown:  # slice used up: a full new one, at the back
                r.shown = shown_of(r.dq, r.qty)
                level.pop(0)
                level.append(r)
            else:
                r.shown -= fill
        return fills, qty, slice_

    def snapshot_hash(self):
        values = []
        for side in (BUY, SELL):
            for o in self.in_priority(side):
                values.append((side, o.price, o.id, o.qty))
        return len(values), fnv_all(values)


# ----------------------------------------------------------------------------- replay

class Replay:
    def __init__(self, inst, events, nse_trades, all_trades, prev_close, window_end, cancel_time):
        self.inst = inst
        self.events = events
        self.prev_close = prev_close
        self.window_end = window_end
        self.cancel_time = cancel_time
        self.tick = 5 if all(e.price % 5 == 0 for e in events) and all(t.price % 5 == 0 for t in all_trades) else 1
        self.trade_times = sorted((t.t, t.price) for t in all_trades)  # LTP lookups (auction included)
        self.nse_rm = [t for t in nse_trades if t.session == "RM"]
        self.nse_po = [t for t in nse_trades if t.session == "PO"]
        self.nse_traded_at = defaultdict(list)  # order id -> NSE trade times
        for t in self.nse_rm:
            self.nse_traded_at[t.buy].append(t.t)
            self.nse_traded_at[t.sell].append(t.t)
        self.ours = []  # (buy, sell, price, qty)
        self.event_starts = []  # len(self.ours) when each regular-market event began
        self.book = Book()
        self.parked_sl = {}
        self.now = 0

    # ---- pre-open, auction, carry-over

    def pre_open(self):
        po = [e for e in self.events if e.session == "PO"]
        auction_t = self.nse_po[0].t if self.nse_po else None
        live = {}

        def apply(e):
            if e.act == "1":
                live[e.id] = {"id": e.id, "side": e.side, "market": e.mkt or e.price == 0, "price": e.price,
                              "qty": e.qty, "prio": e.t}
            elif e.act == "4" and e.id in live:
                o = live[e.id]
                if e.price != o["price"] or e.qty > o["qty"]:
                    o["prio"] = e.t  # a new price or more quantity loses priority
                o.update(price=e.price, qty=e.qty, market=e.mkt or e.price == 0)
            elif e.act == "3":
                live.pop(e.id, None)

        before = [e for e in po if auction_t is None or e.t < auction_t]
        after = [e for e in po if auction_t is not None and e.t >= auction_t]
        for e in before:
            apply(e)
        result = {"price": 0, "volume": 0, "fills": []}
        if auction_t is not None:
            eq = equilibrium(list(live.values()), self.prev_close)
            if eq:
                price, volume = eq
                fills = allocate(list(live.values()), price, volume)
                result = {"price": price, "volume": volume, "fills": fills}
                for b, s, q in fills:
                    for oid in (b, s):
                        live[oid]["qty"] -= q
                        if live[oid]["qty"] == 0:
                            del live[oid]
        for e in after:  # NSE's conversion of unfilled market orders, and any later edits
            apply(e)
        # Carry-over: survivors enter the book in priority order (pre-open DQ is always 0).
        still_market = [o for o in live.values() if o["market"]]
        for o in sorted(live.values(), key=lambda o: o["prio"]):
            if not o["market"]:
                self.book.rest(Order(o["id"], o["side"], o["price"], o["qty"], 0, o["qty"]))
        return result, len(still_market)

    # ---- regular market

    def ltp(self):
        last = None
        for t, p in self.trade_times:
            if t >= self.now:
                break
            last = p
        return last if last is not None else self.prev_close

    def band(self, side):
        ltp = self.ltp()
        if side == BUY:
            cap = max(ltp * (100 + PROTECTION_PCT) // 100, ltp + PROTECTION_MIN)
            return cap - cap % self.tick
        floor = min(-(-ltp * (100 - PROTECTION_PCT) // 100), ltp - PROTECTION_MIN)
        return max(self.tick, -(-floor // self.tick) * self.tick)

    def self_trade_walk(self, side, limit, qty):
        """docs/rules/self-trade-prevention.md: skip (remove) resting orders NSE cancels
        within the window without trading them; count the rest at their full quantity."""
        for o in self.book.in_priority(1 - side):
            if qty <= 0:
                break
            if limit is not None and (o.price > limit if side == BUY else o.price < limit):
                break
            c = self.cancel_time.get(o.id)
            traded = any(self.now <= t <= self.now + NSE_TRADE_LAG for t in self.nse_traded_at.get(o.id, ()))
            if c is not None and self.now <= c <= self.now + STP_WINDOW and not traded:
                self.book.remove(o.id)
            else:
                qty -= o.qty

    def record(self, id_, side, fills):
        for rid, q, p in fills:
            self.ours.append((id_, rid, p, q) if side == BUY else (rid, id_, p, q))

    def submit(self, id_, side, market, ioc, price, qty, dq, slice_=None):
        market_day = market and not ioc
        limit = price
        if market:
            limit, ioc = self.band(side), True
        self.self_trade_walk(side, limit, qty)
        slice_ = dq if slice_ is None else slice_
        fills, left, slice_ = self.book.match(side, limit, qty, dq, slice_)
        self.record(id_, side, fills)
        if left <= 0:
            return
        if not ioc:
            self.book.rest(Order(id_, side, limit, left, dq, shown_of(slice_ if dq else 0, left)))
        elif market_day and self.book.best(1 - side) is None:
            best = self.book.best(side)
            at = best if best is not None else self.ltp()
            self.book.rest(Order(id_, side, at, left, dq, shown_of(dq, left)))

    def modify(self, e):
        o = self.book.orders[e.id]
        if e.mkt or e.price == 0:
            self.book.remove(e.id)
            self.submit(e.id, e.side, True, False, 0, e.qty, e.dq)
            return
        new_iceberg = is_iceberg(e.dq, e.qty)
        keeps_slice = o.shown < o.qty and new_iceberg and e.dq == o.dq
        if e.price == o.price and e.qty <= o.qty:  # keeps its place
            o.qty, o.dq = e.qty, e.dq
            o.shown = min(o.shown, e.dq, e.qty) if new_iceberg else e.qty
            return
        self.book.remove(e.id)
        self.submit(e.id, e.side, False, False, e.price, e.qty, e.dq if new_iceberg else 0,
                    slice_=(o.shown if keeps_slice else e.dq) if new_iceberg else 0)

    def regular(self):
        for e in self.events:
            if e.session != "RM" or e.t >= self.window_end:
                continue
            self.now = e.t
            self.event_starts.append(len(self.ours))
            if e.act == "1":
                if e.id in self.parked_sl:  # NSE repeats the entry record when a stop-loss triggers
                    p = self.parked_sl.pop(e.id)
                    self.submit(e.id, p.side, p.mkt or p.price == 0, p.ioc, p.price, p.qty, self.dq_of(p))
                elif e.sl:
                    self.parked_sl[e.id] = e
                else:
                    self.submit(e.id, e.side, e.mkt or e.price == 0, e.ioc, e.price, e.qty, self.dq_of(e))
            elif e.act == "4":
                if e.id in self.book.orders:
                    self.modify(e)
                elif e.id in self.parked_sl:
                    if not e.sl:  # the modify drops the trigger
                        del self.parked_sl[e.id]
                        self.submit(e.id, e.side, e.mkt or e.price == 0, e.ioc, e.price, e.qty, self.dq_of(e))
                    else:
                        self.parked_sl[e.id] = e
            elif e.act == "3":
                if e.id in self.book.orders:
                    self.book.remove(e.id)
                else:
                    self.parked_sl.pop(e.id, None)

    @staticmethod
    def dq_of(e):
        return e.dq if is_iceberg(e.dq, e.qty) else 0


def nse_window_trades(replay, order_times):
    """NSE's regular-market trades caused by events before the cut. The order file stops at
    window_end but the trade file goes on, so a trade counts only if:
      - the later of its two orders' last entry/modify before it comes before window_end;
      - and it comes at most TRADE_HORIZON jiffies after window_end, unless it continues a
        sweep already counted (the same order, the next jiffy): a later trade may have been
        caused by an event the file no longer holds."""
    out, last = [], None
    for t in sorted(replay.nse_rm, key=lambda t: (t.t, t.tid)):
        cause = max(max((x for x in order_times.get(oid, ()) if x <= t.t), default=0) for oid in (t.buy, t.sell))
        if not (0 < cause < replay.window_end and t.buy in order_times and t.sell in order_times):
            continue
        sweep_tail = last is not None and t.t - last.t <= 1 and (t.buy in (last.buy, last.sell) or
                                                                  t.sell in (last.buy, last.sell))
        if t.t <= replay.window_end + TRADE_HORIZON or sweep_tail:
            out.append((t.buy, t.sell, t.price, t.qty))
            last = t
    return out


# ----------------------------------------------------------------------------- F&O
# docs/data-format.md (F&O records and facts) and docs/rules/multi-leg-orders.md. The F&O
# books start empty at 09:15; the disclosed field is not an iceberg; spread orders stay out
# of the books; no market price band; a 2-leg or 3-leg order trades the same number of
# whole-lot units on every leg, the most every leg's book can fill.

class FoEv:
    __slots__ = ("session", "id", "t", "side", "act", "inst", "under", "qty", "price", "mkt", "sl", "ioc", "comb")


class FoTr(Tr):
    __slots__ = ("under",)


def load_fo(data_dir):
    fo = os.path.join(data_dir, "raw", "fo", "FAO")
    orders, trades = [], []

    def contract(line, at):
        # underlying, instrument, expiry, strike (paise), option type
        return (symbol(line[at:at + 10]), line[at + 10:at + 16], line[at + 16:at + 25], int(line[at + 25:at + 33]),
                line[at + 33:at + 35])

    with open(os.path.join(fo, "FAO_Orders_DDMMYYYY_XX.txt")) as f:
        for line in f:
            if "NSETEST" in line[38:48]:
                continue
            e = FoEv()
            e.session = line[0:2]
            e.id = int(line[6:22])
            e.t = int(line[22:36])
            e.side = BUY if line[36] == "B" else SELL
            e.act = line[37]
            c = contract(line, 38)
            e.under = c[0]
            e.inst = "-".join(str(x) for x in c)
            e.qty = int(line[81:89])
            e.price = int(line[89:97])
            e.mkt = line[105] == "Y"
            e.sl = line[106] == "Y"
            e.ioc = line[107] == "Y"
            e.comb = line[108]
            orders.append(e)
    with open(os.path.join(fo, "FAO_Trades_DDMMYYYY_XX.txt")) as f:
        for line in f:
            if "NSETEST" in line[37:47]:
                continue
            t = FoTr()
            t.session = line[0:2]
            t.tid = int(line[6:23])
            t.t = int(line[23:37])
            c = contract(line, 37)
            t.under = c[0]
            t.inst = "-".join(str(x) for x in c)
            t.price = int(line[72:80])
            t.qty = int(line[80:88])
            t.buy = int(line[88:104])
            t.sell = int(line[106:122])
            trades.append(t)
    return orders, trades


def read_fo_golden(golden_dir):
    out = {}
    for name in ("fo-mode-m", "fo-book-end"):
        with open(os.path.join(golden_dir, name + ".csv")) as f:
            out[name] = {row["instrument"]: row for row in csv.DictReader(f)}
    return out


class FoReplay:
    """Every F&O contract at once, in file order: a multi-leg order spans 2 or 3 contracts."""

    def __init__(self, orders, trades):
        self.orders = orders
        self.window_end = max(e.t for e in orders if e.session == "RM")
        self.books = defaultdict(Book)
        self.ours = defaultdict(list)  # contract -> (buy, sell, price, qty)
        self.parked_sl = {}
        self.share = {}  # (id, contract) -> what this leg may trade, set at the order's first leg
        self.now = 0
        # An order is classified by its first record (docs/data-format.md).
        self.kind = {}
        for e in orders:
            self.kind.setdefault((e.id, e.inst), e.comb)
        # Lot per underlying: the gcd of all its quantities (docs/data-format.md, fact 1).
        self.lot = defaultdict(int)
        for x in list(orders) + list(trades):
            self.lot[x.under] = gcd(self.lot[x.under], x.qty)
        self.cancel_time = {}
        for e in orders:
            if e.act == "3":
                self.cancel_time.setdefault((e.id, e.inst), e.t)
        self.nse_traded_at = defaultdict(list)
        for t in trades:
            self.nse_traded_at[(t.buy, t.inst)].append(t.t)
            self.nse_traded_at[(t.sell, t.inst)].append(t.t)

    def self_trade_walk(self, book, inst, side, limit, qty):
        """As in CM (docs/rules/self-trade-prevention.md), per contract."""
        for o in book.in_priority(1 - side):
            if qty <= 0:
                break
            if limit is not None and (o.price > limit if side == BUY else o.price < limit):
                break
            c = self.cancel_time.get((o.id, inst))
            traded = any(self.now <= t <= self.now + NSE_TRADE_LAG for t in self.nse_traded_at.get((o.id, inst), ()))
            if c is not None and self.now <= c <= self.now + STP_WINDOW and not traded:
                book.remove(o.id)
            else:
                qty -= o.qty

    def record(self, inst, id_, side, fills):
        for rid, q, p in fills:
            self.ours[inst].append((id_, rid, p, q) if side == BUY else (rid, id_, p, q))

    def submit(self, inst, id_, side, market, ioc, price, qty):
        book = self.books[inst]
        limit = None if market else price  # no market band in F&O
        ioc = ioc or market
        self.self_trade_walk(book, inst, side, limit, qty)
        fills, left, _ = book.match(side, limit, qty, 0, 0)
        self.record(inst, id_, side, fills)
        if left > 0 and not ioc:
            book.rest(Order(id_, side, limit, left, 0, left))

    @staticmethod
    def fillable(book, side, limit, qty):
        """What an order would trade now: all of every opposite order its limit reaches."""
        total = 0
        for o in book.in_priority(1 - side):
            if limit is not None and (o.price > limit if side == BUY else o.price < limit):
                break
            total += o.qty
        return min(total, qty)

    def plan_multi_leg(self, i):
        first = self.orders[i]
        legs = []
        for e in self.orders[i:]:
            if (e.id != first.id or e.t != first.t or e.act != "1" or e.session != "RM" or
                    self.kind[(e.id, e.inst)] not in "23"):
                break
            legs.append(e)
        g, lot = 0, 0
        for e in legs:
            g = gcd(g, e.qty)
            lot = gcd(lot, self.lot[e.under])
        units = g // lot if lot > 0 and g % lot == 0 else 0
        done = units
        if len({e.inst for e in legs}) != len(legs):
            done = 0  # two legs in one book: never seen in the sample
        for e in legs:
            if units == 0:
                break
            limit = None if e.mkt else e.price
            done = min(done, self.fillable(self.books[e.inst], e.side, limit, e.qty) // (e.qty // units))
        for e in legs:
            self.share[(e.id, e.inst)] = done * (e.qty // units) if units else 0

    def leg(self, i, e):
        key = (e.id, e.inst)
        if key not in self.share:
            self.plan_multi_leg(i)
        share = self.share.pop(key)
        fills, _, _ = self.books[e.inst].match(e.side, None if e.mkt else e.price, share, 0, 0)
        self.record(e.inst, e.id, e.side, fills)  # the rest of the leg is cancelled

    def modify(self, e):
        book = self.books[e.inst]
        o = book.orders[e.id]
        if e.mkt or e.price == 0:
            book.remove(e.id)
            self.submit(e.inst, e.id, e.side, True, False, 0, e.qty)
            return
        if e.price == o.price and e.qty <= o.qty:  # keeps its place
            o.qty = o.shown = e.qty
            return
        book.remove(e.id)
        self.submit(e.inst, e.id, e.side, False, False, e.price, e.qty)

    def run(self):
        for i, e in enumerate(self.orders):
            if e.session != "RM" or e.t >= self.window_end:
                continue
            key = (e.id, e.inst)
            if self.kind[key] == "S":
                continue  # spread orders: NSE's separate spread book
            self.now = e.t
            book = self.books[e.inst]
            if e.act == "1":
                if self.kind[key] in "23":
                    self.leg(i, e)
                elif key in self.parked_sl:  # NSE repeats the entry record when a stop-loss triggers
                    p = self.parked_sl.pop(key)
                    self.submit(e.inst, e.id, p.side, p.mkt or p.price == 0, p.ioc, p.price, p.qty)
                elif e.sl:
                    self.parked_sl[key] = e
                else:
                    self.submit(e.inst, e.id, e.side, e.mkt or e.price == 0, e.ioc, e.price, e.qty)
            elif e.act == "4":
                if e.id in book.orders:
                    self.modify(e)
                elif key in self.parked_sl:
                    if not e.sl:  # the modify drops the trigger
                        del self.parked_sl[key]
                        self.submit(e.inst, e.id, e.side, e.mkt or e.price == 0, e.ioc, e.price, e.qty)
                    else:
                        self.parked_sl[key] = e
            elif e.act == "3":
                if e.id in book.orders:
                    book.remove(e.id)
                else:
                    self.parked_sl.pop(key, None)

    def nse_window_trades(self, trades):
        """NSE's trades caused by events before the cut, per contract. F&O stamps a trade
        with the jiffy of the event that caused it (docs/data-format.md), so a trade counts
        when both orders have an event at or before it, the later of them before the cut."""
        times = defaultdict(list)
        for e in self.orders:
            if e.act in "14":
                times[(e.id, e.inst)].append(e.t)
        out = defaultdict(list)
        for t in sorted(trades, key=lambda t: (t.t, t.tid)):
            if t.session != "RM" or t.t > self.window_end + TRADE_HORIZON:
                continue
            last = [max((x for x in times.get((oid, t.inst), ()) if x <= t.t), default=0) for oid in (t.buy, t.sell)]
            if min(last) > 0 and max(last) < self.window_end:
                out[t.inst].append((t.buy, t.sell, t.price, t.qty))
        return out


def fo_main(args):
    orders, trades = load_fo(args.data_dir)
    golden = read_fo_golden(args.golden)
    r = FoReplay(orders, trades)
    r.run()
    theirs = r.nse_window_trades(trades)

    names = sorted(set(theirs) | {k for k, v in r.ours.items() if v} | set(golden["fo-mode-m"]))
    if args.instruments:
        names = [n for n in names if n in args.instruments]
    failures = 0
    print(f"{'contract':<40} {'trades vs NSE':<16} {'vs C++ golden':<14}")
    for name in names:
        mine, nse = r.ours.get(name, []), theirs.get(name, [])
        trades_ok = mine == nse
        notes = []
        gm = golden["fo-mode-m"].get(name)
        cpp = (int(gm["our_trades"]), int(gm["our_trades_hash"], 16)) if gm else (0, FNV_OFFSET)
        g_ok = (len(mine), fnv_all(mine)) == cpp and (gm is None or int(gm["nse_trades"]) == len(nse))
        if not g_ok:
            notes.append(f"C++ has {cpp[0]} trades, NSE {gm['nse_trades'] if gm else 0}")
        if not trades_ok:
            first = next((i for i, (a, b) in enumerate(zip(mine, nse)) if a != b), min(len(mine), len(nse)))
            notes.append(f"differ at #{first}")
        failures += not (trades_ok and g_ok)
        print(f"{name:<40} {str(len(nse)) + (' same' if trades_ok else ' DIFFER'):<16} "
              f"{'same' if g_ok else 'DIFFERS':<14} {'; '.join(notes)}")

    # Every book at the window's end, against NSE's (Mode O, fo-book-end.csv).
    books_bad = []
    book_names = set(golden["fo-book-end"]) | {k for k, b in r.books.items() if b.orders}
    for name in sorted(book_names):
        mine = r.books[name].snapshot_hash() if name in r.books else (0, FNV_OFFSET)
        gb = golden["fo-book-end"].get(name)
        if (mine[0] or gb) and (not gb or (int(gb["resting_orders"]), int(gb["book_hash"], 16)) != mine):
            books_bad.append(name)
    for name in books_bad[:10]:
        print(f"book at the window's end differs: {name}")
    total_trades = sum(len(v) for v in theirs.values())
    print(f"\n{len(names)} contracts with trades checked ({total_trades} NSE trades), {failures} failing")
    print(f"{len(book_names)} non-empty books at the window's end, {len(books_bad)} differ from NSE's (Mode O)")
    return 1 if failures or books_bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--data-dir", default=os.environ.get("NSE_DATA_DIR", os.path.expanduser("~/data/nse")))
    ap.add_argument("--golden", default=os.path.join(os.path.dirname(__file__), "..", "..", "tests", "golden"))
    ap.add_argument("--segment", choices=("cm", "fo"), default="cm")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("instruments", nargs="*")
    args = ap.parse_args()
    if args.segment == "fo":
        return fo_main(args)

    orders, trades, prev_close = load(args.data_dir)
    golden = read_golden(args.golden)
    window_end = max(e.t for e in orders if e.session == "RM")
    events_by, trades_by = defaultdict(list), defaultdict(list)
    cancel_time, order_times = {}, defaultdict(list)
    for e in orders:
        events_by[e.inst].append(e)
        if e.session == "RM" and e.act == "3":
            cancel_time[e.id] = e.t
        if e.act in "14":
            order_times[e.id].append(e.t)
    for t in trades:
        trades_by[t.inst].append(t)

    every = set(golden["auction"]) | set(golden["book-0915"]) | set(golden["mode-m"])
    names = sorted(every) if args.all else (args.instruments or DEFAULT_INSTRUMENTS)
    failures = 0
    print(f"{'instrument':<16} {'auction':<8} {'09:15 book':<11} {'trades vs NSE':<20} {'vs C++ golden':<14}")
    for name in names:
        r = Replay(name, events_by[name], trades_by[name], trades_by[name], prev_close.get(name, 0), window_end,
                   cancel_time)
        auction, still_market = r.pre_open()
        nse_auction = [(t.buy, t.sell, t.qty) for t in sorted(r.nse_po, key=lambda t: (t.t, t.tid))]
        auction_ok = auction["fills"] == nse_auction and (not nse_auction or auction["price"] == r.nse_po[0].price)
        resting, book_hash = r.book.snapshot_hash()
        r.regular()
        theirs = nse_window_trades(r, order_times)
        trades_ok = r.ours == theirs
        first_diff = next((i for i, (a, b) in enumerate(zip(r.ours, theirs)) if a != b), min(len(r.ours), len(theirs)))
        # Trades before the event that made the first differing trade (C++ counts by event).
        before_event = max((s for s in r.event_starts if s <= first_diff), default=0)

        notes = []
        g_ok = True
        ga = golden["auction"].get(name)
        if ga or auction["fills"]:
            mine = (auction["price"], auction["volume"], len(auction["fills"]),
                    fnv_all((b, s, auction["price"], q) for b, s, q in auction["fills"]))
            if not ga or (int(ga["price"]), int(ga["volume"]), int(ga["fills"]), int(ga["fills_hash"], 16)) != mine:
                g_ok = False
                notes.append("auction differs from golden")
        gb = golden["book-0915"].get(name)
        if (gb or resting) and (not gb or (int(gb["resting_orders"]), int(gb["book_hash"], 16)) != (resting, book_hash)):
            g_ok = False
            notes.append("09:15 book differs from golden")
        gm = golden["mode-m"].get(name)
        classified = gm is not None and int(gm["differences"]) > 0
        if classified:
            # C++ re-syncs after a difference and this check does not, so the lists part
            # there by design. What must agree is where: the trades matched before divergence.
            if trades_ok or before_event != int(gm["matched_before_divergence"]):
                g_ok = False
                notes.append(f"leaves NSE after {before_event} trades, C++ after {gm['matched_before_divergence']}")
            else:
                notes.append(f"leaves NSE after {before_event} trades, in the same event as C++ (classified)")
        else:
            mine_m = (len(r.ours), fnv_all(r.ours))
            cpp_m = (int(gm["our_trades"]), int(gm["our_trades_hash"], 16)) if gm else (0, FNV_OFFSET)
            if mine_m != cpp_m:
                g_ok = False
                notes.append(f"trades differ from C++ ({cpp_m[0]} there)")
        if gm and int(gm["nse_trades"]) != len(theirs):
            g_ok = False
            notes.append(f"NSE trade count {len(theirs)} here, {gm['nse_trades']} in C++")
        if still_market:
            notes.append(f"{still_market} pre-open market orders never converted")

        ok = auction_ok and g_ok and (trades_ok or classified)
        failures += not ok
        trades_col = f"{len(theirs)} {'same' if trades_ok else f'differ at #{first_diff}'}"
        print(f"{name:<16} {'same' if auction_ok else 'DIFFERS':<8} {resting:<11} {trades_col:<20} "
              f"{'same' if g_ok else 'DIFFERS':<14} {'; '.join(notes)}")
    print(f"\n{len(names)} instruments checked, {failures} failing")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
