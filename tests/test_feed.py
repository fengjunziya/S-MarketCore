"""Exercise the compiled client against a local TLS WebSocket exchange."""

import ipaddress
import json
import os
import pathlib
import select
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from datetime import datetime, timedelta, timezone
from decimal import Decimal
from http.server import BaseHTTPRequestHandler, HTTPServer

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


def replay(path, *args):
    return subprocess.run([EXE, "--replay", path, *args], capture_output=True, text=True,
                          encoding="utf-8", timeout=10)


def create_test_certificate(directory):
    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "MarketCore test")])
    now = datetime.now(timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name)
            .public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now - timedelta(minutes=10)).not_valid_after(now + timedelta(days=1))
            .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
            .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ipaddress.ip_address("127.0.0.1")),
                                                       x509.DNSName("feed.marketcore.test")]),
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

    def exchange(self, scenario, *args, timeout=15, host="127.0.0.1", proxy=None):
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
            port = str(server.socket.getsockname()[1])
            proxy_args = []
            if proxy is not None:
                proxy.upstream = server.socket.getsockname()
                proxy.authority = host + ":" + port
                proxy_args = ["--proxy", "127.0.0.1", str(proxy.server_port)]
            runner = threading.Thread(target=server.serve_forever)
            runner.start()
            try:
                result = subprocess.run(
                    [EXE, "--host", host, "--port", port, "--ca-file", str(self.ca), *proxy_args, *args],
                    capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout)
            except subprocess.TimeoutExpired as exc:
                self.fail(f"client exceeded {timeout}s\n{(exc.stderr or b'').decode(errors='replace')}")
            finally:
                server.shutdown()
                runner.join()
        if errors:
            raise errors[0]
        return result, len(attempts)

    def test_connect_attempt_limit_finishes_the_recording(self):
        def disconnect(ws, _):
            ws.close(1012, "exchange restarting")

        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            capture = pathlib.Path(directory) / "failed.jsonl"
            result, attempts = self.exchange(disconnect, "--monitor", "--max-connect-attempts", "3",
                                             "--record", str(capture))
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(attempts, 3)
            self.assertIn("connection attempts exhausted (3)", result.stderr)
            self.assertEqual(json.loads(result.stdout.splitlines()[-1])["recording_state"], "complete")
            replayed = replay(capture, "--monitor")
            self.assertEqual(replayed.returncode, 0, replayed.stderr)
            self.assertEqual(json.loads(replayed.stdout.splitlines()[-1])["recording_state"], "verified")

    def test_synchronized_snapshot_resets_attempt_limit(self):
        def scenario(ws, n):
            if n in (2, 4):
                ws.send(confirmation())
                ws.send(snapshot(100))
            if n == 4:
                ws.send(update(100))
            else:
                ws.close(1012, "exchange restarting")

        result, attempts = self.exchange(scenario, "--updates", "1", "--max-connect-attempts", "2", timeout=22)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 4)

    def test_public_subscription_through_http_connect(self):
        tunnels = []

        class LocalTunnel(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_CONNECT(self):
                if self.path != self.server.authority or self.headers.get("Host") != self.server.authority:
                    self.send_error(400)
                    return
                tunnels.append(self.path)
                # This proxy only forwards to the test's own loopback TLS server.
                with socket.create_connection(self.server.upstream, timeout=4) as upstream:
                    self.send_response_only(200)
                    self.end_headers()
                    sockets = (self.connection, upstream)
                    while True:
                        readable, _, _ = select.select(sockets, [], [], 6)
                        if not readable:
                            return
                        for source in readable:
                            payload = source.recv(65536)
                            if not payload:
                                return
                            peer = upstream if source is self.connection else self.connection
                            peer.sendall(payload)

        def scenario(ws, _):
            ws.send(confirmation())
            ws.send(snapshot(100))
            ws.send(update(100))

        with HTTPServer(("127.0.0.1", 0), LocalTunnel) as proxy:
            runner = threading.Thread(target=proxy.serve_forever)
            runner.start()
            try:
                result, attempts = self.exchange(scenario, "--raw", "--updates", "1",
                                                 "--max-connect-attempts", "1", host="feed.marketcore.test",
                                                 proxy=proxy)
            finally:
                proxy.shutdown()
                runner.join()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 1)
        self.assertEqual(tunnels, [proxy.authority])
        self.assertEqual([json.loads(row)["type"] for row in result.stdout.splitlines()], ["snapshot", "l2update"])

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

        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            path = pathlib.Path(directory) / "fragmented.jsonl"
            result, attempts = self.exchange(scenario, "--updates", "2", "--raw", "--record", str(path))
            played = replay(path, "--raw")
            self.assertEqual(played.returncode, 0, played.stderr)
            self.assertEqual(played.stdout, result.stdout)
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

    def test_book_views_match_reference_across_reconnect(self):
        initial = {"type": "snapshot", "product_id": "BTC-USD",
                   "bids": [[str(p), "1"] for p in range(89, 101)],
                   "asks": [[str(p), "2"] for p in range(212, 200, -1)]}
        changed = {"type": "l2update", "product_id": "BTC-USD",
                   "changes": [["buy", "100", "0"], ["sell", "201", "0"], ["buy", "99", "5"],
                               ["buy", "99", "3.5"], ["sell", "999", "0"]]}
        fresh = {"type": "snapshot", "product_id": "BTC-USD", "bids": [["80", "0.01"]], "asks": []}
        moved = {"type": "l2update", "product_id": "BTC-USD",
                 "changes": [["sell", "90", "0.25"], ["buy", "80", "0"]]}

        def scenario(ws, n):
            ws.send(confirmation())
            if n == 1:
                ws.send(json.dumps(initial))
                ws.send('{"type":"heartbeat","product_id":"BTC-USD"}')
                ws.send(json.dumps(changed))
                # The bad final level must end this session without publishing any of the batch.
                ws.send('{"type":"l2update","product_id":"BTC-USD","changes":[["buy","101","2"],["sell","202.001","1"]]}')
            else:
                ws.send(json.dumps(fresh))
                ws.send(json.dumps(moved))

        result, attempts = self.exchange(scenario, "--book", "--updates", "2")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 2)
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([(r["session"], r["type"]) for r in rows],
                         [(1, "snapshot"), (1, "update"), (1, "session_end"),
                          (2, "snapshot"), (2, "update"), (2, "session_end")])
        self.assertEqual(rows[1]["receive_index"], 4)
        self.assertIn("changes[1]", rows[2]["reason"])
        self.assertIn("requested updates received", rows[5]["reason"])
        for ended in (rows[2], rows[5]):
            self.assertEqual((ended["state"], ended["bid_count"], ended["ask_count"]), ("stale", 0, 0))
            self.assertEqual([ended["bids"], ended["asks"]], [[], []])

        bids, asks = {}, {}
        for row, source in zip([rows[0], rows[1], rows[3], rows[4]], [initial, changed, fresh, moved]):
            if source["type"] == "snapshot":
                bids = {Decimal(p): Decimal(q) for p, q in source["bids"]}
                asks = {Decimal(p): Decimal(q) for p, q in source["asks"]}
            else:
                for side, p, q in source["changes"]:
                    levels = bids if side == "buy" else asks
                    price, quantity = Decimal(p), Decimal(q)
                    if quantity:
                        levels[price] = quantity
                    else:
                        levels.pop(price, None)
            self.assertEqual((row["state"], row["bid_count"], row["ask_count"]), ("live", len(bids), len(asks)))
            for key, levels in [("bids", bids), ("asks", asks)]:
                displayed = [(Decimal(v["price"]), Decimal(v["quantity"])) for v in row[key]]
                expected = sorted(levels.items(), reverse=key == "bids")[:10]
                self.assertEqual(displayed, expected)
                for v in row[key]:
                    self.assertEqual(v["price_ticks"] * Decimal(row["price_increment"]), Decimal(v["price"]))
                    self.assertEqual(v["quantity_units"] * Decimal(row["quantity_increment"]), Decimal(v["quantity"]))

    def test_features_follow_committed_quotes_and_session_lifetime(self):
        def scenario(ws, n):
            def send(kind, **fields):
                ws.send(json.dumps({"type": kind, "product_id": "BTC-USD", **fields}))

            ws.send(confirmation())
            if n == 1:
                send("snapshot", bids=[["99.99", "120"], ["99.98", "200"]], asks=[["100.01", "80"]])
                send("heartbeat")
                send("l2update", changes=[["buy", "99.99", "1"], ["buy", "99.99", "60"]],
                     time="1970-01-01T00:00:01.123456789Z", sequence=43)
                send("l2update", changes=[["buy", "99.99", "0"]])
                send("l2update", changes=[["sell", "100.01", "0"]])
                ws.close(1012, "test reconnect")
            else:
                send("snapshot", bids=[["10.00", "4"]], asks=[["10.05", "4"]])
                send("l2update", changes=[["buy", "10.06", "9"], ["sell", "10.05", "0"], ["sell", "10.07", "3"]])

        result, attempts = self.exchange(scenario, "--features", "--updates", "4")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(attempts, 2)
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([(r["session"], r["type"]) for r in rows],
                         [(1, "snapshot"), (1, "update"), (1, "update"), (1, "update"), (1, "session_end"),
                          (2, "snapshot"), (2, "update"), (2, "session_end")])
        self.assertEqual((rows[1]["receive_index"], rows[1]["exchange_time_ns"], rows[1]["exchange_sequence"]),
                         (4, 1123456789, 43))
        for index, bid, bid_qty, ask, ask_qty in [
            (0, "99.99", 120, "100.01", 80), (1, "99.99", 60, "100.01", 80),
            (2, "99.98", 200, "100.01", 80), (5, "10.00", 4, "10.05", 4), (6, "10.06", 9, "10.07", 3)
        ]:
            row = rows[index]
            self.assertTrue(row["available"])
            self.assertIsNone(row["unavailable_reason"])
            self.assertEqual((row["state"], row["product"]), ("live", "BTC-USD"))
            self.assertEqual((row["best_bid"]["price"], Decimal(row["best_bid"]["quantity"])), (bid, bid_qty))
            self.assertEqual((row["best_ask"]["price"], Decimal(row["best_ask"]["quantity"])), (ask, ask_qty))
            self.assertEqual(Decimal(row["spread"]), Decimal(ask) - Decimal(bid))
            self.assertEqual(Decimal(row["mid_price"]), (Decimal(bid) + Decimal(ask)) / 2)
            self.assertAlmostEqual(row["imbalance"], float(Decimal(bid_qty - ask_qty) / (bid_qty + ask_qty)), places=15)
        self.assertEqual(rows[3]["best_bid"]["price"], "99.98")
        self.assertIsNone(rows[3]["best_ask"])
        for index, state, reason in [(3, "live", "missing_ask"), (4, "stale", "stale_book"), (7, "stale", "stale_book")]:
            row = rows[index]
            self.assertEqual((row["state"], row["available"], row["unavailable_reason"]), (state, False, reason))
            self.assertTrue(all(row[key] is None for key in ("spread", "mid_price", "imbalance")))
        self.assertIn("test reconnect", rows[4]["reason"])
        self.assertEqual(rows[7]["reason"], "requested updates received")

    def test_certificate_host_mismatch(self):
        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            path = pathlib.Path(directory) / "tls-error.jsonl"
            result, attempts = self.exchange(lambda ws, n: None, "--updates", "1", "--record", str(path), host="localhost")
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(attempts, 0)
            self.assertEqual(result.stdout, "")
            self.assertIn("TLS certificate verification failed", result.stderr)
            played = replay(path, "--book")
            self.assertEqual(played.returncode, 0, played.stderr)
            self.assertIn("TLS certificate verification failed", json.loads(played.stdout)["reason"])

    def test_record_replay_across_bad_input_and_buffered_confirmation(self):
        initial = '{\n"type":"snapshot","product_id":"BTC-USD","bids":[["99.95","1.00"]],"asks":[["100.05","0.50"]]}'
        change = '{"type":"l2update","product_id":"BTC-USD","changes":[["buy","99.95","0.75"]]}'
        bad = '{"type":"l2update",'
        pending = change.replace("0.75", "0.25")
        sessions = [[confirmation(), initial, '{"type":"heartbeat","product_id":"BTC-USD"}', change, bad],
                    [initial, pending, change, confirmation()]]

        def scenario(ws, n):
            for raw in sessions[n - 1]:
                ws.send(raw)

        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            path = pathlib.Path(directory) / "depth.jsonl"
            live, attempts = self.exchange(scenario, "--features", "--record", str(path), "--updates", "2",
                                           "--increments", "0.05", "0.25")
            self.assertEqual(live.returncode, 0, live.stderr)
            self.assertEqual(attempts, 2)
            rows = [json.loads(line) for line in path.read_bytes().splitlines()]
            self.assertEqual((rows[0]["product"], rows[0]["price_increment"], rows[0]["quantity_increment"]),
                             ("BTC-USD", "0.05", "0.25"))
            frames = [r for r in rows if r["kind"] == "frame"]
            self.assertEqual([(r["session"], r["receive_index"], r["raw"]) for r in frames],
                             [(s, i, raw) for s, group in enumerate(sessions, 1) for i, raw in enumerate(group, 1)])
            self.assertEqual([r["input_error"] for r in rows if r["kind"] == "session_end"], [True, False])
            self.assertEqual(rows[-1], {"kind": "end", "frames": 9, "sessions": 2})
            for pace in ("fast", "realtime"):
                played = replay(path, "--pace", pace, "--features")
                self.assertEqual(played.returncode, 0, played.stderr)
                self.assertEqual(played.stdout, live.stdout)
            raw = replay(path, "--raw")
            self.assertEqual(raw.returncode, 0, raw.stderr)
            self.assertEqual(raw.stdout, "\n".join([initial, change, initial, pending]) + "\n")
            books = replay(path, "--book")
            self.assertEqual(books.returncode, 0, books.stderr)
            self.assertEqual([r["type"] for r in map(json.loads, books.stdout.splitlines())],
                             ["snapshot", "update", "session_end", "snapshot", "update", "session_end"])
            normalized = replay(path, "--normalized")
            self.assertEqual(normalized.returncode, 0, normalized.stderr)
            last = json.loads(normalized.stdout.splitlines()[-1])
            self.assertEqual((last["received_us"], last["receive_index"], last["levels"][0]["quantity_units"]),
                             (frames[6]["received_us"], 2, 1))

    def test_raw_recording_can_be_viewed_as_features_and_existing_file_is_preserved(self):
        def scenario(ws, n):
            for raw in [confirmation(), snapshot(100), update(100)]:
                ws.send(raw)

        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            path = pathlib.Path(directory) / "raw.jsonl"
            live, _ = self.exchange(scenario, "--raw", "--record", str(path), "--updates", "1")
            self.assertEqual(live.returncode, 0, live.stderr)
            original = path.read_bytes()
            self.assertFalse(json.loads(original.splitlines()[0])["validated_depth"])
            raw = replay(path, "--raw")
            self.assertEqual(raw.returncode, 0, raw.stderr)
            self.assertEqual(raw.stdout, live.stdout)
            projected = replay(path, "--features")
            self.assertEqual(projected.returncode, 0, projected.stderr)
            first, second, ended = map(json.loads, projected.stdout.splitlines())
            self.assertEqual((Decimal(first["mid_price"]), second["unavailable_reason"], ended["state"]),
                             (Decimal("100.50"), "missing_bid", "stale"))
            monitored = replay(path, "--monitor")
            self.assertEqual(monitored.returncode, 0, monitored.stderr)
            limited = next(row for row in map(json.loads, monitored.stdout.splitlines()) if row["event"] == "update_limit")
            self.assertEqual((limited["book_state"], limited["unavailable_reason"]), ("live", "missing_bid"))
            again, attempts = self.exchange(scenario, "--record", str(path), "--updates", "1")
            self.assertNotEqual(again.returncode, 0)
            self.assertEqual(attempts, 0)
            self.assertEqual(path.read_bytes(), original)

    def test_failed_subscription_is_a_complete_recording_without_a_snapshot(self):
        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            path = pathlib.Path(directory) / "rejected.jsonl"
            rejected = json.dumps({"type": "error", "message": "交易所拒绝订阅"}, ensure_ascii=False)
            live, _ = self.exchange(lambda ws, n: ws.send(rejected),
                                    "--record", str(path), "--book")
            self.assertNotEqual(live.returncode, 0)
            played = replay(path, "--book")
            self.assertEqual(played.returncode, 0, played.stderr)
            self.assertEqual(played.stdout, live.stdout)
            self.assertEqual(json.loads(played.stdout)["state"], "stale")
            self.assertIn("交易所拒绝订阅", json.loads(played.stdout)["reason"])
            monitored = replay(path, "--monitor")
            self.assertEqual(monitored.returncode, 0, monitored.stderr)
            last = json.loads(monitored.stdout.splitlines()[-1])
            self.assertEqual((last["parse_errors"], last["protocol_errors"], last["recording_state"]), (0, 1, "verified"))

    def test_monitor_idle_backlog_reconnect_and_replay(self):
        initial, staged = snapshot(100, levels=12), update(100)

        def scenario(ws, n):
            if n == 1:
                ws.send(initial)
                ws.send(staged)
                time.sleep(0.35)  # The real pending queue should be visible before acknowledgement.
                ws.send(confirmation())
                ws.send('{"type":"heartbeat","product_id":"BTC-USD"}')
                ws.send('{"type":"heartbeat","product_id":"ETH-USD"}')
                time.sleep(0.35)  # Keep the top of book unchanged and the timer running.
                ws.send('{"type":')
            else:
                ws.send(confirmation())
                ws.send(snapshot(200))
                ws.send('{"type":"l2update","product_id":"BTC-USD","changes":[["buy","200","2"]]}')

        args = ["--monitor", "--interval-ms", "50"]
        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            path = pathlib.Path(directory) / "monitor.jsonl"
            live, attempts = self.exchange(scenario, *args, "--updates", "2", "--record", str(path))
            self.assertEqual(live.returncode, 0, live.stderr)
            self.assertEqual(attempts, 2)
            reports = list(map(json.loads, live.stdout.splitlines()))
            self.assertTrue(any(r["event"] == "sample" and r["pending_messages"] == 2 and
                                r["pending_bytes"] == len(initial) + len(staged) for r in reports))
            quiet = [r for r in reports if r["event"] == "sample" and r["connection_state"] == "ready" and
                     r["frames_received"] == 5 and r["heartbeats"] == 1]
            self.assertTrue(any(r["heartbeat_age_ms"] >= 50 and r["receive_age_ms"] >= 40 and
                                r["timer_lag_ms"] >= 0 and r["available"] for r in quiet))
            ready = next(r for r in reports if r["event"] == "ready")
            self.assertEqual((ready["book_receive_index"], ready["last_receive_index"], ready["updates_applied"]), (2, 3, 1))
            self.assertEqual([Decimal(q["price"]) for q in ready["bids"]], list(range(99, 89, -1)))
            self.assertEqual((ready["bid_count"], ready["spread"], ready["mid_price"]), (11, "2.00", "100.00"))
            ended = next(r for r in reports if r["event"] == "session_end")
            self.assertEqual((ended["book_state"], ended["unavailable_reason"], ended["bids"]),
                             ("stale", "stale_book", ready["bids"]))
            new = next(r for r in reports if r["event"] == "session_start" and r["session"] == 2)
            self.assertEqual((new["connection_state"], new["book_state"], new["bids"], new["last_heartbeat_us"]),
                             ("connecting", "waiting_for_snapshot", [], None))
            final = reports[-1]
            counters = ["frames_received", "snapshots_applied", "updates_applied", "reconnects", "heartbeats",
                        "parse_errors", "protocol_errors", "pending_messages", "peak_pending_messages"]
            self.assertEqual([final[k] for k in counters], [9, 2, 2, 1, 1, 1, 0, 0, 2])
            self.assertEqual(final["recording_state"], "complete")
            fast, paced = replay(path, *args), replay(path, *args, "--pace", "realtime")
            self.assertEqual((fast.returncode, paced.returncode), (0, 0), fast.stderr + paced.stderr)
            self.assertEqual(fast.stdout, paced.stdout)
            historical = json.loads(fast.stdout.splitlines()[-1])
            self.assertEqual(historical["recording_state"], "verified")
            for key in counters + ["last_received_us", "book_receive_index", "bids", "asks", "reason"]:
                self.assertEqual(historical[key], final[key], key)

            # Cut the tape just after the first acknowledgement, while the replayed book is live.
            broken = pathlib.Path(directory) / "cut.jsonl"
            broken.write_bytes(b"".join(path.read_bytes().splitlines(keepends=True)[:4]))
            played = replay(broken, *args)
            self.assertNotEqual(played.returncode, 0)
            failure = json.loads(played.stdout.splitlines()[-1])
            self.assertEqual((failure["recording_state"], failure["connection_state"], failure["book_state"],
                              failure["available"], failure["parse_errors"]), ("invalid", "unknown", "stale", False, 0))
            self.assertIn("recording line 5", failure["recording_error"])

    def test_monitor_recorded_clock_and_error_boundary(self):
        path = ROOT / "tests" / "data" / "monitor-reconnect.jsonl"
        args = ["--monitor", "--interval-ms", "50"]
        fast, paced = replay(path, *args), replay(path, *args, "--pace", "realtime")
        self.assertEqual((fast.returncode, paced.returncode), (0, 0), fast.stderr + paced.stderr)
        self.assertEqual(fast.stdout, paced.stdout)
        rows = list(map(json.loads, fast.stdout.splitlines()))
        samples = {r["elapsed_us"]: r for r in rows if r["event"] == "sample"}
        self.assertEqual(samples[50_000]["pending_messages"], 1)
        self.assertEqual((samples[170_000]["last_received_us"], samples[170_000]["receive_age_ms"]), (900000, 50))
        self.assertEqual((samples[220_000]["last_heartbeat_us"], samples[220_000]["heartbeat_age_ms"]), (890000, 40))
        closing = samples[270_000]
        self.assertEqual((closing["connection_state"], closing["book_state"], closing["parse_errors"],
                          closing["available"], closing["spread"]), ("closing", "stale", 1, False, None))
        limited = next(row for row in rows if row["event"] == "update_limit")
        self.assertEqual((limited["reconnects"], limited["book_receive_index"], limited["mid_price"],
                          limited["imbalance"]), (1, 3, "105.005", 0))
        closing = samples[570_000]
        self.assertEqual((closing["connection_state"], closing["available"], closing["bids"]),
                         ("closing", False, limited["bids"]))

    def test_replay_timing_and_incomplete_recordings(self):
        header = {"kind": "header", "format": "marketcore.coinbase.level2", "version": 1, "product": "BTC-USD",
                  "price_increment": "0.01", "quantity_increment": "0.00000001", "validated_depth": True,
                  "update_limit": 0}
        # The initial clock offset is arbitrary. The wall clock steps backwards between two frames.
        start = 60_000_000
        frames = [{"kind": "frame", "session": 1, "receive_index": i + 1, "received_us": 100 - i,
                   "elapsed_us": start + i * 80_000, "raw": raw}
                  for i, raw in enumerate([confirmation(), snapshot(100), update(100)])]
        ended = {"kind": "session_end", "session": 1, "reason": "interrupted", "input_error": False,
                 "elapsed_us": start + 200_000}
        footer = {"kind": "end", "sessions": 1, "frames": 3}
        rows = [header, *frames, ended, footer]

        def encode(records):
            return "".join(json.dumps(row) + "\n" for row in records).encode()

        with tempfile.TemporaryDirectory(dir=self.ca.parent) as directory:
            path = pathlib.Path(directory) / "sample.jsonl"
            path.write_bytes(encode(rows))
            fast = replay(path, "--features")
            before = time.monotonic()
            paced = replay(path, "--features", "--pace", "realtime")
            self.assertGreaterEqual(time.monotonic() - before, 0.19)
            self.assertEqual((fast.returncode, paced.returncode), (0, 0), fast.stderr + paced.stderr)
            self.assertEqual(fast.stdout, paced.stdout)
            self.assertEqual([r["received_us"] for r in map(json.loads, fast.stdout.splitlines()[:-1])], [99, 98])
            for label, content in {
                "missing footer": encode(rows[:-1]),
                "cut off final line": encode(rows)[:-3],
                "missing frame": encode([header, frames[0], frames[2], ended, footer]),
                "missing session end": encode([header, *frames, footer]),
                "extra data": encode(rows + [footer]),
                "incorrect count": encode([*rows[:-1], dict(footer, frames=2)]),
                "wrong session": encode([header, dict(frames[0], session=2), *rows[2:]]),
                "version": encode([dict(header, version=3), *rows[1:]]),
                "reversed elapsed time": encode([*rows[:-2], dict(ended, elapsed_us=1), footer]),
                "unrecorded parse error": encode([*rows[:3], dict(frames[2], raw="{"), ended, footer])
            }.items():
                with self.subTest(label=label):
                    path.write_bytes(content)
                    failed = replay(path, "--features")
                    self.assertNotEqual(failed.returncode, 0)
                    self.assertIn("recording line", failed.stderr)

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
