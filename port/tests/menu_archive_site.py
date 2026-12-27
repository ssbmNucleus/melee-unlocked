"""Loopback-only catalog and payloads shared by the Menus host and game fixtures."""
# SPDX-License-Identifier: GPL-2.0-or-later
from collections import Counter
from contextlib import contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import struct
import threading
from urllib.parse import parse_qs, urlsplit
import zlib

from game_launch import COVERAGE_TIMEOUT_FACTOR


def png():
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress((b"\0" + b"\x38\x70\x90" * 4) * 4)) + chunk(b"IEND", b""))


@contextmanager
def site(first, second, broken, *, gallery=False, release_download=None, hold_file=101,
         first_name="Folder/MNSLCHR v1.USD", effects=False, screenshot=None, unchanged=None,
         effect_title="Blue Laser Ring Pack", effect_fighter=""):
    requests = Counter()
    downloads = threading.Event()
    image = screenshot or png()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            path = urlsplit(self.path)
            query = parse_qs(path.query)
            kind = query.get("type", [""])[0]
            search = query.get("q", [""])[0]
            requests[path.path, kind, search] += 1
            files = {101: first, 102: second, 103: first, 104: first, 105: first, 106: broken}
            if unchanged is not None:
                files[107] = unchanged
            origin = f"http://127.0.0.1:{self.server.server_port}"

            def entry(file_id, filename):
                body = files.get(file_id, first)
                item = {"id": file_id, "filename": filename, "file_type": "effects_dat" if effects else "other",
                        "size": len(body) + (file_id == 104),
                        "sha256": "0" * 64 if file_id == 105 else sha256(body).hexdigest()}
                if screenshot is None:
                    item["preview_url"] = origin + "/preview.png"
                if file_id != 103:
                    item["download_url"] = f"{origin}/files/{file_id}"
                return item

            def post(post_id, title, identifiers, popularity):
                return {"id": post_id, "title": title, "creator": "Fixture", "type": "other",
                        "download_count": popularity, "screenshots": [origin + "/preview.png"],
                        "files": [entry(*item) for item in identifiers]}

            posts = [
                post(201, "First CSS" if screenshot is None else "Blue Space CSS fixture", [(101, first_name)], 90),
                post(202, "Second CSS", [(102, "Blue MnSlChr.dat")], 80),
            ]
            if gallery:
                posts.append(post(206, "Broken CSS", [(106, "Broken MnSlChr.dat")], 70))
                if unchanged is not None:
                    posts.append(post(207, "Unchanged CSS", [(107, "Stock MnSlChr.dat")], 60))
            else:
                posts.extend([
                    post(203, "No download", [(103, "MnSlChr.dat")], 70),
                    post(204, "Wrong size", [(104, "MnSlChr.dat")], 60),
                    post(205, "Wrong hash", [(105, "MnSlChr.dat")], 50),
                    post(207, "Other screens", [(107, "MnSlMap.usd"), (108, "GmPause.dat"),
                                                (109, "MnMaAll.usd"), (110, "MnSlChr.png")], 40),
                ])
            status, body = 404, b""
            if path.path == "/api/public/v1/mods":
                status = 502 if search == "outage" else 200 if kind == ("effects" if effects else "other") else 400
                if effects:
                    posts = [post(201, effect_title, [(101, first_name)], 90)]
                    posts[0]["files"][0]["character"] = effect_fighter
                if search == "pack":
                    posts = [post(211, "Menu Pack", [(101, "Red MnSlChr.usd"), (102, "Blue MnSlChr.dat")], 100)]
                if screenshot is not None:
                    for item in posts:
                        item.pop("screenshots")
                body = json.dumps({"data": posts, "total": len(posts)}).encode()
            elif screenshot is not None and path.path == "/api/public/v1/mods/201":
                status, body = 200, json.dumps({"data": posts[0]}).encode()
            elif path.path == "/api/public/v1/interrupted":
                status, body = 200, first
            elif path.path == "/preview.png":
                status, body = 200, image
            elif path.path.startswith("/files/"):
                file_id = int(path.path.rsplit("/", 1)[1])
                if file_id in files:
                    if file_id == hold_file and release_download is not None:
                        downloads.set()
                        if not release_download.wait(timeout=15 * COVERAGE_TIMEOUT_FACTOR):
                            self.send_error(504)
                            return
                    status, body = 200, files[file_id]
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body[:len(body) // 2] if path.path == "/api/public/v1/interrupted" else body)
            except OSError:
                pass  # A timed-out game closes its own request.

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/api/public/v1", requests, downloads
        finally:
            if release_download is not None:
                release_download.set()
            server.shutdown()
            worker.join()
