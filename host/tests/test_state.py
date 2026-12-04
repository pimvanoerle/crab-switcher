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


def test_agent_kind_and_permission_request():
    r = Registry()
    r.apply(ev("SessionStart", "x", agent="codex"))
    r.apply(ev("SessionStart", "y"))
    assert [t["agent"] for t in r.tiles()] == ["codex", "claude"]
    r.apply(ev("PermissionRequest", "x"))
    assert (r.sessions["x"].state, r.sessions["x"].note) == (ATTENTION, "PERMISSION")
    r.apply(ev("PostToolUse", "x"))
    assert r.sessions["x"].state == WORKING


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


def test_compacts_into_small_grid_when_sessions_end():
    r = Registry()
    for sid in "abcde":
        r.apply(ev("SessionStart", sid))
    assert r.sessions["e"].slot == 4
    r.apply(ev("SessionEnd", "b"))
    assert r.sessions["e"].slot == 1  # fits 2x2 again: moves into the gap
    assert [r.sessions[x].slot for x in "acd"] == [0, 2, 3]  # the others stay put


def test_no_compaction_while_grid_must_stay_large():
    r = Registry()
    for sid in "abcdef":
        r.apply(ev("SessionStart", sid))
    r.apply(ev("SessionEnd", "a"))
    assert r.sessions["f"].slot == 5  # five sessions still need 3x3: nothing moves


def test_prune_compacts():
    r = Registry()
    for i, sid in enumerate("abcde"):
        r.apply(ev("SessionStart", sid, pid=10 + i))
    r.prune(alive=lambda pid: pid != 10)
    assert r.sessions["e"].slot == 0


def test_project_name_uses_git_root(tmp_path):
    from crab_switcher.bus import project_name

    (tmp_path / "repo" / ".git").mkdir(parents=True)
    (tmp_path / "repo" / "firmware" / "main").mkdir(parents=True)
    assert project_name(str(tmp_path / "repo" / "firmware" / "main")) == "repo"
    assert project_name(str(tmp_path)) == tmp_path.name


def test_need_flag_survives_its_own_tool_call_until_answered():
    r = Registry()
    r.apply(ev("UserPromptSubmit", pid=7))
    r.apply({"event": "need", "pid": 7, "message": "REVIEW THE PLAN"})
    for later in ("PostToolUse", "Stop", "PreCompact"):  # the call that ran `crab need`, then the turn ends
        r.apply(ev(later))
        assert (r.sessions["a"].state, r.sessions["a"].note) == (ATTENTION, "REVIEW THE PLAN")
    r.apply(ev("UserPromptSubmit"))  # Pim answered
    assert r.sessions["a"].state == WORKING


def test_need_flag_comes_back_after_a_permission_prompt_and_hold_clears_it():
    r = Registry()
    r.apply(ev("UserPromptSubmit", pid=7))
    r.apply({"event": "need", "pid": 7, "message": "LOOK"})
    r.apply(ev("Notification", notification_type="permission_prompt"))
    assert r.sessions["a"].note == "PERMISSION"
    r.apply(ev("PostToolUse"))  # permission granted: back to the flag, not to WORKING
    assert r.sessions["a"].note == "LOOK"
    r.apply(ev("dismiss"))
    r.apply(ev("PostToolUse"))
    assert r.sessions["a"].state == WORKING
