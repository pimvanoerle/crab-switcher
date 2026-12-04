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
import threading
from typing import Callable

from . import config

log = logging.getLogger(__name__)

SERVICE = "8f1c0001-7b2a-4d8e-9a43-63726162c0de"
RX = "8f1c0002-7b2a-4d8e-9a43-63726162c0de"  # host -> display (write)
TX = "8f1c0003-7b2a-4d8e-9a43-63726162c0de"  # display -> host (notify)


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
        backoff = 2.0
        while not self._stop.is_set():
            paired = config.paired_display()
            if not paired:
                await asyncio.sleep(5.0)  # `crab pair` may write it any time
                continue
            try:
                await self._session(paired["address"])
                backoff = 2.0
            except asyncio.CancelledError:
                raise
            except Exception as e:  # bleak raises a variety; all mean "try again later"
                log.debug("bluetooth: %s", e)
                backoff = min(backoff * 1.5, 30.0)
            await asyncio.sleep(backoff)

    async def _session(self, address: str) -> None:
        from bleak import BleakClient, BleakScanner

        device = await BleakScanner.find_device_by_address(address, timeout=10.0)
        if device is None:
            return
        gone = asyncio.Event()
        lines = LineBuffer(self.on_event)
        async with BleakClient(device, disconnected_callback=lambda _c: self._loop.call_soon_threadsafe(gone.set)) as client:
            await client.start_notify(TX, lambda _h, data: lines.feed(bytes(data)))
            self._queue = asyncio.Queue(maxsize=16)
            self.name = device.name or address
            self._connected = True
            log.info("display connected over bluetooth (%s)", self.name)
            try:
                self.on_up()
                while not gone.is_set() and not self._stop.is_set():
                    try:
                        msg = await asyncio.wait_for(self._queue.get(), timeout=1.0)
                    except asyncio.TimeoutError:
                        continue
                    await write_line(client, msg)
            finally:
                self._connected = False
                self._queue = None
                log.info("bluetooth display disconnected")
                self.on_down()
