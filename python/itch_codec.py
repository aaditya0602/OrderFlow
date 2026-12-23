"""NASDAQ TotalView-ITCH 5.0 encode/decode for the message types OrderFlow uses.

Prices are integers in units of $0.0001. Alphanumeric fields are str, space
padded on the wire and stripped on decode.
"""

import struct
from collections.abc import Iterator
from typing import Any, BinaryIO

Message = dict[str, Any]

_HEADER = struct.Struct(">cHH6s")

_EXECUTED = "ref:Q shares:I match:Q"
_ADD = "ref:Q side:1s shares:I stock:8s price:I"
_LAYOUTS = {
    "S": "event_code:1s",
    "R": "stock:8s market_category:1s financial_status:1s round_lot:I "
         "round_lots_only:1s issue_classification:1s issue_subtype:2s authenticity:1s "
         "short_sale_threshold:1s ipo_flag:1s luld_tier:1s etp_flag:1s etp_leverage:I "
         "inverse:1s",
    "A": _ADD,
    "F": _ADD + " mpid:4s",
    "E": _EXECUTED,
    "C": _EXECUTED + " printable:1s price:I",
    "X": "ref:Q shares:I",
    "D": "ref:Q",
    "U": "old_ref:Q new_ref:Q shares:I price:I",
    "P": _ADD + " match:Q",
}


def _compile(layout: str) -> tuple[struct.Struct, tuple[str, ...], tuple[tuple[int, int], ...]]:
    """(body struct, field names, (index, width) of each text field)."""
    names, codes = zip(*(field.split(":") for field in layout.split()))
    text = tuple((i, int(code[:-1])) for i, code in enumerate(codes) if code.endswith("s"))
    return struct.Struct(">" + "".join(codes)), names, text


_TYPES = {kind: _compile(layout) for kind, layout in _LAYOUTS.items()}
LENGTHS = {kind: _HEADER.size + body.size for kind, (body, _, _) in _TYPES.items()}


def encode(kind: str, locate: int, timestamp: int, tracking: int = 0, **fields: Any) -> bytes:
    """One unframed message. Every body field of the type must be given."""
    body, names, text = _TYPES[kind]
    values = [fields[name] for name in names]
    for i, width in text:
        values[i] = values[i].encode("ascii").ljust(width)
    header = _HEADER.pack(kind.encode("ascii"), locate, tracking, timestamp.to_bytes(6, "big"))
    return header + body.pack(*values)


def decode(data: bytes) -> Message:
    """Raises ValueError for an unknown type or a wrong length."""
    kind = data[:1].decode("latin-1")
    if LENGTHS.get(kind) != len(data):
        raise ValueError(f"bad message: type {kind!r}, {len(data)} bytes")
    body, names, text = _TYPES[kind]
    _, locate, tracking, timestamp = _HEADER.unpack_from(data)
    values = list(body.unpack_from(data, _HEADER.size))
    for i, _ in text:
        values[i] = values[i].decode("latin-1").rstrip(" ")
    message = dict(zip(names, values))
    message.update(type=kind, locate=locate, tracking=tracking,
                   timestamp=int.from_bytes(timestamp, "big"))
    return message


def frame(message: bytes) -> bytes:
    return len(message).to_bytes(2, "big") + message


def read_frames(stream: BinaryIO) -> Iterator[bytes]:
    """Yields messages until end of input or a zero length (end of session)."""
    while prefix := stream.read(2):
        length = int.from_bytes(prefix, "big")
        if len(prefix) == 2 and length == 0:
            return
        message = stream.read(length)
        if len(prefix) < 2 or len(message) < length:
            raise ValueError("truncated frame")
        yield message
