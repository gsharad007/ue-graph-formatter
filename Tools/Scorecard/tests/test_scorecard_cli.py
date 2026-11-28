import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import scorecard  # noqa: E402

# Must match the message ShiftSubsectionsForDataFlow writes in K2LayoutCore.cpp.
MESSAGE = (
    "Data-flow shift: subsection 1 (N:stable:K2Node_CustomEvent_0|N:AB) moved right 3072 so "
    "'N:stable:K2Node_CallFunction_6|N:CD' reads 'N:stable:K2Node_CallFunction_5|N:EF' from subsection 0 forward."
)


def record(diagnostics, status="Formatted", candidate=None):
    r = {"result": {"status": status, "diagnostics": diagnostics}, "after": {"nodes": [], "wires": []}}
    if candidate is not None:
        r["candidate"] = candidate
    return r


def test_given_a_core_shift_diagnostic_then_it_is_parsed():
    (shift,) = scorecard.shifts(record([MESSAGE]))
    assert shift == {
        "subsection": 1,
        "root": "N:stable:K2Node_CustomEvent_0|N:AB",
        "by": 3072,
        "reader": "N:stable:K2Node_CallFunction_6|N:CD",
        "source": "N:stable:K2Node_CallFunction_5|N:EF",
        "from": 0,
    }


def test_given_a_dumped_candidate_then_it_is_the_proposed_layout():
    candidate = {"nodes": [], "wires": []}
    state, source = scorecard.primary_state(record([], candidate=candidate))
    assert state is candidate and source.startswith("candidate")


def test_given_an_accepted_full_layout_then_after_is_the_proposed_layout():
    r = record([])
    assert scorecard.primary_state(r)[0] is r["after"]


def test_given_a_fallback_without_candidate_then_no_proposed_layout():
    assert scorecard.primary_state(record(["Primary layout was unsafe because x; retained 1"]))[0] is None


def _node(identity, kind, x, y):
    return {"id": identity, "name": identity, "kind": kind, "title": identity, "x": x, "y": y, "w": 100, "h": 50}


def _graph_record():
    nodes = [_node("Reader", "exec", 0, 0), _node("Input", "pure", 0, 128), _node("Next", "exec", 300, 0)]
    wires = [
        {"from": "Input", "to": "Reader", "exec": False, "input": True, "points": [[100, 150], [0, 25]]},
        {"from": "Reader", "to": "Next", "exec": True, "primary": True, "points": [[100, 25], [300, 25]]},
    ]
    state = {"nodes": nodes, "wires": wires}
    return {
        "asset": "/Game/T.T",
        "cell": 128,
        "before": state,
        "after": state,
        "result": {"status": "Formatted", "safety_rejected": False, "diagnostics": [], "message": ""},
        "second_pass": {"moved": 0, "knots": 0},
    }


def test_given_a_backward_input_wire_then_the_render_does_not_flag_it():
    import scorecard_render

    flags = scorecard_render._wire_flags(_graph_record()["after"])
    assert flags == {0: "input"}


def test_render_all_writes_one_image_per_graph_and_an_index(tmp_path):
    import json
    import types

    (tmp_path / "G.json").write_text(json.dumps(_graph_record()), encoding="utf-8")
    (tmp_path / "manifest.json").write_text(json.dumps({"graphs": ["G.json"]}), encoding="utf-8")
    out = tmp_path / "renders"
    assert scorecard.command_render_all(types.SimpleNamespace(run=tmp_path, out=out, jobs=1)) == 0
    assert (out / "G.png").exists()
    assert "G.png" in (out / "index.html").read_text(encoding="utf-8")
    assert (out / "index.csv").read_text(encoding="utf-8").count("\n") == 2


def test_positions_are_keyed_by_object_name_not_guid():
    a = {"nodes": [{"id": "G1", "name": "K2Node_A", "kind": "exec", "x": 0, "y": 0}]}
    b = {"nodes": [{"id": "G2", "name": "K2Node_A", "kind": "exec", "x": 0, "y": 0}]}
    assert scorecard.positions(a) == scorecard.positions(b)
