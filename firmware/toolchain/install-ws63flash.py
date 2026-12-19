"""Install the pinned Linux executable from the project's public GitHub release."""
import hashlib
import re
import subprocess
import tempfile
from pathlib import Path
from urllib.request import urlopen

TAG = "v0.4.0"
ASSET = "ws63flash-linux-amd64"
BASE = f"https://github.com/CQUT-OpenProject/CZXT_ws63flash/releases/download/{TAG}"


def download(name, limit):
    with urlopen(f"{BASE}/{name}", timeout=60) as response:
        data = response.read(limit + 1)
    if not data or len(data) > limit:
        raise ValueError(f"Invalid size for {name}")
    return data


def install(directory):
    manifest = download("SHA256SUMS", 65536).decode("ascii")
    hashes = re.findall(rf"^([0-9a-f]{{64}})  {re.escape(ASSET)}$", manifest, re.MULTILINE)
    if len(hashes) != 1:
        raise ValueError(f"Expected exactly one SHA-256 for {ASSET}")
    binary = download(ASSET, 16 * 1024 * 1024)
    if hashlib.sha256(binary).hexdigest() != hashes[0]:
        raise ValueError(f"SHA-256 mismatch for {ASSET}")
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        path = Path(tmp) / "ws63flash"
        path.write_bytes(binary)
        path.chmod(0o755)
        version = subprocess.check_output([str(path), "--version"], text=True).strip()
        if version != f"ws63flash {TAG[1:]}":
            raise ValueError(f"Unexpected executable version: {version}")
        path.replace(directory / "ws63flash")


if __name__ == "__main__":
    try:
        install(Path("/usr/local/bin"))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        raise SystemExit(f"Cannot install {ASSET} from {BASE}: {error}") from None
