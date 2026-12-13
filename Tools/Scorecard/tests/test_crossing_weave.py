import pathlib
import sys

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import scorecard_metrics as m  # noqa: E402


def wire(source, target, points, exec_=False):
    path = [list(p) for p in points]
    return {"from": source, "to": target, "exec": exec_, "primary": False, "points": path, "logical": path}


@pytest.fixture(params=m.WIRE_SHAPES)
def shape(request):
    return request.param


def crossings(shape, *wires):
    r = m.measure({"nodes": [], "wires": list(wires)}, wire_shape=shape)
    return r["crossings_total"], r["crossings_raw_total"], r["crossings_weave"]


STRAIGHT = wire("A", "B", [(0, 0), (400, 0)])
WEAVE_TWICE = wire("C", "D", [(0, 10), (100, -10), (200, 10), (400, 10)])
WEAVE_THRICE = wire("C", "D", [(0, 10), (100, -10), (200, 10), (300, -10), (400, -10)])
U_SHAPE = wire("C", "D", [(100, -50), (100, 300), (300, 300), (300, -50)])


class TestWeaveRule:
    def test_given_two_straight_wires_crossing_once_then_one_crossing(self, shape):
        assert crossings(shape, wire("A", "B", [(0, 0), (100, 100)]), wire("C", "D", [(0, 100), (100, 0)])) == (1, 1, 0)

    @pytest.mark.parametrize("order", [(STRAIGHT, WEAVE_TWICE), (WEAVE_TWICE, STRAIGHT)])
    def test_given_near_parallel_wires_meeting_twice_within_the_weave_distance_then_no_crossing(self, shape, order):
        assert crossings(shape, *order) == (0, 2, 2)

    @pytest.mark.parametrize("order", [(STRAIGHT, WEAVE_THRICE), (WEAVE_THRICE, STRAIGHT)])
    def test_given_three_hits_within_the_weave_distance_then_one_crossing(self, shape, order):
        assert crossings(shape, *order) == (1, 3, 2)

    @pytest.mark.parametrize("order", [(STRAIGHT, U_SHAPE), (U_SHAPE, STRAIGHT)])
    def test_given_a_u_shaped_wire_crossing_a_straight_one_twice_far_apart_then_two_crossings(self, shape, order):
        assert crossings(shape, *order) == (2, 2, 0)

    def test_given_a_shared_terminal_then_only_the_proper_crossing_counts(self, shape):
        first = wire("A", "B", [(0, 0), (200, 0)])
        second = wire("C", "B", [(100, -50), (150, 50), (200, 0)])
        assert crossings(shape, first, second) == (1, 1, 0)

    @pytest.mark.parametrize("through_first_vertex", [True, False])
    def test_given_a_crossing_exactly_on_a_polyline_vertex_then_one_crossing(self, shape, through_first_vertex):
        bent = wire("A", "B", [(0, 0), (100, 0), (200, 0)])
        straight = wire("C", "D", [(100, -100), (100, 100)])
        pair = (bent, straight) if through_first_vertex else (straight, bent)
        assert crossings(shape, *pair)[0] == 1

    def test_given_a_weave_then_penalties_angles_and_clusters_ignore_it(self, shape):
        r = m.measure({"nodes": [], "wires": [STRAIGHT, WEAVE_TWICE]}, wire_shape=shape)
        assert (r["crossing_penalty"], r["readability_penalty"], r["crossing_clusters"]) == (0, 0, 0)
        assert r["crossing_angle_mean_deg"] is None

    def test_given_an_odd_group_then_its_last_hit_represents_it(self):
        first, second = STRAIGHT["points"], WEAVE_THRICE["points"]
        hits = []
        for b in range(1, len(second)):
            hit = m._segment_intersection(first[0], first[1], second[b - 1], second[b])
            if hit is not None:
                hits.append((1, m._hit_parameter(first[0], hit), hit))
        counted = m._counted_hits(list(reversed(hits)), first, second, m.WEAVE_DISTANCE)
        assert [h[0] for h in counted] == [pytest.approx((250.0, 0.0))]
