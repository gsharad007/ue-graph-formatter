import pathlib
import sys

import pytest
from PIL import Image, ImageDraw

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import scorecard_render as render  # noqa: E402

TITLE = "ABCDEFGHIJ"


def ten_per_character(text: str) -> float:
    return 10.0 * len(text)


class TestFitLabel:
    def test_given_a_title_that_fits_then_it_is_unchanged(self):
        assert render.fit_label(TITLE, 100, ten_per_character) == TITLE

    def test_given_a_title_too_wide_then_the_longest_original_prefix_with_an_ellipsis(self):
        assert render.fit_label(TITLE, 75, ten_per_character) == "ABCD..."

    def test_given_a_box_too_small_for_the_ellipsis_then_no_text(self):
        assert render.fit_label(TITLE, 25, ten_per_character) == ""

    def test_given_an_empty_title_then_no_text(self):
        assert render.fit_label("", 100, ten_per_character) == ""

    def test_given_narrower_boxes_then_the_label_only_shrinks_and_always_fits(self):
        labels = [render.fit_label(TITLE, width, ten_per_character) for width in range(120, -1, -5)]
        assert all(ten_per_character(label) <= width for label, width in zip(labels, range(120, -1, -5)))
        assert all(len(a) >= len(b) for a, b in zip(labels, labels[1:]))
        assert all(label == TITLE or TITLE.startswith(label.removesuffix("...")) for label in labels)


def test_given_a_long_title_in_a_narrow_node_then_rendering_ends_with_a_shortened_label(monkeypatch):
    measured = {"calls": 0}
    drawn = []
    original_length, original_text = ImageDraw.ImageDraw.textlength, ImageDraw.ImageDraw.text

    def counting_length(self, text, *args, **kwargs):
        measured["calls"] += 1
        if measured["calls"] > 500:
            raise RuntimeError("the label loop does not end")
        return original_length(self, text, *args, **kwargs)

    def recording_text(self, xy, text, *args, **kwargs):
        drawn.append(text)
        return original_text(self, xy, text, *args, **kwargs)

    monkeypatch.setattr(ImageDraw.ImageDraw, "textlength", counting_length)
    monkeypatch.setattr(ImageDraw.ImageDraw, "text", recording_text)
    title = "K2Node_CallFunction_" + "VeryLongFunctionName" * 3
    node = {"id": "N", "name": "N", "title": title, "kind": "exec", "x": 0, "y": 0, "w": 60, "h": 80}
    render.render_panel({"nodes": [node], "wires": []}, "panel", "", (0, 0, 200, 200), 1.0)
    labels = [text for text in drawn if text.endswith("...")]
    assert len(labels) == 1 and title.startswith(labels[0].removesuffix("..."))


def test_each_panel_is_drawn_with_its_own_cell(monkeypatch, tmp_path):
    cells = []

    def panel(state, title, subtitle, bounds, scale, cell=128.0):
        cells.append((title, cell))
        return Image.new("RGB", (10, 10))

    monkeypatch.setattr(render, "render_panel", panel)
    monkeypatch.setattr(render, "summary_line", lambda state, cell: "")
    state = {"nodes": [], "wires": []}
    render.render_comparison((state, "A", 128.0), (state, "B", 64.0), tmp_path / "x.png")
    render.render_comparison((state, "C"), (state, "D"), tmp_path / "y.png", cell=32.0)
    assert cells == [("A", 128.0), ("B", 64.0), ("C", 32.0), ("D", 32.0)]


@pytest.mark.parametrize("side", [({"nodes": [], "wires": []}, "A", 64.0), ({"nodes": [], "wires": []}, "A")])
def test_a_panel_keeps_its_state_and_title(side):
    panel = render.as_panel(side, 32.0)
    assert (panel.state, panel.title, panel.cell) == (side[0], "A", side[2] if len(side) == 3 else 32.0)
