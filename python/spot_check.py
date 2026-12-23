"""Compare the C++ CLI with the Python reference at a few points of a large file.

    python spot_check.py --cli PATH_TO_orderflow FILE --points 100000 500000

differential_test.py hashes the book after every event, which is too slow for an
active security. This applies every event but compares only at the given counts.
"""

import argparse
import re
import subprocess
import sys

import reference_engine


def cli_state(cli: str, path: str, events: int, book: str) -> dict[int, tuple[int, int]]:
    """instrument -> (order count, state hash) after `events` book events."""
    out = subprocess.run([cli, "replay", path, "--book", book, "--max-events", str(events)],
                         check=True, capture_output=True, text=True).stdout
    rows = re.findall(r"^instrument (\d+) .*?orders=(\d+) .*hash=([0-9a-f]{16})$", out, re.M)
    return {int(i): (int(orders), int(digest, 16)) for i, orders, digest in rows}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("file")
    parser.add_argument("--cli", required=True)
    parser.add_argument("--points", type=int, nargs="+", required=True)
    args = parser.parse_args()

    books: dict[int, reference_engine.ReferenceBook] = {}
    pending = set(args.points)
    rejected = count = 0
    with open(args.file, "rb") as stream:
        for count, event in enumerate(reference_engine.read_events(stream), start=1):
            book = books.setdefault(event.instrument, reference_engine.ReferenceBook())
            rejected += book.apply(event) != reference_engine.OK
            if count not in pending:
                continue
            pending.remove(count)
            expected = {i: (b.order_count(), b.state_hash()) for i, b in books.items()}
            for name in ("baseline", "fast"):
                if cli_state(args.cli, args.file, count, name) != expected:
                    print(f"MISMATCH after {count} events, book={name}")
                    return 1
            print(f"{count} events: ok, {sum(b.order_count() for b in books.values())} orders")
    print(f"{count} events, {rejected} rejected")
    if pending:
        print(f"never reached: {sorted(pending)}")
    return 1 if pending else 0


if __name__ == "__main__":
    sys.exit(main())
