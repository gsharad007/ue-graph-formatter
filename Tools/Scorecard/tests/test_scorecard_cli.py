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


def test_positions_are_keyed_by_object_name_not_guid():
    a = {"nodes": [{"id": "G1", "name": "K2Node_A", "kind": "exec", "x": 0, "y": 0}]}
    b = {"nodes": [{"id": "G2", "name": "K2Node_A", "kind": "exec", "x": 0, "y": 0}]}
    assert scorecard.positions(a) == scorecard.positions(b)
