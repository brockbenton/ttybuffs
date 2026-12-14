#!/usr/bin/env python3
"""Dual-stack (IPv6 + IPv4) zero-cache static + real-time multiplayer server for ttyworld/web.
Serves static files AND provides POST /api/sync for live browser multiplayer (3D human avatars + map pins)."""

from __future__ import annotations

import functools
import http.server
import json
import socket
import sys
import threading
import time
from pathlib import Path

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8046
WEB_DIR = str(Path(__file__).resolve().parents[1] / "web")

SHIRTS = [
    [235, 184, 72],  # Purdue Gold
    [82, 186, 248],  # Sky Cyan
    [238, 96, 108],  # Coral Red
    [108, 214, 132], # Mint Green
    [186, 132, 246], # Lavender
    [246, 146, 72],  # Sunset Orange
    [242, 118, 188], # Rose Pink
    [120, 224, 212], # Teal
]

PLAYERS: dict[str, dict] = {}
PLAYERS_LOCK = threading.Lock()


class MultiplayerHandler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self) -> None:
        self.send_header("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0")
        self.send_header("Pragma", "no-cache")
        self.send_header("Expires", "0")
        super().end_headers()

    def do_POST(self) -> None:
        if self.path != "/api/sync":
            self.send_error(404)
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(min(length, 4096))
            msg = json.loads(raw.decode("utf-8"))
            pid = str(msg.get("id", ""))[:24]
            if not pid:
                self.send_error(400)
                return
            now = time.monotonic()
            with PLAYERS_LOCK:
                if pid not in PLAYERS:
                    col = SHIRTS[len(PLAYERS) % len(SHIRTS)]
                else:
                    col = PLAYERS[pid]["col"]
                PLAYERS[pid] = {
                    "id": pid,
                    "scene": str(msg.get("scene", "purdue_hd"))[:24],
                    "x": float(msg.get("x", 0.0)),
                    "y": float(msg.get("y", 1.75)),
                    "z": float(msg.get("z", -42.0)),
                    "yaw": float(msg.get("yaw", 0.0)),
                    "walk": float(msg.get("walk", 0.0)),
                    "col": col,
                    "ts": now,
                }
                # Prune disconnected players (> 4s stale)
                stale = [k for k, v in PLAYERS.items() if now - v["ts"] > 4.0]
                for k in stale:
                    del PLAYERS[k]
                scene = PLAYERS[pid]["scene"]
                others = [
                    {k: v[k] for k in ("id", "x", "y", "z", "yaw", "walk", "col")}
                    for k, v in PLAYERS.items()
                    if k != pid and v["scene"] == scene
                ]
                online = len(PLAYERS)
            out = json.dumps({"online": online, "players": others}).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(out)))
            self.end_headers()
            self.wfile.write(out)
        except Exception:
            self.send_error(400)

    def log_message(self, format: str, *args: object) -> None:
        pass


class DualStackServer(http.server.ThreadingHTTPServer):
    address_family = socket.AF_INET6
    allow_reuse_address = True

    def server_bind(self) -> None:
        try:
            self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        except OSError:
            pass
        super().server_bind()


def main() -> int:
    handler = functools.partial(MultiplayerHandler, directory=WEB_DIR)
    try:
        httpd = DualStackServer(("::", PORT), handler)
    except OSError:
        httpd = http.server.ThreadingHTTPServer(("0.0.0.0", PORT), handler)
    print(f"Serving {WEB_DIR} (+ /api/sync multiplayer) on http://localhost:{PORT}/ and http://127.0.0.1:{PORT}/", flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
