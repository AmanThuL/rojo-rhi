"""Unit tests for the paired measurement driver and statistics in Measure/IndexedDraw/run.py."""

from __future__ import annotations

import contextlib
import hashlib
import importlib.util
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import ModuleType
from unittest import mock


def _load_run_module() -> ModuleType:
    module_path = Path(__file__).resolve().with_name("run.py")
    spec = importlib.util.spec_from_file_location("measure_indexed_draw_run", module_path)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


run = _load_run_module()


def _strings_in(node: object):  # type: ignore[no-untyped-def]
    """Yield every string in a decoded JSON value: dict keys and values, list items, scalars."""
    if isinstance(node, str):
        yield node
    elif isinstance(node, dict):
        for key, value in node.items():
            yield from _strings_in(key)
            yield from _strings_in(value)
    elif isinstance(node, list):
        for item in node:
            yield from _strings_in(item)


def _temporary_directory_forms(tmp: Path) -> set[str]:
    """Return the spellings of a temporary directory a leaked path could carry.

    The unique directory names match a leak in any separator form, JSON-escaped or not.
    """
    resolved = tmp.resolve()
    return {str(tmp), str(resolved), resolved.as_posix(), tmp.name, resolved.name}


def assert_document_names_no_directory(case: unittest.TestCase, document: object, tmp: Path) -> None:
    forms = _temporary_directory_forms(tmp)
    for text in _strings_in(document):
        for form in forms:
            case.assertNotIn(form, text)


class StatisticsTests(unittest.TestCase):
    def test_median_odd_and_even(self) -> None:
        self.assertEqual(run.median([9.0, 1.0, 5.0]), 5.0)
        self.assertEqual(run.median([10.0, 2.0, 4.0, 8.0]), 6.0)
        with self.assertRaises(ValueError):
            run.median([])

    def test_interquartile_range(self) -> None:
        self.assertEqual(run.interquartile_range([10.0, 20.0, 30.0, 40.0, 50.0]), 20.0)
        self.assertEqual(run.interquartile_range([7.0, 7.0, 7.0, 7.0]), 0.0)
        self.assertAlmostEqual(run.interquartile_range([1.0, 2.0, 3.0, 4.0]), 1.5)

    def test_paired_differences_pair_by_index(self) -> None:
        rojorhi = [105.0, 205.0, 155.0, 305.0]
        native = [100.0, 200.0, 150.0, 300.0]
        self.assertEqual(run.paired_differences(rojorhi, native), [5.0, 5.0, 5.0, 5.0])
        with self.assertRaises(ValueError):
            run.paired_differences([1.0, 2.0], [1.0])

    def test_bootstrap_determinism_and_bounds(self) -> None:
        deltas = [float(i) for i in range(1, 21)]
        first = run.bootstrap_median_interval(deltas, resamples=10_000, seed=12345)
        second = run.bootstrap_median_interval(deltas, resamples=10_000, seed=12345)
        self.assertEqual(first, second)
        low, high = first
        med = run.median(deltas)
        self.assertLessEqual(low, med)
        self.assertLessEqual(med, high)

        constant = run.bootstrap_median_interval([4.5] * 20, resamples=10_000, seed=12345)
        self.assertEqual(constant, (4.5, 4.5))

    def test_bootstrap_interval_is_pinned_to_literal_numbers(self) -> None:
        # Each index is int(random() * n) from random.Random(seed), whose sequence Python keeps
        # across versions; a change to how indices are drawn moves these numbers.
        deltas = [
            8.413, 8.627, 8.291, 8.954, 8.502, 8.718, 8.366, 8.581, 9.043, 8.449,
            8.836, 8.207, 8.675, 8.534, 8.902, 8.318, 8.759, 8.477, 8.611, 8.393,
        ]
        self.assertEqual(
            run.bootstrap_median_interval(deltas, resamples=1000, seed=20261211), (8.421, 8.6965)
        )
        self.assertEqual(
            run.bootstrap_median_interval(deltas, resamples=1000, seed=7), (8.421, 8.675)
        )

    def test_not_quiet_rule(self) -> None:
        # IQRs of 2.0 over medians of 110 and 100 (1.8 % and 2 %): quiet.
        rojorhi_quiet = [108.0, 109.0, 110.0, 111.0, 112.0]
        native_quiet = [98.0, 99.0, 100.0, 101.0, 102.0]
        quiet_summary = run.summarize_k(1000, rojorhi_quiet, native_quiet, resamples=200, seed=7)
        self.assertTrue(quiet_summary.quiet)
        self.assertNotIn("not quiet", run.format_summary(quiet_summary))

        # Arms that cost the same on a quiet machine: a near-zero difference is still quiet.
        same = [99.0, 99.5, 100.0, 100.5, 101.0]
        self.assertTrue(run.summarize_k(1000, same, list(same), resamples=200, seed=7).quiet)

        # RojoRHI IQR of 20 over a median of 105 (19 %): not quiet.
        rojorhi_noisy = [85.0, 95.0, 105.0, 115.0, 125.0]
        native_steady = [99.0, 100.0, 100.0, 100.0, 101.0]
        noisy_r = run.summarize_k(1000, rojorhi_noisy, native_steady, resamples=200, seed=7)
        self.assertFalse(noisy_r.quiet)
        report = run.format_summary(noisy_r)
        self.assertIn("machine was not quiet during the run", report)
        self.assertIn("may not repeat", report)

        # Native IQR of 20 over a median of 100 (20 %): not quiet.
        rojorhi_steady = [104.0, 105.0, 105.0, 105.0, 106.0]
        native_noisy = [80.0, 90.0, 100.0, 110.0, 120.0]
        noisy_n = run.summarize_k(1000, rojorhi_steady, native_noisy, resamples=200, seed=7)
        self.assertFalse(noisy_n.quiet)

        # The bound is inclusive: an IQR of exactly 5 % of the median is quiet, just above it is not.
        at_bound = [97.5, 97.5, 100.0, 102.5, 102.5]
        self.assertTrue(run.is_machine_quiet(at_bound, at_bound))
        above_bound = [97.4, 97.4, 100.0, 102.6, 102.6]
        self.assertFalse(run.is_machine_quiet(above_bound, at_bound))

        # The sign of the difference does not matter: swapped arms are just as quiet.
        neg_summary = run.summarize_k(1000, native_quiet, rojorhi_quiet, resamples=200, seed=7)
        self.assertAlmostEqual(neg_summary.paired_diff_median_ns, -10.0)
        self.assertTrue(neg_summary.quiet)

    def test_formatted_report_avoids_judgement_words(self) -> None:
        rojorhi = [1000.0 + i for i in range(20)]
        native = [900.0 + i for i in range(20)]
        summary_quiet = run.summarize_k(1000, rojorhi, native, resamples=200, seed=1)
        summary_noisy = run.summarize_k(
            1000,
            [1000.0 + i * 20 for i in range(20)],
            [995.0 + i * 20 for i in range(20)],
            resamples=200,
            seed=1,
        )
        forbidden = ("faster", "slower", "pass", "fail", "meets", "misses")
        for text in (run.format_summary(summary_quiet), run.format_summary(summary_noisy)):
            lowered = text.lower()
            for word in forbidden:
                self.assertNotIn(word, lowered)


class DriverTests(unittest.TestCase):
    def _make_fake_runner(
        self,
        expected_exe: Path,
        *,
        backend: str = "metal4",
        build: str = "release",
        fail_check: tuple[str, int] | None = None,
        native_overrides: dict[str, str] | None = None,
    ):
        check_calls: list[tuple[str, int]] = []
        timing_calls: list[tuple[str, int]] = []
        invoked_paths: list[str] = []

        def fake_subprocess_run(cmd, **kwargs):  # type: ignore[no-untyped-def]
            argv = [str(part) for part in cmd]
            if not argv or Path(argv[0]).resolve() != expected_exe.resolve():
                return subprocess.CompletedProcess(argv, 0, stdout="", stderr="")

            invoked_paths.append(argv[0])
            arm = argv[argv.index("--arm") + 1]
            k = int(argv[argv.index("--k") + 1])

            if "--check" in argv:
                check_calls.append((arm, k))
                if fail_check == (arm, k):
                    return subprocess.CompletedProcess(
                        argv, 1, stdout="", stderr="mismatch at pixel 0"
                    )
                return subprocess.CompletedProcess(argv, 0, stdout="check passed\n", stderr="")

            timing_calls.append((arm, k))
            out_path = Path(argv[argv.index("--out") + 1])
            frames = int(argv[argv.index("--frames") + 1])
            base = 1000.0 if arm == "rojorhi" else 900.0
            payload = {
                "arm": arm,
                "backend": backend,
                "build": build,
                "gpu": "Fake GPU",
                "k": k,
                "warmup": int(argv[argv.index("--warmup") + 1]),
                "frames": frames,
                "medianNs": base,
                "cpuNs": [base] * frames,
            }
            if backend == "d3d12":
                payload["d3d12Validation"] = "off"
            if arm == "native" and native_overrides is not None:
                payload.update(native_overrides)
            out_path.write_text(json.dumps(payload), encoding="utf-8")
            return subprocess.CompletedProcess(argv, 0, stdout="", stderr="")

        return fake_subprocess_run, check_calls, timing_calls, invoked_paths

    def test_check_runs_every_distinct_k_sorted_and_stops_on_first_failure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            exe = tmp / "RojoRHIMeasureIndexedDraw"
            exe.write_bytes(b"fake-release-binary")
            out_path = tmp / "results.json"

            fake_run, check_calls, timing_calls, _ = self._make_fake_runner(
                exe, backend="d3d12"
            )
            with (
                mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                rc = run.main(
                    [
                        "--executable",
                        str(exe),
                        "--k",
                        "10000",
                        "1000",
                        "10000",
                        "500",
                        "--processes",
                        "20",
                        "--warmup",
                        "3",
                        "--frames",
                        "2",
                        "--check",
                        "--out",
                        str(out_path),
                    ]
                )

            self.assertEqual(rc, 0)
            self.assertEqual(
                check_calls,
                [
                    ("rojorhi", 500),
                    ("native", 500),
                    ("rojorhi", 1000),
                    ("native", 1000),
                    ("rojorhi", 10000),
                    ("native", 10000),
                ],
            )
            self.assertEqual(
                timing_calls,
                [
                    (arm, k)
                    for k in (10000, 1000, 10000, 500)
                    for _ in range(20)
                    for arm in ("rojorhi", "native")
                ],
            )

            document = json.loads(out_path.read_text(encoding="utf-8"))
            self.assertEqual(document["backend"], "d3d12")
            self.assertNotIn("tree", document)
            self.assertIn("driverTree", document)
            self.assertEqual(
                document["executable"],
                {
                    "path": exe.name,
                    "sha256": hashlib.sha256(b"fake-release-binary").hexdigest(),
                    "build": "release",
                },
            )

            # A failure on one arm at an earlier K stops before later Ks or any timing.
            out_fail = tmp / "results-fail.json"
            fake_run_fail, check_calls_fail, timing_calls_fail, _ = self._make_fake_runner(
                exe, fail_check=("native", 500)
            )
            stderr = io.StringIO()
            with (
                mock.patch.object(run.subprocess, "run", side_effect=fake_run_fail),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(stderr),
            ):
                rc_fail = run.main(
                    [
                        "--executable",
                        str(exe),
                        "--k",
                        "10000",
                        "500",
                        "1000",
                        "--processes",
                        "20",
                        "--warmup",
                        "3",
                        "--frames",
                        "2",
                        "--check",
                        "--out",
                        str(out_fail),
                    ]
                )

            self.assertNotEqual(rc_fail, 0)
            self.assertEqual(check_calls_fail, [("rojorhi", 500), ("native", 500)])
            self.assertEqual(timing_calls_fail, [])
            self.assertFalse(out_fail.exists())

    def test_debug_build_refused_for_timing_but_accepted_by_check(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            exe = tmp / "RojoRHIMeasureIndexedDraw"
            exe.write_bytes(b"fake-debug-binary")
            out_path = tmp / "debug-results.json"

            fake_run, check_calls, timing_calls, _ = self._make_fake_runner(exe, build="debug")
            with (
                mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                self.assertTrue(run.run_checks(exe.resolve(), [1000, 500]))
            self.assertEqual(
                check_calls,
                [("rojorhi", 500), ("native", 500), ("rojorhi", 1000), ("native", 1000)],
            )

            check_calls.clear()
            stderr = io.StringIO()
            with (
                mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(stderr),
            ):
                rc = run.main(
                    [
                        "--executable",
                        str(exe),
                        "--k",
                        "1000",
                        "--processes",
                        "20",
                        "--warmup",
                        "3",
                        "--frames",
                        "2",
                        "--check",
                        "--out",
                        str(out_path),
                    ]
                )

            self.assertNotEqual(rc, 0)
            self.assertEqual(check_calls, [("rojorhi", 1000), ("native", 1000)])
            self.assertEqual(timing_calls, [("rojorhi", 1000)])
            self.assertIn("release", stderr.getvalue().lower())
            self.assertFalse(out_path.exists())

    def _assert_pair_metadata_mismatch(
        self, field: str, rojorhi_value: str, native_value: str
    ) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            exe = tmp / run.EXECUTABLE_STEM
            exe.write_bytes(b"fake-release-binary")
            out_path = tmp / "results.json"
            fake_run, _, timing_calls, _ = self._make_fake_runner(
                exe, backend="d3d12", native_overrides={field: native_value}
            )
            stderr = io.StringIO()
            with (
                mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                mock.patch.object(run, "median") as median,
                contextlib.redirect_stderr(stderr),
            ):
                rc = run.main(["--executable", str(exe), "--k", "1000", "--out", str(out_path)])

            self.assertNotEqual(rc, 0)
            self.assertEqual(timing_calls, [("rojorhi", 1000), ("native", 1000)])
            median.assert_not_called()
            self.assertIn(f"{field} mismatch", stderr.getvalue())
            self.assertIn(f"rojorhi reported {rojorhi_value!r}", stderr.getvalue())
            self.assertIn(f"native reported {native_value!r}", stderr.getvalue())
            self.assertFalse(out_path.exists())

    def test_pair_with_different_builds_is_refused(self) -> None:
        self._assert_pair_metadata_mismatch("build", "release", "debug")

    def test_pair_with_different_d3d12_validation_is_refused(self) -> None:
        self._assert_pair_metadata_mismatch("d3d12Validation", "off", "gbv")

    def test_pair_with_different_gpus_is_refused(self) -> None:
        self._assert_pair_metadata_mismatch("gpu", "Fake GPU", "Other GPU")

    def test_timing_refuses_warmup_below_frame_slot_count(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            exe = tmp / run.EXECUTABLE_STEM
            exe.write_bytes(b"fake-release-binary")
            out_path = tmp / "results.json"
            stderr = io.StringIO()
            with (
                mock.patch.object(run.subprocess, "run") as subprocess_run,
                contextlib.redirect_stderr(stderr),
            ):
                rc = run.main(
                    ["--executable", str(exe), "--warmup", "2", "--check", "--out", str(out_path)]
                )

            self.assertNotEqual(rc, 0)
            self.assertIn("--warmup must be at least 3 when timing", stderr.getvalue())
            subprocess_run.assert_not_called()
            self.assertFalse(out_path.exists())

    def test_executable_paths_are_resolved_to_absolute(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            subdir = tmp / "nested"
            subdir.mkdir()
            exe = tmp / "RojoRHIMeasureIndexedDraw"
            exe.write_bytes(b"fake-rel-binary")
            out_path = tmp / "abs-results.json"

            fake_run, _, _, invoked_paths = self._make_fake_runner(exe)
            previous_cwd = Path.cwd()
            try:
                os.chdir(subdir)
                with (
                    mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                    contextlib.redirect_stdout(io.StringIO()),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    rc = run.main(
                        [
                            "--executable",
                            str(Path("..") / exe.name),
                            "--k",
                            "1000",
                            "--processes",
                            "20",
                            "--warmup",
                            "3",
                            "--frames",
                            "2",
                            "--check",
                            "--out",
                            str(out_path),
                        ]
                    )
            finally:
                os.chdir(previous_cwd)

            self.assertEqual(rc, 0)
            resolved_str = str(exe.resolve())
            self.assertGreater(len(invoked_paths), 0)
            for invoked in invoked_paths:
                self.assertEqual(invoked, resolved_str)
                self.assertTrue(Path(invoked).is_absolute())

            document = json.loads(out_path.read_text(encoding="utf-8"))
            self.assertEqual(document["executable"]["path"], exe.name)

            # find_executable also returns an absolute resolved path from a relative root.
            suffix = ".exe" if os.name == "nt" else ""
            built = (
                tmp
                / "build"
                / "macosx"
                / "arm64"
                / "release"
                / "measure"
                / "indexed-draw"
                / (run.EXECUTABLE_STEM + suffix)
            )
            built.parent.mkdir(parents=True)
            built.write_bytes(b"built-binary")
            try:
                os.chdir(tmp)
                found = run.find_executable(Path("."))
            finally:
                os.chdir(previous_cwd)
            self.assertIsNotNone(found)
            assert found is not None
            self.assertTrue(found.is_absolute())
            self.assertEqual(found, built.resolve())


class RecordedPathTests(unittest.TestCase):
    def test_path_inside_the_repository_is_relative_with_forward_slashes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            root = Path(tmp_name) / "repo"
            exe = root / "build" / "macosx" / "arm64" / "release" / "measure" / "indexed-draw"
            exe.mkdir(parents=True)
            exe = exe / run.EXECUTABLE_STEM
            exe.write_bytes(b"x")
            self.assertEqual(
                run.recorded_executable_path(exe, root),
                "build/macosx/arm64/release/measure/indexed-draw/" + run.EXECUTABLE_STEM,
            )

    def test_path_outside_the_repository_is_its_file_name(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            root = tmp / "repo"
            root.mkdir()
            exe = tmp / "elsewhere" / run.EXECUTABLE_STEM
            exe.parent.mkdir()
            exe.write_bytes(b"x")
            self.assertEqual(run.recorded_executable_path(exe, root), run.EXECUTABLE_STEM)

    def test_written_document_names_no_temporary_directory(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            exe = tmp / "bin" / run.EXECUTABLE_STEM
            exe.parent.mkdir()
            exe.write_bytes(b"fake-release-binary")
            out_path = tmp / "results.json"
            helper = DriverTests()
            fake_run, _, _, _ = helper._make_fake_runner(exe)
            with (
                mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                rc = run.main(
                    ["--executable", str(exe), "--k", "1000", "--warmup", "3", "--frames", "2",
                     "--out", str(out_path)]
                )
            self.assertEqual(rc, 0)
            document = json.loads(out_path.read_text(encoding="utf-8"))
            assert_document_names_no_directory(self, document, tmp)
            self.assertEqual(document["executable"]["path"], run.EXECUTABLE_STEM)

    def _symlink(self, target: Path, link: Path) -> None:
        try:
            os.symlink(target, link, target_is_directory=target.is_dir())
        except OSError as error:
            self.skipTest(f"cannot create symlinks here: {error}")

    def _built_executable(self, root: Path) -> Path:
        exe = root / "build" / "macosx" / "arm64" / "release" / "measure" / "indexed-draw"
        exe.mkdir(parents=True)
        exe = exe / run.EXECUTABLE_STEM
        exe.write_bytes(b"x")
        return exe

    RELATIVE = "build/macosx/arm64/release/measure/indexed-draw/" + run.EXECUTABLE_STEM

    def test_root_reached_through_a_symlink_with_the_real_executable_path(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            real_root = tmp / "real" / "repo"
            exe = self._built_executable(real_root)
            linked_root = tmp / "linked-repo"
            self._symlink(real_root, linked_root)
            self.assertEqual(run.recorded_executable_path(exe, linked_root), self.RELATIVE)

    def test_executable_reached_through_a_symlinked_root_with_the_real_root(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            real_root = tmp / "real" / "repo"
            self._built_executable(real_root)
            linked_root = tmp / "linked-repo"
            self._symlink(real_root, linked_root)
            exe_via_link = linked_root / self.RELATIVE
            self.assertEqual(run.recorded_executable_path(exe_via_link, real_root), self.RELATIVE)

    def test_symlink_inside_the_repository_to_a_binary_outside_is_its_file_name(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            root = tmp / "repo"
            (root / "build").mkdir(parents=True)
            outside = tmp / "elsewhere" / run.EXECUTABLE_STEM
            outside.parent.mkdir()
            outside.write_bytes(b"x")
            link = root / "build" / run.EXECUTABLE_STEM
            self._symlink(outside, link)
            self.assertEqual(run.recorded_executable_path(link, root), run.EXECUTABLE_STEM)

    def test_symlink_outside_the_repository_to_a_binary_inside_is_relative(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            root = tmp / "repo"
            exe = self._built_executable(root)
            link = tmp / "elsewhere" / "link-to-binary"
            link.parent.mkdir()
            self._symlink(exe, link)
            self.assertEqual(run.recorded_executable_path(link, root), self.RELATIVE)

    def test_sibling_directory_sharing_the_repository_name_prefix_is_its_file_name(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            root = tmp / "repo"
            root.mkdir()
            exe = self._built_executable(tmp / "repo-other")
            self.assertEqual(run.recorded_executable_path(exe, root), run.EXECUTABLE_STEM)

    def test_main_records_a_repository_relative_path_for_an_executable_inside(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            root = tmp / "repo"
            script = root / "Measure" / "IndexedDraw" / "run.py"
            script.parent.mkdir(parents=True)
            script.write_bytes(b"")
            exe = self._built_executable(root)
            out_path = tmp / "results.json"
            fake_run, _, _, invoked_paths = DriverTests()._make_fake_runner(exe)
            with (
                mock.patch.object(run, "__file__", str(script)),
                mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                rc = run.main(
                    ["--executable", str(exe), "--k", "1000", "--warmup", "3", "--frames", "2",
                     "--check", "--out", str(out_path)]
                )
            self.assertEqual(rc, 0)
            self.assertGreater(len(invoked_paths), 0)
            for invoked in invoked_paths:
                self.assertEqual(invoked, str(exe.resolve()))
            document = json.loads(out_path.read_text(encoding="utf-8"))
            self.assertEqual(document["executable"]["path"], self.RELATIVE)
            assert_document_names_no_directory(self, document, tmp)


def _synthetic_document() -> dict:
    """Build a results document from varied samples with the functions a run uses."""
    results = []
    for k in (1000, 10000):
        processes = []
        rojorhi_medians: list[float] = []
        native_medians: list[float] = []
        for index in range(20):
            r_samples = [float(k) * 0.065 + (index * 7 + frame * 3) % 11 for frame in range(9)]
            n_samples = [float(k) * 0.057 + (index * 5 + frame * 2) % 13 for frame in range(9)]
            r_med, n_med = run.median(r_samples), run.median(n_samples)
            rojorhi_medians.append(r_med)
            native_medians.append(n_med)
            processes.append(
                {
                    "index": index,
                    "rojorhi": {"medianNs": r_med, "cpuNs": r_samples},
                    "native": {"medianNs": n_med, "cpuNs": n_samples},
                }
            )
        summary = run.summarize_k(k, rojorhi_medians, native_medians, resamples=500, seed=99)
        results.append({"k": k, "processes": processes, "summary": summary.to_dict()})
    return {
        "workload": "indexed-draw-root-block",
        "config": {"bootstrapResamples": 500, "bootstrapSeed": 99},
        "results": results,
    }


class SummarizeTests(unittest.TestCase):
    def _summarize(self, document: dict) -> tuple[int, str, str]:
        with tempfile.TemporaryDirectory() as tmp_name:
            path = Path(tmp_name) / "metal4.json"
            path.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                rc = run.main(["--summarize", str(path)])
        return rc, out.getvalue(), err.getvalue()

    def test_an_untouched_document_recomputes_to_its_stored_figures(self) -> None:
        rc, out, err = self._summarize(_synthetic_document())
        self.assertEqual(rc, 0, err)
        self.assertIn("K = 1000 (20 processes per arm)", out)
        self.assertIn("K = 10000 (20 processes per arm)", out)
        self.assertIn("every stored figure equals its recomputation", out)
        self.assertEqual(err, "")

    def test_a_changed_median_names_k_the_statistic_stored_and_recomputed(self) -> None:
        document = _synthetic_document()
        record = document["results"][0]["processes"][3]["rojorhi"]
        recomputed = record["medianNs"]
        record["medianNs"] = recomputed + 1.0
        rc, _, err = self._summarize(document)
        self.assertEqual(rc, 1)
        self.assertIn(
            f"K = 1000, process 3 rojorhi medianNs: stored {recomputed + 1.0!r}, "
            f"recomputed {recomputed!r}",
            err,
        )
        self.assertIn("1 stored figure(s) not equal to recomputed", err)

    def test_changed_samples_reach_their_medians_and_the_summary(self) -> None:
        # One process cannot move the median of 20 paired differences, so change every process.
        document = _synthetic_document()
        for process in document["results"][1]["processes"]:
            process["native"]["cpuNs"] = [1.0] * 9
        rc, _, err = self._summarize(document)
        self.assertEqual(rc, 1)
        self.assertIn("K = 10000, process 0 native medianNs: stored ", err)
        self.assertIn("recomputed 1.0", err)
        self.assertRegex(err, r"K = 10000, perListNs\.pairedDiffMedian: stored ")
        self.assertNotIn("K = 1000,", err)

    def test_a_changed_summary_statistic_is_named(self) -> None:
        document = _synthetic_document()
        per_draw = document["results"][1]["summary"]["perDrawNs"]
        recomputed = per_draw["ci95Low"]
        per_draw["ci95Low"] = 0.0
        rc, _, err = self._summarize(document)
        self.assertEqual(rc, 1)
        self.assertIn(
            f"K = 10000, perDrawNs.ci95Low: stored 0.0, recomputed {recomputed!r}", err
        )

    def test_a_file_that_is_not_a_results_document_is_refused(self) -> None:
        rc, out, err = self._summarize({"workload": "indexed-draw-root-block"})
        self.assertEqual(rc, 1)
        self.assertEqual(out, "")
        self.assertIn("cannot read", err)

    def _refused(self, text: str) -> str:
        with tempfile.TemporaryDirectory() as tmp_name:
            path = Path(tmp_name) / "metal4.json"
            path.write_text(text, encoding="utf-8")
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                rc = run.main(["--summarize", str(path)])
        self.assertEqual(rc, 1)
        self.assertEqual(out.getvalue(), "")
        self.assertIn("cannot read", err.getvalue())
        return err.getvalue()

    def test_malformed_documents_are_refused_without_a_traceback(self) -> None:
        def edited(change) -> str:  # type: ignore[no-untyped-def]
            document = _synthetic_document()
            change(document)
            return json.dumps(document)

        def set_field(path: tuple, value: object):  # type: ignore[no-untyped-def]
            def change(document: dict) -> None:
                node = document
                for key in path[:-1]:
                    node = node[key]
                node[path[-1]] = value

            return change

        rojorhi = ("results", 0, "processes", 0, "rojorhi")
        cases = {
            "summary null": edited(set_field(("results", 0, "summary"), None)),
            "summary a list": edited(set_field(("results", 0, "summary"), [])),
            "results empty": edited(set_field(("results",), [])),
            "results an object": edited(set_field(("results",), {})),
            "processes empty": edited(set_field(("results", 0, "processes"), [])),
            "seed infinite": edited(set_field(("config", "bootstrapSeed"), 1e309)),
            "seed a boolean": edited(set_field(("config", "bootstrapSeed"), True)),
            "resamples a float": edited(set_field(("config", "bootstrapResamples"), 500.9)),
            "resamples a string": edited(set_field(("config", "bootstrapResamples"), "500")),
            "k a float": edited(set_field(("results", 0, "k"), 1000.9)),
            "k huge": edited(set_field(("results", 0, "k"), 10**400)),
            "cpuNs a string": edited(set_field((*rojorhi, "cpuNs"), "123")),
            "cpuNs an object": edited(set_field((*rojorhi, "cpuNs"), {"100": 1})),
            "cpuNs a string sample": edited(set_field((*rojorhi, "cpuNs"), ["100.0"])),
            "cpuNs a boolean sample": edited(set_field((*rojorhi, "cpuNs"), [True])),
            "cpuNs a huge sample": edited(set_field((*rojorhi, "cpuNs"), [10**400])),
            "medianNs a string": edited(set_field((*rojorhi, "medianNs"), "70.0")),
            "medianNs a boolean": edited(set_field((*rojorhi, "medianNs"), True)),
            "index missing": edited(lambda d: d["results"][0]["processes"][0].pop("index")),
            "not an object": "[]",
        }
        for name, text in cases.items():
            with self.subTest(name):
                self._refused(text)
        with self.subTest("Infinity constant"):
            text = json.dumps(_synthetic_document())
            text = text.replace('"bootstrapSeed": 99', '"bootstrapSeed": Infinity')
            self.assertIn("Infinity", text)
            self._refused(text)

    def test_a_stored_field_with_no_recomputation_is_named(self) -> None:
        document = _synthetic_document()
        document["results"][1]["summary"]["perDrawNs"]["extra"] = 1.5
        rc, out, err = self._summarize(document)
        self.assertEqual(rc, 1)
        self.assertIn("K = 10000, perDrawNs.extra: stored 1.5, recomputed absent", err)
        self.assertNotIn("every stored figure equals", out)

    def test_a_stored_group_with_no_recomputation_is_named(self) -> None:
        document = _synthetic_document()
        document["results"][0]["summary"]["perFrameNs"] = {"rojorhiMedian": 2.0}
        rc, out, err = self._summarize(document)
        self.assertEqual(rc, 1)
        self.assertIn(
            "K = 1000, perFrameNs: stored {'rojorhiMedian': 2.0}, recomputed absent", err
        )
        self.assertNotIn("every stored figure equals", out)

    def test_a_boolean_never_equals_a_number(self) -> None:
        document = _synthetic_document()
        summary = document["results"][0]["summary"]
        quiet = summary["quiet"]
        summary["quiet"] = int(quiet)
        rc, _, err = self._summarize(document)
        self.assertEqual(rc, 1)
        self.assertIn(f"K = 1000, quiet: stored {int(quiet)!r}, recomputed {quiet!r}", err)

        document = _synthetic_document()
        document["results"][0]["summary"]["perListNs"]["rojorhiIqr"] = bool(
            document["results"][0]["summary"]["perListNs"]["rojorhiIqr"]
        )
        rc, _, err = self._summarize(document)
        self.assertEqual(rc, 1)
        self.assertIn("K = 1000, perListNs.rojorhiIqr: stored ", err)

    def test_a_run_s_own_output_recomputes_to_its_stored_figures(self) -> None:
        with tempfile.TemporaryDirectory() as tmp_name:
            tmp = Path(tmp_name)
            exe = tmp / "RojoRHIMeasureIndexedDraw"
            exe.write_bytes(b"fake-release-binary")
            out_path = tmp / "results.json"
            fake_run, _, _, _ = DriverTests()._make_fake_runner(exe)
            with (
                mock.patch.object(run.subprocess, "run", side_effect=fake_run),
                contextlib.redirect_stdout(io.StringIO()),
                contextlib.redirect_stderr(io.StringIO()),
            ):
                self.assertEqual(
                    run.main(["--executable", str(exe), "--frames", "4", "--out", str(out_path)]),
                    0,
                )
            rc, _, err = self._summarize(json.loads(out_path.read_text(encoding="utf-8")))
        self.assertEqual(rc, 0, err)


if __name__ == "__main__":
    unittest.main()
