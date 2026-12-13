import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import scorecard_metrics as m  # noqa: E402


def node(ident, x, y, w=160, h=80, kind="exec", entry=None):
    return {"id": ident, "name": ident, "title": ident, "x": x, "y": y, "w": w, "h": h, "kind": kind, "entry": entry}


def wire(source, target, points, exec_=True, primary=False, knots=0, input_=None):
    record = {
        "from": source,
        "to": target,
        "exec": exec_,
        "primary": primary,
        "points": [list(p) for p in points],
        "knots": knots,
    }
    if input_ is not None:
        record["input"] = input_
    return record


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

    def test_given_a_reroute_centred_inside_a_node_then_one_buried_knot(self):
        s = state([node("A", 0, 0), node("K", 60, 30, 42, 24, kind="knot"), node("K2", 150, 30, 42, 24, kind="knot")], [])
        r = m.measure(s)
        assert r["buried_knots"] == 1
        assert r["readability_penalty"] == pytest.approx(m.WEIGHTS["buried_knots"])

    def test_given_a_wire_above_the_node_then_no_hit(self):
        nodes = [node("A", 0, 0), node("Mid", 300, 200), node("B", 600, 0)]
        s = state(nodes, [wire("A", "B", [(160, 40), (600, 40)])])
        assert m.measure(s)["wire_through_node"] == 0


class TestInputWires:
    """Rule 6 stacks inputs below their consumer, so their wires run backward and over nodes by design."""

    def test_given_an_input_wire_through_a_node_then_no_hit(self):
        nodes = [node("P", 0, 0, kind="pure"), node("Mid", 300, 0), node("B", 600, 0)]
        s = state(nodes, [wire("P", "B", [(160, 40), (600, 40)], exec_=False, input_=True)])
        assert m.measure(s)["wire_through_node"] == 0

    def test_given_a_backward_input_wire_then_not_backward(self):
        s = state([], [wire("P", "B", [(500, 200), (200, 0)], exec_=False, input_=True)])
        r = m.measure(s)
        assert (r["backward_data"], r["backward_data_distance"]) == (0, 0.0)

    def test_given_an_old_dump_without_the_flag_then_a_pure_source_marks_an_input_wire(self):
        nodes = [node("P", 400, 200, kind="pure"), node("B", 0, 0)]
        s = state(nodes, [wire("P", "B", [(560, 240), (0, 40)], exec_=False)])
        assert m.measure(s)["backward_data"] == 0

    def test_given_two_stacked_inputs_a_microgrid_apart_then_no_tight_gap(self):
        nodes = [node("P0", 0, 0, 64, 48, kind="pure"), node("P1", 80, 0, 64, 48, kind="pure")]
        nodes[0]["stacked_input"] = nodes[1]["stacked_input"] = True
        assert m.measure(state(nodes, []), cell=128)["tight_gaps"] == 0

    def test_given_a_stacked_input_next_to_a_statement_then_tight_gap_still_counts(self):
        nodes = [node("P0", 0, 0, 64, 48, kind="pure"), node("S", 80, 0)]
        nodes[0]["stacked_input"] = True
        assert m.measure(state(nodes, []), cell=128)["tight_gaps"] == 1

    def test_given_an_impure_data_source_then_backward_still_counts(self):
        nodes = [node("I", 400, 0), node("B", 0, 0)]
        s = state(nodes, [wire("I", "B", [(560, 40), (0, 40)], exec_=False, input_=False)])
        assert m.measure(s)["backward_data"] == 1


def pinned(record, to_pin):
    record["to_pin"] = to_pin
    return record


class TestConventions:
    """Owner conventions: Target inputs above, other inputs below, reroutes straight and clear."""

    def test_given_a_self_input_below_its_reader_then_one_violation(self):
        nodes = [node("S", 0, 0), node("T", 0, 200, kind="pure")]
        s = state(nodes, [pinned(wire("T", "S", [(160, 240), (0, 30)], exec_=False, input_=True), "self")])
        assert m.measure(s)["self_input_not_above"] == 1

    def test_given_a_self_input_and_its_own_input_above_the_reader_then_no_violation(self):
        nodes = [node("S", 0, 300), node("T", 0, 100, kind="pure"), node("U", 0, 0, kind="pure")]
        wires = [
            pinned(wire("T", "S", [(160, 140), (0, 330)], exec_=False, input_=True), "self"),
            pinned(wire("U", "T", [(160, 40), (0, 130)], exec_=False, input_=True), "self"),
        ]
        r = m.measure(state(nodes, wires))
        assert (r["self_input_not_above"], r["self_upstream_not_above"]) == (0, 0)

    def test_given_the_self_providers_input_below_the_reader_then_one_upstream_violation(self):
        nodes = [node("S", 0, 0), node("T", 0, -200, kind="pure"), node("U", 0, 300, kind="pure")]
        wires = [
            pinned(wire("T", "S", [(160, -160), (0, 30)], exec_=False, input_=True), "self"),
            pinned(wire("U", "T", [(160, 340), (0, -170)], exec_=False, input_=True), "A"),
        ]
        assert m.measure(state(nodes, wires))["self_upstream_not_above"] == 1

    def test_given_a_lower_input_whose_target_input_continues_down_then_no_violation(self):
        nodes = [node("S", 0, 0), node("P", 0, 128, kind="pure"), node("T", 0, 256, kind="pure")]
        wires = [
            pinned(wire("P", "S", [(160, 152), (0, 60)], exec_=False, input_=True), "Value"),
            pinned(wire("T", "P", [(160, 280), (0, 152)], exec_=False, input_=True), "self"),
        ]
        r = m.conventions(state(nodes, wires))
        assert {k: r[k] for k in ("self_input_not_above", "input_not_below", "input_upstream_not_below")} == {
            "self_input_not_above": 0,
            "input_not_below": 0,
            "input_upstream_not_below": 0,
        }

    def test_given_a_lower_inputs_own_input_above_the_reader_then_one_upstream_violation(self):
        nodes = [node("S", 0, 200), node("P", 0, 328, kind="pure"), node("T", 0, 0, kind="pure")]
        wires = [
            pinned(wire("P", "S", [(160, 352), (0, 260)], exec_=False, input_=True), "Value"),
            pinned(wire("T", "P", [(160, 40), (0, 352)], exec_=False, input_=True), "self"),
        ]
        r = m.conventions(state(nodes, wires))
        assert (r["input_upstream_not_below"], r["self_input_not_above"]) == (1, 0)

    def test_given_an_ordinary_input_above_its_reader_then_one_violation(self):
        nodes = [node("S", 0, 200), node("P", 0, 0, kind="pure")]
        s = state(nodes, [pinned(wire("P", "S", [(160, 40), (0, 230)], exec_=False, input_=True), "Value")])
        r = m.measure(s)
        assert (r["input_not_below"], r["self_input_not_above"]) == (1, 0)

    def test_given_a_reroute_below_on_the_target_column_and_clear_then_no_violation(self):
        nodes = [
            node("A", 0, 0),
            node("Mid", 300, 0),
            node("B", 640, 0),
            node("K1", 139, 245, 42, 24, kind="knot"),
            node("K2", 619, 245, 42, 24, kind="knot"),
        ]
        wires = [
            wire("A", "K1", [(160, 40), (160, 256)], exec_=False),
            wire("K1", "K2", [(160, 256), (640, 256)], exec_=False),
            pinned(wire("K2", "B", [(640, 256), (640, 40)], exec_=False), "Value"),
        ]
        r = m.conventions(state(nodes, wires))
        assert r["reroute_routes"] == 1
        assert {k: r[k] for k in m.CONVENTION_KEYS if k.startswith("reroute")} == dict.fromkeys(
            [k for k in m.CONVENTION_KEYS if k.startswith("reroute")], 0
        )

    def test_given_a_diagonal_reroute_run_above_and_off_column_then_each_rule_reports(self):
        nodes = [
            node("A", 0, 300),
            node("Mid", 300, 100),
            node("B", 900, 300),
            node("K1", 200, 150, 42, 24, kind="knot"),
            node("K2", 500, 100, 42, 24, kind="knot"),
        ]
        wires = [
            wire("A", "K1", [(160, 340), (221, 162)], exec_=False),
            wire("K1", "K2", [(221, 162), (521, 112)], exec_=False),
            pinned(wire("K2", "B", [(521, 112), (900, 340)], exec_=False), "Value"),
        ]
        r = m.conventions(state(nodes, wires))
        assert r["reroute_not_straight"] == 1
        assert r["reroute_not_on_target_column"] == 1
        assert r["reroute_lane_wrong_side"] == 1
        assert r["reroute_lane_tight"] == 1

    def test_given_a_reroute_to_a_self_pin_above_then_the_side_is_right(self):
        nodes = [node("P", 0, -400, kind="pure"), node("S", 600, 0), node("K", 579, -268, 42, 24, kind="knot")]
        wires = [
            wire("P", "K", [(160, -360), (600, -256)], exec_=False, input_=True),
            pinned(wire("K", "S", [(600, -256), (600, 30)], exec_=False, input_=True), "self"),
        ]
        assert m.conventions(state(nodes, wires))["reroute_lane_wrong_side"] == 0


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

    def test_given_wires_from_one_pin_through_a_common_reroute_then_no_crossing(self):
        first = wire("A", "B", [(0, 0), (100, 50), (200, 0)], exec_=False)
        second = wire("A", "C", [(0, 0), (100, 50), (150, 100), (200, 0)], exec_=False)
        for record, logical in ((first, [(0, 0), (100, 50), (200, 0)]), (second, [(0, 0), (100, 50), (200, 0)])):
            record["from_pin"] = "Out"
            record["logical"] = [list(p) for p in logical]
        assert m.measure(state([], [first, second]))["crossings_data_data"] == 0

    def test_given_one_lone_crossing_then_no_tangle(self):
        wires = [
            wire("A", "B", [(0, 0), (100, 100)], exec_=False),
            wire("C", "D", [(0, 100), (100, 0)], exec_=False),
        ]
        r = m.measure(state([], wires))
        assert (r["crossings_total"], r["crossing_clusters"], r["crossing_tangle"]) == (1, 0, 0)

    def test_given_three_wires_crossing_in_one_place_then_tangle_counts_pairs(self):
        wires = [
            wire("A", "B", [(0, 40), (100, 60)], exec_=False),
            wire("C", "D", [(40, 0), (60, 100)], exec_=False),
            wire("E", "F", [(0, 0), (100, 100)], exec_=False),
        ]
        r = m.measure(state([], wires))
        assert (r["crossings_total"], r["crossing_clusters"], r["crossing_tangle"]) == (3, 1, 3)

    def test_given_wires_of_one_source_pin_crossing_then_counted_apart_and_no_tangle(self):
        wires = [
            wire("A", "B", [(0, 40), (100, 60)], exec_=False),
            wire("A", "C", [(40, 0), (60, 100)], exec_=False),
            wire("A", "D", [(0, 0), (100, 100)], exec_=False),
        ]
        for record in wires:
            record["from_pin"] = "Out"
        r = m.measure(state([], wires))
        assert (r["crossings_total"], r["crossings_same_source"], r["crossing_tangle"]) == (3, 3, 0)

    def test_given_the_same_crossings_spread_out_then_no_tangle(self):
        wires = [
            wire("A", "B", [(0, 0), (100, 100)], exec_=False),
            wire("C", "D", [(0, 100), (100, 0)], exec_=False),
            wire("E", "F", [(1000, 0), (1100, 100)], exec_=False),
            wire("G", "H", [(1000, 100), (1100, 0)], exec_=False),
        ]
        r = m.measure(state([], wires))
        assert (r["crossings_total"], r["crossing_clusters"], r["crossing_tangle"]) == (2, 0, 0)

    def test_given_perpendicular_crossing_then_angle_is_ninety(self):
        wires = [
            wire("A", "B", [(0, 50), (100, 50)], exec_=False),
            wire("C", "D", [(50, 0), (50, 100)], exec_=False),
        ]
        assert m.measure(state([], wires))["crossing_angle_mean_deg"] == pytest.approx(90.0)


EXEC_A = wire("A", "B", [(0, 0), (100, 100)])
CROSSING = [(0, 100), (100, 0)]
AWAY = [(500, 100), (600, 0)]


class TestCrossingPairs:
    """K2GraphFormatter.cpp EvaluateCrossingTradeoff charges each crossing pair the original did not have."""

    def test_given_two_crossing_wires_then_their_pair_is_recorded(self):
        r = m.measure(state([], [EXEC_A, wire("C", "D", CROSSING, exec_=False)]))
        assert r["crossing_pairs"] == {frozenset({("A", None, "B", None), ("C", None, "D", None)})}

    def test_given_a_weave_then_no_crossing_pair(self):
        straight = wire("A", "B", [(0, 0), (400, 0)], exec_=False)
        weave = wire("C", "D", [(0, 10), (100, -10), (200, 10), (400, 10)], exec_=False)
        assert m.measure(state([], [straight, weave]))["crossing_pairs"] == frozenset()

    def test_given_one_crossing_pair_replaced_by_another_at_equal_count_then_rejected(self):
        before = m.measure(state([], [EXEC_A, wire("C", "D", CROSSING, exec_=False), wire("E", "F", AWAY, exec_=False)]))
        after = m.measure(state([], [EXEC_A, wire("C", "D", AWAY, exec_=False), wire("E", "F", CROSSING, exec_=False)]))
        assert before["crossings_total"] == after["crossings_total"] == 1
        tradeoff = m.crossing_tradeoff(before, after)
        assert (tradeoff["added_crossings"], tradeoff["new_crossing_pairs"]) == (0, 1)
        assert tradeoff["applies"] and not tradeoff["accepted"]

    def test_given_the_same_crossing_pair_at_a_new_place_then_the_tradeoff_does_not_apply(self):
        before = m.measure(state([], [EXEC_A, wire("C", "D", CROSSING, exec_=False)]))
        moved = wire("C", "D", [(0, 80), (100, 20)], exec_=False)
        tradeoff = m.crossing_tradeoff(before, m.measure(state([], [EXEC_A, moved])))
        assert not tradeoff["applies"] and tradeoff["accepted"]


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

    def test_given_no_crossing_change_then_the_tradeoff_does_not_apply(self):
        tradeoff = m.crossing_tradeoff(terms(), terms(backward_data=3), new_pairs=0)
        assert not tradeoff["applies"] and tradeoff["accepted"]

    def test_given_one_added_crossing_that_removes_a_backward_data_wire_then_accepted(self):
        after = terms(crossings_exec_data=4, backward_data=1, backward_data_distance=3 * 128.0)
        tradeoff = m.crossing_tradeoff(terms(), after, new_pairs=1)
        assert tradeoff["applies"] and tradeoff["crossing_cost"] > 0.0 and tradeoff["accepted"]

    def test_given_a_crossing_that_buys_nothing_then_rejected(self):
        assert not m.crossing_tradeoff(terms(), terms(crossings_exec_data=4), new_pairs=1)["accepted"]

    def test_given_many_crossings_for_one_fix_then_rejected(self):
        after = terms(crossings_exec_data=9, backward_data=1, backward_data_distance=3 * 128.0)
        assert not m.crossing_tradeoff(terms(), after, new_pairs=6)["accepted"]

    def test_given_more_added_crossings_then_cost_grows_faster_than_linear(self):
        one = m.crossing_tradeoff(terms(), terms(crossings_exec_data=4), new_pairs=1)["crossing_cost"]
        six = m.crossing_tradeoff(terms(), terms(crossings_exec_data=9), new_pairs=6)["crossing_cost"]
        assert six > 6 * one

    def test_given_each_crossing_kind_then_exec_over_exec_costs_most_and_data_over_data_least(self):
        def cost(**added):
            return m.crossing_tradeoff(terms(), terms(**added), new_pairs=1)["crossing_cost"]

        assert cost(crossings_exec_exec=1) > cost(crossings_exec_data=4) > cost(crossings_data_data=3)

    def test_given_a_crossing_that_clears_a_wire_under_a_node_then_accepted(self):
        after = terms(crossings_exec_exec=1, wire_through_node=0)
        assert m.crossing_tradeoff(terms(wire_through_node=1), after, new_pairs=1)["accepted"]

    def test_given_a_crossing_swapped_for_another_at_equal_count_then_it_needs_a_real_gain(self):
        neutral = m.crossing_tradeoff(terms(), terms(), new_pairs=1)
        assert neutral["applies"] and not neutral["accepted"]
        gain = terms(backward_data=1, backward_data_distance=5 * 128.0)
        assert m.crossing_tradeoff(terms(), gain, new_pairs=1)["accepted"]

    def test_given_crossings_removed_then_the_change_is_a_net_gain(self):
        tradeoff = m.crossing_tradeoff(terms(), terms(crossings_exec_data=1), new_pairs=0)
        assert tradeoff["crossing_cost"] < 0.0 and tradeoff["accepted"]

    def test_given_no_pair_identities_then_the_tradeoff_refuses_to_guess(self):
        with pytest.raises(ValueError):
            m.crossing_tradeoff(terms(), terms())

    def test_given_a_zero_cell_then_distance_is_priced_per_unit_like_the_gate(self):
        after = terms(backward_data_distance=6 * 128.0 - 4.0)
        assert m.crossing_tradeoff(terms(), after, cell=0.0, new_pairs=0)["other_cost"] == pytest.approx(-1.0)

    def test_given_a_wider_layout_then_penalty_ignores_area(self):
        assert m.readability_penalty(terms(bbox_area=1e9)) == m.readability_penalty(terms())

    def test_given_a_long_wire_then_penalty_is_higher_by_its_weight(self):
        assert m.readability_penalty(terms(long_wires=1)) == pytest.approx(m.readability_penalty(terms()) + 1.0)

    def test_given_a_far_input_then_penalty_grows_with_its_excess_distance(self):
        far = m.readability_penalty(terms(input_wire_excess=8 * 128.0))
        assert far == pytest.approx(m.readability_penalty(terms()) + 8 * 0.25)

    def test_given_long_wires_and_far_inputs_then_the_crossing_tradeoff_ignores_them(self):
        after = terms(crossings_exec_data=4, long_wires=0, input_wire_excess=0.0)
        before = terms(long_wires=10, input_wire_excess=100 * 128.0)
        assert not m.crossing_tradeoff(before, after, new_pairs=1)["accepted"]

    def test_given_an_input_within_slack_then_it_costs_nothing(self):
        nodes = [node("I", 0, 200, kind="pure"), node("R", 0, 0)]
        near = wire("I", "R", [(160, 230), (0, 30)], exec_=False, input_=True)
        assert m.measure(state(nodes, [near]))["input_wire_excess"] == 0.0

    def test_given_an_input_far_below_its_reader_then_the_excess_is_measured(self):
        nodes = [node("I", 0, 5000, kind="pure"), node("R", 0, 0)]
        far = wire("I", "R", [(0, 5030), (0, 30)], exec_=False, input_=True)
        r = m.measure(state(nodes, [far]))
        assert r["input_wire_excess"] == pytest.approx(5000 - 4 * 128.0)
        assert r["long_wires"] == 1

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
