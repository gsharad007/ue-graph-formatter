import pathlib
import sys

import pytest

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


def _second_press(change=None, status="NoChanges"):
    import copy

    record = _graph_record()
    record["after"] = copy.deepcopy(record["after"])
    record["after"]["nodes"].append({"id": "Box", "name": "Box", "kind": "comment", "x": -64, "y": -64, "w": 600, "h": 300})
    record["second"] = copy.deepcopy(record["after"])
    if change:
        change(record["second"])
    record["second_pass"] = {"status": status, "moved": 0, "knots": 0}
    return record


def test_given_no_second_press_then_stability_is_not_evaluated():
    record = _graph_record()
    del record["second_pass"]
    assert scorecard.graph_metrics(record)["second_pass_changes"] is None
    assert scorecard.total([scorecard.graph_metrics(record)])["second_pass_not_evaluated"] == 1


def test_given_a_failed_second_press_then_stability_is_not_evaluated():
    assert scorecard.graph_metrics(_second_press(status="LayoutFailed"))["second_pass_changes"] is None


def test_given_an_unchanged_second_press_then_it_is_a_fixed_point():
    assert scorecard.graph_metrics(_second_press())["second_pass_changes"] == 0


def test_given_a_second_press_that_only_resizes_a_comment_then_it_counts():
    def widen(state):
        state["nodes"][-1]["w"] += 128

    assert scorecard.graph_metrics(_second_press(widen))["second_pass_changes"] == 1


def test_given_a_second_press_that_reroutes_a_wire_then_it_counts():
    def add_knot(state):
        state["nodes"].append({"id": "K", "name": "K", "kind": "knot", "x": 150, "y": 200, "w": 42, "h": 24})
        state["wires"][0]["knots"] = 1

    assert scorecard.graph_metrics(_second_press(add_knot))["second_pass_changes"] == 3


def _knot(identity, x, y):
    return {"id": identity, "name": identity, "kind": "knot", "generated": True, "x": x, "y": y, "w": 42, "h": 24}


def _routed_state(upper_route, lower_route, knot_ids=("K1", "K2")):
    nodes = [_node(n, "exec", x, y) for n, x, y in (("A", 0, 0), ("B", 600, 0), ("C", 0, 300), ("D", 600, 300))]
    nodes += [_knot(knot_ids[0], 279, 188), _knot(knot_ids[1], 279, 488)]

    def data(source, target, start, waypoint, end):
        return {
            "from": source, "from_pin": "Out", "to": target, "to_pin": "In", "exec": False, "knots": 1,
            "logical": [start, waypoint, end], "points": [start, waypoint, end],
        }

    wires = [data("A", "B", [100, 25], upper_route, [600, 25]), data("C", "D", [100, 325], lower_route, [600, 325])]
    return {"nodes": nodes, "wires": wires}


UPPER, LOWER = [300, 200], [300, 500]


def test_given_two_routes_swapped_by_a_second_press_then_both_wires_count():
    after = _routed_state(UPPER, LOWER)
    swapped = _routed_state(LOWER, UPPER)
    assert scorecard.metrics.second_pass_changes(after, swapped) == 4


def test_given_regenerated_knot_ids_on_unchanged_routes_then_it_is_a_fixed_point():
    after = _routed_state(UPPER, LOWER)
    regenerated = _routed_state(UPPER, LOWER, knot_ids=("K7", "K8"))
    assert scorecard.metrics.second_pass_changes(after, regenerated) == 0


def test_given_two_authored_knots_swapped_by_a_second_press_then_both_count():
    def authored(identity, x, y):
        return {"id": identity, "name": identity, "kind": "knot", "x": x, "y": y, "w": 42, "h": 24}

    def state(first, second):
        return {"nodes": [authored("K1", *first), authored("K2", *second)], "wires": []}

    after = state((100, 100), (400, 400))
    assert scorecard.metrics.second_pass_changes(after, state((400, 400), (100, 100))) == 2


def test_given_a_waypoint_within_one_unit_then_it_is_a_fixed_point():
    after = _routed_state(UPPER, LOWER)
    assert scorecard.metrics.second_pass_changes(after, _routed_state([300.5, 200], LOWER)) == 0


def test_given_a_route_through_more_waypoints_then_it_counts():
    after = _routed_state(UPPER, LOWER)
    second = _routed_state(UPPER, LOWER)
    second["nodes"].append(_knot("K3", 429, 188))
    second["wires"][0].update(knots=2, logical=[[100, 25], UPPER, [450, 200], [600, 25]])
    assert scorecard.metrics.second_pass_changes(after, second) == 3


@pytest.mark.parametrize("after, second", [(None, {"nodes": [], "wires": []}), ({"nodes": [], "wires": []}, None), ({}, {})])
def test_given_a_missing_state_then_stability_is_not_evaluated(after, second):
    assert scorecard.metrics.second_pass_changes(after, second) is None


def test_given_a_record_without_after_then_stability_is_not_evaluated():
    record = {"second_pass": {"status": "NoChanges"}, "second": _routed_state(UPPER, LOWER)}
    assert scorecard.second_pass_changes(record) is None


def test_given_a_missing_record_then_stability_is_not_evaluated():
    assert scorecard.second_pass_changes(None) is None


def test_given_no_graph_with_a_second_press_then_the_total_is_not_evaluated_not_zero():
    record = _graph_record()
    del record["second_pass"]
    assert scorecard.total([scorecard.graph_metrics(record)])["second_pass_changes"] is None


def test_given_a_missing_run_directory_then_loading_stops(tmp_path):
    with pytest.raises(SystemExit):
        scorecard.load_run(tmp_path / "missing")


def test_positions_are_keyed_by_object_name_not_guid():
    a = {"nodes": [{"id": "G1", "name": "K2Node_A", "kind": "exec", "x": 0, "y": 0}]}
    b = {"nodes": [{"id": "G2", "name": "K2Node_A", "kind": "exec", "x": 0, "y": 0}]}
    assert scorecard.positions(a) == scorecard.positions(b)
