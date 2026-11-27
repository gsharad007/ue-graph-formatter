import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import scorecard_metrics as m  # noqa: E402


def node(ident, x, y, w=160, h=80, kind="exec", entry=None):
    return {"id": ident, "name": ident, "title": ident, "x": x, "y": y, "w": w, "h": h, "kind": kind, "entry": entry}


def wire(source, target, points, exec_=True, primary=False, knots=0):
    return {
        "from": source,
        "to": target,
        "exec": exec_,
        "primary": primary,
        "points": [list(p) for p in points],
        "knots": knots,
    }


def state(nodes, wires):
    return {"nodes": nodes, "wires": wires}


class TestOverlapsAndWiresThroughNodes:
    def test_given_two_overlapping_nodes_then_one_overlap_pair(self):
        s = state([node("A", 0, 0), node("B", 100, 40), node("C", 400, 0)], [])
        assert m.measure(s)["overlaps"] == 1

    def test_given_touching_nodes_then_no_overlap(self):
        s = state([node("A", 0, 0), node("B", 160, 0)], [])
        assert m.measure(s)["overlaps"] == 0

    def test_given_a_wire_through_a_third_node_then_one_hit_and_endpoints_are_exempt(self):
        nodes = [node("A", 0, 0), node("Mid", 300, 0), node("B", 600, 0)]
        s = state(nodes, [wire("A", "B", [(160, 40), (600, 40)])])
        assert m.measure(s)["wire_through_node"] == 1

    def test_given_a_wire_above_the_node_then_no_hit(self):
        nodes = [node("A", 0, 0), node("Mid", 300, 200), node("B", 600, 0)]
        s = state(nodes, [wire("A", "B", [(160, 40), (600, 40)])])
        assert m.measure(s)["wire_through_node"] == 0


class TestCrossings:
    def test_given_an_x_of_one_exec_and_one_data_wire_then_one_exec_data_crossing(self):
        wires = [
            wire("A", "B", [(0, 0), (100, 100)], exec_=True),
            wire("C", "D", [(0, 100), (100, 0)], exec_=False),
        ]
        r = m.measure(state([], wires))
        assert (r["crossings_exec_exec"], r["crossings_exec_data"], r["crossings_data_data"]) == (0, 1, 0)

    def test_given_wires_sharing_a_source_pin_then_no_crossing(self):
        wires = [
            wire("A", "B", [(0, 0), (100, 0)], exec_=False),
            wire("A", "C", [(0, 0), (100, 100)], exec_=False),
        ]
        assert m.measure(state([], wires))["crossings_data_data"] == 0

    def test_given_perpendicular_crossing_then_angle_is_ninety(self):
        wires = [
            wire("A", "B", [(0, 50), (100, 50)], exec_=False),
            wire("C", "D", [(50, 0), (50, 100)], exec_=False),
        ]
        assert m.measure(state([], wires))["crossing_angle_mean_deg"] == pytest.approx(90.0)


class TestFlow:
    def test_given_a_backward_data_wire_then_count_and_distance(self):
        wires = [wire("A", "B", [(500, 0), (200, 0)], exec_=False), wire("C", "D", [(0, 0), (300, 0)], exec_=False)]
        r = m.measure(state([], wires))
        assert r["backward_data"] == 1
        assert r["backward_data_distance"] == pytest.approx(300.0)
        assert r["forward_wire_ratio"] == pytest.approx(0.5)

    def test_given_primary_exec_wires_then_straight_ratio_counts_level_ones(self):
        wires = [
            wire("A", "B", [(0, 40), (300, 40)], primary=True),
            wire("B", "C", [(500, 40), (800, 140)], primary=True),
        ]
        assert m.measure(state([], wires))["primary_exec_straight_ratio"] == pytest.approx(0.5)


class TestLengthAndCompactness:
    def test_given_one_wire_then_length_is_polyline_length(self):
        r = m.measure(state([], [wire("A", "B", [(0, 0), (300, 0), (300, 400)], exec_=False, knots=1)]))
        assert r["wire_length_total"] == pytest.approx(700.0)
        assert r["knots_total"] == 1

    def test_given_two_nodes_then_bounding_area_and_density(self):
        r = m.measure(state([node("A", 0, 0, 100, 100), node("B", 300, 100, 100, 100)], []))
        assert r["bbox_area"] == pytest.approx(400 * 200)
        assert r["ink_density"] == pytest.approx(20000 / 80000)

    def test_given_nodes_on_and_off_the_major_grid_then_fraction(self):
        r = m.measure(state([node("A", 128, 256), node("B", 130, 0)], []), cell=128)
        assert r["on_major_grid_ratio"] == pytest.approx(0.5)

    def test_given_nodes_side_by_side_closer_than_a_cell_then_one_tight_gap(self):
        r = m.measure(state([node("A", 0, 0), node("B", 200, 0), node("C", 600, 0)], []), cell=128)
        assert r["tight_gaps"] == 1


class TestSubsections:
    def test_given_two_roots_then_first_root_offset_and_left_edge(self):
        nodes = [
            node("Begin", 384, 0, kind="entry", entry="Event:ReceiveBeginPlay"),
            node("Tick", 0, 600, kind="entry", entry="Event:ReceiveTick"),
        ]
        r = m.measure(state(nodes, []))
        assert r["first_root_x_offset"] == pytest.approx(384.0)
        assert r["roots_left_aligned_ratio"] == pytest.approx(0.5)


class TestStability:
    def test_given_a_moved_node_then_displacement_and_moved_ratio(self):
        before = state([node("A", 0, 0), node("B", 400, 0)], [])
        after = state([node("A", 0, 0), node("B", 400, 300)], [])
        r = m.compare_states(before, after)
        assert r["moved_ratio"] == pytest.approx(0.5)
        assert r["displacement_mean"] == pytest.approx(150.0)

    def test_given_swapped_columns_then_order_preservation_drops(self):
        before = state([node("A", 0, 0), node("B", 400, 0)], [])
        after = state([node("A", 400, 0), node("B", 0, 0)], [])
        assert m.compare_states(before, after)["orthogonal_order_preserved"] == pytest.approx(0.0)


class TestComparison:
    def test_lower_is_better_metrics_report_improvement_direction(self):
        a = {"overlaps": 2, "primary_exec_straight_ratio": 0.5}
        b = {"overlaps": 0, "primary_exec_straight_ratio": 0.75}
        verdict = m.compare_metrics(a, b)
        assert verdict["overlaps"] == "better"
        assert verdict["primary_exec_straight_ratio"] == "better"

    def test_equal_metrics_are_unchanged(self):
        assert m.compare_metrics({"overlaps": 1}, {"overlaps": 1})["overlaps"] == "same"

    def test_given_a_larger_layout_then_area_is_informational_not_worse(self):
        verdict = m.compare_metrics({"bbox_area": 100.0, "area_per_node": 10.0}, {"bbox_area": 900.0, "area_per_node": 90.0})
        assert "bbox_area" not in verdict
        assert "area_per_node" not in verdict


def terms(**values):
    base = {
        "crossings_exec_exec": 0,
        "crossings_exec_data": 3,
        "crossings_data_data": 2,
        "overlaps": 0,
        "wire_through_node": 0,
        "backward_exec": 0,
        "primary_exec_bent": 0,
        "tight_gaps": 0,
        "backward_data": 2,
        "backward_data_distance": 6 * 128.0,
    }
    base.update(values)
    return base


class TestReadabilityPenalty:
    """Mirrors Private/Tests/K2ReadabilityScore.Spec.cpp so both sides agree on the same cases."""

    def test_given_one_crossing_more_then_penalty_is_higher(self):
        assert m.readability_penalty(terms(crossings_exec_data=4)) > m.readability_penalty(terms())

    def test_given_one_added_crossing_that_removes_a_backward_data_wire_then_accepted(self):
        after = terms(crossings_exec_data=4, backward_data=1, backward_data_distance=3 * 128.0)
        assert m.crossing_tradeoff(terms(), after)["accepted"]

    def test_given_a_crossing_that_buys_nothing_then_rejected(self):
        assert not m.crossing_tradeoff(terms(), terms(crossings_exec_data=4))["accepted"]

    def test_given_many_crossings_for_one_fix_then_rejected(self):
        after = terms(crossings_exec_data=9, backward_data=1, backward_data_distance=3 * 128.0)
        assert not m.crossing_tradeoff(terms(), after)["accepted"]

    def test_given_more_added_crossings_then_cost_grows_faster_than_linear(self):
        one = m.crossing_tradeoff(terms(), terms(crossings_exec_data=4))["crossing_cost"]
        six = m.crossing_tradeoff(terms(), terms(crossings_exec_data=9))["crossing_cost"]
        assert six > 6 * one

    def test_given_a_crossing_that_clears_a_wire_under_a_node_then_accepted(self):
        after = terms(crossings_exec_exec=1, wire_through_node=0)
        assert m.crossing_tradeoff(terms(wire_through_node=1), after)["accepted"]

    def test_given_a_wider_layout_then_penalty_ignores_area(self):
        assert m.readability_penalty(terms(bbox_area=1e9)) == m.readability_penalty(terms())

    def test_given_measured_state_then_penalties_are_reported(self):
        wires = [
            wire("A", "B", [(0, 0), (100, 100)], exec_=True),
            wire("C", "D", [(0, 100), (100, 0)], exec_=False),
            wire("E", "F", [(0, 300), (100, 400)], primary=True),
        ]
        r = m.measure(state([], wires))
        assert r["primary_exec_bent"] == 1
        assert r["crossing_penalty"] == pytest.approx(0.5)
        assert r["readability_penalty"] == pytest.approx(0.5 + 2.0)
