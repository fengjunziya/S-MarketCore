"""MarketCore browser workbench: python -B web/serve.py"""
from datetime import datetime, timezone
import gzip
import json
import shutil
import sys
from urllib.parse import urlsplit
from urllib.request import getproxies, proxy_bypass
from server import ROOT, STORE, choice, whole, launch

NAME, BINARY, PORT = "MarketCore", "marketcore-feed", 8871
FORMAT = "marketcore.coinbase.level2"
DEFAULTS = dict(mode="replay", source="btc-5000", product="BTC-USD", interval=500, updates=300,
                route="system", proxy="")
FEED_HOST = "ws-feed.exchange.coinbase.com"


def sources():
    items = {"btc-5000": ("BTC-USD · 5,000 批更新", ROOT / "benchmarks/data/coinbase-btc-usd-5000.jsonl.gz"),
             "reconnect": ("断线重连样本", ROOT / "tests/data/monitor-reconnect.jsonl")}
    for path in sorted((STORE / "runs").glob("*/market.jsonl"), key=lambda p: p.stat().st_mtime, reverse=True):
        with path.open("rb") as f:
            first = f.readline(16384)
            f.seek(max(0, path.stat().st_size - 1024))
            last = f.read().splitlines()
        try:
            if not first or not last:
                continue
            header, footer = json.loads(first), json.loads(last[-1])
            if footer.get("kind") != "end":
                continue
            product, count = header["product"], int(footer["frames"])
        except (ValueError, KeyError, TypeError, AttributeError):
            continue
        stamp = datetime.fromtimestamp(path.stat().st_mtime, timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC")
        items["session/" + path.parent.name] = (f"{product} · {stamp} · {count:,} 帧", path)
    return items


def proxy_endpoint(address):
    message = "请输入 HTTP 代理地址，例如 http://127.0.0.1:7897。支持无需密码的 HTTP CONNECT 代理。"
    if not isinstance(address, str) or any(c.isspace() or ord(c) < 32 for c in address):
        raise ValueError(message)
    try:
        parts = urlsplit(address if "://" in address else "http://" + address)
        host, port = parts.hostname, parts.port
    except ValueError:
        raise ValueError(message) from None
    if (parts.scheme != "http" or not host or parts.username is not None or parts.password is not None
            or parts.path not in ("", "/") or parts.query or parts.fragment or port == 0
            or parts.netloc.endswith(":")):
        raise ValueError(message)
    return host, str(port or 80)


def configure(data):
    route = choice(data["route"], ("system", "direct", "proxy"))
    proxy = data["proxy"] if route == "proxy" else ""
    if route == "proxy":
        proxy_endpoint(proxy)
    return dict(mode=choice(data["mode"], ("replay", "live")), source=str(data["source"]),
                product=choice(data["product"], ("BTC-USD", "ETH-USD")),
                interval=whole(data["interval"], 50, 5000), updates=whole(data["updates"], 1, 100000),
                route=route, proxy=proxy)


def execute(run, binary, source):
    cfg = run.config
    args = [binary, "--monitor", "--interval-ms", str(cfg["interval"])]
    if source is None:
        address = cfg["proxy"]
        if cfg["route"] == "system":
            system = getproxies()
            if system and not proxy_bypass(FEED_HOST):
                address = system.get("wss") or system.get("https") or system.get("all")
        if address:
            args.extend(["--proxy", *proxy_endpoint(address)])
        run.native([*args, "--product", cfg["product"], "--updates", str(cfg["updates"]),
                    "--max-connect-attempts", "3", "--record", run.folder / "market.jsonl"])
        return
    if source.suffix != ".gz":
        run.native([*args, "--replay", source])
        return
    unpacked = run.folder / "input.jsonl"
    try:
        with gzip.open(source, "rb") as archive, unpacked.open("xb") as result:
            shutil.copyfileobj(archive, result)
        run.native([*args, "--replay", unpacked])
    finally:
        unpacked.unlink(missing_ok=True)


if __name__ == "__main__":
    launch(sys.modules[__name__])
