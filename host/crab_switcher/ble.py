"""The Bluetooth LE link to the display, once paired (`crab pair`).

The display offers one GATT service: the host writes JSON lines to `RX`, the
display notifies JSON lines on `TX`. Both are chunked to the link's MTU and
split on newlines. The link needs an encrypted, authenticated connection, so
the first connection makes macOS ask for the code shown on the display; after
that macOS and the display both keep the bond.

bleak is asyncio; this runs its own event loop on a background thread.
"""
from __future__ import annotations

import asyncio
import json
import logging
import re
import subprocess
import threading
import time
from typing import Callable

from . import config

log = logging.getLogger(__name__)

SERVICE = "8f1c0001-7b2a-4d8e-9a43-63726162c0de"
RX = "8f1c0002-7b2a-4d8e-9a43-63726162c0de"  # host -> display (write)
TX = "8f1c0003-7b2a-4d8e-9a43-63726162c0de"  # display -> host (notify)

HEARTBEAT_ID = "hb"
HEARTBEAT_S = 10.0   # ping the display this often...
SILENT_S = 25.0      # ...and give up on the link after this long without a word back
SLEPT_S = 15.0       # a gap this long in our 1 s loop means the computer slept
STEP_TIMEOUT_S = 20.0
RETRY_MIN_S = 2.0
RETRY_MAX_S = 10.0


class LinkLost(Exception):
    pass


def idle_seconds() -> float | None:
    """Seconds since the last key press, click or touch on this Mac (None if unknown)."""
    try:
        out = subprocess.run(["ioreg", "-c", "IOHIDSystem", "-d", "4", "-r", "-k", "HIDIdleTime"],
                             capture_output=True, text=True, timeout=2).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    m = re.search(r'"HIDIdleTime" = (\d+)', out)
    return int(m.group(1)) / 1e9 if m else None


def someone_is_back(woke_at: float, idle: float | None, now: float, margin: float = 30.0) -> bool:
    """After a sleep, has a person used the computer since it woke?

    A closed MacBook dark-wakes every few minutes (Power Nap) with nobody at it. Reconnecting then would
    tell the display this laptop is back, keep its screen from going dark on battery, and flash a
    CONNECTED card each time. The margin covers input that came just before we noticed the wake.
    """
    return idle is None or idle < (now - woke_at) + margin


def describe(e: BaseException) -> str:
    """An exception for the log. bleak's timeouts and some CoreBluetooth errors have no message."""
    msg = str(e).strip()
    return f"{type(e).__name__}: {msg}" if msg else type(e).__name__


class LineBuffer:
    """Reassembles JSON lines from notification chunks."""

    def __init__(self, on_message: Callable[[dict], None]):
        self.on_message = on_message
        self._buf = b""

    def feed(self, data: bytes) -> None:
        self._buf += data
        while b"\n" in self._buf:
            line, self._buf = self._buf.split(b"\n", 1)
            if not line.startswith(b"{"):
                continue
            try:
                self.on_message(json.loads(line))
            except ValueError:
                continue
        if len(self._buf) > 8192:  # no newline in sight: junk
            self._buf = b""


def chunks(data: bytes, size: int) -> list[bytes]:
    size = max(20, size)
    return [data[i:i + size] for i in range(0, len(data), size)]


async def write_line(client, msg: dict) -> None:
    data = (json.dumps(msg, separators=(",", ":")) + "\n").encode()
    # With response: keeps order and paces us to what the display can take.
    for part in chunks(data, client.mtu_size - 3):
        await client.write_gatt_char(RX, part, response=True)


async def scan(timeout: float = 6.0) -> list[tuple[str, str, int]]:
    """Displays in range: (address, name, rssi), strongest first."""
    from bleak import BleakScanner

    found = await BleakScanner.discover(timeout=timeout, service_uuids=[SERVICE], return_adv=True)
    out = [(d.address, d.name or adv.local_name or "crab-switcher", adv.rssi) for d, adv in found.values()]
    return sorted(out, key=lambda x: -x[2])


class BleLink:
    """Keeps a connection to the paired display; reconnects when it drops."""

    def __init__(self, on_event: Callable[[dict], None], on_up: Callable[[], None], on_down: Callable[[], None]):
        self.on_event = on_event
        self.on_up = on_up
        self.on_down = on_down
        self.name: str | None = None
        self._loop: asyncio.AbstractEventLoop | None = None
        self._queue: asyncio.Queue | None = None
        self._connected = False
        self._woke_at: float | None = None  # set after a sleep, until someone uses the computer
        self._stop = threading.Event()

    @property
    def connected(self) -> bool:
        return self._connected

    def start(self) -> None:
        threading.Thread(target=self._thread, name="ble", daemon=True).start()

    def stop(self) -> None:
        self._stop.set()

    def send(self, msg: dict) -> bool:
        if not self._connected or not self._loop:
            return False
        self._loop.call_soon_threadsafe(self._enqueue, msg)
        return True

    def _enqueue(self, msg: dict) -> None:
        if self._queue is None:
            return
        if self._queue.full():
            self._queue.get_nowait()  # slow link: drop the oldest, a newer heartbeat follows
        self._queue.put_nowait(msg)

    def _thread(self) -> None:
        try:
            asyncio.run(self._main())
        except Exception:
            log.exception("bluetooth link stopped")

    async def _main(self) -> None:
        self._loop = asyncio.get_running_loop()
        backoff = RETRY_MIN_S
        while not self._stop.is_set():
            paired = config.paired_display()
            if not paired:
                await asyncio.sleep(5.0)  # `crab pair` may write it any time
                continue
            if self._woke_at is not None:
                if not someone_is_back(self._woke_at, idle_seconds(), time.time()):
                    await self._nap(5.0)  # a dark wake: stay off the display
                    continue
                log.info("someone is using the computer again: reconnecting over bluetooth")
                self._woke_at = None
            try:
                await self._session(paired["address"])
                backoff = RETRY_MIN_S
            except asyncio.CancelledError:
                raise
            except Exception as e:  # bleak raises a variety; all mean "try again later"
                log.info("bluetooth: %s; retrying in %.0f s", describe(e), backoff)
                backoff = min(backoff * 1.5, RETRY_MAX_S)
            await self._nap(backoff)

    async def _nap(self, seconds: float) -> None:
        """Sleep, noticing if the computer slept meanwhile (the wall clock jumps)."""
        before = time.time()
        await asyncio.sleep(seconds)
        if time.time() - before > seconds + SLEPT_S:
            self._woke_at = time.time()

    async def _session(self, address: str) -> None:
        from bleak import BleakClient, BleakScanner

        device = await BleakScanner.find_device_by_address(address, timeout=10.0)
        if device is None:
            raise LinkLost("display not found")
        gone = asyncio.Event()
        heard = [time.monotonic()]  # anything from the display proves the link is alive

        def on_message(msg: dict) -> None:
            heard[0] = time.monotonic()
            if msg.get("id") != HEARTBEAT_ID:
                self.on_event(msg)

        lines = LineBuffer(on_message)
        client = BleakClient(device, timeout=15.0,
                             disconnected_callback=lambda _c: self._loop.call_soon_threadsafe(gone.set))
        # Every step has a time limit: after a laptop wakes up, CoreBluetooth calls can hang forever.
        await asyncio.wait_for(client.connect(), STEP_TIMEOUT_S)
        try:
            await asyncio.wait_for(client.start_notify(TX, lambda _h, data: lines.feed(bytes(data))), STEP_TIMEOUT_S)
            self._queue = asyncio.Queue(maxsize=16)
            self.name = device.name or address
            self._connected = True
            log.info("display connected over bluetooth (%s)", self.name)
            try:
                self.on_up()
                await self._pump(client, gone, heard)
            finally:
                self._connected = False
                self._queue = None
                self.on_down()
        finally:
            try:
                await asyncio.wait_for(client.disconnect(), 5.0)
            except Exception:
                pass

    async def _pump(self, client, gone: asyncio.Event, heard: list) -> None:
        """Write queued lines until the link drops, goes silent, or the laptop has slept."""
        wall = time.time()
        next_ping = time.monotonic() + HEARTBEAT_S
        while not self._stop.is_set():
            if gone.is_set():
                raise LinkLost("display disconnected")
            # time.time() keeps counting through sleep (monotonic does not on macOS): a jump means we slept,
            # and the link from before is not to be trusted.
            if time.time() - wall > SLEPT_S:
                self._woke_at = time.time()
                raise LinkLost("computer was asleep; reconnecting once someone uses it")
            wall = time.time()
            now = time.monotonic()
            if now - heard[0] > SILENT_S:
                raise LinkLost(f"no reply from the display for {SILENT_S:.0f} s")
            if now >= next_ping:
                next_ping = now + HEARTBEAT_S
                self._enqueue({"cmd": "ping", "id": HEARTBEAT_ID})  # the display answers anything with an id
            try:
                msg = await asyncio.wait_for(self._queue.get(), timeout=1.0)
            except asyncio.TimeoutError:
                continue
            await asyncio.wait_for(write_line(client, msg), STEP_TIMEOUT_S)
