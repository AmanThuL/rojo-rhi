#!/usr/bin/env python3
"""Build and run the D3D12 test entries on this machine's GPU, then print one screen to photograph.

A machine that cannot push to the repository can still run RojoRHI's D3D12 tests from a release
tree and report them as a photograph of the screen. This command configures the tree for the
D3D12 backend on the hardware adapter and builds `RojoRHITests` twice: in Debug under GPU-based
validation, then in Release. Each time it runs the five entries `abi`, `contract`, `capture`,
`death` and `conformance` with the cases `xmake test` runs for them. The screen it prints names
the family of the GPU the contract cases ran on, each installed GPU's family and driver version, the pass,
skip and fail counts of each entry and build, and the names of the failed cases. It prints no machine name, user name or path, and in a
console it clears the window first and holds the screen until Enter, so no prompt shows a path
beside it. A Release build compiles the death cases out, so they skip there.

    python Tools/d3d12_report.py                 # xmake setup, both builds, every entry
    python Tools/d3d12_report.py --skip-setup    # when `xmake setup` has already run
    python Tools/d3d12_report.py -P RojoRHI      # a tree mounted inside another project
    python Tools/d3d12_report.py --show          # the last run's screen again, without running anything

Each entry's full Catch2 output stays under `build/d3d12-report/`. The guide is
docs/guides/d3d12-report.md.
"""

from __future__ import annotations

import argparse
import dataclasses
import json
import os
import re
import subprocess
import sys
import traceback
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path

# The Catch2 arguments each entry passes, as xmake/targets.lua's d3d12 branch declares them (a test checks they agree).
ENTRIES: dict[str, tuple[str, ...]] = {
    "abi": ("[abi]",),
    "contract": ("[contract]~[death]~[capture],[d3d12]~[death]~[capture]",),
    "capture": ("[capture]",),
    "death": ("[death]",),
    "conformance": ("[conformance]", "--order", "decl"),
}
# The builds, each a mode and a `--rojorhi_d3d12_debug` value.
BUILDS = (("Debug + GBV", "debug", "gbv"), ("Release", "release", "mode"))
# An entry that runs longer is stopped, with every process it started. Conformance under GPU-based validation takes
# 20 to 40 minutes on an RTX 3080 Ti and may take twice that on a slower GPU, so it alone gets 150 minutes.
TIMEOUT_SECONDS = 3600
LONG_TIMEOUT_SECONDS = 9000
LONG_ENTRY = (BUILDS[0][0], "conformance")
# Catch2 3's exit codes (catch_session.cpp): no case matched, and every case that ran skipped.
NO_TESTS_RAN = 2
ALL_SKIPPED = 4
FAMILIES = (
    (re.compile(r"(?i)\bAMD\b.*\bRadeon\b|\bRadeon\b"), "AMD Radeon"),
    (re.compile(r"(?i)\bNVIDIA\b"), "NVIDIA"),
    (re.compile(r"(?i)\bIntel\b"), "Intel"),
    (re.compile(r"(?i)\bQualcomm\b|\bAdreno\b"), "Qualcomm"),
)
DRIVER_VERSION = re.compile(r"\d{1,6}(?:\.\d{1,6}){1,4}")
# The line the contract case "the device names the adapter it was created on" prints to its process's output: a name
# that isn't empty and one of the kinds the case writes. Anything else names no adapter.
ADAPTER_LINE = re.compile(r"^rojorhi\.adapter: (\S[^;\r\n]*?); (integrated|discrete|software|unknown)[ \t\r]*$", re.M)
KINDS = {"integrated": "integrated", "discrete": "discrete", "software": "software", "unknown": "kind unknown"}
FAMILY_NAMES = {family for _, family in FAMILIES} | {"another vendor", "the basic render driver"}
# Every text a result's problem can hold, and the exit codes inside them, so a saved run carries no other text.
EXIT = r"(?:\d{1,3}|0x[0-9A-F]{8})"
PROBLEMS = re.compile(
    rf"setup failed|build failed|the command stopped|no case ran|no case ran \(exit {EXIT}\)|no report \(exit {EXIT}\)"
    rf"|report cut short|report cut short \(exit {EXIT}\)|exit {EXIT} with \d+ failed|exit {EXIT}, no case failed"
    rf"|stopped after \d+ min"
)
RELEASE = re.compile(r"\d+\.\d+\.\d+|unknown")
WIDTH = 78
MAX_FAILED_NAMES = 12


@dataclass
class EntryResult:
    passed: int = 0
    skipped: int = 0
    failed: int = 0
    expected: int = 0  # cases tagged `[!shouldfail]` that failed as Catch2 expected: the death harness's own checks
    failures: list[str] = field(default_factory=list)
    problem: str | None = None  # set when the entry gave no trustworthy result: a crash, a timeout, a failed build
    ran_on: list[str] = field(default_factory=list)  # the family of each adapter the entry's cases named

    def cell(self) -> str:
        if self.problem:
            return self.problem
        text = f"{self.passed} pass {self.skipped} skip {self.failed} fail"
        return text + (f" {self.expected} xfail" if self.expected else "")


def timeout_seconds(build: str, entry: str) -> int:
    return LONG_TIMEOUT_SECONDS if (build, entry) == LONG_ENTRY else TIMEOUT_SECONDS


def family_of(name: str) -> str | None:
    """The adapter's vendor family, or None for an adapter to leave out (the basic render driver)."""
    if re.search(r"(?i)\bBasic (?:Render|Display)\b", name):
        return None
    for pattern, family in FAMILIES:
        if pattern.search(name):
            return family
    return "another vendor"


def adapters() -> list[tuple[str, str]] | None:
    """Each GPU's family and driver version from Windows' video controller records, or None when the query failed."""
    query = ("[Console]::OutputEncoding = [System.Text.Encoding]::UTF8; "
             "Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, PNPDeviceID | ConvertTo-Json")
    try:
        done = subprocess.run(["powershell", "-NoProfile", "-Command", query], capture_output=True, encoding="utf-8",
                              errors="replace", timeout=60)
        records = json.loads(done.stdout) if done.stdout.strip() else []
    except (OSError, subprocess.TimeoutExpired, ValueError):
        return None
    if done.returncode != 0:
        return None
    return families(records if isinstance(records, list) else [records])


def families(records: list[dict]) -> list[tuple[str, str]]:
    """The family and driver version of each record that is a GPU. Only PCI devices count: a virtual or remote display
    (a ROOT or SWD device) is no GPU the tests can create a device on. A driver version that is not a dotted number,
    which is all Windows writes there, shows as unknown, so the field can carry nothing else to the screen."""
    found = []
    for record in records:
        if not isinstance(record, dict) or not str(record.get("PNPDeviceID") or "").upper().startswith("PCI\\"):
            continue
        family = family_of(str(record.get("Name") or ""))
        if family is not None:
            driver = str(record.get("DriverVersion") or "")
            found.append((family, driver if DRIVER_VERSION.fullmatch(driver) else "unknown"))
    return found


def parse_report(text: str) -> EntryResult:
    """Counts and failed case names from Catch2's XML report: one OverallResult per test case. A case Catch2 expects
    to fail (`[!shouldfail]`) and that fails is counted apart, as an xfail. A report without the run's closing totals is
    a run that stopped partway."""
    root = ET.fromstring(text)
    if root.find("OverallResultsCases") is None:
        return EntryResult(problem="report cut short")
    result = EntryResult()
    for case in root.iter("TestCase"):
        overall = case.find("OverallResult")
        if overall is None:
            continue
        name = case.get("name", "")
        if overall.get("success") != "true":
            result.failed += 1
            result.failures.append(name)
        elif int(overall.get("skips", "0") or 0) > 0:
            result.skipped += 1
        elif "[!shouldfail]" in case.get("tags", ""):
            result.expected += 1
        else:
            result.passed += 1
    return result


def judge(code: int, result: EntryResult) -> EntryResult:
    """The report checked against the process's exit code. Catch2 exits 0 when every case passed, with the number of
    failed assertions when some failed, and 4 when every case skipped; any other combination, a crash among them, is
    no result to count."""
    if result.problem:
        return result
    if result.passed + result.skipped + result.failed + result.expected == 0:
        return EntryResult(problem="no case ran" if code in (0, NO_TESTS_RAN) else f"no case ran (exit {exit_text(code)})")
    if result.failed:
        return result if 0 < code <= 255 else EntryResult(problem=f"exit {exit_text(code)} with {result.failed} failed")
    if code == 0 or (code == ALL_SKIPPED and result.passed + result.expected == 0):
        return result
    return EntryResult(problem=f"exit {exit_text(code)}, no case failed")


def exit_text(code: int) -> str:
    """A crash's NTSTATUS in hex, as Windows writes it; anything else in decimal."""
    return f"0x{code & 0xFFFFFFFF:08X}" if code < 0 or code > 255 else str(code)


def version(root: Path) -> str:
    header = (root / "Include" / "rojoRHI" / "RHI.h").read_text(encoding="utf-8", errors="replace")
    parts = [re.search(rf"#define ROJORHI_VERSION_{p} (\d+)", header) for p in ("MAJOR", "MINOR", "PATCH")]
    return ".".join(m.group(1) for m in parts) if all(parts) else "unknown"


def xmake(root: Path, args: list[str], log: Path) -> bool:
    with log.open("w", encoding="utf-8", errors="replace") as f:
        # `-P` follows the subcommand: after a target name, xmake reads it as a second target.
        command = ["xmake", args[0], "-P", str(root), *args[1:]]
        try:
            return subprocess.run(command, cwd=root, stdout=f, stderr=subprocess.STDOUT).returncode == 0
        except OSError as error:
            f.write(f"could not start xmake: {error}\n")
            return False


def kill_tree(process: subprocess.Popen) -> None:
    """Stop the process and every process it started: a death case waits on a child of its own."""
    subprocess.run(["taskkill", "/T", "/F", "/PID", str(process.pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    process.wait()


def run_entry(exe: Path, args: tuple[str, ...], out: Path, timeout: int) -> EntryResult:
    report, log, output = out.with_suffix(".xml"), out.with_suffix(".log"), out.with_suffix(".out")
    report.unlink(missing_ok=True)
    # Catch2 reads a narrow command line, so the reporter paths are relative to the executable's directory: both lie
    # under the tree's build directory, and the part between them is the ASCII this command names.
    xml_path, log_path = (os.path.relpath(p, exe.parent) for p in (report, log))
    command = [
        str(exe), *args, "--reporter", f"xml::out={xml_path}",
        "--reporter", f"console::out={log_path}::colour-mode=none",
    ]
    with output.open("wb") as sink:
        process = subprocess.Popen(command, cwd=exe.parent, stdout=sink, stderr=subprocess.STDOUT)
        try:
            code = process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            kill_tree(process)
            code = None
    # The adapter line is read whatever the result: a case that printed it before a later one hung still named it.
    result = EntryResult(problem=f"stopped after {timeout // 60} min") if code is None else read_result(code, report)
    result.ran_on = ran_on(output.read_text(encoding="utf-8", errors="replace"))
    return result


def read_result(code: int, report: Path) -> EntryResult:
    if not report.exists():
        return EntryResult(problem=f"no report (exit {exit_text(code)})")
    try:
        parsed = parse_report(report.read_text(encoding="utf-8", errors="replace"))
    except ET.ParseError:
        return EntryResult(problem=f"report cut short (exit {exit_text(code)})")
    return judge(code, parsed)


def ran_on(output: str) -> list[str]:
    """The family of each adapter a case named in the process's output, with its kind, in order and without repeats.
    Only the family reaches the screen, as for the installed GPUs."""
    found: list[str] = []
    for name, kind in ADAPTER_LINE.findall(output):
        family = f"{family_of(name) or 'the basic render driver'} ({KINDS[kind]})"
        if family not in found:
            found.append(family)
    return found


def screen(release: str, found_adapters: list[tuple[str, str]] | None, results: dict[str, dict[str, EntryResult]]) -> str:
    """The one screen: no machine name, user name or path."""
    lines = [f"RojoRHI {release}  D3D12 report", "=" * WIDTH]
    # Only the contract entry runs the case that names the adapter, so the line names what that entry saw, nothing more.
    for build in results:
        seen = results[build]["contract"].ran_on
        lines.append(f"{build}, contract cases' GPU: {' and '.join(seen) if seen else 'not observed'}")
    if found_adapters is None:
        lines.append("GPUs: Windows did not list them")
    elif not found_adapters:
        lines.append("GPUs: none listed")
    for family, driver in found_adapters or []:
        lines.append(f"GPU installed: {family}, driver {driver}")
    lines.append("")
    builds = list(results)
    lines.append(f"{'entry':<12}" + "".join(f"{b:<33}" for b in builds))
    for entry in ENTRIES:
        lines.append(f"{entry:<12}" + "".join(f"{results[b][entry].cell():<33}" for b in builds))
    failed = [(b, e, name) for b in builds for e in ENTRIES for name in results[b][e].failures]
    lines.append("")
    if not failed and not any(r.problem for b in builds for r in results[b].values()):
        lines.append("no failed case")
    for build, entry, name in failed[:MAX_FAILED_NAMES]:
        text = f"FAIL {build} {entry}: {name if shown(name) else 'a case whose name the screen leaves out'}"
        lines.append(text if len(text) <= WIDTH else text[: WIDTH - 3] + "...")
    if len(failed) > MAX_FAILED_NAMES:
        lines.append(f"... and {len(failed) - MAX_FAILED_NAMES} more failed cases")
    lines.append("=" * WIDTH)
    return "\n".join(line.rstrip() for line in lines)


def shown(name: str) -> bool:
    """Whether a case name can go on the screen: printable ASCII naming no drive or network path."""
    return name.isascii() and name.isprintable() and not re.search(r"[A-Za-z]:[\\/]|\\\\", name)


def every_entry(problem: str) -> dict[str, dict[str, EntryResult]]:
    return {label: {entry: EntryResult(problem=problem) for entry in ENTRIES} for label, _, _ in BUILDS}


def run(root: Path, out: Path, skip_setup: bool) -> dict[str, dict[str, EntryResult]]:
    if not skip_setup:
        print("xmake setup", flush=True)
        if not xmake(root, ["setup"], out / "setup.log"):
            return every_entry("setup failed")
    results: dict[str, dict[str, EntryResult]] = {}
    for label, mode, debug in BUILDS:
        print(f"{label}: configuring and building", flush=True)
        # The platform, architecture and build directory are given, so the executable is where this command looks,
        # whatever an earlier configure chose; one left by an earlier build is removed so a failed build can't reuse it.
        # xmake keeps an option a command does not name, and a forced-validation build leaves cases out of its entries.
        configure = ["f", "-p", "windows", "-a", "x64", "-o", str(root / "build"), "-m", mode, "-y", "--rojorhi_backend=d3d12",
                     "--rojorhi_d3d12_adapter=hardware", f"--rojorhi_d3d12_debug={debug}", "--rojorhi_force_validation=n"]
        exe = root / "build" / "windows" / "x64" / mode / "rojorhi-test" / "RojoRHITests.exe"
        exe.unlink(missing_ok=True)
        built = xmake(root, configure, out / f"{mode}-configure.log") and xmake(root, ["build", "RojoRHITests"], out / f"{mode}-build.log")
        results[label] = {}
        for entry, args in ENTRIES.items():
            if not built or not exe.exists():
                results[label][entry] = EntryResult(problem="build failed")
                continue
            print(f"{label}: {entry}", flush=True)
            results[label][entry] = run_entry(exe, args, out / f"{mode}-{entry}", timeout_seconds(label, entry))
    return results


def show(report: str) -> None:
    """In a console, clear the window first and hold the screen until Enter, so neither the command line above it nor
    the prompt after it shows a path in the photograph."""
    interactive = sys.stdin.isatty() and sys.stdout.isatty()
    if interactive:
        import ctypes

        ctypes.windll.kernel32.SetConsoleTitleW("RojoRHI D3D12 report")
        subprocess.run(["cmd", "/c", "cls"])
    print(report if interactive else "\n" * 3 + report, flush=True)
    if interactive:
        try:
            input("photograph the screen, then press Enter")
        except EOFError:
            pass
        subprocess.run(["cmd", "/c", "cls"])


def save(path: Path, release: str, found_adapters: list[tuple[str, str]] | None,
         results: dict[str, dict[str, EntryResult]]) -> None:
    """What the screen is rendered from, for `--show` to render it again. It replaces the last run's file only once it is
    whole, so a run stopped partway leaves the last finished one to show."""
    data = {"release": release, "adapters": found_adapters,
            "results": {b: {e: dataclasses.asdict(r) for e, r in entries.items()} for b, entries in results.items()}}
    partial = path.with_suffix(".json.partial")
    partial.write_text(json.dumps(data, indent=1) + "\n", encoding="utf-8")
    os.replace(partial, path)


def load(path: Path) -> tuple[str, list[tuple[str, str]] | None, dict[str, dict[str, EntryResult]]]:
    """A saved run, checked to hold every build and entry and only the values a run writes: the screen shows the file
    without the checks a live run applies, so a file edited or left by another version is refused, never shown."""
    data = json.loads(path.read_text(encoding="utf-8"))

    def need(ok: bool) -> None:
        if not ok:
            raise ValueError("not a saved D3D12 report run")

    need(isinstance(data, dict) and set(data) == {"release", "adapters", "results"})
    need(isinstance(data["release"], str) and RELEASE.fullmatch(data["release"]) is not None)
    found = data["adapters"]
    need(found is None or isinstance(found, list))
    for item in found or []:
        need(isinstance(item, list) and len(item) == 2 and all(isinstance(x, str) for x in item))
        need(item[0] in FAMILY_NAMES - {"the basic render driver"})
        need(item[1] == "unknown" or DRIVER_VERSION.fullmatch(item[1]) is not None)
    saved = data["results"]
    need(isinstance(saved, dict) and list(saved) == [label for label, _, _ in BUILDS])
    fields = {f.name for f in dataclasses.fields(EntryResult)}
    ran_on_text = re.compile(rf"(?:{'|'.join(map(re.escape, FAMILY_NAMES))}) \((?:{'|'.join(KINDS.values())})\)")
    results: dict[str, dict[str, EntryResult]] = {}
    for label, entries in saved.items():
        need(isinstance(entries, dict) and list(entries) == list(ENTRIES))
        results[label] = {}
        for entry, r in entries.items():
            need(isinstance(r, dict) and set(r) == fields)
            need(all(type(r[k]) is int and r[k] >= 0 for k in ("passed", "skipped", "failed", "expected")))
            need(isinstance(r["failures"], list) and all(isinstance(n, str) for n in r["failures"]))
            need(len(r["failures"]) == r["failed"])
            need(r["problem"] is None or (isinstance(r["problem"], str) and PROBLEMS.fullmatch(r["problem"]) is not None))
            need(isinstance(r["ran_on"], list) and all(isinstance(x, str) and ran_on_text.fullmatch(x) for x in r["ran_on"]))
            results[label][entry] = EntryResult(**r)
    return data["release"], None if found is None else [tuple(a) for a in found], results


def failing(results: dict[str, dict[str, EntryResult]]) -> bool:
    return any(r.failed or r.problem for build in results.values() for r in build.values())


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("-P", "--project", default=".", help="the RojoRHI tree (default: the current directory)")
    parser.add_argument("--skip-setup", action="store_true", help="leave out `xmake setup`")
    parser.add_argument("--show", action="store_true", help="show the last run's screen again and run nothing")
    args = parser.parse_args()
    if sys.platform != "win32":
        print("the D3D12 report runs on Windows only", file=sys.stderr)
        return 2
    root = Path(args.project).resolve()
    out = root / "build" / "d3d12-report"
    if args.show:
        try:
            release, found, results = load(out / "results.json")
        except (OSError, ValueError, KeyError, TypeError):
            print("no finished run to show: run the report first", file=sys.stderr)
            return 2
        show(screen(release, found, results))
        return 1 if failing(results) else 0
    out.mkdir(parents=True, exist_ok=True)
    # results.json stays until this run's replaces it, for `--show`.
    for name in ("report.txt", "error.txt"):
        (out / name).unlink(missing_ok=True)
    try:
        results = run(root, out, args.skip_setup)
    except Exception:
        # A traceback names paths, so it stays in the log; the screen says only that the command stopped.
        (out / "error.txt").write_text(traceback.format_exc(), encoding="utf-8")
        results = every_entry("the command stopped")
    release, found = version(root), adapters()
    report = screen(release, found, results)
    save(out / "results.json", release, found, results)
    (out / "report.txt").write_text(report + "\n", encoding="utf-8")
    show(report)
    return 1 if failing(results) else 0


if __name__ == "__main__":
    sys.exit(main())
