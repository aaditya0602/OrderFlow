# Market data

No market data is stored in or redistributed with this repository. Obtain it from the provider and
check the provider's terms before using or sharing it.

## NASDAQ TotalView-ITCH sample files

Listing: <https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/> (reachable on 2026-12-23).

- Files are gzip-compressed. Names include `01302019.NASDAQ_ITCH50.gz` and `S121825-v50.txt.gz`.
- The full-day ITCH 5.0 files listed on that date were about 3.5 GB to 18 GB compressed (assuming
  the listed sizes are bytes). `12302019.NASDAQ_ITCH50.gz`,
  the smallest full day, is 3.5 GB compressed and 8.3 GB decompressed.
- Some entries have a `.md5sum` file next to them; several of those have no data file, and
  the one for `12302019.NASDAQ_ITCH50.gz` returned 404.
- The listing page shows no license or terms of use. Which NASDAQ terms apply was not verified.

Decompress before use; `ItchFrameReader` does not read gzip:

```sh
gzip -dk 01302019.NASDAQ_ITCH50.gz
```

`-k` keeps the compressed file. Check that the disk has room for both. The framing is described in
[../docs/itch_messages.md](../docs/itch_messages.md).

## LOBSTER samples

<https://lobsterdata.com> offers sample files derived from NASDAQ data. The site's pages could not
be read by the tool used to write this file, so the following is unverified: the samples are CSV
message and order book files limited to a fixed number of price levels, and their use is subject to
LOBSTER's terms. OrderFlow has no LOBSTER reader in `ItchParser`.

A snapshot limited to some depth omits the orders resting outside that depth, and aggregated level
sizes do not identify individual orders. Full order-level reconstruction is therefore not possible
from such snapshots alone.
