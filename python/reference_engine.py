"""Deliberately simple order book, written only from the C++ headers' contract.

Readability over speed: aggregates are summed on demand, nothing is cached.

    python reference_engine.py FILE --trace OUT.csv
"""

import argparse
from collections.abc import Iterator
from dataclasses import dataclass
from typing import BinaryIO, TextIO

import itch_codec

OK = "ok"
DUPLICATE_ORDER_ID = "duplicate_order_id"
UNKNOWN_ORDER_ID = "unknown_order_id"
INVALID_QUANTITY = "invalid_quantity"
INVALID_PRICE = "invalid_price"

BUY = "B"
SELL = "S"

TRACE_HEADER = "seq,instrument,type,status,hash,orders\n"


@dataclass
class Order:
    id: int
    side: str
    price: int
    quantity: int
    timestamp: int = 0


@dataclass
class Event:
    type: str  # add, cancel, delete, execute, replace
    instrument: int
    id: int
    new_id: int = 0
    side: str = BUY
    price: int = 0
    quantity: int = 0
    timestamp: int = 0


class ReferenceBook:
    def __init__(self) -> None:
        # side -> price -> orders in time priority
        self.levels: dict[str, dict[int, list[Order]]] = {BUY: {}, SELL: {}}
        self.orders: dict[int, Order] = {}

    def add(self, order_id: int, side: str, price: int, quantity: int, timestamp: int = 0) -> str:
        if quantity == 0:
            return INVALID_QUANTITY
        if price <= 0:
            return INVALID_PRICE
        if order_id in self.orders:
            return DUPLICATE_ORDER_ID
        self._insert(Order(order_id, side, price, quantity, timestamp))
        return OK

    def reduce(self, order_id: int, quantity: int) -> str:
        """Cancel and execute have the same effect on the book."""
        order = self.orders.get(order_id)
        if order is None:
            return UNKNOWN_ORDER_ID
        if quantity == 0 or quantity > order.quantity:
            return INVALID_QUANTITY
        order.quantity -= quantity
        if order.quantity == 0:
            self._remove(order)
        return OK

    def delete(self, order_id: int) -> str:
        order = self.orders.get(order_id)
        if order is None:
            return UNKNOWN_ORDER_ID
        self._remove(order)
        return OK

    def replace(self, order_id: int, new_id: int, price: int, quantity: int,
                timestamp: int = 0) -> str:
        old = self.orders.get(order_id)
        if old is None:
            return UNKNOWN_ORDER_ID
        if quantity == 0:
            return INVALID_QUANTITY
        if price <= 0:
            return INVALID_PRICE
        if new_id != order_id and new_id in self.orders:
            return DUPLICATE_ORDER_ID
        self._remove(old)
        # A replacement always joins the back of its queue.
        self._insert(Order(new_id, old.side, price, quantity, timestamp))
        return OK

    def apply(self, event: Event) -> str:
        match event.type:
            case "add":
                return self.add(event.id, event.side, event.price, event.quantity, event.timestamp)
            case "cancel" | "execute":
                return self.reduce(event.id, event.quantity)
            case "delete":
                return self.delete(event.id)
            case "replace":
                return self.replace(event.id, event.new_id, event.price, event.quantity,
                                    event.timestamp)
        raise ValueError(f"unknown event type {event.type!r}")

    def side_orders(self, side: str) -> Iterator[Order]:
        """Best to worst price, FIFO within a price."""
        for price in sorted(self.levels[side], reverse=side == BUY):
            yield from self.levels[side][price]

    def best_price(self, side: str) -> int | None:
        prices = self.levels[side]
        if not prices:
            return None
        return max(prices) if side == BUY else min(prices)

    def level_quantity(self, side: str, price: int) -> int:
        return sum(order.quantity for order in self.levels[side].get(price, []))

    def order_count(self) -> int:
        return len(self.orders)

    def state_hash(self) -> int:
        """64-bit FNV-1a, as documented for stateHash in book_common.hpp."""
        data = bytearray()
        for side in (BUY, SELL):
            orders = list(self.side_orders(side))
            data += len(orders).to_bytes(8, "little")
            for order in orders:
                for word in (order.price, order.id, order.quantity):
                    data += word.to_bytes(8, "little", signed=word < 0)
        digest = 14695981039346656037
        for byte in data:
            digest = (digest ^ byte) * 1099511628211 & 0xFFFF_FFFF_FFFF_FFFF
        return digest

    def _insert(self, order: Order) -> None:
        self.levels[order.side].setdefault(order.price, []).append(order)
        self.orders[order.id] = order

    def _remove(self, order: Order) -> None:
        queue = self.levels[order.side][order.price]
        queue.remove(order)
        if not queue:
            del self.levels[order.side][order.price]
        del self.orders[order.id]


def to_event(message: itch_codec.Message) -> Event | None:
    """None for messages that do not change the book."""
    kind, locate, ts = message["type"], message["locate"], message["timestamp"]
    match kind:
        case "A" | "F" if message["side"] in (BUY, SELL):
            return Event("add", locate, message["ref"], side=message["side"],
                         price=message["price"], quantity=message["shares"], timestamp=ts)
        case "E" | "C":
            return Event("execute", locate, message["ref"], quantity=message["shares"],
                         price=message.get("price", 0), timestamp=ts)
        case "X":
            return Event("cancel", locate, message["ref"], quantity=message["shares"], timestamp=ts)
        case "D":
            return Event("delete", locate, message["ref"], timestamp=ts)
        case "U":
            return Event("replace", locate, message["old_ref"], new_id=message["new_ref"],
                         price=message["price"], quantity=message["shares"], timestamp=ts)
    return None


def read_events(stream: BinaryIO) -> Iterator[Event]:
    """Book events in stream order. Unknown types and wrong lengths are skipped."""
    for data in itch_codec.read_frames(stream):
        if itch_codec.LENGTHS.get(data[:1].decode("latin-1")) != len(data):
            continue
        event = to_event(itch_codec.decode(data))
        if event is not None:
            yield event


def write_trace(stream: BinaryIO, out: TextIO) -> None:
    books: dict[int, ReferenceBook] = {}
    out.write(TRACE_HEADER)
    for seq, event in enumerate(read_events(stream)):
        book = books.setdefault(event.instrument, ReferenceBook())
        status = book.apply(event)
        out.write(f"{seq},{event.instrument},{event.type},{status},"
                  f"{book.state_hash():016x},{book.order_count()}\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file")
    parser.add_argument("--trace", required=True)
    args = parser.parse_args()
    with open(args.file, "rb") as stream, open(args.trace, "w", newline="\n") as out:
        write_trace(stream, out)


if __name__ == "__main__":
    main()
