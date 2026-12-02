"""Find the claude process (and its terminal) above a given process."""
from __future__ import annotations

import os
import subprocess


def _process_table() -> dict[int, tuple[int, str, str]]:
    out = subprocess.run(["ps", "-axo", "pid=,ppid=,tty=,comm="], capture_output=True, text=True).stdout
    table = {}
    for line in out.splitlines():
        parts = line.split(None, 3)
        if len(parts) == 4 and parts[0].isdigit():
            table[int(parts[0])] = (int(parts[1]), parts[2], parts[3])
    return table


def _cwds(pids: list[int]) -> dict[int, str]:
    """Working directory of each pid we are allowed to see."""
    if not pids:
        return {}
    if os.path.isdir("/proc"):
        cwds = {}
        for pid in pids:
            try:
                cwds[pid] = os.readlink(f"/proc/{pid}/cwd")
            except OSError:
                pass
        return cwds
    out = subprocess.run(["lsof", "-a", "-d", "cwd", "-Fpn", "-p", ",".join(map(str, pids))],
                         capture_output=True, text=True).stdout
    cwds, pid = {}, 0
    for line in out.splitlines():
        if line.startswith("p"):
            pid = int(line[1:])
        elif line.startswith("n") and pid:
            cwds[pid] = line[1:]
    return cwds


def _agent_terminal_by_cwd(table, agent: str, cwd: str) -> tuple[int, str] | None:
    """(pid, tty) of the newest `agent` process with a terminal whose cwd is `cwd`.

    Codex 0.173+ runs hooks from a shared app-server under launchd, so the
    terminal UI is not an ancestor of the hook; the session's cwd is the link.
    """
    candidates = [pid for pid, (_, tty, comm) in table.items()
                  if os.path.basename(comm) == agent and tty not in ("??", "-", "")]
    cwd = os.path.realpath(cwd)
    matches = [pid for pid, c in _cwds(candidates).items() if os.path.realpath(c) == cwd]
    if not matches:
        return None
    pid = max(matches)  # several sessions in one folder: the newest is the one just starting
    return pid, f"/dev/{table[pid][1]}"


AGENTS = ("claude", "codex", "devin")


def find_agent(start_pid: int, cwd: str = "") -> tuple[int, str, str]:
    """(pid, tty, agent) of the nearest coding-agent process at or above start_pid.

    `agent` is one of AGENTS. An agent process without a terminal adopts the
    nearest ancestor that has one, or else a same-named agent process with a
    terminal in `cwd`. Falls back to the nearest process with a terminal
    (agent "claude"), then (0, "", "claude").
    """
    table = _process_table()
    pid, fallback = start_pid, (0, "", "claude")
    found, found_pid = "", 0
    for _ in range(32):
        if pid not in table or pid <= 1:
            break
        ppid, tty, comm = table[pid]
        has_tty = tty not in ("??", "-", "")
        name = os.path.basename(comm)
        if found:
            # Agent process had no terminal (e.g. Codex's background app-server
            # runs the hooks): adopt the nearest ancestor that has one.
            if has_tty:
                return pid, f"/dev/{tty}", found
        elif name in AGENTS:
            if has_tty:
                return pid, f"/dev/{tty}", name
            found, found_pid = name, pid
        elif has_tty and not fallback[0]:
            fallback = (pid, f"/dev/{tty}", "claude")
        pid = ppid
    if found:
        match = _agent_terminal_by_cwd(table, found, cwd) if cwd else None
        if match:
            return match[0], match[1], found
        return found_pid, "", found
    return fallback


def find_claude(start_pid: int) -> tuple[int, str]:
    """(pid, tty) of the nearest agent process; kept for `crab need`."""
    pid, tty, _ = find_agent(start_pid)
    return pid, tty
