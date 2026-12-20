"""Verify offline serial capture logs for timing, storage readback, and batch rotation."""
from pathlib import Path
import re
import sys

SAMPLE_RE = re.compile(
    r"Coldchain: seq=(\d+) elapsed_ms=(\d+) temp=(valid|failed|not_due) "
    r"value10=(-?\d+) door=(?:open|closed|error) opto=-?\d+\s*$"
)
BATCH_RE = re.compile(r"Coldchain: batch=([1-4]) bytes=([1-9]\d*) crc=(0x[0-9a-f]+)", re.I)
BATCH_END_RE = re.compile(r"Coldchain: batch=([1-4]) bytes=([1-9]\d*) crc=(0x[0-9a-f]+)\s*$", re.I)
GEN_RE = re.compile(r"Coldchain: log_generation=(\d+)")
STORAGE_RE = re.compile(r"Coldchain: storage=(init|read) rc=0 bytes=([1-9]\d*) crc=(0x[0-9a-f]+)\s*$", re.I)


def fail(message: str) -> None:
    raise SystemExit(message)


def check_rotate(lines: list[str]) -> None:
    previous = None
    changes = 0
    files: list[str | None] = []
    for line in lines:
        if re.search(r"Coldchain: (storage_full|log_stopped)", line):
            fail(line)
        if "Coldchain: batches=" in line:
            files = []
        batch = BATCH_RE.search(line)
        if batch:
            idx = int(batch[1]) - 1
            while len(files) <= idx:
                files.append(None)
            files[idx] = batch[3]
        match = GEN_RE.search(line)
        if not match or int(match[1]) < 4:
            continue
        generation = int(match[1])
        if sum(1 for item in files if item) != 4:
            fail("Expected 4 batches before rotation check")
        if previous is not None:
            prev_gen, prev_files = previous
            if generation != prev_gen + 1:
                fail(f"Expected generation {prev_gen + 1}, got {generation}")
            for i, crc in enumerate(files):
                if (crc != prev_files[i]) != (i == (generation - 1) % 4):
                    fail(f"Unexpected CRC change at slot {i + 1} for generation {generation}")
            changes += 1
        previous = (generation, list(files))
    if changes < 2:
        fail("Capture at least two consecutive rotations")
    print("Verified rotations:", changes)


def find_index(lines: list[str], predicate, start: int = 0) -> int:
    for i in range(start, len(lines)):
        if predicate(lines[i]):
            return i
    return -1


def main() -> None:
    if len(sys.argv) < 2:
        fail("Pass a serial capture file")
    path = sys.argv[1]
    flags = set(sys.argv[2:])
    lines = Path(path).read_text(encoding="utf-8").splitlines()

    if "--rotate" in flags:
        check_rotate(lines)
        return

    offset = 0
    if "--storage" in flags:
        init = find_index(lines, lambda line: (m := STORAGE_RE.search(line)) is not None and m[1] == "init")
        if init < 0:
            fail("Missing successful initialization")
        boot = find_index(lines, lambda line: "Coldchain Tracker: boot" in line, init + 1)
        if boot <= init:
            fail("Missing reset after initialization")
        read = find_index(
            lines,
            lambda line: (m := STORAGE_RE.search(line)) is not None and m[1] == "read",
            boot + 1,
        )
        if read <= boot:
            fail("Missing successful read after reset")
        if not any("flash_probe=nonblank" in line for line in lines[boot:read]):
            fail("Missing flash_probe=nonblank after reset")
        expected = STORAGE_RE.search(lines[init]).groups()[1:]  # type: ignore[union-attr]
        actual = STORAGE_RE.search(lines[read]).groups()[1:]  # type: ignore[union-attr]
        if actual != expected:
            fail(f"Readback mismatch: expected {expected}, got {actual}")
        print(f"Verified readback of {expected[0]} bytes, CRC {expected[1]}.")
        offset = read

    if "--batches" in flags:
        full = find_index(lines, lambda line: "Coldchain: batches=4 free_blocks=1" in line)
        if full < 0:
            fail("Missing final batch summary")
        boot = find_index(lines, lambda line: "Coldchain Tracker: boot" in line, full + 1)
        if boot <= full:
            fail("Missing reset after the last batch")

        def snapshot(segment: list[str]):
            batches: dict[str, tuple[str, str]] = {}
            for line in segment:
                match = BATCH_END_RE.search(line)
                if not match:
                    continue
                bid, byte_count, crc = match.groups()
                if bid in batches and batches[bid] != (byte_count, crc):
                    fail(f"Batch {bid} changed within segment")
                batches[bid] = (byte_count, crc)
            if len(batches) != 4:
                fail(f"Expected 4 batches, got {len(batches)}")
            if not any("Coldchain: batches=4 free_blocks=1" in line for line in segment):
                fail("Missing batches=4 free_blocks=1 summary")
            if sum(1 for line in segment if "Coldchain: storage_full event=" in line) != 1:
                fail("Expected exactly one storage_full event")
            if not any("Coldchain: log_stopped rc=-28" in line for line in segment):
                fail("Missing log_stopped rc=-28")
            original = next((line for line in segment if "Coldchain: storage=read rc=0 " in line), None)
            if original is None:
                fail("Missing original file check")
            return original, batches

        if snapshot(lines[boot:]) != snapshot(lines[:boot]):
            fail("Batch snapshot mismatch across reset")
        print("Verified four batches, original file and full notifications across reset.")
        offset = boot

    first = None
    count = 0
    max_delay = 0
    for line in lines[offset:]:
        if first is not None and "Coldchain Tracker: boot" in line:
            fail("Board reset during capture")
        if "Coldchain: seq=" not in line:
            continue
        match = SAMPLE_RE.search(line)
        if not match:
            fail(f"Invalid sample at slot {count}")
        seq, ms, status, value = match.groups()
        seq = int(seq)
        if first is None:
            if seq % 30:
                continue
            first = seq
        expected = first + count
        if seq != expected:
            fail(f"Expected seq {expected}, got {seq}")
        delay = int(ms) - seq * 1000
        if not 0 <= delay < 1000:
            fail(f"Sample {seq} outside its one-second slot")
        if (status == "not_due") != (seq % 3 != 0):
            fail(f"Unexpected temperature status {status} at seq {seq}")
        if status != "valid" and int(value) != 0:
            fail(f"Unexpected temperature value at seq {seq}")
        max_delay = max(max_delay, delay)
        count += 1
        if count == 30:
            break
    if count != 30:
        fail(f"Expected 30 samples, got {count}")
    print(f"Verified 30 samples over 30 s, max schedule offset {max_delay} ms.")


if __name__ == "__main__":
    main()
