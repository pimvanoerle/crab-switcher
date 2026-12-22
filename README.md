# crab-switcher

A little desk screen with **one pixel crab per Claude Code session**. Crabs that
are working shuffle their claws; a crab that needs you (a permission prompt, a
question) waves both claws on a flashing tile. **Tap a tile and its terminal
tab comes to the front.**

```
┌─────────────┬─────────────┐
│   WORKING   │ PERMISSION  │   blue: busy
│    \(°°)/   │   \(°°)/ !  │   flashing red/amber: needs you
│ crab-switch │ matter-debug│   charcoal: done / waiting
├─────────────┼─────────────┤
│    DONE     │   WORKING   │   up to 4 tiles in a 2x2 grid,
│    (°°)     │    \(°°)    │   up to 9 in 3x3
│ ipinch-brain│ echoshow    │
└─────────────┴─────────────┘
```

> **Status: early.** It runs on the hardware below with macOS. Tap-to-focus
> picks the exact tab in Terminal.app and iTerm2; other terminals are brought
> forward as a whole app.

It works over USB or, with a battery in the box, over Bluetooth. One display
can serve several laptops at once: the buttons flip between their crab screens.

## How it fits together

```
 Claude Code hooks ──HTTP (localhost)──►  crab daemon  ──USB or Bluetooth, JSON lines──►  display
   (crab hook)                            (the bus)   ◄────────── tap / hold ────────────┘
                                              │
                                              └── AppleScript ──► the right terminal tab
```

- **`host/`**: the `crab` command (Python): the hook, the daemon, and focusing terminals.
- **`firmware/`**: ESP-IDF firmware for the display.

Each Claude session gets a tile when it starts (`SessionStart` hook) and gives
it back when it ends. The hook records which terminal the session runs in (its
tty and `$TERM_PROGRAM`), so a tap on the tile can find that tab again.

| Hook | Tile shows |
| --- | --- |
| `SessionStart` | READY, takes the lowest free tile (crabs move back into 2x2 when sessions end) |
| `UserPromptSubmit`, `PostToolUse`, `PreCompact` | WORKING |
| `Notification` (permission, question) | **NEEDS YOU**: flashing, full brightness |
| `Notification` (idle for a while) | WAITING |
| `Stop` | DONE |
| `SessionEnd` (or the claude process exits) | tile freed |

On the screen: **tap** a tile to jump to its terminal, **hold** it to dismiss an alert.

The buttons on the side:

| Button | Does |
| --- | --- |
| **IO10** | next laptop's crabs |
| **BOOT** | previous laptop's crabs |
| **PWR** | screen off / on (hold it a few seconds to power the board off; press to power on) |

With more than one laptop connected, a card names the laptop each time you
switch. If a laptop that is *not* on screen has a crab that needs you, the
gaps between the tiles glow amber. When the laptop on screen has no sessions
and another one starts working, the display moves to that one by itself
(unless you pressed a button in the last minute).

From inside a session, Claude (or you) can raise a flag on its own tile:

```sh
crab need "review the plan"
```

The flag stays up while the session carries on working. It clears when you
send your next prompt or hold the tile.

## Hardware

[Waveshare ESP32-C6-Touch-AMOLED-2.16](https://docs.waveshare.com/ESP32-C6-Touch-AMOLED-2.16):
480×480 AMOLED (CO5300, QSPI), CST9220 capacitive touch, AXP2101 power chip.
It needs only a USB cable to the computer, or a 3.7 V LiPo on the BAT
connector (MX1.25) to run on Bluetooth. Other ESP32 boards are not supported yet.

**Battery.** The battery icon appears only when the charge is at 15% or
lower and it is not charging. USB charges the battery at a gentle 200 mA
(set in `firmware/main/board.c`), which is safe for any cell of 200 mAh or
more. On battery with no laptop around, the screen turns itself off after
10 minutes. A touch or a button press wakes it, and so does a laptop
connecting.

AMOLED panels can burn in, so the picture shifts by a few pixels every minute,
dims when nothing needs you, and dims further after 15 quiet minutes.

## Setup

Flash the display (ESP-IDF 5.4 or newer, board plugged in by USB):

```sh
cd firmware
idf.py set-target esp32c6
idf.py flash
```

Coming from firmware 0.1? Delete `firmware/sdkconfig` first. It is generated
from `sdkconfig.defaults`, and the old one has no Bluetooth or the larger app
partition.

Install the host tool and the hooks (no clone needed):

```sh
python3 -m venv ~/.crab-switcher
~/.crab-switcher/bin/pip install "git+https://github.com/pimvanoerle/crab-switcher#subdirectory=host"
~/.crab-switcher/bin/crab install   # adds hooks to ~/.claude/settings.json (backup kept next to it)
```

From a clone, `pip install -e host` works too. Over USB, the display needs no
setup: plug it into any machine with the host tool and the next hook picks it up.

The daemon then remembers that display's USB serial number and never opens the
port of another ESP32 board again, so it does not get in the way of uploads.
Before it knows a display, it asks each new board three times what it is. For a
new or replaced display, plug it in and run `crab pair --usb`.

### Bluetooth

Pair each computer once:

```sh
crab pair
```

The display shows a six-digit code. Type it into the dialog macOS shows.
After that the daemon reconnects by itself whenever the display is in range,
and both sides remember the pairing across restarts. Up to three laptops can be
connected at the same time. When USB is plugged in as well, the daemon uses USB
and keeps Bluetooth as a fallback.

- The first Bluetooth use asks macOS for permission for your terminal app
  (or Python). If you said no, allow it under System Settings › Privacy &
  Security › Bluetooth. The daemon started by the hooks inherits this
  permission from the terminal that Claude runs in.
- The display appears under the name of the computer (`scutil --get
  ComputerName`, in capitals). Set `CRAB_HOST_NAME` to pick another name.
- `crab unpair` forgets the display. If pairing gets stuck, for example after
  erasing the board's flash, remove the display under System Settings ›
  Bluetooth and run `crab pair` again.

To upgrade, reinstall, restart the daemon (it keeps running the old code and holds the
serial port) and reflash if the firmware changed:

```sh
~/.crab-switcher/bin/pip install --upgrade --force-reinstall "git+https://github.com/pimvanoerle/crab-switcher#subdirectory=host"
pkill -f "crab daemon"      # the next hook starts the new one
```

If you change `firmware/sdkconfig.defaults`, delete `firmware/sdkconfig` before building.

That is all: the first hook starts the daemon. Check on it with:

```sh
crab status                  # link in use, battery, sessions, their tiles and terminals
crab demo                    # six made-up crabs, to try the screen; crab demo --clear
crab daemon -v               # run the bus in the foreground, with a log
```

The daemon logs to `~/Library/Logs/crab-switcher.log` when the hooks start it.
The first tap asks macOS for permission to let Python control Terminal.

Remove the hooks with `crab uninstall`.

### Other coding agents

The crab tells the agents apart by the process the hook runs under:

| Agent | Crab | How it gets hooked |
|-------|------|--------------------|
| Claude Code | coral, bare-headed | `~/.claude/settings.json` |
| Devin CLI | green, yellow hard hat | reads `~/.claude/settings.json` too (its `read_config_from.claude` default), so nothing extra to install |
| Codex | periwinkle, floating `>_` | `crab install` also writes `~/.codex/hooks.json` when `~/.codex` exists (or with `--codex`); run `/hooks` in Codex once to trust them |

Codex and Devin have `PermissionRequest` instead of Claude's `Notification`, so
`crab install` hooks that too and a permission prompt still flashes the tile
(Devin users who installed before 0.1.2: run `crab install` again to get it). Devin sends no working directory, so
the tile is named after `$DEVIN_PROJECT_DIR` (or the hook's own directory). If you
set `read_config_from.claude` to `false` for Devin, add the hooks to its own
`~/.config/devin/config.json` instead. The firmware needs reflashing to learn the
new colours; an old display just shows every crab in coral.

## Protocol

Both links are plain JSON, so other tools can use the display too.

**Daemon** (127.0.0.1:7461, override with `CRAB_PORT`):

- `POST /event`: a Claude Code hook payload, or `{"event": "need", "pid": <claude pid>, "message": "..."}`
- `GET /sessions`: current sessions and tiles
- `POST /focus` `{"slot": n}`: as if tile `n` were tapped

**Display** (one JSON object per line, over USB serial or Bluetooth LE):

```
→ {"cmd":"hello","host":"<stable id>","name":"WORK MBP"}   which laptop this is
→ {"cmd":"tiles","host":"…","name":"…","tiles":[{"slot":0,"state":"working","name":"my-repo","note":""}]}
→ {"cmd":"brightness","level":120}          upper limit for automatic brightness
→ {"cmd":"info","id":1}                      firmware, link, laptops, battery
← {"ev":"hello","firmware":"crab-switcher","version":"0.2.0"}   at boot, on USB
← {"ev":"tap","slot":0}   {"ev":"hold","slot":0}                to the laptop on screen
← {"ev":"battery","percent":80,"charging":false,"usb":false}    when it changes
```

Each connection is a separate laptop, known by its `host` id (it is the same
laptop when it moves from USB to Bluetooth). Without a message from the laptop
on screen for 20 seconds, the display moves to another connected laptop, or
shows a sleeping "NO HOST" crab.

Bluetooth: one GATT service, `8f1c0001-7b2a-4d8e-9a43-63726162c0de`. Write
lines to `8f1c0002-…` and subscribe to notifications on `8f1c0003-…`. Both
are chunked to the MTU and split on newlines. Both need an encrypted link
with passkey pairing.

## Development

```sh
.venv/bin/pip install -e 'host[dev]'
cd host && ../.venv/bin/pytest
python tools/preview_crab.py crabs.png   # render the crab sprites without flashing
```

The crab sprites are ASCII art in `firmware/main/crab_sprites.h`.

## License

MIT
