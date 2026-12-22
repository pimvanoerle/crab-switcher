from crab_switcher import cli, config, device
from crab_switcher.ble import LineBuffer, chunks, describe
from crab_switcher.config import display_name


def test_display_name_fits_the_font_and_the_card():
    assert display_name("Pim’s MacBook Pro") == "PIMS MACBOOK PRO"
    assert display_name("work-laptop (2)") == "WORK-LAPTOP (2)"
    assert display_name("Ünïcødé ✨ box") == "N C D BOX"
    assert len(display_name("a very long computer name indeed")) <= 18
    assert display_name("✨") == "LAPTOP"


def test_line_buffer_joins_chunks_and_skips_noise():
    got = []
    lines = LineBuffer(got.append)
    lines.feed(b'{"ev":"ta')
    lines.feed(b'p","slot":1}\nI (123) log line\n{"ev":"hold",')
    assert got == [{"ev": "tap", "slot": 1}]
    lines.feed(b'"slot":2}\n')
    assert got[-1] == {"ev": "hold", "slot": 2}


def test_describe_names_errors_without_a_message():
    assert describe(TimeoutError()) == "TimeoutError"
    assert describe(OSError("  ")) == "OSError"
    assert describe(RuntimeError("Bluetooth device is turned off")) == "RuntimeError: Bluetooth device is turned off"


def test_chunks_cover_the_data_in_order():
    data = bytes(range(250))
    parts = chunks(data, 100)
    assert [len(p) for p in parts] == [100, 100, 50]
    assert b"".join(parts) == data
    assert len(chunks(data, 0)[0]) == 20  # never below the BLE minimum


class FakeLink:
    def __init__(self, connected):
        self.connected = connected
        self.sent = []

    def send(self, msg):
        self.sent.append(msg)
        return True


def test_device_prefers_usb_then_bluetooth():
    connects = []
    d = device.Device(lambda m: None, lambda: connects.append(1))
    d.serial, d.ble = FakeLink(True), FakeLink(True)
    d.send({"cmd": "ping"})
    assert d.serial.sent and not d.ble.sent
    d.serial.connected = False
    d._usb_down()  # unplugged: introduce ourselves again over Bluetooth
    assert connects == [1]
    d.send({"cmd": "ping"})
    assert d.ble.sent


import asyncio

import pytest

from crab_switcher import ble


class FakeClient:
    mtu_size = 185

    def __init__(self):
        self.written = []

    async def write_gatt_char(self, uuid, data, response=True):
        self.written.append(bytes(data))


def run_pump(monkeypatch, heard_at, clock_jump=0.0, **consts):
    for k, v in consts.items():
        monkeypatch.setattr(ble, k, v)
    link = ble.BleLink(lambda m: None, lambda: None, lambda: None)
    client = FakeClient()

    async def go():
        link._loop = asyncio.get_running_loop()
        link._queue = asyncio.Queue(maxsize=16)
        if clock_jump:
            real = ble.time.time
            start = real()
            monkeypatch.setattr(ble.time, "time", lambda: real() + (clock_jump if real() - start > 0.5 else 0))
        await link._pump(client, asyncio.Event(), [heard_at])

    with pytest.raises(ble.LinkLost) as err:
        asyncio.run(asyncio.wait_for(go(), 10))
    return str(err.value), client.written


def test_pump_pings_and_gives_up_on_a_silent_display(monkeypatch):
    msg, written = run_pump(monkeypatch, heard_at=ble.time.monotonic(), HEARTBEAT_S=0.0, SILENT_S=1.5)
    assert "no reply" in msg
    assert any(b'"cmd":"ping"' in w for w in written)


def test_pump_reconnects_after_the_computer_slept(monkeypatch):
    msg, _ = run_pump(monkeypatch, heard_at=1e12, clock_jump=3600.0)  # the display is chatty; only the clock jumps
    assert "asleep" in msg


def test_dark_wake_stays_off_the_display_until_someone_is_back():
    woke = 1000.0
    # Power Nap: nobody has touched the Mac since the lid closed 7 minutes ago.
    assert not ble.someone_is_back(woke, idle=420.0, now=woke + 5)
    # Lid opened, password typed after we noticed the wake.
    assert ble.someone_is_back(woke, idle=2.0, now=woke + 5)
    # Typed just before we noticed: within the margin.
    assert ble.someone_is_back(woke, idle=20.0, now=woke + 1)
    # Can't tell: don't hold the link back.
    assert ble.someone_is_back(woke, idle=None, now=woke + 1)


def test_idle_seconds_reads_this_mac():
    idle = ble.idle_seconds()
    assert idle is None or idle >= 0


# ---- USB: only our own display is ever opened ----
OURS, OTHER = ("/dev/ours", "AA:01"), ("/dev/other", "BB:02")


class FakeSerial:
    """A board that answers the probe with `firmware`, or stays silent."""
    opened: list = []
    firmware: dict = {}

    def __init__(self, port, *a, **k):
        self.port, self.closed = port, False
        FakeSerial.opened.append(port)

    def reset_input_buffer(self):
        pass

    def write(self, data):
        pass

    def readline(self):
        name = FakeSerial.firmware.get(self.port)
        return b'{"id":"probe","data":{"firmware":"%s","version":"9"}}\n' % name.encode() if name else b""

    def close(self):
        self.closed = True

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()


@pytest.fixture
def usb(monkeypatch, tmp_path):
    monkeypatch.setattr(config, "CONFIG", tmp_path / "config.json")
    monkeypatch.setattr(device.serial, "Serial", FakeSerial)
    monkeypatch.setattr(device, "espressif_ports", lambda: [OTHER, OURS])
    FakeSerial.opened = []
    FakeSerial.firmware = {OURS[0]: "crab-switcher", OTHER[0]: "something-else"}
    return device.SerialLink(lambda m: None, lambda: None, lambda: None)


def poll(link):
    """One round of the daemon's search for the display."""
    return any(link._open(port, sn) for port, sn in link._candidates())


def test_usb_remembers_the_display_and_then_leaves_other_boards_alone(usb):
    assert poll(usb)
    assert config.usb_display() == OURS[1]
    usb._close()
    FakeSerial.opened.clear()
    for _ in range(5):
        assert poll(usb)
        usb._close()
    assert set(FakeSerial.opened) == {OURS[0]}


def test_usb_known_display_unplugged_opens_nothing(usb, monkeypatch):
    config.set_usb_display(OURS[1])
    monkeypatch.setattr(device, "espressif_ports", lambda: [OTHER])
    for _ in range(5):
        assert not poll(usb)
    assert FakeSerial.opened == []


def test_usb_gives_up_on_unknown_boards_even_when_replugged(usb, monkeypatch):
    for n in range(10):  # a sleepy board comes back on another port each time
        monkeypatch.setattr(device, "espressif_ports", lambda n=n: [(f"/dev/other{n}", OTHER[1])])
        FakeSerial.firmware = {f"/dev/other{n}": "something-else"}
        assert not poll(usb)
    assert len(FakeSerial.opened) == device.PROBE_TRIES


def test_usb_port_that_cannot_be_opened_is_not_ruled_out(usb, monkeypatch):
    def busy(*a, **k):
        raise OSError("busy")

    monkeypatch.setattr(device.serial, "Serial", busy)
    for _ in range(5):
        assert not poll(usb)
    monkeypatch.setattr(device.serial, "Serial", FakeSerial)
    assert poll(usb)


def test_usb_saving_the_display_keeps_the_bluetooth_pairing(usb):
    config.set_paired_display("ADDR", "crab-switcher-1A2B")
    assert poll(usb)
    assert config.paired_display()["address"] == "ADDR"


def test_pair_usb_replaces_the_remembered_display(usb):
    config.set_usb_display("OLD")
    assert cli.main(["pair", "--usb"]) == 0
    assert config.usb_display() == OURS[1]


def test_pair_usb_without_a_display_changes_nothing(usb):
    config.set_usb_display("OLD")
    FakeSerial.firmware = {OTHER[0]: "something-else", OURS[0]: "something-else"}
    assert cli.main(["pair", "--usb"]) == 1
    assert config.usb_display() == "OLD"
