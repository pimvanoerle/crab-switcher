"""What this computer remembers: its own id and name, and the display it is paired with.

    ~/.config/crab-switcher/config.json
    {"host_id": "...", "ble": {"address": "<CoreBluetooth id>", "name": "crab-switcher-1A2B"},
     "usb": {"serial": "<the display's USB serial number>"}}
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import uuid
from pathlib import Path

CONFIG = Path.home() / ".config/crab-switcher/config.json"
NAME_LEN = 18  # what fits on the display's card


def load() -> dict:
    try:
        return json.loads(CONFIG.read_text())
    except (OSError, ValueError):
        return {}


def save(cfg: dict) -> None:
    CONFIG.parent.mkdir(parents=True, exist_ok=True)
    tmp = CONFIG.with_suffix(".tmp")
    tmp.write_text(json.dumps(cfg, indent=2) + "\n")
    tmp.replace(CONFIG)


def host_id() -> str:
    """A random id for this computer, made once: the display knows a laptop by it on USB and Bluetooth."""
    cfg = load()
    if not cfg.get("host_id"):
        cfg["host_id"] = uuid.uuid4().hex[:16]
        save(cfg)
    return cfg["host_id"]


def display_name(name: str) -> str:
    """Upper case, only what the display's font has, short enough for its card."""
    name = name.upper().replace("’", "").replace("'", "")
    name = re.sub(r"[^A-Z0-9\-.:/_!+()? ]+", " ", name)
    return re.sub(r"\s+", " ", name).strip()[:NAME_LEN].strip() or "LAPTOP"


def host_name() -> str:
    """$CRAB_HOST_NAME, else the Mac's computer name ("Pim's MacBook Pro" -> "PIMS MACBOOK PRO")."""
    name = os.environ.get("CRAB_HOST_NAME", "")
    if not name:
        try:
            name = subprocess.run(["scutil", "--get", "ComputerName"], capture_output=True, text=True,
                                  timeout=2).stdout.strip()
        except (OSError, subprocess.SubprocessError):
            name = ""
    return display_name(name or os.uname().nodename.split(".")[0])


def paired_display() -> dict | None:
    ble = load().get("ble")
    return ble if ble and ble.get("address") else None


def usb_display() -> str | None:
    """USB serial number of our display, once it has been seen over USB."""
    return (load().get("usb") or {}).get("serial")


def set_usb_display(serial: str) -> None:
    cfg = load()
    cfg["usb"] = {"serial": serial}
    save(cfg)


def set_paired_display(address: str | None, name: str = "") -> None:
    cfg = load()
    if address:
        cfg["ble"] = {"address": address, "name": name}
    else:
        cfg.pop("ble", None)
    save(cfg)
