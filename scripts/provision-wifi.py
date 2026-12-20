"""Send local Wi-Fi settings to a trusted Coldchain UART, without logging them."""
import datetime
import hmac
import secrets
import os
from pathlib import Path
import re
import select
from contextlib import contextmanager
import sys
import termios
import time
import tty
import zlib


def settings_lines(path):
    with path.open("rb") as stream:
        if os.fstat(stream.fileno()).st_mode & 0o077:
            raise SystemExit("Restrict firmware/config/.env permissions to 600")
        return stream.read().splitlines()


def load_frame(path):
    values = {}
    for line in settings_lines(path):
        key, sep, value = line.partition(b"=")
        if key not in (b"WIFI_SSID", b"WIFI_PASSWORD"):
            continue
        if not sep or key in values or any(c < 32 or c == 127 for c in value):
            raise SystemExit("Invalid or duplicate Wi-Fi setting")
        values[key] = value
    ssid = values.get(b"WIFI_SSID", b"")
    password = values.get(b"WIFI_PASSWORD", b"")
    if not 1 <= len(ssid) <= 32 or not 8 <= len(password) <= 63:
        raise SystemExit("Expected 1-32 SSID bytes and 8-63 passphrase bytes")
    body = f"CCW1={ssid.hex()}:{password.hex()}".encode()
    return body + b":%08x\n" % zlib.crc32(body)


def cloud_frame(path, persist=False):
    config = {}
    for line in settings_lines(path):
        name, _, value = line.partition(b"=")
        if name.startswith(b"IOTDA_"):
            if name in config or not value:
                raise SystemExit("Invalid or duplicate IoTDA setting")
            config[name] = value
    host = config.get(b"IOTDA_MQTT_HOST", b"")
    device = config.get(b"IOTDA_DEVICE_ID", b"")
    secret = config.get(b"IOTDA_DEVICE_SECRET", b"")
    if (not re.fullmatch(rb"[a-z0-9.-]+\.iotda-device\.cn-north-4\.myhuaweicloud\.com", host)
            or len(host) > 95 or not re.fullmatch(rb"[A-Za-z0-9_-]{1,64}", device) or not secret):
        raise SystemExit("Missing or invalid Beijing IoTDA settings")
    if persist:
        if len(secret) > 64:
            raise SystemExit("IoTDA secret exceeds device capacity")
        body = b"CCI2=" + b":".join([host, device, secret.hex().encode()])
        return body + b":%08x\n" % zlib.crc32(body)
    now = time.time_ns() // 1_000_000
    hour = datetime.datetime.fromtimestamp(now / 1000, datetime.timezone.utc).strftime("%Y%m%d%H").encode()
    password = hmac.digest(hour, secret, "sha256").hex().encode()
    boot = secrets.token_hex(8).encode()
    body = b"CCI1=" + b":".join([host, device, boot, str(now).encode(), hour, password])
    return body + b":%08x\n" % zlib.crc32(body)


def provision(fd, frame, cloud=None, persist=False):
    saved = False
    probe = b"\nCCI1?\n" if cloud else b"\nCCW1?\n"
    if persist and cloud:
        probe = b"\nCCI2?\n"
    probes = 0
    next_probe = 0
    sent = False
    end = time.monotonic() + 6
    pending = b""
    while (now := time.monotonic()) < end:
        if not sent and probes < 3 and now >= next_probe:
            if os.write(fd, probe) != len(probe):
                raise SystemExit("Incomplete UART probe")
            probes += 1
            next_probe = now + 2
        if not select.select([fd], [], [], 0.5)[0]:
            continue
        chunk = os.read(fd, 4096)
        if not chunk:
            raise SystemExit("Serial disconnected")
        pending += chunk
        while b"\n" in pending:
            line, pending = pending.split(b"\n", 1)
            match = re.fullmatch(rb"Coldchain: wifi=([a-z_]+)((?: [a-z]+=(?:-?[0-9]+|0x[a-fA-F0-9]+))*)\r?", line)
            if not match:
                continue
            state = match[1]
            if not sent:
                expected = b"profile_ready" if persist else b"cloud_ready"
                if state != (expected if cloud else b"ready"):
                    continue
                if cloud:
                    payload = cloud_frame(cloud, persist)
                    if not persist:
                        print("mqtt_boot=" + payload.split(b":")[2].decode(), flush=True)
                    if os.write(fd, payload) != len(payload):
                        raise SystemExit("Incomplete cloud configuration")
                    sent = True
                    end = time.monotonic() + 6
                    continue
                if os.write(fd, frame) != len(frame):
                    raise SystemExit("Incomplete UART configuration")
                sent = True
                end = time.monotonic() + 210
                continue
            if cloud and state == b"cloud_accepted":
                print("cloud_accepted", flush=True)
                return provision(fd, frame, persist=persist)
            if state == b"save_error":
                raise SystemExit("Device profile storage failed")
            if state == b"saved":
                saved = True
                print("profile_saved", flush=True)
                continue
            if state not in (b"accepted", b"online", b"found", b"no_match", b"invalid",
                             b"unsupported", b"association_timeout", b"connect_error",
                             b"dhcp_failed", b"dhcp_start_error", b"waiting", b"scan_error",
                             b"scan_timeout", b"scan_result_error"):
                continue
            print((state + match[2]).decode(), flush=True)
            if state == b"online":
                if persist and not saved:
                    raise SystemExit("Device did not confirm storage")
                return
            if state in (b"waiting", b"invalid"):
                raise SystemExit("Provisioning failed")
        pending = pending[-512:]
    raise SystemExit("No DHCP lease" if sent else "No ready response, settings not sent")


@contextmanager
def serial_port(port):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        old = termios.tcgetattr(fd)
        try:
            tty.setraw(fd)
            attr = termios.tcgetattr(fd)
            attr[4] = attr[5] = termios.B115200
            termios.tcsetattr(fd, termios.TCSAFLUSH, attr)
            yield fd
        finally:
            termios.tcsetattr(fd, termios.TCSANOW, old)
    finally:
        os.close(fd)


def main():
    path = Path(__file__).resolve().parents[1] / "firmware/config/.env"
    frame = load_frame(path)
    port = os.environ.get("WS63_PORT", "")
    if not port.startswith(("/dev/cu.", "/dev/ttyUSB", "/dev/ttyACM")):
        raise SystemExit("Set WS63_PORT to the connected serial device")
    cloud = path if os.environ.get("COLDCHAIN_MQTT") == "1" else None
    persist = os.environ.get("COLDCHAIN_PERSIST") == "1"
    if persist and not cloud:
        raise SystemExit("Persistent profile requires COLDCHAIN_MQTT=1")
    with serial_port(port) as fd:
        provision(fd, frame, cloud, persist)


if __name__ == "__main__":
    try:
        main()
    except (OSError, termios.error) as exc:
        sys.exit(f"Wi-Fi configuration or UART error ({exc.args[0]})")
