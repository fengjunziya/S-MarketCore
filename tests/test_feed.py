"""Exercise the compiled client against a local TLS WebSocket exchange."""

import ipaddress
import json
import os
import pathlib
import ssl
import subprocess
import sys
import threading
import time
import unittest
from datetime import datetime, timedelta, timezone

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID
from websockets.exceptions import ConnectionClosed
from websockets.sync.server import serve


ROOT = pathlib.Path(__file__).resolve().parents[1]
EXE = ROOT / ("build/Release/marketcore-feed.exe" if os.name == "nt" else "build/marketcore-feed")


def confirmation(channel="level2_50", product="BTC-USD"):
    return json.dumps({"type": "subscriptions", "channels": [
        {"name": channel, "product_ids": [product]},
        {"name": "heartbeat", "product_ids": [product]},
    ]})


def snapshot(price, levels=1):
    return json.dumps({"type": "snapshot", "product_id": "BTC-USD",
                       "bids": [[str(price - i), "0.02300000"] for i in range(levels)],
                       "asks": [[str(price + 1), "0.01234567"]]})


def update(price):
    return json.dumps({"type": "l2update", "product_id": "BTC-USD",
                       "changes": [["buy", str(price), "0.00000000"]]})


def create_test_certificate(directory):
    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "MarketCore test")])
    now = datetime.now(timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name)
            .public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now - timedelta(minutes=10)).not_valid_after(now + timedelta(days=1))
            .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
            .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]),
                           critical=False)
            .sign(key, hashes.SHA256()))
    ca = directory / "test.pem"
    private = directory / "test-key.pem"
    ca.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    private.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                          serialization.NoEncryption()))
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(ca, private)
    return tls, ca


class FeedTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        directory = ROOT / "build" / "test-tls" / str(os.getpid())
        directory.mkdir(parents=True, exist_ok=True)
        cls.tls, cls.ca = create_test_certificate(directory)

    def exchange(self, scenario, *args, timeout=15, host="127.0.0.1"):
        attempts = []
        errors = []

        def handle(ws):
            try:
                request = json.loads(ws.recv(timeout=4))
                self.assertEqual(request, {"type": "subscribe", "product_ids": ["BTC-USD"],
                                           "channels": ["level2_batch", "heartbeat"]})
                attempts.append(request)
                scenario(ws, len(attempts))
            except ConnectionClosed:
                pass
            except Exception as exc:
                errors.append(exc)

        with serve(handle, "127.0.0.1", 0, ssl=self.tls, compression=None, close_timeout=1) as server:
            runner = threading.Thread(target=server.serve_forever)
            runner.start()
            try:
                result = subprocess.run(
                    [EXE, "--host", host, "--port", str(server.socket.getsockname()[1]),
                     "--ca-file", str(self.ca), *args],
                    capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)
            except subprocess.TimeoutExpired as exc:
                self.fail(f"client exceeded {timeout}s\n{(exc.stderr or b'').decode(errors='replace')}")
            finally:
                server.shutdown()
                runner.join()
        if errors:
            raise errors[0]
        return result, len(attempts)

    def test_fragmented_snapshot_and_fresh_snapshot_on_reconnect(self):
        first = snapshot(60000, levels=5000)
        fresh = snapshot(61000)

        def scenario(ws, n):
            if n == 1:
                ws.send(confirmation())
                ws.send('{"type":"future_message"}')
                ws.send(first.replace("BTC-USD", "ETH-USD"))
                ws.send([first[:4096], first[4096:]])
                ws.send(update(60000))
                ws.close(1012, "exchange restarting")
            elif n == 2:
                ws.send(confirmation())
                ws.send(update(60500))  # New connection still needs its own snapshot.
            else:
                ws.send(fresh)
                ws.send(update(61000))
                ws.send(confirmation(channel="level2_batch"))

        result, attempts = self.exchange(scenario, "--updates", "2", "--raw")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 3)
        self.assertEqual(result.stdout.splitlines(), [first, update(60000), fresh, update(61000)])
        self.assertIn("WebSocket closed code=1012 reason=exchange restarting", result.stderr)
        self.assertIn("l2update arrived before the session snapshot", result.stderr)

    def test_rejected_subscription(self):
        for response, expected in [
            (confirmation(product="ETH-USD"), "did not confirm"),
            ('{"type":"error","message":"Failed to subscribe","reason":"unknown product"}', "unknown product"),
        ]:
            with self.subTest(response=response):
                def reject(ws, n):
                    ws.send(snapshot(100))
                    ws.send(response)
                result, attempts = self.exchange(reject, "--updates", "1", "--raw")
                self.assertEqual(attempts, 1)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                self.assertIn(expected, result.stderr)

    def test_invalid_json_ends_the_session(self):
        def scenario(ws, n):
            ws.send(confirmation())
            ws.send(snapshot(100 * n))
            if n == 1:
                ws.send('{"type":"l2update",')
            else:
                ws.send(update(200))

        result, attempts = self.exchange(scenario, "--updates", "1")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 2)
        rows = result.stdout.splitlines()
        self.assertEqual(len(rows), 3)
        self.assertTrue(rows[0].startswith("session=1 rx=2 type=snapshot"))
        self.assertTrue(rows[1].startswith("session=2 rx=2 type=snapshot"))
        self.assertTrue(rows[2].startswith("session=2 rx=3 type=l2update"))

    def test_normalized_batch_is_atomic_and_recovers(self):
        def scenario(ws, n):
            ws.send(confirmation())
            ws.send(json.dumps({"type": "snapshot", "product_id": "BTC-USD",
                                "bids": [[f"{n}00.05", "1.2500"]], "asks": []}))
            changes = [["buy", "200.05", "0.25"], ["sell", "201.10", "0"]]
            if n == 1:
                changes[1][1] = "201.11"  # Off the configured 0.05 grid.
            ws.send(json.dumps({"type": "l2update", "product_id": "BTC-USD",
                                "time": "1970-01-01T00:00:01.123456789Z", "changes": changes}))

        result, attempts = self.exchange(scenario, "--updates", "1", "--normalized",
                                         "--increments", "0.05", "0.25")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 2)
        self.assertIn("changes[1]", result.stderr)
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([(r["session"], r["type"]) for r in rows],
                         [(1, "snapshot"), (2, "snapshot"), (2, "update")])
        self.assertEqual(rows[1]["levels"], [{"side": "bid", "price_ticks": 4001, "quantity_units": 5}])
        self.assertEqual(rows[2]["levels"], [{"side": "bid", "price_ticks": 4001, "quantity_units": 1},
                                             {"side": "ask", "price_ticks": 4022, "quantity_units": 0}])
        self.assertIsNone(rows[1]["exchange_time_ns"])
        self.assertIsNone(rows[2]["exchange_sequence"])
        self.assertEqual(rows[2]["exchange_time_ns"], 1123456789)
        self.assertEqual(rows[2]["receive_index"], 3)
        self.assertGreater(rows[2]["received_us"], 0)

    def test_heartbeat_timeout_and_quiet_market(self):
        def scenario(ws, n):
            ws.send(confirmation())
            ws.send(snapshot(100 * n))
            product = "ETH-USD" if n == 1 else "BTC-USD"
            for _ in range(12):
                ws.send(json.dumps({"type": "heartbeat", "product_id": product}))
                time.sleep(1)
            ws.send(update(100 * n))

        result, attempts = self.exchange(scenario, "--updates", "1", "--raw", timeout=40)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 2)
        self.assertIn("heartbeat timed out", result.stderr)
        self.assertEqual(result.stdout.splitlines(), [snapshot(100), snapshot(200), update(200)])

    def test_certificate_host_mismatch(self):
        result, attempts = self.exchange(lambda ws, n: None, "--updates", "1", host="localhost")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(attempts, 0)
        self.assertEqual(result.stdout, "")
        self.assertIn("TLS certificate verification failed", result.stderr)

    def test_heartbeat_does_not_replace_initial_snapshot(self):
        def scenario(ws, n):
            ws.send(confirmation())
            if n == 1:
                for _ in range(22):
                    ws.send('{"type":"heartbeat","product_id":"BTC-USD"}')
                    time.sleep(1)
            else:
                ws.send(snapshot(200))
                ws.send(update(200))

        result, attempts = self.exchange(scenario, "--updates", "1", "--raw", timeout=32)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 2)
        self.assertIn("subscription confirmation or snapshot timed out", result.stderr)
        self.assertEqual(result.stdout.splitlines(), [snapshot(200), update(200)])


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        EXE = pathlib.Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
