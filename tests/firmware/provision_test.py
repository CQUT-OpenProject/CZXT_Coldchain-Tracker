"""Exercise the serial sender locally without loading real settings."""
import contextlib
import io
from pathlib import Path
import runpy
import socket
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from unittest.mock import patch

sender = runpy.run_path(str(Path(__file__).resolve().parents[2] / "scripts/provision-wifi.py"))


class ProvisionTest(unittest.TestCase):
    def test_frame(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / ".env"
            path.write_bytes(b"WIFI_SSID=test\nWIFI_PASSWORD=12345678\n")
            path.chmod(0o600)
            self.assertEqual(sender["load_frame"](path), b"CCW1=74657374:3132333435363738:17e25a48\n")
            path.chmod(0o644)
            with self.assertRaises(SystemExit):
                sender["load_frame"](path)
            path.chmod(0o600)
            path.write_bytes(b"WIFI_SSID=x\nWIFI_SSID=y\nWIFI_PASSWORD=12345678\n")
            with self.assertRaises(SystemExit):
                sender["load_frame"](path)

    def test_handshake(self):
        host, board = socket.socketpair()
        with host, board, contextlib.redirect_stdout(io.StringIO()) as output:
            board.sendall(b"unrelated log\nColdchain: wifi=ready\r\nColdchain: wifi=online\r\n")
            sender["provision"](host.fileno(), b"example\n")
            self.assertEqual(board.recv(100), b"\nCCW1?\nexample\n")
            self.assertEqual(output.getvalue(), "online\n")

    def test_cloud_frame(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / ".env"
            path.write_bytes(b"IOTDA_MQTT_HOST=lab.st1.iotda-device.cn-north-4.myhuaweicloud.com\n"
                             b"IOTDA_DEVICE_ID=dev_1\nIOTDA_DEVICE_SECRET=12345678\n")
            path.chmod(0o600)
            with patch("time.time_ns", return_value=1744592400000000000):
                frame = sender["cloud_frame"](path)
            self.assertLessEqual(len(frame), 301)
            self.assertIn(b":2025041401:", frame)
            self.assertIn(b":c75150e6cb841417396819e4d2ee4358a416344a03a083e3a8567074ddec820a:", frame)
            self.assertNotIn(b"IOTDA_DEVICE_SECRET", frame)
            path.chmod(0o644)
            with self.assertRaises(SystemExit):
                sender["cloud_frame"](path)

    def test_cloud_then_wifi(self):
        host, board = socket.socketpair()
        with tempfile.TemporaryDirectory() as folder, host, board:
            board.settimeout(3)
            path = Path(folder) / ".env"
            path.write_bytes(b"IOTDA_MQTT_HOST=lab.st1.iotda-device.cn-north-4.myhuaweicloud.com\n"
                             b"IOTDA_DEVICE_ID=dev_1\nIOTDA_DEVICE_SECRET=secret-for-testing\n")
            path.chmod(0o600)
            with contextlib.redirect_stdout(io.StringIO()) as output, ThreadPoolExecutor(1) as executor:
                result = executor.submit(sender["provision"], host.fileno(), b"wifi-frame\n", path)
                reader = board.makefile("rb")
                self.assertEqual(reader.readline() + reader.readline(), b"\nCCI1?\n")
                board.sendall(b"Coldchain: wifi=cloud_ready\r\n")
                payload = reader.readline()
                self.assertTrue(payload.startswith(b"CCI1="))
                self.assertNotIn(b"secret-for-testing", payload)
                board.sendall(b"Coldchain: wifi=cloud_accepted\r\n")
                self.assertEqual(reader.readline() + reader.readline(), b"\nCCW1?\n")
                board.sendall(b"Coldchain: wifi=ready\r\n")
                self.assertEqual(reader.readline(), b"wifi-frame\n")
                board.sendall(b"Coldchain: wifi=online\r\n")
                result.result(timeout=3)
                reader.close()
            self.assertRegex(output.getvalue(), r"^mqtt_boot=[a-f0-9]{16}\ncloud_accepted\nonline\n$")

    def test_persistent_profile(self):
        host, board = socket.socketpair()
        with tempfile.TemporaryDirectory() as folder, host, board:
            board.settimeout(3)
            path = Path(folder) / ".env"
            path.write_bytes(b"IOTDA_MQTT_HOST=lab.st1.iotda-device.cn-north-4.myhuaweicloud.com\n"
                             b"IOTDA_DEVICE_ID=dev_1\nIOTDA_DEVICE_SECRET=0123\n")
            path.chmod(0o600)
            with contextlib.redirect_stdout(io.StringIO()) as output, ThreadPoolExecutor(1) as executor:
                result = executor.submit(sender["provision"], host.fileno(), b"wifi-frame\n", path, True)
                with board.makefile("rb") as reader:
                    self.assertEqual(reader.readline() + reader.readline(), b"\nCCP1?\n")
                    board.sendall(b"Coldchain: wifi=profile_ready\r\n")
                    frame = reader.readline()
                    self.assertTrue(frame.startswith(b"CCP1="))
                    self.assertIn(b":dev_1:30313233:", frame)
                    board.sendall(b"Coldchain: wifi=cloud_accepted\r\n")
                    self.assertEqual(reader.readline() + reader.readline(), b"\nCCW1?\n")
                    board.sendall(b"Coldchain: wifi=ready\r\n")
                    self.assertEqual(reader.readline(), b"wifi-frame\n")
                    board.sendall(b"Coldchain: wifi=saved\r\nColdchain: wifi=online\r\n")
                    result.result(timeout=3)
            self.assertEqual(output.getvalue(), "cloud_accepted\nprofile_saved\nonline\n")

    def test_no_handshake(self):
        host, board = socket.socketpair()
        with host, board, patch("time.monotonic", side_effect=[0, 0, 2, 4, 7]), \
                patch("select.select", return_value=([], [], [])):
            with self.assertRaises(SystemExit):
                sender["provision"](host.fileno(), b"example\n")
            self.assertEqual(board.recv(100), b"\nCCW1?\n" * 3)


if __name__ == "__main__":
    unittest.main()
