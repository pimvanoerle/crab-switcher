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

## How it fits together

```
 Claude Code hooks ──HTTP (localhost)──►  crab daemon  ──USB serial, JSON lines──►  display
   (crab hook)                            (the bus)   ◄────────── tap / hold ─────────┘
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

From inside a session, Claude (or you) can raise a flag on its own tile:

```sh
crab need "review the plan"
```

## Hardware

[Waveshare ESP32-C6-Touch-AMOLED-2.16](https://docs.waveshare.com/ESP32-C6-Touch-AMOLED-2.16):
480×480 AMOLED (CO5300, QSPI), CST9220 capacitive touch, AXP2101 power chip.
It needs only a USB cable to the computer. Other ESP32 boards are not supported yet.

AMOLED panels can burn in, so the picture shifts by a few pixels every minute,
dims when nothing needs you, and dims further after 15 quiet minutes.

## Setup

Flash the display (ESP-IDF 5.4 or newer, board plugged in by USB):

```sh
cd firmware
idf.py set-target esp32c6
idf.py flash
```

Install the host tool and the hooks (no clone needed):

```sh
python3 -m venv ~/.crab-switcher
~/.crab-switcher/bin/pip install "git+https://github.com/pimvanoerle/crab-switcher#subdirectory=host"
~/.crab-switcher/bin/crab install   # adds hooks to ~/.claude/settings.json (backup kept next to it)
```

From a clone, `pip install -e host` works too. The display remembers nothing
about the computer, so you can move it between machines that both have the
host tool: plug it in and the next hook picks it up.

To upgrade, reinstall, restart the daemon (it keeps running the old code and holds the
serial port) and reflash if the firmware changed:

```sh
~/.crab-switcher/bin/pip install --upgrade --force-reinstall "git+https://github.com/pimvanoerle/crab-switcher#subdirectory=host"
pkill -f "crab daemon"      # the next hook starts the new one
```

If you change `firmware/sdkconfig.defaults`, delete `firmware/sdkconfig` before building.

That is all: the first hook starts the daemon. Check on it with:

```sh
crab status                  # sessions, their tiles and terminals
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

**Display** (USB serial, one JSON object per line):

```
→ {"cmd":"tiles","tiles":[{"slot":0,"state":"working","name":"my-repo","note":""}]}
→ {"cmd":"brightness","level":120}          upper limit for automatic brightness
→ {"cmd":"info","id":1}
← {"ev":"hello","firmware":"crab-switcher","version":"0.1.0"}
← {"ev":"tap","slot":0}   {"ev":"hold","slot":0}
```

Without a `tiles` message for 20 seconds, the display shows a sleeping "NO HOST" crab.

## Development

```sh
.venv/bin/pip install -e 'host[dev]'
cd host && ../.venv/bin/pytest
python tools/preview_crab.py crabs.png   # render the crab sprites without flashing
```

The crab sprites are ASCII art in `firmware/main/crab_sprites.h`.

## License

MIT
