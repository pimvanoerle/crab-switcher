"""Bring the terminal that runs a Claude session to the front (macOS).

Terminal.app and iTerm2 can pick the exact tab by its tty. Other terminals are
activated as a whole, which is still right when you keep one window per app.
"""
from __future__ import annotations

import logging
import subprocess

log = logging.getLogger(__name__)

_TERMINAL_APP = """
on run argv
    set wanted to item 1 of argv
    tell application "Terminal"
        repeat with w in windows
            repeat with t in tabs of w
                if tty of t is wanted then
                    set miniaturized of w to false
                    set selected of t to true
                    set index of w to 1
                    activate
                    return "ok"
                end if
            end repeat
        end repeat
    end tell
    return "missing"
end run
"""

_ITERM = """
on run argv
    set wanted to item 1 of argv
    tell application "iTerm2"
        repeat with w in windows
            repeat with t in tabs of w
                repeat with s in sessions of t
                    if tty of s is wanted then
                        select w
                        select t
                        select s
                        activate
                        return "ok"
                    end if
                end repeat
            end repeat
        end repeat
    end tell
    return "missing"
end run
"""

# $TERM_PROGRAM -> application to activate when the tab cannot be picked.
_APPS = {
    "Apple_Terminal": "Terminal",
    "iTerm.app": "iTerm",
    "WarpTerminal": "Warp",
    "vscode": "Visual Studio Code",
    "ghostty": "Ghostty",
    "WezTerm": "WezTerm",
    "Hyper": "Hyper",
    "kitty": "kitty",
    "alacritty": "Alacritty",
}


def _osascript(script: str, *args: str) -> str:
    try:
        out = subprocess.run(
            ["osascript", "-", *args], input=script, capture_output=True, text=True, timeout=5
        )
    except (OSError, subprocess.TimeoutExpired) as e:
        log.warning("osascript failed: %s", e)
        return ""
    if out.returncode != 0:
        log.warning("osascript: %s", out.stderr.strip())
    return out.stdout.strip()


def focus(term_program: str, tty: str) -> bool:
    """Returns True if the exact tab was found, False if only the app was activated (or nothing)."""
    if tty and term_program == "Apple_Terminal":
        if _osascript(_TERMINAL_APP, tty) == "ok":
            return True
    elif tty and term_program == "iTerm.app":
        if _osascript(_ITERM, tty) == "ok":
            return True
    app = _APPS.get(term_program)
    if app:
        subprocess.run(["open", "-a", app], capture_output=True)
    else:
        log.info("don't know how to focus TERM_PROGRAM=%r", term_program)
    return False
