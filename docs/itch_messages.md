# NASDAQ TotalView-ITCH 5.0 messages

Source: [Nasdaq TotalView-ITCH 5.0 specification](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf),
read on 2026-12-23. The newest entry in its revision log is April 28, 2023. File framing:
[BinaryFILE 1.00](https://www.nasdaqtrader.com/content/technicalSupport/specifications/dataproducts/binaryfile.pdf).

## Encoding

Integers are unsigned big-endian. Alpha fields are ASCII, left-justified, space-padded. Price(4)
has 4 implied decimals. Every message starts with type (1 byte), stock locate (2), tracking number
(2) and timestamp (6, nanoseconds since midnight). Lengths below include the type byte.

## Book messages (`ParseStatus::Event`)

Offsets are from the type byte. The order reference number is at offset 11 (8 bytes).

| Type | Message | Length | Event | Fields used |
|---|---|---|---|---|
| A | Add Order | 36 | Add | side 19, shares 20, price 32 |
| F | Add Order with MPID | 40 | Add | as A; MPID ignored |
| E | Order Executed | 31 | Execute | shares 19; `price` is 0 |
| C | Order Executed with Price | 36 | Execute | shares 19, printable 31, execution price 32 |
| X | Order Cancel | 23 | Cancel | cancelled shares 19 |
| D | Order Delete | 19 | Delete | none beyond the header and reference |
| U | Order Replace | 35 | Replace | new reference 19, shares 27, price 31; side is inherited |

`C` messages with printable `N` still change the book and are counted in
`non_printable_executions`.

## Other messages (`ParseStatus::NonBook`)

The parser checks the length and counts them. Only `R` has a further effect.

| Type | Message | Length | Engine action |
|---|---|---|---|
| S | System Event | 12 | none |
| R | Stock Directory | 39 | records locate to symbol (offset 11, 8 bytes) |
| H | Stock Trading Action | 25 | none; halts are not modelled |
| Y | Reg SHO Restriction | 20 | none |
| L | Market Participant Position | 26 | none |
| V | MWCB Decline Level | 35 | none |
| W | MWCB Status | 12 | none |
| K | IPO Quoting Period Update | 28 | none |
| J | LULD Auction Collar | 35 | none |
| h | Operational Halt | 21 | none |
| P | Trade (non-cross) | 44 | none; reports a non-displayed order |
| Q | Cross Trade | 40 | none |
| B | Broken Trade | 19 | none; does not change the book |
| I | Net Order Imbalance Indicator | 50 | none |
| N | Retail Price Improvement Indicator | 20 | none |
| O | Direct Listing with Capital Raise Price Discovery | 48 | none |

## Rejected input

- Wrong length for a known type, a side byte other than `B` or `S` in `A`/`F`, or an empty message:
  `Malformed`.
- Any other type byte: `Unsupported`.

Other alpha fields are not validated.

## File framing

Each message is preceded by a 2-byte big-endian length. A zero length marks the end of the session.
BinaryFILE states that a file without this marker is incomplete. `ItchFrameReader` accepts end of
input on a frame boundary without reporting truncation, so it does not detect that case;
`truncated()` reports only input that ends inside a frame.
