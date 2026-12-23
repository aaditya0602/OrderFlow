import io

import itch_codec
import reference_engine as ref
from reference_engine import BUY, SELL, ReferenceBook

# FNV-1a of 16 zero bytes: two empty sides.
EMPTY_HASH = 0x8820_1FB9_60FF_6465


def fnv(data: bytes) -> int:
    digest = 0xCBF29CE484222325
    for byte in data:
        digest = ((digest ^ byte) * 0x100000001B3) % 2**64
    return digest


def words(*values: int) -> bytes:
    return b"".join(v.to_bytes(8, "little") for v in values)


def book_with(*orders):
    book = ReferenceBook()
    for order in orders:
        assert book.add(*order) == "ok"
    return book


def ids(book, side=BUY):
    return [o.id for o in book.side_orders(side)]


def test_add_statuses_and_check_order():
    book = book_with((1, BUY, 100, 10))
    assert book.add(1, BUY, 0, 0) == "invalid_quantity"
    assert book.add(1, BUY, 0, 1) == "invalid_price"
    assert book.add(1, BUY, -1, 1) == "invalid_price"
    assert book.add(1, SELL, 101, 1) == "duplicate_order_id"


def test_reduce_and_delete_statuses():
    book = book_with((1, BUY, 100, 10))
    before = book.state_hash()
    assert book.reduce(2, 0) == "unknown_order_id"
    assert book.reduce(1, 0) == "invalid_quantity"
    assert book.reduce(1, 11) == "invalid_quantity"
    assert book.delete(2) == "unknown_order_id"
    assert book.state_hash() == before
    assert book.reduce(1, 4) == "ok"
    assert book.level_quantity(BUY, 100) == 6
    assert book.reduce(1, 6) == "ok"
    assert book.order_count() == 0 and book.best_price(BUY) is None


def test_replace_check_order():
    book = book_with((1, BUY, 100, 10), (2, BUY, 100, 10))
    assert book.replace(9, 2, 0, 0) == "unknown_order_id"
    assert book.replace(1, 2, 0, 0) == "invalid_quantity"
    assert book.replace(1, 2, 0, 1) == "invalid_price"
    assert book.replace(1, 2, 100, 1) == "duplicate_order_id"
    assert ids(book) == [1, 2]


def test_priority():
    book = book_with((1, BUY, 100, 10), (2, BUY, 101, 10), (3, BUY, 100, 10),
                     (4, SELL, 105, 1), (5, SELL, 104, 1))
    assert ids(book) == [2, 1, 3] and ids(book, SELL) == [5, 4]
    book.reduce(1, 5)
    assert ids(book) == [2, 1, 3]  # reducing keeps priority


def test_replace_loses_priority_and_keeps_side():
    book = book_with((1, SELL, 100, 10), (2, SELL, 100, 10))
    assert book.replace(1, 1, 100, 10) == "ok"  # same id, same everything
    assert ids(book, SELL) == [2, 1]
    assert book.replace(2, 3, 99, 4) == "ok"
    assert ids(book, SELL) == [3, 1] and ids(book) == []


def test_empty_hash():
    assert ReferenceBook().state_hash() == EMPTY_HASH == fnv(bytes(16))


def test_hand_computed_hash():
    book = book_with((7, SELL, 1_010_000, 5), (3, BUY, 1_000_000, 10))
    assert book.state_hash() == fnv(words(1, 1_000_000, 3, 10, 1, 1_010_000, 7, 5))


def test_trace_format():
    def msg(kind, locate, **fields):
        return itch_codec.frame(itch_codec.encode(kind, locate, 1, **fields))

    add = dict(side="B", shares=10, stock="AAA", price=1_000_000)
    data = b"".join([
        msg("S", 0, event_code="O"),
        msg("A", 1, ref=1, **add),
        msg("P", 1, ref=0, match=1, **add),
        msg("F", 2, ref=2, mpid="X", **add),
        msg("X", 1, ref=1, shares=4),
        msg("E", 1, ref=1, shares=7, match=2),
        msg("C", 1, ref=1, shares=1, match=3, printable="N", price=5),
        msg("U", 1, old_ref=1, new_ref=3, shares=2, price=990_000),
        msg("D", 1, ref=3),
    ])
    out = io.StringIO()
    ref.write_trace(io.BytesIO(data), out)

    def h(*order):
        return f"{fnv(words(1, *order, 0) if order else bytes(16)):016x}"

    assert out.getvalue().split("\n") == [
        "seq,instrument,type,status,hash,orders",
        f"0,1,add,ok,{h(1_000_000, 1, 10)},1",
        f"1,2,add,ok,{h(1_000_000, 2, 10)},1",
        f"2,1,cancel,ok,{h(1_000_000, 1, 6)},1",
        f"3,1,execute,invalid_quantity,{h(1_000_000, 1, 6)},1",
        f"4,1,execute,ok,{h(1_000_000, 1, 5)},1",
        f"5,1,replace,ok,{h(990_000, 3, 2)},1",
        f"6,1,delete,ok,{h()},0",
        "",
    ]
