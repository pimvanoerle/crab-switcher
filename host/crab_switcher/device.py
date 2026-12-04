"""The links to the crab-switcher display: USB serial, and Bluetooth once paired.

USB: finds the board by Espressif's USB vendor ID, checks it runs crab-switcher
firmware (so other ESP32 boards on the desk are left alone), and reconnects
when it is unplugged.

`Device` keeps both links up and sends over USB when it is plugged in, else
over Bluetooth. Each time the link in use changes, `on_connect` runs so the
daemon can introduce itself and send the tiles again.
"""
from __future__ import annotations

import json
import logging
import threading
import time
from typing import Callable

import serial
from serial.tools import list_ports

log = logging.getLogger(__name__)

ESPRESSIF_VID = 0x303A


def candidate_ports() -> list[str]:
    return [p.device for p in list_ports.comports() if p.vid == ESPRESSIF_VID]


class SerialLink:
    def __init__(self, on_event: Callable[[dict], None], on_up: Callable[[], None], on_down: Callable[[], None],
                 port: str | None = None):
        self.on_event = on_event
        self.on_connect = on_up
        self.on_down = on_down
        self.fixed_port = port
        self.port: str | None = None
        self._serial: serial.Serial | None = None
        self._lock = threading.Lock()
        self._stop = threading.Event()

    @property
    def connected(self) -> bool:
        return self._serial is not None

    def start(self) -> None:
        threading.Thread(target=self._run, name="device", daemon=True).start()

    def stop(self) -> None:
        self._stop.set()

    def send(self, msg: dict) -> bool:
        with self._lock:
            if not self._serial:
                return False
            try:
                self._serial.write((json.dumps(msg, separators=(",", ":")) + "\n").encode())
                return True
            except (serial.SerialException, OSError) as e:
                log.warning("write failed: %s", e)
                self._close()
                threading.Thread(target=self.on_down, daemon=True).start()
                return False

    def _close(self) -> None:
        if self._serial:
            try:
                self._serial.close()
            except Exception:
                pass
        self._serial = None
        self.port = None

    def _open(self, port: str) -> bool:
        """Open the port and check it is our firmware."""
        try:
            ser = serial.Serial(port, 115200, timeout=0.2)
        except (serial.SerialException, OSError) as e:
            log.debug("cannot open %s: %s", port, e)
            return False
        try:
            ser.reset_input_buffer()
            ser.write(b'{"id":"probe","cmd":"info"}\n')
            deadline = time.time() + 2.0
            while time.time() < deadline:
                line = ser.readline()
                if not line.startswith(b"{"):
                    continue
                try:
                    msg = json.loads(line)
                except ValueError:
                    continue
                if msg.get("id") == "probe":
                    if (msg.get("data") or {}).get("firmware") == "crab-switcher":
                        with self._lock:
                            self._serial = ser
                            self.port = port
                        log.info("display connected on %s (firmware %s)", port, msg["data"].get("version"))
                        return True
                    break
        except (serial.SerialException, OSError):
            pass
        ser.close()
        return False

    def _run(self) -> None:
        while not self._stop.is_set():
            if not self._serial:
                for port in [self.fixed_port] if self.fixed_port else candidate_ports():
                    if self._open(port):
                        self.on_connect()
                        break
                else:
                    self._stop.wait(2.0)
                    continue
            try:
                line = self._serial.readline()
            except (serial.SerialException, OSError, AttributeError, TypeError):
                log.info("display disconnected")
                with self._lock:
                    self._close()
                self.on_down()
                continue
            if not line.startswith(b"{"):
                continue
            try:
                msg = json.loads(line)
            except ValueError:
                continue
            if msg.get("ev") == "hello":
                self.on_connect()  # the board rebooted: send it the tiles again
            try:
                self.on_event(msg)
            except Exception:
                log.exception("handling %s", msg)


class Device:
    """USB when plugged in, otherwise Bluetooth (if paired)."""

    def __init__(self, on_event: Callable[[dict], None], on_connect: Callable[[], None], port: str | None = None):
        self.on_event = on_event
        self.on_connect = on_connect
        self.serial = SerialLink(self._event, self._usb_up, self._usb_down, port)
        self.ble = None
        try:
            from .ble import BleLink

            self.ble = BleLink(self._event, self._ble_up, lambda: None)
        except ImportError:  # bleak missing: USB only
            log.info("bleak not installed: USB only")

    @property
    def connected(self) -> bool:
        return self.serial.connected or bool(self.ble and self.ble.connected)

    @property
    def port(self) -> str | None:
        """Which link is in use, for `crab status`."""
        if self.serial.connected:
            return self.serial.port
        if self.ble and self.ble.connected:
            return f"bluetooth {self.ble.name}"
        return None

    def start(self) -> None:
        self.serial.start()
        if self.ble:
            self.ble.start()

    def stop(self) -> None:
        self.serial.stop()
        if self.ble:
            self.ble.stop()

    def send(self, msg: dict) -> bool:
        if self.serial.connected:
            return self.serial.send(msg)
        if self.ble and self.ble.connected:
            return self.ble.send(msg)
        return False

    def _event(self, msg: dict) -> None:
        if msg.get("id") == "probe":
            return
        self.on_event(msg)

    def _usb_up(self) -> None:
        self.on_connect()

    def _usb_down(self) -> None:
        if self.ble and self.ble.connected:
            self.on_connect()  # carry on over Bluetooth

    def _ble_up(self) -> None:
        if not self.serial.connected:
            self.on_connect()
