"""crab: command line for crab-switcher.

    crab install          add the hooks to ~/.claude/settings.json (Claude Code, and Devin CLI which
                          reads it too) and ~/.codex/hooks.json (Codex)
    crab uninstall        remove them again
    crab daemon           run the bus (the hooks start it on demand)
    crab status           list sessions and their tiles
    crab pair             pair with the display over Bluetooth (once per computer)
    crab unpair           forget the paired display
    crab need [MESSAGE]   from inside a Claude session: flag it as needing you
    crab focus SLOT       bring a tile's terminal forward, as if tapped
    crab demo             show made-up sessions, to try the display
    crab hook             what the hooks run; reads the hook payload on stdin
"""
from __future__ import annotations

# Imports are kept light: `crab hook` runs after every tool call.
import json
import os
import socket
import sys
import time
from pathlib import Path

LOG_FILE = Path.home() / "Library/Logs/crab-switcher.log"
SETTINGS = Path.home() / ".claude/settings.json"
# PermissionRequest is for Devin, which reads this file but never sends Notification. Claude sends
# both for a permission prompt; they set the same tile, and a silent PermissionRequest hook leaves
# the prompt to the user.
HOOK_EVENTS = ["SessionStart", "UserPromptSubmit", "PostToolUse", "Notification", "PermissionRequest",
               "Stop", "PreCompact", "SessionEnd"]
HOOK_MARK = "crab hook"
CODEX_DIR = Path(os.environ.get("CODEX_HOME") or Path.home() / ".codex")
CODEX_HOOKS = CODEX_DIR / "hooks.json"
# Codex has PermissionRequest where Claude has Notification; it has no PreCompact worth showing.
CODEX_EVENTS = ["SessionStart", "UserPromptSubmit", "PostToolUse", "PermissionRequest", "Stop", "SessionEnd"]


DEFAULT_PORT = 7461


class DaemonDown(Exception):
    pass


# -- talking to the daemon (plain HTTP/1.0 over a socket: http.client costs 20 ms to import) --

def _port() -> int:
    return int(os.environ.get("CRAB_PORT", DEFAULT_PORT))


def _request(path: str, body: dict | None = None, timeout: float = 1.0):
    data = json.dumps(body).encode() if body is not None else b""
    method = "POST" if body is not None else "GET"
    head = (f"{method} {path} HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
            f"Content-Length: {len(data)}\r\n\r\n").encode()
    try:
        with socket.create_connection(("127.0.0.1", _port()), timeout=timeout) as sock:
            sock.sendall(head + data)
            chunks = []
            while chunk := sock.recv(65536):
                chunks.append(chunk)
    except OSError as e:
        raise DaemonDown(str(e)) from e
    raw = b"".join(chunks)
    status_line, _, rest = raw.partition(b"\r\n")
    _, _, payload = rest.partition(b"\r\n\r\n")
    if b" 2" not in status_line[:13]:
        raise DaemonDown(status_line.decode(errors="replace"))
    return json.loads(payload) if payload.strip() else None


def _start_daemon() -> None:
    import subprocess

    LOG_FILE.parent.mkdir(parents=True, exist_ok=True)
    with open(LOG_FILE, "ab") as log:
        subprocess.Popen([sys.executable, "-m", "crab_switcher", "daemon"], stdin=subprocess.DEVNULL,
                         stdout=log, stderr=log, start_new_session=True)


def _post_event(event: dict, autostart: bool = True) -> bool:
    for attempt in range(8):
        try:
            _request("/event", event)
            return True
        except DaemonDown:
            if not autostart:
                return False
            if attempt == 0:
                _start_daemon()
            time.sleep(0.25)
    return False


# -- what we know about our terminal --

def _terminal_info() -> dict:
    """Cheap facts from the environment; the daemon looks up the claude process from ppid."""
    return {
        "ppid": os.getppid(),
        "term_program": os.environ.get("TERM_PROGRAM", ""),
        "term_session": os.environ.get("ITERM_SESSION_ID") or os.environ.get("TERM_SESSION_ID", ""),
        "name": os.environ.get("CRAB_NAME", ""),
        # Devin exports this to its hooks; trust it over the process walk, which can hit an outer agent.
        "agent_hint": "devin" if os.environ.get("DEVIN_PROJECT_DIR") else "",
    }


# -- commands --

def cmd_hook(args) -> int:
    # Hooks must stay quiet (stdout can end up in Claude's context) and never fail the session.
    try:
        event = json.load(sys.stdin)
        event = {k: event[k] for k in ("session_id", "hook_event_name", "cwd", "message",
                                       "notification_type", "source", "reason") if k in event}
        event.setdefault("cwd", os.environ.get("DEVIN_PROJECT_DIR") or os.getcwd())  # Devin sends no cwd
        event.update({k: v for k, v in _terminal_info().items() if v})
        _post_event(event)
        if event.get("hook_event_name") == "Stop":
            print("{}")  # Codex insists on JSON from Stop hooks; Claude and Devin ignore an empty object
    except Exception as e:  # noqa: BLE001
        try:
            with open(LOG_FILE, "a") as log:
                log.write(f"hook error: {e!r}\n")
        except OSError:
            pass
    return 0


def cmd_need(args) -> int:
    from .procs import find_claude

    pid, _ = find_claude(os.getppid())
    if not pid:
        print("crab: not inside a Claude session", file=sys.stderr)
        return 1
    ok = _post_event({"event": "need", "pid": pid, "message": " ".join(args.message).upper()})
    if not ok:
        print("crab: daemon not reachable", file=sys.stderr)
    return 0 if ok else 1


def cmd_daemon(args) -> int:
    import logging

    from . import bus

    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(name)s %(levelname)s %(message)s")
    try:
        bus.Daemon(args.port).run()
    except OSError as e:
        logging.error("cannot start: %s (already running?)", e)
        return 1
    return 0


def cmd_status(args) -> int:
    try:
        data = _request("/sessions")
    except DaemonDown:
        print("daemon not running (it starts with the first Claude session)")
        return 1
    battery = data.get("battery") or {}
    extra = ""
    if battery.get("percent") is not None:
        extra = f", battery {battery['percent']}%" + (" charging" if battery.get("charging") else "")
    host = data.get("host") or {}
    print(f"display: {data['display'] or 'not connected'}{extra}")
    if host:
        print(f"this computer shows up as: {host.get('name')}")
    for s in data["sessions"]:
        note = f" ({s['note']})" if s["note"] else ""
        print(f"  [{s['slot']}] {s['name']:<24} {s['state']}{note}  {s['term_program']} {s['tty']}")
    if not data["sessions"]:
        print("  no sessions")
    return 0


def cmd_pair(args) -> int:
    if args.usb:
        return _pair_usb()
    import asyncio

    try:
        from . import ble
    except ImportError:
        print("crab: Bluetooth needs bleak: pip install bleak", file=sys.stderr)
        return 1
    from . import config

    async def run() -> int:
        from bleak import BleakClient

        print("Looking for the display (it advertises while it has room for another laptop)...")
        found = await ble.scan()
        if not found:
            print("No crab-switcher found. Is it on, running the Bluetooth firmware, and nearby?")
            return 1
        if len(found) > 1 and not args.first:
            for i, (_, name, rssi) in enumerate(found):
                print(f"  [{i}] {name}  (signal {rssi} dBm)")
            choice = input("Which one? [0] ").strip() or "0"
            address, name, _ = found[int(choice)]
        else:
            address, name, _ = found[0]
        print(f"Connecting to {name}.")
        print("If macOS asks for a code, type the six digits shown on the display.")
        reply = asyncio.get_running_loop().create_future()

        def on_message(msg: dict) -> None:
            if msg.get("id") == "pair" and not reply.done():
                reply.set_result(msg)

        lines = ble.LineBuffer(on_message)
        async with BleakClient(address, timeout=20.0) as client:
            await client.start_notify(ble.TX, lambda _h, data: lines.feed(bytes(data)))
            # The first write needs an authenticated link: this is what starts pairing.
            await ble.write_line(client, {"cmd": "hello", "host": config.host_id(), "name": config.host_name()})
            await ble.write_line(client, {"cmd": "info", "id": "pair"})
            try:
                msg = await asyncio.wait_for(reply, timeout=90.0)
            except asyncio.TimeoutError:
                print("No answer from the display; pairing did not finish.")
                return 1
        config.set_paired_display(address, name)
        version = (msg.get("data") or {}).get("version", "?")
        print(f"Paired with {name} (firmware {version}). The daemon connects to it by itself from now on.")
        print(f"This computer shows up on the display as {config.host_name()}; set CRAB_HOST_NAME to change it.")
        return 0

    try:
        return asyncio.run(run())
    except Exception as e:  # bleak errors: permission, pairing cancelled, out of range
        print(f"crab: pairing failed: {e}", file=sys.stderr)
        print("If macOS has an old pairing with the display, remove it under System Settings > Bluetooth "
              "and try again.", file=sys.stderr)
        return 1


def _pair_usb() -> int:
    """Find the display among the plugged-in boards and remember it. Asks every Espressif board once."""
    import serial

    from . import config, device

    boards = [(port, sn) for port, sn in device.espressif_ports() if sn]
    for port, sn in boards:
        try:
            with serial.Serial(port, 115200, timeout=0.2) as ser:
                info = device.identify(ser)
        except (serial.SerialException, OSError) as e:
            print(f"Could not check {port}: {e}")
            continue
        if info:
            config.set_usb_display(sn)
            print(f"Found the display on {port} (firmware {info.get('version', '?')}). "
                  "The daemon only opens this board over USB from now on.")
            return 0
    print("No crab-switcher display found over USB." if boards else "No Espressif board is plugged in.")
    return 1


def cmd_unpair(args) -> int:
    from . import config

    paired = config.paired_display()
    config.set_paired_display(None)
    if paired:
        print(f"Forgot {paired.get('name') or paired['address']}. To drop the bond on the Mac too, remove it "
              "under System Settings > Bluetooth.")
    else:
        print("No display was paired.")
    return 0


def cmd_focus(args) -> int:
    try:
        _request("/focus", {"slot": args.slot}, timeout=6)
    except DaemonDown:
        print("daemon not running", file=sys.stderr)
        return 1
    return 0


def cmd_demo(args) -> int:
    demo = [("crab-switcher", "UserPromptSubmit", {}), ("matter-debugger", "Notification",
            {"notification_type": "permission_prompt"}), ("ipinch-brain", "Stop", {}),
            ("echoshow", "UserPromptSubmit", {}),
            ("codex-spike", "UserPromptSubmit", {"agent": "codex"}),
            ("devin-spike", "PermissionRequest", {"agent": "devin"})]
    if args.clear:
        for i in range(len(demo)):
            _post_event({"session_id": f"demo-{i}", "hook_event_name": "SessionEnd"}, autostart=False)
        return 0
    for i, (name, ev, extra) in enumerate(demo):
        _post_event({"session_id": f"demo-{i}", "hook_event_name": ev, "name": name, **extra})
    print(f"Showing {len(demo)} demo crabs. Clear them with: crab demo --clear")
    return 0


def _hook_command() -> str:
    import shutil

    # The crab next to this Python first: another `crab` on PATH could be a different tool.
    own = Path(sys.executable).parent / "crab"
    exe = str(own) if own.exists() else (shutil.which("crab") or "crab")
    return f"{exe} hook"


def _add_hooks(path: Path, events: list[str], command: str, wrapped: bool) -> None:
    """Add our hook to `events` in a Claude-style hooks file. `wrapped`: hooks sit under a "hooks" key."""
    import shutil

    data = json.loads(path.read_text()) if path.exists() else {}
    if path.exists():
        shutil.copy(path, path.with_suffix(path.suffix + ".crab-backup"))
    hooks = data.setdefault("hooks", {}) if wrapped else data
    for event in events:
        groups = [g for g in hooks.get(event, [])
                  if not any(HOOK_MARK in h.get("command", "") for h in g.get("hooks", []))]
        entry = {"hooks": [{"type": "command", "command": command, "timeout": 5}]}
        if event in ("PostToolUse", "PermissionRequest"):
            entry["matcher"] = "*"
        groups.append(entry)
        hooks[event] = groups
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + "\n")


def _remove_hooks(path: Path, wrapped: bool) -> bool:
    if not path.exists():
        return False
    data = json.loads(path.read_text())
    hooks = data.get("hooks", {}) if wrapped else data
    for event in list(hooks):
        hooks[event] = [g for g in hooks[event]
                        if not any(HOOK_MARK in h.get("command", "") for h in g.get("hooks", []))]
        if not hooks[event]:
            del hooks[event]
    if wrapped and not hooks:
        data.pop("hooks", None)
    path.write_text(json.dumps(data, indent=2) + "\n")
    return True


def cmd_install(args) -> int:
    command = _hook_command()
    _add_hooks(SETTINGS, HOOK_EVENTS, command, wrapped=True)
    print(f"Added crab-switcher hooks for {', '.join(HOOK_EVENTS)} to {SETTINGS}")
    print("New Claude sessions get a tile; running ones pick one up at their next prompt.")
    print("Devin CLI reads that same file by default, so its sessions show up too (as green crabs).")
    if CODEX_DIR.exists() or args.codex:
        _add_hooks(CODEX_HOOKS, CODEX_EVENTS, command, wrapped=True)
        print(f"Added the same hooks for Codex to {CODEX_HOOKS}.")
        print("Codex skips new hooks until you trust them: run /hooks inside Codex once.")
    return 0


def cmd_uninstall(args) -> int:
    if _remove_hooks(SETTINGS, wrapped=True):
        print(f"Removed crab-switcher hooks from {SETTINGS}")
    if _remove_hooks(CODEX_HOOKS, wrapped=True):
        print(f"Removed crab-switcher hooks from {CODEX_HOOKS}")
    return 0


def main(argv=None) -> int:
    if (argv or sys.argv[1:]) == ["hook"]:
        return cmd_hook(None)  # fast path: skip argparse
    import argparse

    p = argparse.ArgumentParser(prog="crab", description="A crab per Claude session on your desk.")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("hook", help="run by Claude Code hooks").set_defaults(fn=cmd_hook)
    need = sub.add_parser("need", help="flag the current Claude session as needing you")
    need.add_argument("message", nargs="*")
    need.set_defaults(fn=cmd_need)
    d = sub.add_parser("daemon", help="run the bus in the foreground")
    d.add_argument("--port", help="serial port of the display (default: find it)")
    d.add_argument("-v", "--verbose", action="store_true")
    d.set_defaults(fn=cmd_daemon)
    sub.add_parser("status", help="list sessions").set_defaults(fn=cmd_status)
    pair = sub.add_parser("pair", help="pair with the display over Bluetooth")
    pair.add_argument("--first", action="store_true", help="take the strongest signal without asking")
    pair.add_argument("--usb", action="store_true",
                      help="remember the display plugged in over USB instead (for a new or replaced display)")
    pair.set_defaults(fn=cmd_pair)
    sub.add_parser("unpair", help="forget the paired display").set_defaults(fn=cmd_unpair)
    f = sub.add_parser("focus", help="bring a tile's terminal forward")
    f.add_argument("slot", type=int)
    f.set_defaults(fn=cmd_focus)
    demo = sub.add_parser("demo", help="show made-up sessions")
    demo.add_argument("--clear", action="store_true")
    demo.set_defaults(fn=cmd_demo)
    inst = sub.add_parser("install", help="add hooks to ~/.claude/settings.json (and ~/.codex/hooks.json)")
    inst.add_argument("--codex", action="store_true", help="also set up Codex even if ~/.codex does not exist yet")
    inst.set_defaults(fn=cmd_install)
    sub.add_parser("uninstall", help="remove the hooks").set_defaults(fn=cmd_uninstall)
    args = p.parse_args(argv)
    return args.fn(args)
