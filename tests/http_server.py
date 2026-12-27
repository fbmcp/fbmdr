#!/usr/bin/env python3
# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

"""Tiny HTTP server for fbmdr's HTTP reporter tests (standard library only).

Every request is appended as one JSON line to the log file:
  {"method", "path", "query", "headers", "body", "attempt"}
(gzip bodies are decoded first).

Special paths:
  /flaky/...   first request for each distinct body gets 503 (with Retry-After: 0)
  /status/N    always answers with status N
  anything else answers 200 {"ok": true}

usage: http_server.py PORT_FILE LOG_FILE
  Binds to 127.0.0.1 on a free port and writes the port number to PORT_FILE.
"""

import gzip
import hashlib
import json
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

LOCK = threading.Lock()
SEEN = set()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _handle(self):
        n = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(n) if n else b""
        if self.headers.get("Content-Encoding") == "gzip":
            raw = gzip.decompress(raw)
        parts = urlsplit(self.path)
        digest = hashlib.sha1(parts.path.encode() + raw).hexdigest()
        status = 200
        extra = {}
        with LOCK:
            if parts.path.startswith("/flaky") and digest not in SEEN:
                SEEN.add(digest)
                status = 503
                extra["Retry-After"] = "0"
            elif parts.path.startswith("/status/"):
                status = int(parts.path.split("/")[2])
            entry = {
                "method": self.command,
                "path": parts.path,
                "query": {k: v[0] for k, v in parse_qs(parts.query).items()},
                "headers": {k.lower(): v for k, v in self.headers.items()},
                "body": raw.decode("utf-8", "replace"),
                "status": status,
            }
            with open(LOG, "a") as f:
                f.write(json.dumps(entry) + "\n")
        body = b'{"ok": true}' if status < 300 else b'{"error": "test"}'
        self.send_response(status)
        for k, v in extra.items():
            self.send_header(k, v)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    do_POST = do_PUT = do_PATCH = do_GET = do_DELETE = _handle


if __name__ == "__main__":
    port_file, LOG = sys.argv[1], sys.argv[2]
    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    with open(port_file, "w") as f:
        f.write(str(srv.server_address[1]))
    srv.serve_forever()
