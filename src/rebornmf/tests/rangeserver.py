#!/usr/bin/env python3
"""One-file HTTP server with Range support, for httpstreamtest.c.

    python3 rangeserver.py FILE --port PORT [--content-type video/mp4]

A GET with "Range: bytes=a-b" (or "bytes=a-") answers 206 + Content-Range; a GET
without one answers 200 with the whole file. Any other path answers 404. Standard
library only; Ctrl-C to stop. The server without Range support the test needs is
Python's own: python3 -m http.server PORT (run it in the folder with the file).
"""
import argparse
import os
import re
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

STATE = {"file": "", "ctype": "video/mp4"}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass  # quiet

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        name = "/" + os.path.basename(STATE["file"])
        if path not in ("/", name):
            self.send_error(404)
            return
        with open(STATE["file"], "rb") as f:
            data = f.read()
        size = len(data)
        m = re.match(r"bytes=(\d+)-(\d*)$", self.headers.get("Range", ""))
        if m:
            start = int(m.group(1))
            end = int(m.group(2)) if m.group(2) else size - 1
            if start >= size:
                self.send_response(416)
                self.send_header("Content-Range", "bytes */%d" % size)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            end = min(end, size - 1)
            body = data[start:end + 1]
            self.send_response(206)
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
        else:
            body = data
            self.send_response(200)
        self.send_header("Content-Type", STATE["ctype"])
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--content-type", default="video/mp4")
    args = ap.parse_args()
    STATE["file"] = os.path.abspath(args.file)
    STATE["ctype"] = args.content_type
    ThreadingHTTPServer(("127.0.0.1", args.port), Handler).serve_forever()
