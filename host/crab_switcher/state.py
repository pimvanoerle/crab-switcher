"""Which Claude sessions exist, which tile each one holds, and what it is doing.

Pure logic with no I/O, so it is easy to test. The daemon feeds it events and
sends `tiles()` to the device.
"""
from __future__ import annotations

import os
import time
from dataclasses import asdict, dataclass, field

MAX_TILES = 9
SMALL_GRID = 4  # the display uses 2x2 while slots 0-3 suffice, else 3x3

WORKING = "working"
IDLE = "idle"
ATTENTION = "attention"


@dataclass
class Session:
    session_id: str
    slot: int
    name: str
    state: str = IDLE
    note: str = ""
    cwd: str = ""
    tty: str = ""            # e.g. /dev/ttys004, used to find the terminal tab
    term_program: str = ""   # $TERM_PROGRAM: Apple_Terminal, iTerm.app, vscode, ...
    term_session: str = ""   # $ITERM_SESSION_ID and the like, when available
    pid: int = 0             # the agent process, to notice sessions that died
    agent: str = "claude"    # claude | codex | devin: picks the crab's colours and hat
    flag: str = ""           # a `crab need` message: stays up until Pim answers or dismisses it
    updated: float = field(default_factory=time.time)

    def to_dict(self) -> dict:
        return asdict(self)


def _note_for_notification(event: dict) -> tuple[str, str]:
    """(state, note) for a Notification hook."""
    kind = event.get("notification_type", "")
    message = (event.get("message") or "").lower()
    if kind == "permission_prompt" or "permission" in message:
        return ATTENTION, "PERMISSION"
    if kind == "idle_prompt" or "waiting for your input" in message:
        # Finished a while ago and still waiting: worth a word, not a flashing tile.
        return IDLE, "WAITING"
    if kind == "elicitation_dialog":
        return ATTENTION, "QUESTION"
    return ATTENTION, "NEEDS YOU"


class Registry:
    def __init__(self, max_tiles: int = MAX_TILES):
        self.max_tiles = max_tiles
        self.sessions: dict[str, Session] = {}

    # -- lookups --

    def by_slot(self, slot: int) -> Session | None:
        return next((s for s in self.sessions.values() if s.slot == slot), None)

    def by_pid(self, pid: int) -> Session | None:
        if not pid:
            return None
        return next((s for s in self.sessions.values() if s.pid == pid), None)

    def _free_slot(self) -> int | None:
        used = {s.slot for s in self.sessions.values()}
        for slot in range(self.max_tiles):
            if slot not in used:
                return slot
        # Full: give up the tile of the session that has been idle longest.
        idle = [s for s in self.sessions.values() if s.state == IDLE]
        if not idle:
            return None
        oldest = min(idle, key=lambda s: s.updated)
        del self.sessions[oldest.session_id]
        return oldest.slot

    # -- events --

    def _register(self, event: dict) -> Session | None:
        sid = event["session_id"]
        if sid in self.sessions:
            return self.sessions[sid]
        pid = int(event.get("pid") or 0)
        # Same claude process under a new id (/clear, /resume): keep its tile.
        previous = self.by_pid(pid)
        if previous:
            del self.sessions[previous.session_id]
            slot = previous.slot
        else:
            slot = self._free_slot()
            if slot is None:
                return None
        cwd = event.get("cwd") or ""
        session = Session(
            session_id=sid,
            slot=slot,
            name=event.get("name") or os.path.basename(cwd.rstrip("/")) or "claude",
            cwd=cwd,
            tty=event.get("tty") or "",
            term_program=event.get("term_program") or "",
            term_session=event.get("term_session") or "",
            pid=pid,
            agent=event.get("agent") or "claude",
        )
        self.sessions[sid] = session
        return session

    def apply(self, event: dict) -> bool:
        """Apply one hook or CLI event. Returns True when the tiles changed."""
        name = event.get("hook_event_name") or event.get("event") or ""
        sid = event.get("session_id")
        if not sid:
            # `crab need` from inside a session knows only its claude pid.
            match = self.by_pid(int(event.get("pid") or 0))
            if not match:
                return False
            sid = event["session_id"] = match.session_id

        if name == "SessionEnd":
            if self.sessions.pop(sid, None) is None:
                return False
            self.compact()
            return True

        before = self.sessions.get(sid)
        before = (before.slot, before.state, before.note, before.name) if before else None
        session = self._register(event)
        if session is None:
            return False
        for key in ("tty", "term_program", "term_session"):
            if event.get(key):
                setattr(session, key, event[key])

        if name == "SessionStart":
            session.state, session.note = IDLE, "READY"
        elif name in ("UserPromptSubmit", "PostToolUse", "PreCompact"):
            session.state, session.note = WORKING, ""
        elif name == "Stop":
            session.state, session.note = IDLE, ""
        elif name == "Notification":
            session.state, session.note = _note_for_notification(event)
        elif name == "PermissionRequest":  # Codex and Devin have this instead of Notification
            session.state, session.note = ATTENTION, "PERMISSION"
        elif name == "need":
            session.state = ATTENTION
            session.note = session.flag = (event.get("message") or "NEEDS YOU")[:24]
        elif name == "dismiss":
            session.flag = ""
            if session.state == ATTENTION:
                session.state, session.note = IDLE, ""

        # A raised flag outlives the session's own activity: `crab need` runs inside a tool
        # call, and that call's PostToolUse (or the Stop after it) would otherwise wipe it at once.
        # Only Pim clears it: a new prompt, a fresh start, or holding the tile.
        if name in ("UserPromptSubmit", "SessionStart"):
            session.flag = ""
        elif session.flag and session.state != ATTENTION:
            session.state, session.note = ATTENTION, session.flag
        session.updated = time.time()
        return (session.slot, session.state, session.note, session.name) != before

    def prune(self, alive=None) -> bool:
        """Drop sessions whose claude process has exited."""
        alive = alive or _pid_alive
        dead = [sid for sid, s in self.sessions.items() if s.pid and not alive(s.pid)]
        for sid in dead:
            del self.sessions[sid]
        if dead:
            self.compact()
        return bool(dead)

    def compact(self) -> bool:
        """Move tiles off slots 4+ once everything fits the 2x2 grid again.

        Tiles otherwise keep their slot, so they don't move under your finger.
        """
        if len(self.sessions) > SMALL_GRID:
            return False
        high = sorted((s for s in self.sessions.values() if s.slot >= SMALL_GRID), key=lambda s: s.slot)
        if not high:
            return False
        used = {s.slot for s in self.sessions.values()}
        free = [slot for slot in range(SMALL_GRID) if slot not in used]
        for session, slot in zip(high, free):
            session.slot = slot
        return True

    def tiles(self) -> list[dict]:
        return [
            {"slot": s.slot, "state": s.state, "name": s.name[:31], "note": s.note[:31], "agent": s.agent}
            for s in sorted(self.sessions.values(), key=lambda s: s.slot)
        ]


def _pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True
