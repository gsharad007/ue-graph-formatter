import json
import pathlib
import sys
import types

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import scorecard  # noqa: E402

ABP = "/Game/Anims/ABP_Unarmed.ABP_Unarmed:AnimGraph.AnimGraphNode_StateMachine_0.StateMachine"
FIRST = f"{ABP}.AnimStateTransitionNode_0.Transition"
SECOND = f"{ABP}.AnimStateTransitionNode_1.Transition"


def _record(graph_path=None, x=0, cell=128):
    state = {"nodes": [{"id": "N", "name": "N", "kind": "exec", "title": "N", "x": x, "y": 0, "w": 100, "h": 50}], "wires": []}
    record = {
        "asset": "/Game/Anims/ABP_Unarmed.ABP_Unarmed",
        "graph": "Transition",
        "cell": cell,
        "before": state,
        "after": state,
        "result": {"status": "Formatted", "safety_rejected": False, "diagnostics": [], "message": ""},
        "second_pass": {"moved": 0, "knots": 0},
    }
    if graph_path is not None:
        record["graph_path"] = graph_path
    return record


def _write_run(directory, records):
    directory.mkdir()
    for name, record in records.items():
        (directory / name).write_text(json.dumps(record), encoding="utf-8")
    (directory / "manifest.json").write_text(json.dumps({"graphs": sorted(records)}), encoding="utf-8")
    return directory


def test_given_suffixes_in_another_order_then_runs_join_on_graph_path():
    a = {"ABP_Unarmed__Transition.json": _record(FIRST), "ABP_Unarmed__Transition__2.json": _record(SECOND)}
    b = {"ABP_Unarmed__Transition.json": _record(SECOND), "ABP_Unarmed__Transition__2.json": _record(FIRST)}
    pairs, joined_by = scorecard.join_runs(a, b)
    assert joined_by == "graph_path"
    assert pairs == [
        ("ABP_Unarmed__Transition.json", "ABP_Unarmed__Transition__2.json"),
        ("ABP_Unarmed__Transition__2.json", "ABP_Unarmed__Transition.json"),
    ]


def test_given_same_named_assets_in_different_folders_then_they_do_not_join():
    a = {"BPC_CameraZoom__EventGraph.json": _record("/Game/Blueprints/CommandChair/BPC_CameraZoom.BPC_CameraZoom:EventGraph")}
    b = {"BPC_CameraZoom__EventGraph.json": _record("/Game/Features/Keeper/Zoom/BPC_CameraZoom.BPC_CameraZoom:EventGraph")}
    assert scorecard.join_runs(a, b) == ([], "graph_path")


def test_given_a_run_without_graph_path_then_runs_join_on_file_name():
    a = {"G.json": _record(FIRST), "H.json": _record(SECOND)}
    b = {"G.json": _record(), "K.json": _record()}
    assert scorecard.join_runs(a, b) == ([("G.json", "G.json")], "file name")


def test_given_one_graph_recorded_twice_then_the_first_file_name_joins(capsys):
    a = {"G.json": _record(FIRST), "G__2.json": _record(FIRST)}
    b = {"X.json": _record(FIRST)}
    assert scorecard.join_runs(a, b) == ([("G.json", "X.json")], "graph_path")
    assert "G__2.json" in capsys.readouterr().err


def test_compare_matches_graphs_by_graph_path_not_file_name(tmp_path, capsys):
    run_a = _write_run(
        tmp_path / "a",
        {"ABP_Unarmed__Transition.json": _record(FIRST, 0), "ABP_Unarmed__Transition__2.json": _record(SECOND, 500)},
    )
    run_b = _write_run(
        tmp_path / "b",
        {"ABP_Unarmed__Transition.json": _record(SECOND, 500), "ABP_Unarmed__Transition__2.json": _record(FIRST, 0)},
    )
    assert scorecard.command_compare(types.SimpleNamespace(run_a=run_a, run_b=run_b, md=None)) == 0
    text = capsys.readouterr().out
    assert "2 graphs." in text
    assert "Joined by graph_path; 0 graph(s) of A and 0 of B unmatched." in text
    assert "## Graphs whose layout differs (0)" in text


def test_compare_lists_both_file_names_when_they_differ(tmp_path, capsys):
    run_a = _write_run(tmp_path / "a", {"G.json": _record(FIRST, 0)})
    run_b = _write_run(tmp_path / "b", {"G__2.json": _record(FIRST, 300)})
    scorecard.command_compare(types.SimpleNamespace(run_a=run_a, run_b=run_b, md=None))
    assert "- `G.json` (B: `G__2.json`) Formatted -> Formatted" in capsys.readouterr().out


def test_render_other_uses_the_graph_with_the_same_graph_path(tmp_path, monkeypatch):
    run_a = _write_run(tmp_path / "a", {"G.json": _record(FIRST, 0)})
    run_b = _write_run(tmp_path / "b", {"G.json": _record(SECOND, 500), "G__2.json": _record(FIRST, 300)})
    drawn = _fake_render(monkeypatch)
    args = types.SimpleNamespace(run=run_a, graph="G.json", other=run_b, left=None, right=None, out=tmp_path / "x.png")
    assert scorecard.command_render(args) == 0
    assert drawn["right"][0]["nodes"][0]["x"] == 300


def _fake_render(monkeypatch):
    drawn = {}

    def render_comparison(left, right, out, cell=128.0):
        drawn.update(left=left, right=right)
        return out

    monkeypatch.setitem(sys.modules, "scorecard_render", types.SimpleNamespace(render_comparison=render_comparison))
    return drawn


def test_render_other_titles_and_scales_each_panel_from_its_own_record(tmp_path, monkeypatch):
    run_a = _write_run(tmp_path / "a", {"G.json": _record(FIRST, 0, cell=128)})
    run_b = _write_run(tmp_path / "b", {"G.json": _record(SECOND, 500), "G__2.json": _record(FIRST, 300, cell=256)})
    drawn = _fake_render(monkeypatch)
    args = types.SimpleNamespace(run=run_a, graph="G.json", other=run_b, left=None, right=None, out=tmp_path / "x.png")
    scorecard.command_render(args)
    assert drawn["left"][1:] == ("a after: G.json", 128.0)
    assert drawn["right"][1:] == ("b after: G__2.json", 256.0)
