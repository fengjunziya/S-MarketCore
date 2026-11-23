"""Verify the fixed Coinbase recording and measure a local Release build offline."""

import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory
from time import perf_counter_ns


HERE = Path(__file__).resolve().parent
BUILD = HERE.parent / "build"
DATA = HERE / "data"


def verify_hash(data, expected, label):
    actual = hashlib.sha256(data).hexdigest()
    if actual != expected:
        raise ValueError(f"{label} SHA-256 mismatch: expected {expected}, got {actual}")


def verified_replay(feed, recording, mode, manifest):
    command = [feed, "--replay", recording, "--" + mode]
    first = subprocess.check_output(command, stderr=subprocess.PIPE)
    if first != subprocess.check_output(command, stderr=subprocess.PIPE):
        raise ValueError(f"two --{mode} replays produced different output")
    canonical = first.replace(b"\r\n", b"\n")
    verify_hash(canonical, manifest[f"{mode}_sha256_lf"], f"--{mode} (LF)")
    if mode == "features":
        verify_hash(canonical.replace(b"\n", b"\r\n"), manifest["live_features_sha256_crlf"],
                    "live capture comparison (CRLF)")
    return canonical


def median_ms(operation, runs):
    operation()  # Prime the file cache and the output path before collecting samples.
    samples = []
    for _ in range(runs):
        start = perf_counter_ns()
        operation()
        samples.append((perf_counter_ns() - start) / 1_000_000)
    return median(samples)


def measure_io(feed, recording, rows, runs):
    buffer = bytearray(256 * 1024)
    destination = recording.parent / "features.jsonl"

    def read_recording():
        with recording.open("rb") as source:
            while source.readinto(buffer):
                pass

    def write_rows():
        with destination.open("wb") as output:
            for row in rows:
                output.write(row)
                output.flush()

    def replay_to_null():
        subprocess.run([feed, "--replay", recording, "--features"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=True)

    measurements = {
        "warm_read_ms": median_ms(read_recording, runs),
        "file_write_flush_per_row_ms": median_ms(write_rows, runs),
        "cli_replay_features_to_null_ms": median_ms(replay_to_null, runs),
    }
    if destination.stat().st_size != sum(map(len, rows)):
        raise ValueError("unexpected size of the file output")
    return measurements


def measure_terminal(rows, count):
    lines = [row.decode("utf-8") for row in rows[:count]]
    start = perf_counter_ns()
    for line in lines:
        sys.stderr.write(line)
        sys.stderr.flush()
    return {"rows": count, "write_flush_ms": (perf_counter_ns() - start) / 1_000_000}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runs", type=int, default=7, help="measured repetitions after warm-up (default: 7)")
    parser.add_argument("--bin-dir", type=Path, help="directory containing marketcore-feed and marketcore-bench")
    parser.add_argument("--terminal-rows", type=int, default=0, metavar="N",
                        help="also write the first N preformatted rows to an interactive stderr, flushing each row")
    args = parser.parse_args()
    if args.runs < 1 or args.terminal_rows < 0:
        parser.error("--runs must be positive and --terminal-rows must be nonnegative")
    if args.terminal_rows and not sys.stderr.isatty():
        parser.error("--terminal-rows requires an interactive stderr")
    manifest = json.loads((DATA / "manifest.json").read_text(encoding="utf-8"))
    suffix = ".exe" if os.name == "nt" else ""
    bindir = args.bin_dir
    if bindir is None:
        bindir = BUILD / "Release" if (BUILD / "Release" / ("marketcore-bench" + suffix)).is_file() else BUILD
    feed = (bindir / ("marketcore-feed" + suffix)).resolve(strict=True)
    bench = (bindir / ("marketcore-bench" + suffix)).resolve(strict=True)
    archive = (DATA / manifest["archive"]).read_bytes()
    verify_hash(archive, manifest["archive_sha256"], "gzip archive")
    raw = gzip.decompress(archive)
    verify_hash(raw, manifest["recording_sha256"], "recording")

    BUILD.mkdir(exist_ok=True)
    with TemporaryDirectory(prefix="bench-", dir=BUILD) as work:
        recording = Path(work) / "input.jsonl"
        recording.write_bytes(raw)
        verified_replay(feed, recording, "book", manifest)
        features = verified_replay(feed, recording, "features", manifest)
        rows = features.splitlines(keepends=True)
        if args.terminal_rows > len(rows):
            parser.error(f"recording has only {len(rows)} output rows")

        result = json.loads(subprocess.check_output([bench, recording, "--runs", str(args.runs)]))
        if result["build_config"] != "Release":
            raise ValueError(f"the fixed baseline requires a Release build, got {result['build_config']!r}")
        for key, expected in manifest["expected"].items():
            if result[key] != expected:
                raise ValueError(f"unexpected {key}: expected {expected}, got {result[key]}")
        if result["formatted_rows"] != len(rows) or result["formatted_bytes_lf"] != len(features):
            raise ValueError("benchmark formatting disagrees with --features output size")
        result["recording_bytes"] = len(raw)
        result["verified_sha256"] = {key: manifest[key] for key in
                                    ("recording_sha256", "book_sha256_lf", "features_sha256_lf")}
        result["io"] = measure_io(feed, recording, rows, args.runs)
        if args.terminal_rows:
            result["io"]["terminal"] = measure_terminal(rows, args.terminal_rows)
        print(json.dumps(result, indent=2))


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        if error.stderr:
            sys.stderr.buffer.write(error.stderr)
        sys.exit(f"benchmark: {error}")
    except (OSError, ValueError) as error:
        sys.exit(f"benchmark: {error}")
