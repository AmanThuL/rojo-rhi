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
                    "path": str(exe.resolve()),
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
            self.assertEqual(document["executable"]["path"], resolved_str)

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


if __name__ == "__main__":
    unittest.main()
