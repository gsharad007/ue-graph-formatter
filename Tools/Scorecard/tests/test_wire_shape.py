import copy
import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import scorecard_metrics as m  # noqa: E402


def node(ident, x, y, w=160, h=80):
    return {"id": ident, "name": ident, "title": ident, "x": x, "y": y, "w": w, "h": h, "kind": "exec"}


def wire(source, target, logical, points, exec_=True, knots=0):
    return {
        "from": source,
        "to": target,
        "exec": exec_,
        "primary": False,
        "knots": knots,
        "logical": [list(p) for p in logical],
        "points": [list(p) for p in points],
    }


def both(state, key):
    return tuple(m.measure(state, wire_shape=shape)[key] for shape in ("straight", "spline"))


class TestWireShape:
    def test_default_shape_is_straight(self):
        assert m.WIRE_SHAPE == "straight"

    def test_given_a_spline_clipping_a_node_corner_whose_straight_path_misses_it_then_not_through_node(self):
        clipping = wire("A", "B", [(0, 90), (400, 90)], [(0, 90), (110, 110), (400, 90)])
        state = {"nodes": [node("N", 100, 100)], "wires": [clipping]}
        assert both(state, "wire_through_node") == (0, 1)

    def test_given_a_reroute_that_takes_the_straight_path_through_a_node_then_through_node(self):
        knotted = wire("A", "B", [(0, 0), (200, 300), (400, 0)], [(0, 0), (400, 0)], knots=1)
        state = {"nodes": [node("N", 150, 250)], "wires": [knotted]}
        assert both(state, "wire_through_node") == (1, 0)

    def test_given_two_straight_paths_crossing_once_while_their_splines_do_not_then_one_crossing(self):
        first = wire("A", "B", [(0, 0), (200, 100)], [(0, 0), (-50, 150), (200, 100)], exec_=False)
        second = wire("C", "D", [(0, 100), (200, 0)], [(0, 100), (200, 0)], exec_=False)
        state = {"nodes": [], "wires": [first, second]}
        assert both(state, "crossings_total") == (1, 0)
        assert m.measure(state)["crossing_angle_mean_deg"] == pytest.approx(53.13, abs=0.01)

    def test_given_a_straight_path_then_length_is_measured_on_it(self):
        state = {"nodes": [], "wires": [wire("A", "B", [(0, 0), (300, 400)], [(0, 0), (0, 400), (300, 400)])]}
        assert both(state, "wire_length_total") == (pytest.approx(500.0), pytest.approx(700.0))

    def test_given_a_dump_without_logical_then_straight_mode_uses_points(self):
        legacy = wire("A", "B", [], [(0, 90), (110, 110), (400, 90)])
        del legacy["logical"]
        state = {"nodes": [node("N", 100, 100)], "wires": [legacy]}
        assert both(state, "wire_through_node") == (1, 1)

    def test_measuring_leaves_the_drawn_points_untouched(self):
        state = {"nodes": [], "wires": [wire("A", "B", [(0, 0), (200, 0)], [(0, 0), (100, 30), (200, 0)])]}
        before = copy.deepcopy(state)
        m.measure(state)
        assert state == before

    def test_given_an_unknown_shape_then_error(self):
        with pytest.raises(ValueError):
            m.measure({"nodes": [], "wires": []}, wire_shape="curvy")
