"""Compare the C++ CLI's per-event traces with the Python reference, byte for byte.

    python differential_test.py --cli PATH_TO_orderflow [--runs 20] [--events 5000] [--seed 1]
"""

import argparse
import subprocess
import sys
import tempfile
from collections.abc import Callable
from pathlib import Path

import generate_events
import reference_engine

BOOKS = ("baseline", "fast")
SYMBOLS = ("AAA", "BBB", "CCC", "DDD")
INVALID_RATE = 0.1
ACTIVE_ORDERS = 200  # the reference rehashes the whole book after every event

# (cli, book, itch file, trace file) -> None
Runner = Callable[[str, str, Path, Path], None]


def run_cli(cli: str, book: str, itch: Path, trace: Path) -> None:
    subprocess.run([cli, "replay", str(itch), "--book", book, "--trace", str(trace)],
                   check=True, stdout=subprocess.DEVNULL)


def first_difference(expected: bytes, actual: bytes, context: int = 3) -> str | None:
    """None if identical, otherwise a report of the first differing row."""
    if expected == actual:
        return None
    want, got = expected.split(b"\n"), actual.split(b"\n")
    row = next((i for i, (a, b) in enumerate(zip(want, got)) if a != b), min(len(want), len(got)))

    def show(rows: list[bytes]) -> str:
        return repr(rows[row]) if row < len(rows) else "<end of trace>"

    lines = [f"first difference at line {row + 1}"]
    lines += [f"    {line!r}" for line in want[max(0, row - context):row]]
    lines += [f"  reference: {show(want)}", f"  cli:       {show(got)}"]
    return "\n".join(lines)


def check(cli: str, runs: int, events: int, seed: int, workdir: Path,
          runner: Runner = run_cli) -> bool:
    for run_seed in range(seed, seed + runs):
        itch = workdir / f"seed{run_seed}.itch"
        generate_events.generate(str(itch), events, run_seed, SYMBOLS, INVALID_RATE, ACTIVE_ORDERS)
        reference = workdir / "reference.csv"
        with open(itch, "rb") as stream, open(reference, "w", newline="\n") as out:
            reference_engine.write_trace(stream, out)
        expected = reference.read_bytes()
        for book in BOOKS:
            trace = workdir / f"{book}.csv"
            trace.unlink(missing_ok=True)
            runner(cli, book, itch, trace)
            report = first_difference(expected, trace.read_bytes())
            if report:
                print(f"MISMATCH seed={run_seed} events={events} book={book}\n{report}")
                return False
        print(f"seed {run_seed}: ok")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", required=True)
    parser.add_argument("--runs", type=int, default=20)
    parser.add_argument("--events", type=int, default=5000)
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as workdir:
        ok = check(args.cli, args.runs, args.events, args.seed, Path(workdir))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
