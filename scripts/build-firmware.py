"""Fetch the pinned BearPi-Pico H3863 SDK and run Docker firmware build/plan/probe/flash."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REVISION = "08d2880956249642cc90d7eae9b80ed721646967"
URL = "https://gitee.com/bearpi/bearpi-pico_h3863.git"
CACHE = Path("build/ws63").resolve()
SDK = CACHE / "sdk.git"
PLATFORM = "linux/amd64"


def run(*args: str) -> None:
    subprocess.run(args, check=True)


def main() -> None:
    if len(sys.argv) > 2:
        raise SystemExit("Expected build, plan, probe or flash")
    mode = sys.argv[1] if len(sys.argv) == 2 else "build"
    if mode not in ("build", "plan", "probe", "flash"):
        raise SystemExit("Expected build, plan, probe or flash")

    port = os.environ.get("WS63_PORT", "")
    baud = os.environ.get("WS63_BAUD", "1000000")
    device = mode in ("flash", "probe")
    if device and not re.fullmatch(r"/dev/tty(?:USB|ACM)\d+", port):
        raise SystemExit("Set WS63_PORT to a Linux serial port such as /dev/ttyUSB0")
    if not re.fullmatch(r"\d+", baud) or not 1 <= int(baud) <= 4_000_000:
        raise SystemExit("WS63_BAUD must be an integer between 1 and 4000000")

    image = "coldchain-ws63:sdk" if mode == "build" else "coldchain-ws63:local"

    CACHE.mkdir(parents=True, exist_ok=True)
    archive = CACHE / f"{REVISION}.tar"
    if mode != "probe" and not archive.exists():
        if not SDK.exists():
            run("git", "init", "--bare", str(SDK))
        run("git", "-C", str(SDK), "fetch", "--depth=1", URL, REVISION)
        temp = archive.with_suffix(".tar.tmp")
        run("git", "-C", str(SDK), "archive", "--format=tar", f"--output={temp}", REVISION)
        temp.replace(archive)

    run(
        "docker",
        "build",
        "--platform",
        PLATFORM,
        "--target",
        "sdk" if mode == "build" else "workstation",
        "-t",
        image,
        "firmware/toolchain",
    )

    initialize = os.environ.get("COLDCHAIN_INIT_BLANK") == "1"
    logging = os.environ.get("COLDCHAIN_LOG_BATCHES") == "1"
    if initialize and logging:
        raise SystemExit("Choose initialization or batch logging, not both")
    mqtt = os.environ.get("COLDCHAIN_MQTT") == "1"
    if initialize and mqtt:
        raise SystemExit("MQTT diagnostics cannot initialize storage")
    durable = os.environ.get("COLDCHAIN_DURABLE") == "1"
    if durable and (not mqtt or logging):
        raise SystemExit("Durable mode requires MQTT and exclusive storage")

    runtime = [
        "run",
        "--rm",
        "--platform",
        PLATFORM,
        "--network=none",
        *(["-e", "COLDCHAIN_INIT_BLANK=1"] if initialize else []),
        *(["-e", "COLDCHAIN_DURABLE=1"] if durable else []),
        *(["-e", "COLDCHAIN_MQTT=1"] if mqtt else []),
        *(["-e", "COLDCHAIN_WIFI=1"] if mqtt or os.environ.get("COLDCHAIN_WIFI") == "1" else []),
        *(["-e", "COLDCHAIN_LOG_BATCHES=1"] if logging else []),
        "-e",
        f"WS63_BAUD={baud}",
        *(["--device", f"{port}:/dev/ttyUSB0"] if device else []),
    ]

    if mode == "probe":
        run(
            "docker",
            *runtime,
            "--entrypoint",
            "ws63flash",
            image,
            "probe",
            "--baud",
            baud,
            "/dev/ttyUSB0",
        )
        return

    board_local = Path("firmware/config/board.local.h").resolve()
    output = Path(tempfile.mkdtemp(prefix="output-", dir=CACHE))
    try:
        run(
            "docker",
            *runtime,
            "-v",
            f"{archive}:/sdk.tar:ro",
            "-v",
            f"{Path('firmware/src').resolve()}:/project/src:ro",
            *(["-v", f"{board_local}:/project/board.local.h:ro"] if board_local.exists() else []),
            "-v",
            f"{Path('firmware/CMakeLists.txt').resolve()}:/project/CMakeLists.txt:ro",
            "-v",
            f"{output}:/out",
            image,
            mode,
        )
        print("WS63 output:", output)
    except Exception:
        if (output / "SHA256SUMS").exists():
            print("WS63 output:", output, file=sys.stderr)
        else:
            shutil.rmtree(output, ignore_errors=True)
        raise


if __name__ == "__main__":
    main()
