import json
import os
import pathlib
import subprocess
import sys
import time
import types

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import run_scorecard  # noqa: E402

PREFIX = "[2026.12.07-18.42.08:482][ 30]LogGraphFormatter: "
SUMMARY = PREFIX + "Display: Scorecard: wrote 1 graph(s) from 1 asset(s) to S:/out"
CLEAN = {"graphs": ["A__G.json"], "write_failed": 0, "write_failed_files": []}


def _fake_editor(monkeypatch, log_lines=(SUMMARY,), manifest=CLEAN, files=("A__G.json",), timeout=False, returncode=0):
    calls = []

    def run(argv, **kwargs):
        calls.append(argv)
        if timeout:
            raise subprocess.TimeoutExpired(argv, kwargs.get("timeout"))
        log = pathlib.Path(next(a for a in argv if a.startswith("-AbsLog=")).split("=", 1)[1])
        log.write_text("\n".join(log_lines) + "\n", encoding="utf-8")
        for name in files:
            (log.parent / name).write_text("{}", encoding="utf-8")
        if manifest is not None:
            (log.parent / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        return subprocess.CompletedProcess(argv, returncode)

    fake = types.SimpleNamespace(run=run, TimeoutExpired=subprocess.TimeoutExpired, DEVNULL=subprocess.DEVNULL)
    monkeypatch.setattr(run_scorecard, "subprocess", fake)
    return calls


def _main(tmp_path):
    return run_scorecard.main(["--out", str(tmp_path / "run"), "--assets", "/Game/A.A"])


def test_given_a_clean_run_then_exit_zero(tmp_path, monkeypatch):
    calls = _fake_editor(monkeypatch)
    assert _main(tmp_path) == 0
    assert len(calls) == 1 and "GraphFormatter.Scorecard" in calls[0][2]


def test_given_a_manifest_from_a_build_without_write_counts_then_exit_zero(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, manifest={"graphs": ["A__G.json"]})
    assert _main(tmp_path) == 0


def test_given_a_progress_line_for_an_asset_named_error_then_exit_zero(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, log_lines=(PREFIX + "Display: Scorecard: 1/1 /Game/UI/WBP_ErrorPopup.WBP_ErrorPopup", SUMMARY))
    assert _main(tmp_path) == 0


def test_given_the_manifest_counts_a_failed_write_then_exit_one(tmp_path, monkeypatch, capsys):
    manifest = {"graphs": ["A__G.json"], "write_failed": 1, "write_failed_files": ["A__G__2.json"]}
    _fake_editor(monkeypatch, manifest=manifest)
    assert _main(tmp_path) == 1
    assert "A__G__2.json" in capsys.readouterr().err


def test_given_a_write_error_in_the_log_then_exit_one(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, log_lines=(PREFIX + "Error: Scorecard: could not write S:/out/A__G.json", SUMMARY))
    assert _main(tmp_path) == 1


def test_given_the_manifest_could_not_be_written_then_exit_one(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, log_lines=(PREFIX + "Error: Scorecard: could not write the manifest to S:/out", SUMMARY), manifest=None)
    assert _main(tmp_path) == 1


def test_given_only_a_manifest_from_an_earlier_run_then_exit_one(tmp_path, monkeypatch):
    out = tmp_path / "run"
    out.mkdir()
    (out / "A__G.json").write_text("{}", encoding="utf-8")
    stale = out / "manifest.json"
    stale.write_text(json.dumps(CLEAN), encoding="utf-8")
    old = time.time() - 3600
    os.utime(stale, (old, old))
    _fake_editor(monkeypatch, manifest=None, files=())
    assert _main(tmp_path) == 1


def test_given_a_listed_graph_file_is_missing_then_exit_one(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, files=())
    assert _main(tmp_path) == 1


def test_given_no_summary_line_then_exit_one(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, log_lines=(PREFIX + "Display: Scorecard: 1/1 /Game/A.A",))
    assert _main(tmp_path) == 1


def test_given_a_timeout_then_exit_two(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, timeout=True)
    assert _main(tmp_path) == 2


def test_given_a_nonzero_editor_exit_with_valid_artifacts_then_exit_one(tmp_path, monkeypatch, capsys):
    _fake_editor(monkeypatch, returncode=3)
    assert _main(tmp_path) == 1
    assert "exited with code 3" in capsys.readouterr().err


def test_given_an_empty_manifest_and_a_positive_logged_count_then_exit_one(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, manifest={})
    assert _main(tmp_path) == 1


def test_given_a_manifest_listing_fewer_graphs_than_the_log_then_exit_one(tmp_path, monkeypatch, capsys):
    _fake_editor(monkeypatch, manifest={"graphs": [], "write_failed": 0, "write_failed_files": []}, files=())
    assert _main(tmp_path) == 1
    assert "log reports 1 graph(s) but the manifest lists 0" in capsys.readouterr().err


def test_given_a_manifest_that_is_not_an_object_then_exit_one(tmp_path, monkeypatch):
    _fake_editor(monkeypatch, manifest=["A__G.json"])
    assert _main(tmp_path) == 1


def test_given_a_genuinely_empty_run_then_exit_zero_and_it_is_labelled_empty(tmp_path, monkeypatch, capsys):
    empty = PREFIX + "Display: Scorecard: wrote 0 graph(s) from 0 asset(s) to S:/out"
    _fake_editor(monkeypatch, log_lines=(empty,), manifest={"graphs": [], "write_failed": 0}, files=())
    assert _main(tmp_path) == 0
    assert "EMPTY" in capsys.readouterr().out


def test_given_a_manifest_written_just_before_the_run_and_not_rewritten_then_exit_one(tmp_path, monkeypatch):
    out = tmp_path / "run"
    out.mkdir()
    (out / "A__G.json").write_text("{}", encoding="utf-8")
    (out / "manifest.json").write_text(json.dumps(CLEAN), encoding="utf-8")
    _fake_editor(monkeypatch, manifest=None, files=())
    assert _main(tmp_path) == 1
