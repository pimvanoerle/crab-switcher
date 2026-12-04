from crab_switcher import device
from crab_switcher.ble import LineBuffer, chunks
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
