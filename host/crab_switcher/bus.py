"""The crab daemon: a tiny local message bus between Claude sessions and the display.

    Claude hooks / `crab need`  --HTTP-->  daemon  --USB serial or Bluetooth-->  display
    display tap                 --link---> daemon  --AppleScript--> terminal tab

It listens on 127.0.0.1 only. Endpoints:
    POST /event      a hook payload (JSON), plus tty/pid/term fields added by `crab hook`
    GET  /sessions   the current sessions, as JSON
    POST /focus      {"slot": n}  as if the tile was tapped
"""
from __future__ import annotations

import json
import logging
import os
import threading
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from . import config, focus
from .device import Device
from .procs import find_agent
from .state import Registry

log = logging.getLogger(__name__)

DEFAULT_PORT = 7461
HEARTBEAT_S = 4.0


def project_name(cwd: str) -> str:
    """The git repo's folder name when inside one (not the subfolder Claude happens to be in)."""
    path = Path(cwd)
    for candidate in (path, *path.parents):
        if (candidate / ".git").exists():
            return candidate.name
    return path.name


def port() -> int:
    return int(os.environ.get("CRAB_PORT", DEFAULT_PORT))


class Daemon:
    def __init__(self, serial_port: str | None = None):
        self.registry = Registry()
        self.lock = threading.Lock()
        self.device = Device(self._on_device_event, self._on_connect, serial_port)
        self.host = {"host": config.host_id(), "name": config.host_name()}
        self.battery: dict | None = None
        self._stop = threading.Event()

    # -- state --

    def handle_event(self, event: dict) -> None:
        self._resolve_process(event)
        if not event.get("name") and event.get("cwd"):
            event["name"] = project_name(event["cwd"])
        with self.lock:
            changed = self.registry.apply(event)
        log.debug("event %s %s changed=%s", event.get("hook_event_name") or event.get("event"),
                  event.get("session_id"), changed)
        if changed:
            self.push()

    def _resolve_process(self, event: dict) -> None:
        """Hooks send only their parent pid; find the claude process and tty once per session."""
        ppid = int(event.pop("ppid", 0) or 0)
        hint = event.pop("agent_hint", "")
        if not ppid or event.get("pid"):
            return
        with self.lock:
            known = self.registry.sessions.get(event.get("session_id", ""))
            if known and known.pid:
                return
        # The hook is still waiting for our reply, so its process chain is intact.
        event["pid"], tty, event["agent"] = find_agent(ppid, event.get("cwd", ""))
        if hint:
            event["agent"] = hint
        if tty:
            event["tty"] = tty

    def push(self) -> None:
        with self.lock:
            tiles = self.registry.tiles()
        # Who we are rides along: the display may be shared with other laptops.
        self.device.send({"cmd": "tiles", **self.host, "tiles": tiles})

    def _on_connect(self) -> None:
        self.device.send({"cmd": "hello", **self.host})
        self.device.send({"cmd": "info", "id": "info"})
        self.push()

    def sessions(self) -> list[dict]:
        with self.lock:
            return [s.to_dict() for s in sorted(self.registry.sessions.values(), key=lambda s: s.slot)]

    def focus_slot(self, slot: int) -> bool:
        with self.lock:
            session = self.registry.by_slot(slot)
            target = (session.term_program, session.tty, session.name) if session else None
        if not target:
            return False
        log.info("focusing slot %d (%s, %s %s)", slot, target[2], target[0], target[1])
        return focus.focus(target[0], target[1])

    # -- display --

    def _on_device_event(self, msg: dict) -> None:
        ev = msg.get("ev")
        if ev == "tap":
            threading.Thread(target=self.focus_slot, args=(int(msg["slot"]),), daemon=True).start()
        elif ev == "hold":
            with self.lock:
                session = self.registry.by_slot(int(msg["slot"]))
                sid = session.session_id if session else None
            if sid:
                self.handle_event({"event": "dismiss", "session_id": sid})
        elif ev == "battery":
            self.battery = {k: msg.get(k) for k in ("percent", "charging", "usb")}
        elif ev == "touch":
            log.debug("touch %s", msg)
        elif msg.get("id") == "info" and msg.get("data"):
            data = msg["data"]
            log.info("display: firmware %s, %s link, %s laptop(s)", data.get("version"), data.get("link"),
                     data.get("hosts"))
            if data.get("battery"):
                self.battery = {k: data["battery"].get(k) for k in ("percent", "charging", "usb")}

    # -- main loop --

    def run(self) -> None:
        # Bind first: a second daemon fails here, before it touches the serial port.
        server = ThreadingHTTPServer(("127.0.0.1", port()), _handler(self))
        self.device.start()
        threading.Thread(target=server.serve_forever, name="http", daemon=True).start()
        log.info("listening on 127.0.0.1:%d", port())
        try:
            while not self._stop.wait(HEARTBEAT_S):
                with self.lock:
                    self.registry.prune()
                self.push()  # also the display's heartbeat
        except KeyboardInterrupt:
            pass
        finally:
            server.shutdown()
            self.device.stop()


def _handler(daemon: Daemon):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            log.debug("http " + fmt, *args)

        def _reply(self, code: int, body=None) -> None:
            data = json.dumps(body).encode() if body is not None else b""
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def _body(self) -> dict:
            length = int(self.headers.get("Content-Length") or 0)
            return json.loads(self.rfile.read(length) or b"{}")

        def do_GET(self):
            if self.path == "/sessions":
                self._reply(200, {"display": daemon.device.port, "battery": daemon.battery,
                                  "host": daemon.host, "sessions": daemon.sessions()})
            else:
                self._reply(404, {"error": "not found"})

        def do_POST(self):
            # Browsers send an Origin header; local tools don't. Refuse web pages.
            if self.headers.get("Origin"):
                self._reply(403, {"error": "forbidden"})
                return
            try:
                body = self._body()
            except ValueError:
                self._reply(400, {"error": "invalid JSON"})
                return
            if self.path == "/event":
                daemon.handle_event(body)
                self._reply(204)
            elif self.path == "/focus":
                self._reply(200, {"exact": daemon.focus_slot(int(body.get("slot", -1)))})
            else:
                self._reply(404, {"error": "not found"})

    return Handler
