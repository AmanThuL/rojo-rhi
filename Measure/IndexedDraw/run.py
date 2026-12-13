#!/usr/bin/env python3
"""Run a paired measurement of an indexed draw with a root block on Metal 4 or D3D12.

Runs RojoRHI and native code in separate processes, interleaved (RojoRHI,
native, RojoRHI, native, ...), writes every raw frame sample and per-process
median to one JSON file, and prints per-draw and per-list summaries. With --summarize FILE it
recomputes a results file's figures from its raw samples instead, and times nothing.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import platform
import random
import statistics
import subprocess
import sys
import tempfile
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any


DEFAULT_K_VALUES: tuple[int, ...] = (1000, 10000)
DEFAULT_PROCESSES = 20
MIN_PROCESSES = 20
DEFAULT_WARMUP = 50
MIN_WARMUP = 3  # kFrameSlots in IndexedDraw.h.
DEFAULT_FRAMES = 200
BOOTSTRAP_RESAMPLES = 10_000
BOOTSTRAP_SEED = 20261211
# Above this spread of an arm's process medians, as a fraction of its median, a run is not quiet.
QUIET_SPREAD = 0.05
DEFAULT_OUT = Path("indexed-draw-results.json")
EXECUTABLE_STEM = "RojoRHIMeasureIndexedDraw"


@dataclass(frozen=True)
class Summary:
    """Per-K paired statistics in nanoseconds per command list."""

    k: int
    processes: int
    rojorhi_median_ns: float
    native_median_ns: float
    paired_diff_median_ns: float
    ci95_low_ns: float
    ci95_high_ns: float
    rojorhi_iqr_ns: float
    native_iqr_ns: float
    quiet: bool

    def to_dict(self) -> dict[str, Any]:
        scale = float(self.k)
        return {
            "k": self.k,
            "processes": self.processes,
            "perListNs": {
                "rojorhiMedian": self.rojorhi_median_ns,
                "nativeMedian": self.native_median_ns,
                "pairedDiffMedian": self.paired_diff_median_ns,
                "ci95Low": self.ci95_low_ns,
                "ci95High": self.ci95_high_ns,
                "rojorhiIqr": self.rojorhi_iqr_ns,
                "nativeIqr": self.native_iqr_ns,
            },
            "perDrawNs": {
                "rojorhiMedian": self.rojorhi_median_ns / scale,
                "nativeMedian": self.native_median_ns / scale,
                "pairedDiffMedian": self.paired_diff_median_ns / scale,
                "ci95Low": self.ci95_low_ns / scale,
                "ci95High": self.ci95_high_ns / scale,
            },
            "quiet": self.quiet,
        }


def median(values: Sequence[float]) -> float:
    """Return the median of a non-empty sequence of numbers."""
    if not values:
        raise ValueError("median requires at least one value")
    return float(statistics.median(values))


def quantile(values: Sequence[float], p: float) -> float:
    """Return the linear-interpolated quantile at p in [0, 1]."""
    if not values:
        raise ValueError("quantile requires at least one value")
    if not 0.0 <= p <= 1.0:
        raise ValueError("p must be in [0, 1]")
    ordered = sorted(float(v) for v in values)
    pos = p * (len(ordered) - 1)
    lo = math.floor(pos)
    hi = math.ceil(pos)
    if lo == hi:
        return ordered[lo]
    weight = pos - lo
    return ordered[lo] + (ordered[hi] - ordered[lo]) * weight


def interquartile_range(values: Sequence[float]) -> float:
    """Return the interquartile range (Q3 - Q1) of values."""
    if not values:
        raise ValueError("interquartile_range requires at least one value")
    return quantile(values, 0.75) - quantile(values, 0.25)


def paired_differences(
    rojorhi_medians: Sequence[float],
    native_medians: Sequence[float],
) -> list[float]:
    """Return process-paired differences (RojoRHI minus native)."""
    if len(rojorhi_medians) != len(native_medians):
        raise ValueError("both arms must have the same number of process medians")
    if not rojorhi_medians:
        raise ValueError("at least one process pair is required")
    return [float(r) - float(n) for r, n in zip(rojorhi_medians, native_medians)]


def bootstrap_median_interval(
    deltas: Sequence[float],
    resamples: int = BOOTSTRAP_RESAMPLES,
    seed: int = BOOTSTRAP_SEED,
) -> tuple[float, float]:
    """Return the 95% percentile bootstrap interval for the median of deltas."""
    if not deltas:
        raise ValueError("deltas must be non-empty")
    if resamples < 40:
        raise ValueError("resamples must be at least 40")
    population = [float(d) for d in deltas]
    n = len(population)
    rng = random.Random(seed)
    # Each index is int(random() * n): Python keeps random()'s sequence for a seed across
    # versions, which rng.choices does not promise, so a stored interval stays recomputable.
    boot_medians = sorted(
        float(statistics.median([population[int(rng.random() * n)] for _ in range(n)]))
        for _ in range(resamples)
    )
    low_index = int(0.025 * resamples)
    high_index = int(0.975 * resamples) - 1
    return boot_medians[low_index], boot_medians[high_index]


def is_machine_quiet(
    rojorhi_medians: Sequence[float],
    native_medians: Sequence[float],
) -> bool:
    """Return False when either arm's process-median IQR exceeds QUIET_SPREAD of its median.

    The spread is judged against each arm's own median, not the paired difference, so two arms
    that cost the same on a quiet machine still read as quiet.
    """
    for medians in (rojorhi_medians, native_medians):
        if interquartile_range(medians) > QUIET_SPREAD * abs(median(medians)):
            return False
    return True


def summarize_k(
    k: int,
    rojorhi_medians: Sequence[float],
    native_medians: Sequence[float],
    resamples: int = BOOTSTRAP_RESAMPLES,
    seed: int = BOOTSTRAP_SEED,
) -> Summary:
    """Compute per-K paired statistics from process medians of both arms."""
    if k < 1:
        raise ValueError("k must be >= 1")
    deltas = paired_differences(rojorhi_medians, native_medians)
    rojorhi_med = median(rojorhi_medians)
    native_med = median(native_medians)
    diff_med = median(deltas)
    ci_low, ci_high = bootstrap_median_interval(deltas, resamples=resamples, seed=seed)
    return Summary(
        k=k,
        processes=len(deltas),
        rojorhi_median_ns=rojorhi_med,
        native_median_ns=native_med,
        paired_diff_median_ns=diff_med,
        ci95_low_ns=ci_low,
        ci95_high_ns=ci_high,
        rojorhi_iqr_ns=interquartile_range(rojorhi_medians),
        native_iqr_ns=interquartile_range(native_medians),
        quiet=is_machine_quiet(rojorhi_medians, native_medians),
    )


def format_summary(summary: Summary) -> str:
    """Format one K's summary in nanoseconds per draw and per command list."""
    k = float(summary.k)
    lines = [
        f"K = {summary.k} ({summary.processes} processes per arm)",
        (
            f"  per draw (ns): RojoRHI {summary.rojorhi_median_ns / k:.2f}, "
            f"native {summary.native_median_ns / k:.2f}, "
            f"diff (RojoRHI - native) {summary.paired_diff_median_ns / k:+.2f} "
            f"[95% CI {summary.ci95_low_ns / k:+.2f}, {summary.ci95_high_ns / k:+.2f}]"
        ),
        (
            f"  per list (ns): RojoRHI {summary.rojorhi_median_ns:.1f}, "
            f"native {summary.native_median_ns:.1f}, "
            f"diff (RojoRHI - native) {summary.paired_diff_median_ns:+.1f} "
            f"[95% CI {summary.ci95_low_ns:+.1f}, {summary.ci95_high_ns:+.1f}]"
        ),
        (
            f"  process-median IQR (ns per list): "
            f"RojoRHI {summary.rojorhi_iqr_ns:.1f}, native {summary.native_iqr_ns:.1f}"
        ),
    ]
    if not summary.quiet:
        lines.append(
            "  note: the machine was not quiet during the run "
            f"(an arm's process-median IQR exceeds {QUIET_SPREAD:.0%} of its median); "
            "the figures may not repeat."
        )
    return "\n".join(lines)


def _run_text(command: Sequence[str], cwd: Path | None = None) -> str | None:
    try:
        proc = subprocess.run(
            list(command),
            cwd=cwd,
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError:
        return None
    if proc.returncode != 0:
        return None
    value = proc.stdout.strip()
    return value if value else None


def detect_tree(repo_root: Path) -> dict[str, str | None]:
    """Return git commit and describe strings when available."""
    return {
        "commit": _run_text(["git", "rev-parse", "HEAD"], cwd=repo_root),
        "describe": _run_text(["git", "describe", "--always", "--dirty"], cwd=repo_root),
    }


def detect_cpu() -> str:
    """Return a CPU model string from sysctl, wmic, /proc/cpuinfo or platform."""
    system = platform.system()
    if system == "Darwin":
        brand = _run_text(["sysctl", "-n", "machdep.cpu.brand_string"])
        if brand:
            return brand
    elif system == "Windows":
        wmic = _run_text(["wmic", "cpu", "get", "Name", "/value"])
        if wmic:
            for line in wmic.splitlines():
                if line.startswith("Name="):
                    name = line.split("=", 1)[1].strip()
                    if name:
                        return name
    elif system == "Linux":
        cpuinfo = Path("/proc/cpuinfo")
        if cpuinfo.is_file():
            for line in cpuinfo.read_text(encoding="utf-8", errors="ignore").splitlines():
                if line.lower().startswith("model name"):
                    parts = line.split(":", 1)
                    if len(parts) == 2 and parts[1].strip():
                        return parts[1].strip()
    return platform.processor() or platform.machine() or "unknown"


def detect_os() -> str:
    """Return an OS version string."""
    if platform.system() == "Darwin":
        name = _run_text(["sw_vers", "-productName"])
        version = _run_text(["sw_vers", "-productVersion"])
        build = _run_text(["sw_vers", "-buildVersion"])
        if name and version:
            return f"{name} {version} ({build})" if build else f"{name} {version}"
    return platform.platform()


def detect_machine(gpu_name: str | None) -> dict[str, str | None]:
    """Return CPU, GPU, OS and architecture metadata for the current host."""
    return {
        "cpu": detect_cpu(),
        "gpu": gpu_name or None,
        "os": detect_os(),
        "arch": platform.machine() or None,
    }


def file_sha256(path: Path) -> str:
    """Return the lowercase hexadecimal SHA-256 digest of a file."""
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def find_executable(repo_root: Path) -> Path | None:
    """Locate a built RojoRHIMeasureIndexedDraw executable, preferring Release."""
    suffix = ".exe" if os.name == "nt" else ""
    name = EXECUTABLE_STEM + suffix
    build_dir = repo_root / "build"
    if not build_dir.is_dir():
        return None
    for mode in ("release", "debug"):
        matches = sorted(build_dir.glob(f"*/*/{mode}/measure/indexed-draw/{name}"))
        for candidate in matches:
            if candidate.is_file():
                return candidate.resolve()
    return None


def recorded_executable_path(executable: Path, repo_root: Path) -> str:
    """Return the executable's path as recorded in results: private to no machine.

    Inside the repository it is relative to the root, with forward slashes; outside, only the
    file name is kept, so the results name no volume, home directory or user.
    """
    resolved = executable.resolve()
    try:
        return resolved.relative_to(repo_root.resolve()).as_posix()
    except ValueError:
        return resolved.name


def run_check(executable: Path, k: int) -> bool:
    """Run the executable's --check mode for both arms; return True when both exit 0."""
    for arm in ("rojorhi", "native"):
        proc = subprocess.run(
            [str(executable), "--arm", arm, "--k", str(k), "--check"],
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout).strip()
            print(
                f"check stopped on {arm} (K = {k}, exit {proc.returncode}): {detail}",
                file=sys.stderr,
            )
            return False
        print(f"check ok: {arm} (K = {k})")
    return True


def run_checks(executable: Path, k_values: Sequence[int]) -> bool:
    """Run both arms' --check at every distinct requested K in sorted order."""
    for k in sorted(set(k_values)):
        if not run_check(executable, k):
            return False
    return True


def run_arm_process(
    executable: Path,
    arm: str,
    k: int,
    warmup: int,
    frames: int,
) -> dict[str, Any]:
    """Run one arm process and return its parsed JSON payload."""
    with tempfile.NamedTemporaryFile(
        prefix=f"indexed-draw-{arm}-",
        suffix=".json",
        delete=False,
    ) as handle:
        temp_path = Path(handle.name)
    try:
        proc = subprocess.run(
            [
                str(executable),
                "--arm",
                arm,
                "--k",
                str(k),
                "--warmup",
                str(warmup),
                "--frames",
                str(frames),
                "--out",
                str(temp_path),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout).strip()
            raise RuntimeError(
                f"{arm} process exited {proc.returncode}: {detail}"
            )
        return json.loads(temp_path.read_text(encoding="utf-8"))
    finally:
        temp_path.unlink(missing_ok=True)


def _field(container: Any, key: str, where: str) -> Any:
    """Return container[key], refusing a container that is not an object or lacks the key."""
    if not isinstance(container, dict):
        raise ValueError(f"{where} is not an object")
    if key not in container:
        raise ValueError(f"{where} has no {key!r}")
    return container[key]


# The largest integer a double holds exactly: a count or seed above it is not one a run writes.
_MAX_EXACT_INT = 2**53


def _exact_int(value: Any, where: str, minimum: int) -> int:
    """Return value when it is a JSON integer (not a boolean) from minimum to 2**53."""
    if type(value) is not int or not minimum <= value <= _MAX_EXACT_INT:
        raise ValueError(f"{where} is not an integer from {minimum} to 2**53: {value!r}")
    return value


def _finite_number(value: Any, where: str) -> float:
    """Return value as a float when it is a finite JSON number (not a boolean)."""
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{where} is not a number: {value!r}")
    try:
        number = float(value)
    except OverflowError:
        raise ValueError(f"{where} is out of a double's range") from None
    if not math.isfinite(number):
        raise ValueError(f"{where} is not finite: {value!r}")
    return number


def _non_empty_list(value: Any, where: str) -> list[Any]:
    if not isinstance(value, list) or not value:
        raise ValueError(f"{where} is not a non-empty list")
    return value


def _same(stored: Any, recomputed: Any) -> bool:
    """Compare a stored JSON value with its recomputation; a boolean equals only a boolean."""
    if isinstance(stored, bool) or isinstance(recomputed, bool):
        return type(stored) is type(recomputed) and stored == recomputed
    return stored == recomputed


def summarize_document(document: Any) -> tuple[list[Summary], list[str]]:
    """Recompute every K's summary from a results document's raw frame samples.

    Uses the functions a run uses. Returns the recomputed summaries and one line for each stored
    figure that is not equal to its recomputation, naming K, the statistic, the stored value and
    the recomputed one (or "absent" for a stored summary group or field a run does not write): a
    process median recomputed from its samples, and each summary statistic recomputed from those
    medians (the interval with the document's bootstrap resamples and seed). Raises ValueError for
    a document that is not a results file.
    """
    config = _field(document, "config", "the document")
    resamples = _exact_int(_field(config, "bootstrapResamples", "config"), "bootstrapResamples", 40)
    seed = _exact_int(_field(config, "bootstrapSeed", "config"), "bootstrapSeed", 0)
    summaries: list[Summary] = []
    mismatches: list[str] = []
    for result in _non_empty_list(_field(document, "results", "the document"), "results"):
        k = _exact_int(_field(result, "k", "a result"), "a result's k", 1)
        processes = _non_empty_list(_field(result, "processes", f"K = {k}"), f"K = {k} processes")
        stored = _field(result, "summary", f"K = {k}")
        if not isinstance(stored, dict):
            raise ValueError(f"K = {k} summary is not an object")
        medians: dict[str, list[float]] = {"rojorhi": [], "native": []}
        for process in processes:
            index = _exact_int(_field(process, "index", f"K = {k} process"), "a process index", 0)
            for arm, arm_medians in medians.items():
                where = f"K = {k}, process {index} {arm}"
                record = _field(process, arm, where)
                samples = _non_empty_list(_field(record, "cpuNs", where), f"{where} cpuNs")
                recomputed = median([_finite_number(x, f"{where} cpuNs") for x in samples])
                held = _field(record, "medianNs", where)
                _finite_number(held, f"{where} medianNs")
                if not _same(held, recomputed):
                    mismatches.append(
                        f"{where} medianNs: stored {held!r}, recomputed {recomputed!r}"
                    )
                arm_medians.append(recomputed)
        summary = summarize_k(
            k=k,
            rojorhi_medians=medians["rojorhi"],
            native_medians=medians["native"],
            resamples=resamples,
            seed=seed,
        )
        summaries.append(summary)
        expected = json.loads(json.dumps(summary.to_dict()))
        for group, value in expected.items():
            fields = value if isinstance(value, dict) else {"": value}
            stored_group = stored.get(group)
            for name, recomputed in fields.items():
                statistic = f"{group}.{name}" if name else group
                if isinstance(value, dict):
                    held = stored_group.get(name) if isinstance(stored_group, dict) else None
                else:
                    held = stored_group
                if not _same(held, recomputed):
                    mismatches.append(
                        f"K = {k}, {statistic}: stored {held!r}, recomputed {recomputed!r}"
                    )
        # A stored group or field that a run does not write has no recomputation: name it too.
        for group, held_group in stored.items():
            if group not in expected:
                mismatches.append(f"K = {k}, {group}: stored {held_group!r}, recomputed absent")
            elif isinstance(expected[group], dict) and isinstance(held_group, dict):
                for name, held in held_group.items():
                    if name not in expected[group]:
                        mismatches.append(
                            f"K = {k}, {group}.{name}: stored {held!r}, recomputed absent"
                        )
    return summaries, mismatches


def _refuse_constant(name: str) -> Any:
    raise ValueError(f"{name} is not a JSON number")


def run_summarize(path: Path) -> int:
    """Print the figures a results file's raw samples give; fail if any stored figure differs."""
    try:
        text = path.read_text(encoding="utf-8")
        document = json.loads(text, parse_constant=_refuse_constant)
        summaries, mismatches = summarize_document(document)
    except (OSError, ValueError) as exc:
        print(f"error: cannot read {path} as a results file: {exc!r}", file=sys.stderr)
        return 1
    for summary in summaries:
        print(format_summary(summary))
    for line in mismatches:
        print(line, file=sys.stderr)
    if mismatches:
        count = len(mismatches)
        print(f"{path}: {count} stored figure(s) not equal to recomputed", file=sys.stderr)
        return 1
    print(f"{path}: every stored figure equals its recomputation")
    return 0


def parse_args(argv: Sequence[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=(
            "Run paired RojoRHI and native measurements of an indexed draw "
            "with a root block."
        )
    )
    parser.add_argument(
        "--executable",
        "--bin",
        dest="executable",
        type=Path,
        default=None,
        help="Path to the built RojoRHIMeasureIndexedDraw binary",
    )
    parser.add_argument(
        "--k",
        type=int,
        nargs="+",
        default=list(DEFAULT_K_VALUES),
        help="Draw counts K to time (default: 1000 10000)",
    )
    parser.add_argument(
        "--processes",
        type=int,
        default=DEFAULT_PROCESSES,
        help=f"Processes per arm per K (default and minimum: {MIN_PROCESSES})",
    )
    parser.add_argument(
        "--warmup",
        type=int,
        default=DEFAULT_WARMUP,
        help=f"Warm-up frames per process (default: {DEFAULT_WARMUP}, minimum: {MIN_WARMUP})",
    )
    parser.add_argument(
        "--frames",
        type=int,
        default=DEFAULT_FRAMES,
        help=f"Measured frames per process (default: {DEFAULT_FRAMES})",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify both arms' readback before timing and stop on any mismatch",
    )
    parser.add_argument(
        "--summarize",
        type=Path,
        default=None,
        metavar="FILE",
        help="Recompute a results file's figures from its raw samples; times nothing",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=DEFAULT_OUT,
        help=f"JSON file for raw samples and summaries (default: {DEFAULT_OUT})",
    )
    return parser.parse_args(argv)


def main(argv: Sequence[str] | None = None) -> int:
    args = parse_args(argv)
    repo_root = Path(__file__).resolve().parents[2]

    if args.summarize is not None:
        return run_summarize(args.summarize)

    if args.processes < MIN_PROCESSES:
        print(
            f"error: --processes must be at least {MIN_PROCESSES}",
            file=sys.stderr,
        )
        return 1
    if any(k < 1 for k in args.k):
        print("error: every --k value must be >= 1", file=sys.stderr)
        return 1
    if args.warmup < MIN_WARMUP:
        print(f"error: --warmup must be at least {MIN_WARMUP} when timing", file=sys.stderr)
        return 1
    if args.frames < 1:
        print("error: --frames must be >= 1", file=sys.stderr)
        return 1

    executable = args.executable if args.executable is not None else find_executable(repo_root)
    if executable is not None:
        executable = executable.resolve()
    if executable is None or not executable.is_file():
        print(
            "error: RojoRHIMeasureIndexedDraw binary not found; build with "
            "`xmake f -m release -y --rojorhi_measure=y && "
            "xmake build RojoRHIMeasureIndexedDraw` or provide --executable",
            file=sys.stderr,
        )
        return 1

    if args.check:
        if not run_checks(executable, args.k):
            return 1

    backend: str | None = None
    build: str | None = None
    gpu_name: str | None = None
    results_by_k: list[dict[str, Any]] = []
    summaries: list[Summary] = []

    for k in args.k:
        process_records: list[dict[str, Any]] = []
        rojorhi_medians: list[float] = []
        native_medians: list[float] = []

        for index in range(args.processes):
            # Interleave RojoRHI and native by process: R, N, R, N, ...
            try:
                rojorhi_payload = run_arm_process(
                    executable, "rojorhi", k, args.warmup, args.frames
                )
            except RuntimeError as exc:
                print(f"error: {exc}", file=sys.stderr)
                return 1

            rojorhi_build = str(rojorhi_payload.get("build", "")).strip().lower() or None
            if rojorhi_build == "debug":
                print(
                    "error: timing requires a Release build; this binary is a Debug build",
                    file=sys.stderr,
                )
                return 1

            try:
                native_payload = run_arm_process(
                    executable, "native", k, args.warmup, args.frames
                )
            except RuntimeError as exc:
                print(f"error: {exc}", file=sys.stderr)
                return 1

            for field in ("build", "d3d12Validation", "gpu"):
                rojorhi_value = rojorhi_payload.get(field)
                native_value = native_payload.get(field)
                if rojorhi_value != native_value:
                    print(
                        f"error: {field} mismatch (K = {k}, pair {index + 1}): "
                        f"rojorhi reported {rojorhi_value!r}, native reported {native_value!r}",
                        file=sys.stderr,
                    )
                    return 1

            build = build or rojorhi_build
            backend = backend or str(rojorhi_payload.get("backend", "")) or None
            gpu_name = gpu_name or str(rojorhi_payload.get("gpu", "")) or None

            r_samples = [float(x) for x in rojorhi_payload["cpuNs"]]
            n_samples = [float(x) for x in native_payload["cpuNs"]]
            r_med = median(r_samples)
            n_med = median(n_samples)
            rojorhi_medians.append(r_med)
            native_medians.append(n_med)
            process_records.append(
                {
                    "index": index,
                    "rojorhi": {"medianNs": r_med, "cpuNs": r_samples},
                    "native": {"medianNs": n_med, "cpuNs": n_samples},
                }
            )

        summary = summarize_k(
            k=k,
            rojorhi_medians=rojorhi_medians,
            native_medians=native_medians,
        )
        summaries.append(summary)
        results_by_k.append(
            {
                "k": k,
                "processes": process_records,
                "summary": summary.to_dict(),
            }
        )

    document: dict[str, Any] = {
        "workload": "indexed-draw-root-block",
        "driverTree": detect_tree(repo_root),
        "executable": {
            "path": recorded_executable_path(executable, repo_root),
            "sha256": file_sha256(executable),
            "build": build,
        },
        "backend": backend,
        "machine": detect_machine(gpu_name),
        "config": {
            "kValues": list(args.k),
            "processes": args.processes,
            "warmup": args.warmup,
            "frames": args.frames,
            "bootstrapResamples": BOOTSTRAP_RESAMPLES,
            "bootstrapSeed": BOOTSTRAP_SEED,
        },
        "results": results_by_k,
    }

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")

    for summary in summaries:
        print(format_summary(summary))
    print(f"wrote {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
