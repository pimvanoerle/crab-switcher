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
