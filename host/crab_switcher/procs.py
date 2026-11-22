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


def find_claude(start_pid: int) -> tuple[int, str]:
    """(pid, tty) of the nearest `claude` process at or above start_pid.

    Falls back to the nearest process with a terminal, then (0, "").
    """
    table = _process_table()
    pid, fallback = start_pid, (0, "")
    for _ in range(32):
        if pid not in table or pid <= 1:
            break
        ppid, tty, comm = table[pid]
        has_tty = tty not in ("??", "-", "")
        if os.path.basename(comm) == "claude":
            return pid, f"/dev/{tty}" if has_tty else ""
        if has_tty and not fallback[0]:
            fallback = (pid, f"/dev/{tty}")
        pid = ppid
    return fallback
