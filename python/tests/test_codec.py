import io

import pytest

import itch_codec

TS = 0x0102_0304_0506
HEADER = "0007" "0009" "010203040506"
ADD = dict(ref=1, side="B", shares=100, stock="AAA", price=1_000_000)
ADD_HEX = "0000000000000001" "42" "00000064" "4141412020202020" "000f4240"
EXEC = dict(ref=2, shares=5, match=3)
EXEC_HEX = "0000000000000002" "00000005" "0000000000000003"
DIRECTORY = dict(stock="AAA", market_category="Q", financial_status="N", round_lot=100,
                 round_lots_only="N", issue_classification="C", issue_subtype="Z",
                 authenticity="P", short_sale_threshold="N", ipo_flag="N", luld_tier="1",
                 etp_flag="N", etp_leverage=0, inverse="N")

VECTORS = [
    ("S", 12, {"event_code": "O"}, "4f"),
    ("R", 39, DIRECTORY, "4141412020202020514e000000644e435a20504e4e314e000000004e"),
    ("A", 36, ADD, ADD_HEX),
    ("F", 40, ADD | {"mpid": "MM"}, ADD_HEX + "4d4d2020"),
    ("E", 31, EXEC, EXEC_HEX),
    ("C", 36, EXEC | {"printable": "Y", "price": 7}, EXEC_HEX + "59" "00000007"),
    ("X", 23, {"ref": 2, "shares": 5}, "0000000000000002" "00000005"),
    ("D", 19, {"ref": 2}, "0000000000000002"),
    ("U", 35, {"old_ref": 1, "new_ref": 2, "shares": 3, "price": 4},
     "0000000000000001" "0000000000000002" "00000003" "00000004"),
    ("P", 44, ADD | {"match": 3}, ADD_HEX + "0000000000000003"),
]


@pytest.mark.parametrize("kind,length,fields,body", VECTORS, ids=[v[0] for v in VECTORS])
def test_literal_bytes_and_round_trip(kind, length, fields, body):
    data = itch_codec.encode(kind, 7, TS, tracking=9, **fields)
    assert data == kind.encode() + bytes.fromhex(HEADER + body)
    assert len(data) == length == itch_codec.LENGTHS[kind]
    assert itch_codec.decode(data) == fields | dict(type=kind, locate=7, tracking=9, timestamp=TS)


def test_decode_rejects_unknown_and_wrong_length():
    for data in (b"Z" + bytes(11), b"D" + bytes(17)):
        with pytest.raises(ValueError):
            itch_codec.decode(data)


def test_frames():
    stream = io.BytesIO(itch_codec.frame(b"ab") + itch_codec.frame(b"c") + b"\0\0ignored")
    assert list(itch_codec.read_frames(stream)) == [b"ab", b"c"]


@pytest.mark.parametrize("data", [b"\0", b"\0\5ab"])
def test_truncated_frame(data):
    with pytest.raises(ValueError):
        list(itch_codec.read_frames(io.BytesIO(data)))
