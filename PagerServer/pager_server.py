#!/usr/bin/env python3
"""Friend pager relay for M5 Dials.

A tiny HTTP service (Python 3.9+, standard library only) that passes "wanna play?" pages between
the Dials in a group. Run it on your home server and expose it with a Cloudflare tunnel; the Dials
reach it over HTTPS through Cloudflare, so nothing on your network has to be opened.

  POST /api/page   {"group": "...", "from": "Sam", "dev": "<device id>", "kind": "play"|"ok"}
                   -> {"id": 17}
  GET  /api/poll?group=...&since=<id>&dev=<device id>&wait=<seconds, max 25>
                   -> {"last": 18, "pages": [{"id": 18, "from": "Alex", "kind": "play", "age": 2}]}
                   Waits until a newer page from another device arrives or `wait` runs out.
                   since=-1 returns at once with just "last" (start from now).
  GET  /healthz    -> ok

The group code is the shared secret: anyone with it can read and send that group's pages. Set
PAGER_GROUPS to a comma-separated list to accept only your own groups.

Environment: PAGER_HOST (default 127.0.0.1), PAGER_PORT (8787), PAGER_GROUPS (empty = any group).
"""

import json
import os
import re
import threading
import time
from collections import defaultdict, deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HOST = os.environ.get("PAGER_HOST", "127.0.0.1")
PORT = int(os.environ.get("PAGER_PORT", "8787"))
ALLOWED_GROUPS = {g.strip().lower() for g in os.environ.get("PAGER_GROUPS", "").split(",") if g.strip()}

GROUP_RE = re.compile(r"^[a-z0-9]{8,32}$")
DEV_RE = re.compile(r"^[A-Za-z0-9_-]{1,40}$")
KINDS = {"play", "ok"}
KEEP_PAGES = 50           # per group
KEEP_SECONDS = 3600       # pages older than this are dropped
MAX_WAIT = 25             # long-poll ceiling (Cloudflare closes idle requests at ~100 s)
SEND_INTERVAL = 5         # min seconds between "wanna play" pages from one device (answers aren't limited)
REQUESTS_PER_MINUTE = 120  # per client IP

lock = threading.Condition()
pages = defaultdict(lambda: deque(maxlen=KEEP_PAGES))  # group -> deque of page dicts
last_id = defaultdict(int)                              # group -> newest page id
last_send = {}                                          # dev -> time of its last page
hits = defaultdict(deque)                               # ip -> request times in the last minute


def group_ok(group):
    return bool(GROUP_RE.match(group)) and (not ALLOWED_GROUPS or group in ALLOWED_GROUPS)


def prune(group, now):
    q = pages[group]
    while q and now - q[0]["t"] > KEEP_SECONDS:
        q.popleft()


def newer_pages(group, since, dev, now):
    return [
        {"id": p["id"], "from": p["from"], "kind": p["kind"], "age": int(now - p["t"])}
        for p in pages[group]
        if p["id"] > since and p["dev"] != dev
    ]


class Handler(BaseHTTPRequestHandler):
    server_version = "DialPager/1.0"
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):  # keep logs short: no query strings (they hold the group code)
        print(f"{self.client_ip()} {self.command} {urlparse(self.path).path} -> {args[1] if len(args) > 1 else ''}",
              flush=True)

    def client_ip(self):
        return self.headers.get("CF-Connecting-IP") or self.client_address[0]

    def reply(self, code, obj):
        body = json.dumps(obj, separators=(",", ":")).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def rate_limited(self):
        now = time.time()
        with lock:
            q = hits[self.client_ip()]
            while q and now - q[0] > 60:
                q.popleft()
            q.append(now)
            return len(q) > REQUESTS_PER_MINUTE

    def do_GET(self):
        url = urlparse(self.path)
        if url.path == "/healthz":
            return self.reply(200, "ok")
        if url.path != "/api/poll":
            return self.reply(404, {"error": "not found"})
        if self.rate_limited():
            return self.reply(429, {"error": "slow down"})

        q = parse_qs(url.query)
        group = q.get("group", [""])[0].lower()
        dev = q.get("dev", [""])[0]
        try:
            since = int(q.get("since", ["-1"])[0])
            wait = min(max(float(q.get("wait", ["20"])[0]), 0), MAX_WAIT)
        except ValueError:
            return self.reply(400, {"error": "bad number"})
        if not group_ok(group) or not DEV_RE.match(dev):
            return self.reply(403, {"error": "unknown group"})

        deadline = time.time() + (wait if since >= 0 else 0)
        with lock:  # waits release the lock; the reply is written after it's dropped
            prune(group, time.time())
            if since > last_id[group]:  # the server restarted and its ids began again: resync the device
                since, deadline = -1, 0
            while True:
                now = time.time()
                found = newer_pages(group, since, dev, now) if since >= 0 else []
                if found or now >= deadline:
                    break
                lock.wait(deadline - now)
            result = {"last": last_id[group], "pages": found}
        self.reply(200, result)

    def do_POST(self):
        if urlparse(self.path).path != "/api/page":
            return self.reply(404, {"error": "not found"})
        if self.rate_limited():
            return self.reply(429, {"error": "slow down"})
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if length > 1024:
                return self.reply(413, {"error": "too big"})
            data = json.loads(self.rfile.read(length) or b"{}")
        except (ValueError, json.JSONDecodeError):
            return self.reply(400, {"error": "bad json"})

        group = str(data.get("group", "")).lower()
        dev = str(data.get("dev", ""))
        kind = str(data.get("kind", "play"))
        sender = " ".join(str(data.get("from", "")).split())[:24] or "a friend"
        if not group_ok(group) or not DEV_RE.match(dev):
            return self.reply(403, {"error": "unknown group"})
        if kind not in KINDS:
            return self.reply(400, {"error": "bad kind"})

        now = time.time()
        with lock:
            too_soon = kind == "play" and now - last_send.get(dev, 0) < SEND_INTERVAL
            if not too_soon:
                if kind == "play":
                    last_send[dev] = now
                prune(group, now)
                last_id[group] += 1
                new_id = last_id[group]
                pages[group].append({"id": new_id, "from": sender, "dev": dev, "kind": kind, "t": now})
                lock.notify_all()
        if too_soon:
            return self.reply(429, {"error": "slow down"})
        self.reply(200, {"id": new_id})


def main():
    server = ThreadingHTTPServer((HOST, PORT), Handler)
    server.daemon_threads = True
    groups = ", ".join(sorted(ALLOWED_GROUPS)) if ALLOWED_GROUPS else "any"
    print(f"Dial pager listening on http://{HOST}:{PORT} (groups: {groups})", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
