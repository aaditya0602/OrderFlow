import itertools

import pytest

import generate_events as gen
import itch_codec
import reference_engine as ref


def make(tmp_path, name="a.itch", **kwargs):
    options = dict(events=4000, seed=5, active_orders=150) | kwargs
    path = tmp_path / name
    gen.generate(str(path), **options)
    return path


def messages(path):
    with open(path, "rb") as stream:
        return [itch_codec.decode(data) for data in itch_codec.read_frames(stream)]


def replay(path):
    books = {}
    for message in messages(path):
        event = ref.to_event(message)
        if event:
            book = books.setdefault(event.instrument, ref.ReferenceBook())
            yield event, book, book.apply(event)


def test_deterministic(tmp_path):
    a = make(tmp_path, "a.itch", invalid_rate=0.1)
    b = make(tmp_path, "b.itch", invalid_rate=0.1)
    c = make(tmp_path, "c.itch", invalid_rate=0.1, seed=6)
    assert a.read_bytes() == b.read_bytes() != c.read_bytes()


def test_structure_and_timestamps(tmp_path):
    msgs = messages(make(tmp_path, symbols=("XX", "YY")))
    kinds = [m["type"] for m in msgs]
    assert kinds[:5] == ["S", "S", "S", "R", "R"] and kinds[-3:] == ["S"] * 3
    assert sum(k in "AFECXDU" for k in kinds) == 4000
    assert set(kinds) == set("SRAFECXDUP")
    times = [m["timestamp"] for m in msgs]
    assert times == sorted(times) and times[0] == gen.OPEN and times[-1] == gen.CLOSE
    assert any(a == b for a, b in itertools.pairwise(times[5:-3]))


@pytest.mark.parametrize("seed", [1, 2, 3])
def test_valid_and_never_crossed(tmp_path, seed):
    for event, book, status in replay(make(tmp_path, seed=seed)):
        assert status == "ok", event
        bid, ask = book.best_price(ref.BUY), book.best_price(ref.SELL)
        assert bid is None or ask is None or bid < ask


def test_executions_hit_front_of_best(tmp_path):
    books = {}
    for message in messages(make(tmp_path)):
        event = ref.to_event(message)
        if event:
            book = books.setdefault(event.instrument, ref.ReferenceBook())
            if event.type == "execute":
                side = book.orders[event.id].side
                assert next(book.side_orders(side)).id == event.id
            book.apply(event)


def test_active_orders_near_target(tmp_path):
    books = {e.instrument: b for e, b, _ in replay(make(tmp_path, events=10_000))}
    assert 75 < sum(b.order_count() for b in books.values()) < 300


def test_invalid_events_cover_every_status(tmp_path):
    statuses = {status for _, _, status in replay(make(tmp_path, invalid_rate=0.3))}
    assert statuses == {"ok", "duplicate_order_id", "unknown_order_id",
                        "invalid_quantity", "invalid_price"}
