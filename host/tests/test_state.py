from crab_switcher.state import ATTENTION, IDLE, WORKING, Registry


def ev(name, sid="a", **kw):
    return {"hook_event_name": name, "session_id": sid, "cwd": f"/x/{sid}-repo", **kw}


def test_session_gets_lowest_free_tile_and_frees_it():
    r = Registry()
    r.apply(ev("SessionStart", "a"))
    r.apply(ev("SessionStart", "b"))
    assert [t["slot"] for t in r.tiles()] == [0, 1]
    assert r.tiles()[0]["name"] == "a-repo"
    assert r.apply(ev("SessionEnd", "a"))
    r.apply(ev("SessionStart", "c"))
    assert r.sessions["c"].slot == 0


def test_lifecycle_states():
    r = Registry()
    r.apply(ev("SessionStart"))
    assert r.sessions["a"].state == IDLE
    r.apply(ev("UserPromptSubmit"))
    assert r.sessions["a"].state == WORKING
    r.apply(ev("Notification", notification_type="permission_prompt", message="Claude needs your permission to use Bash"))
    assert (r.sessions["a"].state, r.sessions["a"].note) == (ATTENTION, "PERMISSION")
    r.apply(ev("PostToolUse"))  # permission granted, tool ran
    assert r.sessions["a"].state == WORKING
    r.apply(ev("Stop"))
    assert r.sessions["a"].state == IDLE
    r.apply(ev("Notification", message="Claude is waiting for your input"))
    assert (r.sessions["a"].state, r.sessions["a"].note) == (IDLE, "WAITING")


def test_unchanged_event_reports_no_change():
    r = Registry()
    assert r.apply(ev("UserPromptSubmit"))
    assert not r.apply(ev("PostToolUse"))


def test_need_finds_session_by_pid_and_dismiss_clears_it():
    r = Registry()
    r.apply(ev("UserPromptSubmit", pid=42))
    assert r.apply({"event": "need", "pid": 42, "message": "REVIEW ME"})
    assert (r.sessions["a"].state, r.sessions["a"].note) == (ATTENTION, "REVIEW ME")
    assert not r.apply({"event": "need", "pid": 99})
    r.apply({"event": "dismiss", "session_id": "a"})
    assert r.sessions["a"].state == IDLE


def test_clear_keeps_tile_for_same_process():
    r = Registry()
    r.apply(ev("SessionStart", "a", pid=7))
    r.apply(ev("SessionStart", "b", pid=8))
    r.apply(ev("SessionStart", "a2", pid=7))  # /clear gives a new id
    assert set(r.sessions) == {"a2", "b"}
    assert r.sessions["a2"].slot == 0


def test_full_board_evicts_longest_idle():
    r = Registry(max_tiles=2)
    r.apply(ev("Stop", "a"))
    r.apply(ev("UserPromptSubmit", "b"))
    r.apply(ev("SessionStart", "c"))
    assert set(r.sessions) == {"b", "c"} and r.sessions["c"].slot == 0
    r.sessions["c"].state = WORKING
    assert not r.apply(ev("SessionStart", "d"))  # all busy: no tile


def test_prune_drops_dead_processes():
    r = Registry()
    r.apply(ev("SessionStart", "a", pid=1))
    r.apply(ev("SessionStart", "b", pid=2))
    assert r.prune(alive=lambda pid: pid == 1)
    assert set(r.sessions) == {"a"}
