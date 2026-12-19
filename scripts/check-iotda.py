"""Check a dedicated host diagnostic batch via MQTT and the deployed read API."""
import argparse
import datetime
import hmac
import json
import os
from pathlib import Path
import re
import secrets
import ssl
import time
from urllib.parse import urlencode
from urllib.request import Request, urlopen

import paho.mqtt.client as mqtt


def settings():
    path = Path(__file__).resolve().parents[1] / "firmware/config/.env"
    if path.stat().st_mode & 0o077:
        raise SystemExit("Restrict firmware/config/.env permissions to 600")
    config = {}
    for line in path.read_text().splitlines():
        if line.startswith("IOTDA_"):
            key, _, value = line.partition("=")
            if key in config or not value.strip():
                raise SystemExit("Missing or duplicate IoTDA setting")
            config[key] = value
    host = config["IOTDA_MQTT_HOST"]
    device = config["IOTDA_DEVICE_ID"]
    if not host.endswith(".myhuaweicloud.com") or not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", device):
        raise SystemExit("Invalid IoTDA host or device")
    return host, device, config["IOTDA_DEVICE_SECRET"]


def diagnostic(device):
    return {
        "deviceId": device, "batchId": "host-diagnostics",
        "bootId": "host-" + secrets.token_hex(8), "volumeId": "diag-" + secrets.token_hex(8),
        "uptimeMs": 0, "atMs": time.time_ns() // 1_000_000, "seq": 0,
        "temperature": {"status": "failed", "valueC": None}, "door": "error",
        "position": {"source": "simulated", "lat": 0, "lon": 0},
        "lowC": 2, "highC": 8, "alarm": "unknown", "storage": "ok",
    }


def publish(host, device, secret, record):
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d%H")
    password = hmac.digest(stamp.encode(), secret.encode(), "sha256").hex()
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"{device}_0_1_{stamp}",
                         protocol=mqtt.MQTTv311, reconnect_on_failure=False)
    client.username_pw_set(device, password)
    client.tls_set_context(ssl.create_default_context())
    client.connect(host, 8883, 60)
    try:
        deadline = time.monotonic() + 12
        while not client.is_connected():
            result = client.loop(timeout=1)
            if result != mqtt.MQTT_ERR_SUCCESS or time.monotonic() >= deadline:
                raise SystemExit(f"MQTT connect failed or timed out ({result})")
        print("MQTTS CONNACK Success", flush=True)
        if record is None:
            return
        client.loop_start()
        msg = client.publish(f"$oc/devices/{device}/sys/messages/up",
                             json.dumps({"records": [record]}), qos=1)
        msg.wait_for_publish(timeout=10)
        if not msg.is_published():
            raise SystemExit("MQTT PUBACK timeout")
        print("PUBACK", record["bootId"], flush=True)
    finally:
        client.disconnect()
        client.loop_stop()


def verify(record, timeout, api_base):
    query = urlencode({"batchId": record["batchId"], "fromMs": record["atMs"],
                       "toMs": record["atMs"] + 1})
    base = api_base.rstrip("/") + "/"
    url = base + record["deviceId"] + "/samples?" + query
    deadline = time.monotonic() + timeout
    while True:
        with urlopen(Request(url, headers={"User-Agent": "ColdchainTracker/1.0"}), timeout=10) as response:
            page = json.load(response)
        for item in page["items"]:
            if item["record"] == record and item["source"] == "iotda":
                print("D1 verified", record["bootId"], item["receivedAtMs"] - record["atMs"], "ms")
                return
        if time.monotonic() >= deadline:
            raise SystemExit("PUBACK received but D1 read-back timed out: " + url)
        time.sleep(5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--send", action="store_true", help="Publish one sensorless diagnostic")
    parser.add_argument("--timeout", type=int, default=120, help="Read-back timeout in seconds")
    parser.add_argument("--api-base", default=os.environ.get("COLDCHAIN_API_BASE", ""),
                        help="Deployed API base URL, e.g. https://<your-domain>/api/v1/devices/")
    args = parser.parse_args()
    if args.send and not args.api_base.startswith("https://"):
        raise SystemExit("Set COLDCHAIN_API_BASE or --api-base to https://<your-domain>/api/v1/devices/")
    host, device, secret = settings()
    record = diagnostic(device) if args.send else None
    publish(host, device, secret, record)
    if record:
        verify(record, args.timeout, args.api_base)
