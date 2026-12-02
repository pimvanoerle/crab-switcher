from crab_switcher import procs


def _table(monkeypatch, table):
    monkeypatch.setattr(procs, "_process_table", lambda: table)


def test_agent_without_tty_adopts_ancestor_tty(monkeypatch):
    # Codex runs hooks from a background app-server with no terminal.
    _table(monkeypatch, {
        82826: (82805, "??", "codex"),
        82805: (500, "ttys007", "codex"),
        500: (1, "ttys007", "zsh"),
    })
    assert procs.find_agent(82826) == (82805, "/dev/ttys007", "codex")


def test_agent_without_any_tty_keeps_agent_pid(monkeypatch):
    _table(monkeypatch, {82826: (1, "??", "codex")})
    assert procs.find_agent(82826) == (82826, "", "codex")


def test_agent_with_tty_unchanged(monkeypatch):
    _table(monkeypatch, {5: (4, "ttys001", "claude"), 4: (1, "ttys001", "zsh")})
    assert procs.find_agent(5) == (5, "/dev/ttys001", "claude")


def _cwds(monkeypatch, cwds):
    monkeypatch.setattr(procs, "_cwds", lambda pids: {p: c for p, c in cwds.items() if p in pids})


def test_detached_app_server_finds_tui_by_cwd(monkeypatch):
    # Codex 0.173+: shared app-server under launchd; the TUI is not an ancestor.
    _table(monkeypatch, {
        82842: (1, "??", "codex"),
        83488: (82842, "??", "codex"),
        87202: (82755, "ttys007", "codex"),
        90000: (82756, "ttys008", "codex"),
    })
    _cwds(monkeypatch, {87202: "/Users/me/dev/codex", 90000: "/Users/me/dev/other"})
    assert procs.find_agent(83488, "/Users/me/dev/codex") == (87202, "/dev/ttys007", "codex")


def test_detached_app_server_picks_newest_tui_in_same_cwd(monkeypatch):
    _table(monkeypatch, {
        83488: (1, "??", "codex"),
        87202: (1, "ttys007", "codex"),
        91000: (1, "ttys009", "codex"),
    })
    _cwds(monkeypatch, {87202: "/w", 91000: "/w"})
    assert procs.find_agent(83488, "/w") == (91000, "/dev/ttys009", "codex")


def test_detached_app_server_without_matching_tui_keeps_agent_pid(monkeypatch):
    _table(monkeypatch, {83488: (1, "??", "codex"), 87202: (1, "ttys007", "codex")})
    _cwds(monkeypatch, {87202: "/elsewhere"})
    assert procs.find_agent(83488, "/w") == (83488, "", "codex")
