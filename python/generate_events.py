"""Seeded synthetic ITCH 5.0 order flow.

    python generate_events.py OUT.itch --events N --seed S

Per symbol, a reference mid does an unbiased random walk in $0.01 ticks. Orders
rest around it with an exponentially decaying distance (plus a thin long tail),
never crossing the opposite best. Executions take the front order at the best
price, on the side the mid has moved through, otherwise on a random side.

No rule reads queue imbalance, but imbalance does predict the mid here, strongly.
Orders and executions follow the hidden reference mid and the displayed book lags
it, so imbalance reveals moves that are already decided. A shorter queue at the
touch is also exhausted sooner. Neither effect is evidence about real markets.

--active-orders is the target number of resting orders over all symbols.
--invalid-rate is the fraction of book events that are edge cases: mostly
rejections (duplicate or unknown id, zero or oversized quantity, zero price),
plus valid replaces that reuse the same id.
"""

import argparse
import heapq
import math
import random
from collections import OrderedDict
from typing import BinaryIO

import itch_codec

NS = 1_000_000_000
OPEN = 34_200 * NS
CLOSE = 57_600 * NS
CENT = 100  # in ITCH price units
UNUSED_ID = 1 << 40  # ids from here up are never added
DEFAULT_SYMBOLS = ("AAA", "BBB", "CCC")

BUY, SELL = "B", "S"


class Resting:
    __slots__ = ("id", "side", "price", "quantity", "slot")

    def __init__(self, order_id: int, side: str, price: int, quantity: int) -> None:
        self.id = order_id
        self.side = side
        self.price = price  # cents
        self.quantity = quantity
        self.slot = 0  # index in Symbol.live


class Symbol:
    """The generator's own view of one book, just enough to stay consistent."""

    def __init__(self, locate: int, name: str, mid: int) -> None:
        self.locate = locate
        self.name = name
        self.mid = mid  # cents
        self.live: list[Resting] = []  # for O(1) random picks
        self.levels: dict[str, dict[int, OrderedDict[int, Resting]]] = {BUY: {}, SELL: {}}
        self.heaps: dict[str, list[int]] = {BUY: [], SELL: []}  # lazily pruned; bids negated

    def best(self, side: str) -> int | None:
        heap, sign = self.heaps[side], -1 if side == BUY else 1
        while heap:
            if sign * heap[0] in self.levels[side]:
                return sign * heap[0]
            heapq.heappop(heap)
        return None

    def front(self, side: str) -> Resting:
        return next(iter(self.levels[side][self.best(side)].values()))

    def insert(self, order: Resting) -> None:
        queue = self.levels[order.side].get(order.price)
        if queue is None:
            queue = self.levels[order.side][order.price] = OrderedDict()
            heapq.heappush(self.heaps[order.side], -order.price if order.side == BUY else order.price)
        queue[order.id] = order
        order.slot = len(self.live)
        self.live.append(order)

    def remove(self, order: Resting) -> None:
        queue = self.levels[order.side][order.price]
        del queue[order.id]
        if not queue:
            del self.levels[order.side][order.price]
        last = self.live.pop()
        if last is not order:
            last.slot = order.slot
            self.live[order.slot] = last


class Generator:
    def __init__(self, out: BinaryIO, events: int, seed: int, symbols: tuple[str, ...],
                 invalid_rate: float, active_orders: int) -> None:
        self.out = out
        self.events = events
        self.rng = random.Random(seed)
        self.invalid_rate = invalid_rate
        self.symbols = [Symbol(i, name, self.rng.randrange(2_000, 30_000))
                        for i, name in enumerate(symbols, start=1)]
        weights = [1 / math.sqrt(s.locate) for s in self.symbols]
        total = sum(weights)
        self.cum_weights = [sum(weights[: i + 1]) for i in range(len(weights))]
        self.targets = [max(1.0, active_orders * w / total) for w in weights]
        self.next_id = 1
        self.next_match = 1
        self.now = OPEN
        self.day = 0.0  # fraction of the session elapsed

    def run(self) -> None:
        for code in "OSQ":
            self.emit("S", 0, event_code=code)
        for s in self.symbols:
            self.emit("R", s.locate, stock=s.name, market_category="Q", financial_status="N",
                      round_lot=100, round_lots_only="N", issue_classification="C",
                      issue_subtype="Z", authenticity="P", short_sale_threshold="N",
                      ipo_flag="N", luld_tier="1", etp_flag="N", etp_leverage=0, inverse="N")
        for i in range(self.events):
            self.tick(i)
            symbol = self.rng.choices(self.symbols, cum_weights=self.cum_weights)[0]
            self.walk(symbol)
            if self.invalid_rate and self.rng.random() < self.invalid_rate:
                self.edge_case(symbol)
            else:
                self.book_event(symbol)
            if self.rng.random() < 0.02:
                self.hidden_trade(symbol)
        self.now = CLOSE
        for code in "MEC":
            self.emit("S", 0, event_code=code)

    def emit(self, kind: str, locate: int, **fields: object) -> None:
        self.out.write(itch_codec.frame(itch_codec.encode(kind, locate, self.now, **fields)))

    def tick(self, i: int) -> None:
        u = (i + self.rng.random()) / self.events
        self.day = 0.35 * u + 0.65 * u * u  # events are densest just after the open
        if i == 0 or self.rng.random() >= 0.1:  # otherwise share the previous timestamp
            self.now = max(self.now, OPEN + int(self.day * (CLOSE - OPEN)))

    def walk(self, s: Symbol) -> None:
        if self.rng.random() < 0.02 + 0.08 * math.exp(-self.day / 0.05):
            s.mid = max(500, s.mid + self.rng.choice((-1, 1)))

    def price(self, s: Symbol, side: str) -> int:
        """A non-crossing price in cents."""
        rng = self.rng
        half = int(rng.random() < 0.7) + round(4 * math.exp(-self.day / 0.05))
        distance = half + int(rng.expovariate(1 / 3))
        if rng.random() < 0.02:
            distance += rng.randrange(20, 200)
        if side == BUY:
            price, ask = s.mid - distance, s.best(SELL)
            return max(1, price if ask is None else min(price, ask - 1))
        price, bid = s.mid + distance, s.best(BUY)
        return price if bid is None else max(price, bid + 1)

    def size(self) -> int:
        if self.rng.random() < 0.1:
            return self.rng.randrange(1, 100)  # odd lot
        return 100 * (1 + int(self.rng.expovariate(0.6)))

    def take_id(self) -> int:
        self.next_id += 1
        return self.next_id - 1

    def book_event(self, s: Symbol) -> None:
        target = self.targets[s.locate - 1]
        shortfall = max(-1.0, min(1.0, (target - len(s.live)) / target))
        add = 0.45 + 0.25 * shortfall
        roll = self.rng.random()
        if not s.live or roll < add:
            self.add(s)
        elif roll < add + 0.06:
            self.cancel(s)
        elif roll < add + 0.12:
            self.execute(s)
        elif roll < add + 0.17:
            self.replace(s, self.rng.choice(s.live), self.take_id())
        else:
            self.delete(s)

    def add_message(self, s: Symbol, order_id: int, side: str, shares: int, price: int) -> None:
        fields = dict(ref=order_id, side=side, shares=shares, stock=s.name, price=price)
        if self.rng.random() < 0.05:
            self.emit("F", s.locate, mpid="SYNT", **fields)
        else:
            self.emit("A", s.locate, **fields)

    def add(self, s: Symbol) -> None:
        side = BUY if self.rng.random() < 0.5 else SELL
        order = Resting(self.take_id(), side, self.price(s, side), self.size())
        s.insert(order)
        self.add_message(s, order.id, side, order.quantity, order.price * CENT)

    def delete(self, s: Symbol) -> None:
        order = self.rng.choice(s.live)
        s.remove(order)
        self.emit("D", s.locate, ref=order.id)

    def cancel(self, s: Symbol) -> None:
        order = self.rng.choice(s.live)
        shares = self.rng.randrange(1, order.quantity) if order.quantity > 1 else 1
        self.emit("X", s.locate, ref=order.id, shares=shares)
        self.reduce(s, order, shares)

    def execute(self, s: Symbol) -> None:
        bid, ask = s.best(BUY), s.best(SELL)
        if bid is not None and bid >= s.mid:
            side = BUY
        elif ask is not None and ask <= s.mid:
            side = SELL
        elif bid is None or ask is None:
            side = BUY if ask is None else SELL
        else:
            side = BUY if self.rng.random() < 0.5 else SELL
        order = s.front(side)
        shares = order.quantity
        if shares > 1 and self.rng.random() < 0.4:
            shares = self.rng.randrange(1, shares)
        fields = dict(ref=order.id, shares=shares, match=self.next_match)
        self.next_match += 1
        if self.rng.random() < 0.1:
            printable = "N" if self.rng.random() < 0.1 else "Y"
            self.emit("C", s.locate, printable=printable, price=order.price * CENT, **fields)
        else:
            self.emit("E", s.locate, **fields)
        self.reduce(s, order, shares)

    def reduce(self, s: Symbol, order: Resting, shares: int) -> None:
        order.quantity -= shares
        if order.quantity == 0:
            s.remove(order)

    def replace(self, s: Symbol, old: Resting, new_id: int) -> None:
        s.remove(old)
        new = Resting(new_id, old.side, self.price(s, old.side), self.size())
        s.insert(new)
        self.emit("U", s.locate, old_ref=old.id, new_ref=new.id, shares=new.quantity,
                  price=new.price * CENT)

    def hidden_trade(self, s: Symbol) -> None:
        self.emit("P", s.locate, ref=0, side=BUY, shares=self.size(), stock=s.name,
                  price=s.mid * CENT, match=self.next_match)
        self.next_match += 1

    def edge_case(self, s: Symbol) -> None:
        rng = self.rng
        unknown = UNUSED_ID + rng.randrange(1_000_000)
        price = s.mid * CENT
        order = rng.choice(s.live) if s.live else None
        kind = rng.randrange(13 if order else 5)
        match kind:
            case 0:
                self.emit("D", s.locate, ref=unknown)
            case 1:
                self.emit("X", s.locate, ref=unknown, shares=rng.choice((0, 100)))
            case 2:
                self.emit("E", s.locate, ref=unknown, shares=100, match=self.next_match)
            case 3:
                self.emit("U", s.locate, old_ref=unknown, new_ref=self.take_id(),
                          shares=rng.choice((0, 100)), price=rng.choice((0, price)))
            case 4:  # zero quantity and/or zero price on a fresh id
                shares = rng.choice((0, 100))
                self.add_message(s, self.take_id(), BUY, shares, 0 if shares else
                                 rng.choice((0, price)))
            case 5:
                self.add_message(s, order.id, order.side, 100, price)
            case 6:  # duplicate id that also has a bad field
                self.add_message(s, order.id, order.side, rng.choice((0, 100)), 0)
            case 7:
                self.emit("X", s.locate, ref=order.id,
                          shares=rng.choice((0, order.quantity + rng.randrange(1, 100))))
            case 8:
                self.emit("E", s.locate, ref=order.id, match=self.next_match,
                          shares=rng.choice((0, order.quantity + rng.randrange(1, 100))))
            case 9:
                self.emit("U", s.locate, old_ref=order.id, new_ref=self.take_id(),
                          shares=0, price=rng.choice((0, price)))
            case 10:
                self.emit("U", s.locate, old_ref=order.id, new_ref=self.take_id(),
                          shares=100, price=0)
            case 11:
                other = rng.choice(s.live)
                if other is order:  # same id is legal: exercise it
                    self.replace(s, order, order.id)
                else:
                    self.emit("U", s.locate, old_ref=order.id, new_ref=other.id,
                              shares=100, price=price)
            case 12:
                self.replace(s, order, order.id)


def generate(path: str, events: int, seed: int, symbols: tuple[str, ...] = DEFAULT_SYMBOLS,
             invalid_rate: float = 0.0, active_orders: int = 5_000) -> None:
    with open(path, "wb", buffering=1 << 20) as out:
        Generator(out, events, seed, symbols, invalid_rate, active_orders).run()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out")
    parser.add_argument("--events", type=int, required=True)
    parser.add_argument("--seed", type=int, required=True)
    parser.add_argument("--symbols", default=",".join(DEFAULT_SYMBOLS))
    parser.add_argument("--invalid-rate", type=float, default=0.0)
    parser.add_argument("--active-orders", type=int, default=5_000)
    args = parser.parse_args()
    generate(args.out, args.events, args.seed, tuple(args.symbols.split(",")),
             args.invalid_rate, args.active_orders)


if __name__ == "__main__":
    main()
