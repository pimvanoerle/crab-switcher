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


AGENTS = ("claude", "codex", "devin")


def find_agent(start_pid: int) -> tuple[int, str, str]:
    """(pid, tty, agent) of the nearest coding-agent process at or above start_pid.

    `agent` is one of AGENTS. Falls back to the nearest process with a terminal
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
        return found_pid, "", found
    return fallback


def find_claude(start_pid: int) -> tuple[int, str]:
    """(pid, tty) of the nearest agent process; kept for `crab need`."""
    pid, tty, _ = find_agent(start_pid)
    return pid, tty
