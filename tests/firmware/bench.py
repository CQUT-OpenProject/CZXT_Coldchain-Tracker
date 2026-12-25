"""Verify offline serial capture logs for sample timing."""
from pathlib import Path
import re
import sys

SAMPLE_RE = re.compile(
    r"Coldchain: seq=(\d+) elapsed_ms=(\d+) temp=(valid|failed|not_due) "
    r"value10=(-?\d+) door=(?:open|closed|error) opto=-?\d+\s*$"
)


def fail(message: str) -> None:
    raise SystemExit(message)


def main() -> None:
    if len(sys.argv) != 2:
        fail("Pass a serial capture file")
    path = sys.argv[1]
    lines = Path(path).read_text(encoding="utf-8").splitlines()

    first = None
    count = 0
    max_delay = 0
    for line in lines:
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
