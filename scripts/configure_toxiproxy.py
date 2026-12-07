#!/usr/bin/env python3
"""Create the project's local strategy links in Toxiproxy."""

import argparse
import json
import urllib.error
import urllib.request


def request(api_url, method, path, payload=None):
    body = None if payload is None else json.dumps(payload).encode("utf-8")
    headers = {} if body is None else {"Content-Type": "application/json"}
    req = urllib.request.Request(api_url + path, data=body, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=3) as response:
        raw = response.read()
        return None if not raw else json.loads(raw.decode("utf-8"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--api-url", default="http://127.0.0.1:8474")
    parser.add_argument("--feed-port", type=int, default=7410)
    parser.add_argument("--exchange-port", type=int, default=7420)
    parser.add_argument("--delay-ms", type=int, default=0,
                        help="one-way delay applied to both directions of each link")
    parser.add_argument("--jitter-ms", type=int, default=0)
    args = parser.parse_args()
    if args.delay_ms < 0 or args.jitter_ms < 0 or args.jitter_ms > args.delay_ms:
        parser.error("require delay-ms >= 0 and 0 <= jitter-ms <= delay-ms")

    proxies = [
        {"name": "peng_feed_baseline", "listen": "127.0.0.1:%d" % (args.feed_port + 1),
         "upstream": "127.0.0.1:%d" % args.feed_port, "enabled": True},
        {"name": "peng_feed_optimized", "listen": "127.0.0.1:%d" % (args.feed_port + 2),
         "upstream": "127.0.0.1:%d" % args.feed_port, "enabled": True},
        {"name": "peng_exchange_baseline", "listen": "127.0.0.1:%d" % (args.exchange_port + 1),
         "upstream": "127.0.0.1:%d" % args.exchange_port, "enabled": True},
        {"name": "peng_exchange_optimized", "listen": "127.0.0.1:%d" % (args.exchange_port + 2),
         "upstream": "127.0.0.1:%d" % args.exchange_port, "enabled": True},
    ]
    request(args.api_url, "POST", "/populate", proxies)

    for proxy in proxies:
        name = proxy["name"]
        for direction in ("upstream", "downstream"):
            toxic_name = "latency_" + direction
            try:
                request(args.api_url, "DELETE", "/proxies/%s/toxics/%s" % (name, toxic_name))
            except urllib.error.HTTPError as error:
                if error.code != 404:
                    raise
            if args.delay_ms > 0:
                request(args.api_url, "POST", "/proxies/%s/toxics" % name, {
                    "name": toxic_name,
                    "type": "latency",
                    "stream": direction,
                    "toxicity": 1.0,
                    "attributes": {"latency": args.delay_ms, "jitter": args.jitter_ms},
                })

    print(json.dumps({
        "api_url": args.api_url,
        "delay_ms_each_direction": args.delay_ms,
        "jitter_ms": args.jitter_ms,
        "proxies": proxies,
    }, indent=2))


if __name__ == "__main__":
    main()
