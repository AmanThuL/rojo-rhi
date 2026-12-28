#!/usr/bin/env python3
"""Package a consumer's Slang entry files into RojoRHI shader libraries, without xmake.

  python3 Tools/package_shaders.py --slangc PATH --module-dir DIR [-I DIR]... [--precise NAME]...
      [--target {null,vulkan,d3d12,metal4,vulkan-sets}]... --out DIR ENTRY.slang...

The libraries are the ones the xmake rule `rojorhi.slang` (xmake/slang.lua) writes, byte for byte for the
same inputs, by the same compiler commands and `Tools/shader_library.py` invocations, in the same order:

  <name>.nulllib, <name>.vklib    the Null and Vulkan libraries (the default targets)
  <name>.d3d12lib                 the D3D12 library, only for --target d3d12
  <name>.metal4lib                the Metal 4 library, only for --target metal4
  <name>.sets.vklib               the Vulkan library of the `sets` build, only for --target vulkan-sets

Naming vulkan or vulkan-sets, as the default does, asks for a Vulkan library, so an entry that one refuses fails
the run.

Besides them, --out holds what the rule keeps beside its libraries: <name>.metal and <name>.metal.json (the
MSL and the reflection every library reads), <name>.spv, <name>.<entry>.spv for each entry of a file of
several, and <name>.dxil, or <name>.<entry>.dxil for a file of several, for d3d12, <name>.metallib, the
compiled Metal library the .metal4lib carries, for metal4, and <name>.sets.spv, with <name>.<entry>.sets.spv
for each entry of a file of several, for vulkan-sets.

--target vulkan-sets packages for a Vulkan backend built with `--rojorhi_vulkan_binding=sets`, which loads
<name>.sets.vklib: each module is compiled for the sets lowering and checked by Tools/check_spirv_sets.py, as the
rule does in that build. `sets` is the binding of an Android build and a test configuration elsewhere, in
neither a supported capability, so the target is not among the default ones.

--module-dir holds RojoRHI.slang, whose ABI version stamps each library, and is the first -I directory,
before each -I in order. --precise NAME names an entry file, by its basename without the extension, whose
compiles keep every multiply and add rounded (as `slang.precise_files` does). Every run rebuilds every
output it writes and leaves the rest of --out, such as an earlier run's other targets, alone.
Paths reach slangc and shader_library.py as given on the command line, and the working directory is the
caller's, as xmake runs the rule's tools from the project root. --slangc, the program to run, is run from that
directory and never looked up on PATH: on Windows it is made absolute against it first; elsewhere it stays
relative, a bare name gaining `./`.

--target metal4 needs a macOS host with the Metal toolchain (`xcrun -f metal` finds it; `xcodebuild
-downloadComponent MetalToolchain` installs it) and is refused on any other host, as the rule skips its
metallibs there. Its .metal4lib equals the rule's byte for byte, as every target's library does.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections.abc import Callable, Sequence
from pathlib import Path
from typing import NamedTuple

if __package__:
    from . import shader_library
else:
    _tools_dir = str(Path(__file__).resolve().parent)
    if sys.path[:1] != [_tools_dir]:
        sys.path.insert(0, _tools_dir)
    import shader_library  # type: ignore[import-not-found,no-redef]


DEFAULT_TARGETS = ("null", "vulkan")
TARGETS = ("null", "vulkan", "d3d12", "metal4", "vulkan-sets")
DEFAULT_METAL_SDK = "macosx"
DEFAULT_METAL_MIN_VERSION = "26.0"
METAL_MIN_FLAGS = {
    "macosx": "-mmacosx-version-min",
    "iphoneos": "-miphoneos-version-min",
    "iphonesimulator": "-mios-simulator-version-min",
}
METAL_SDKS = tuple(METAL_MIN_FLAGS)
METAL_MIN_VERSION = re.compile(r"\d+\.\d+(?:\.\d+)?")
METAL_FLAGS = ["-sdk", DEFAULT_METAL_SDK, "metal", "-std=metal4.0", f"-mmacosx-version-min={DEFAULT_METAL_MIN_VERSION}"]
METAL_PRECISE_FLAGS = ["-fno-fast-math", "-ffp-contract=off"]
# shader_library.py's REFUSED_STATUS: a Vulkan library it refuses for a 16-bit stage input or output.
REFUSED_STATUS = 3
WITHOUT_VULKAN = (
    "to package without a Vulkan library, name the other targets with --target, once for each, as in --target null\n"
)
SPIRV_FLAGS = ["-fvk-use-scalar-layout", "-fvk-use-entrypoint-name", "-capability", "spvDescriptorHeapEXT"]
SPIRV_SETS_FLAGS = ["-fvk-use-scalar-layout", "-fvk-use-entrypoint-name"]
LIBRARY_TOOL = Path(__file__).resolve().with_name("shader_library.py")
# The rule runs it on each .metal right after slangc: a file whose entries would not each get their lane inputs is
# compiled again, one entry at a time, and joined.
WAVES_TOOL = Path(__file__).resolve().with_name("metal_wave_entries.py")
# The rule runs it on each .metal next: the .metal kept beside the libraries is the rewritten one,
# and a writable [[buffer(N)]] parameter fails here as it fails there.
READONLY_TOOL = Path(__file__).resolve().with_name("metal_readonly_buffers.py")
# The rule runs it on each module of the sets lowering right after slangc; a module that fails is not packaged.
SETS_TOOL = Path(__file__).resolve().with_name("check_spirv_sets.py")
ATTRIBUTE = re.compile(r"\[\s*shader\s*\(\s*\"([A-Za-z0-9]+)\"\s*\)\s*\]")
DECLARED_NAME = re.compile(r"\S\s+([A-Za-z_][A-Za-z0-9_]*)\s*$")
PROBE_SOURCE = '[shader("compute")]\n[numthreads(1, 1, 1)]\nvoid probeMain() {}\n'


class PackageError(Exception):
    """An input or a tool run that stops the packaging."""


class Entry(NamedTuple):
    name: str
    stage: str


class Result(NamedTuple):
    returncode: int
    stderr: str


Runner = Callable[[Sequence[str]], Result]


def run_process(argv: Sequence[str]) -> Result:
    try:
        completed = subprocess.run(
            list(argv), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, encoding="utf-8", errors="replace"
        )
    except OSError as error:
        raise PackageError(f"cannot run {argv[0]}: {error}") from error
    return Result(completed.returncode, completed.stderr)


def skip_brackets(text: str, start: int) -> int | None:
    """The index after the bracket group that follows whitespace at `start`, or None when none does."""
    index = start
    while index < len(text) and text[index].isspace():
        index += 1
    if index >= len(text) or text[index] != "[":
        return None
    depth = 0
    for position in range(index, len(text)):
        if text[position] == "[":
            depth += 1
        elif text[position] == "]":
            depth -= 1
            if depth == 0:
                return position + 1
    return None


def entry_points(text: str, source: str) -> list[Entry]:
    """The [shader("stage")] entries of a source text, as the rule reads them, comments removed first."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    text = re.sub(r"//[^\n]*", "", text)
    entries: list[Entry] = []
    init = 0
    while True:
        attribute = ATTRIBUTE.search(text, init)
        if attribute is None:
            break
        stage = attribute.group(1)
        tail = attribute.end()
        while (after := skip_brackets(text, tail)) is not None:
            tail = after
        end = re.compile(r"[^(;{}]*\(").match(text, tail)
        declared = DECLARED_NAME.search(text[tail : end.end() - 1]) if end else None
        if declared is None:
            raise PackageError(
                f"no function declaration (return type, name, `(`) follows the [shader(\"{stage}\")] attribute in {source}"
            )
        entries.append(Entry(declared.group(1), stage))
        init = attribute.end()
    return entries


def include_args(module_dir: str, include_dirs: Sequence[str]) -> list[str]:
    result = ["-I", module_dir]
    for directory in include_dirs:
        result += ["-I", directory]
    return result


def msl_flags_argv(slangc: str, base: list[str]) -> list[str]:
    return [slangc, *base, "-D", "ROJORHI_TARGET_METAL", "-target", "metal", "-warnings-as-errors", "40100"]


def msl_argv(slangc: str, base: list[str], reflection: str, msl: str) -> list[str]:
    return [*msl_flags_argv(slangc, base), "-reflection-json", reflection, "-o", msl]


def spirv_argv(slangc: str, base: list[str], spv: str, entry: Entry | None = None) -> list[str]:
    selected = ["-entry", entry.name, "-stage", entry.stage] if entry else []
    return [slangc, *base, "-D", "ROJORHI_TARGET_SPIRV", "-target", "spirv", *selected, *SPIRV_FLAGS, "-o", spv]


def spirv_sets_argv(slangc: str, base: list[str], spv: str, entry: Entry | None = None) -> list[str]:
    selected = ["-entry", entry.name, "-stage", entry.stage] if entry else []
    head = [slangc, *base, "-D", "ROJORHI_TARGET_SPIRV_SETS", "-target", "spirv"]
    return [*head, *selected, *SPIRV_SETS_FLAGS, "-o", spv]


def dxil_argv(slangc: str, base: list[str], entry: Entry, dxil: str, precise: bool, wave: bool = False) -> list[str]:
    # DXC (v1.9.2607) copies wave ops across divergent branches unless compiled with -Od; -O0 makes Slang
    # pass -Od to DXC (-Xdxc -Od alone is overridden by Slang's default -O1). Remove when a pinned DXC fixes it.
    dxc_args = ["-O0"] if wave else []
    if precise:
        dxc_args += ["-Xdxc", "-Gis"]
    return [slangc, *base, "-D", "ROJORHI_TARGET_HLSL", "-target", "dxil", "-profile", "sm_6_6",
            "-entry", entry.name, "-stage", entry.stage, "-o", dxil, *dxc_args]  # fmt: skip


def probe_argv(slangc: str, probe: str, output: str) -> list[str]:
    return [slangc, probe, "-D", "ROJORHI_TARGET_HLSL", "-target", "dxil", "-entry", "probeMain",
            "-stage", "compute", "-o", output]  # fmt: skip


def library_argv(python: str, tool: str, library_format: str, module: str, reflection: str, spv: str,
                 pairs: list[str], out: str, msl: str | None = None) -> list[str]:  # fmt: skip
    head = [python, tool, "--format", library_format, "--module", module, "--reflection", reflection, "--spirv", spv]
    return [*head, *(["--msl", msl] if msl else []), *pairs, "--out", out]


def metal_flags(sdk: str = DEFAULT_METAL_SDK, min_version: str = DEFAULT_METAL_MIN_VERSION) -> list[str]:
    if sdk not in METAL_MIN_FLAGS:
        raise PackageError(f"--metal-sdk '{sdk}' is not one of {', '.join(METAL_SDKS)}")
    if not METAL_MIN_VERSION.fullmatch(min_version):
        raise PackageError(f"--metal-min-version '{min_version}' is not a version such as 26.0")
    return ["-sdk", sdk, "metal", "-std=metal4.0", f"{METAL_MIN_FLAGS[sdk]}={min_version}"]


def metallib_argv(msl: str, metallib: str, precise: bool, *, metal_sdk: str = DEFAULT_METAL_SDK,
                  metal_min_version: str = DEFAULT_METAL_MIN_VERSION) -> list[str]:  # fmt: skip
    return ["xcrun", *metal_flags(metal_sdk, metal_min_version), *(METAL_PRECISE_FLAGS if precise else []),
            "-o", metallib, msl]  # fmt: skip


def metal4_library_argv(python: str, tool: str, module: str, reflection: str, spv: str, msl: str,
                        metallib: str, out: str) -> list[str]:  # fmt: skip
    return [python, tool, "--module", module, "--reflection", reflection, "--spirv", spv, "--msl", msl,
            "--metallib", metallib, "--out", out]  # fmt: skip


def run_checked(run: Runner, label: str, argv: Sequence[str]) -> str:
    result = run(argv)
    if result.returncode != 0:
        hint = WITHOUT_VULKAN if label == "shader_library" and result.returncode == REFUSED_STATUS else ""
        raise PackageError(f"{label} failed for {' '.join(argv)}\n{result.stderr}{hint}")
    return result.stderr


def check_dxil(run: Runner, slangc: str) -> None:
    """The rule's probe: one known-good DXIL compile, so a slangc without a DXC fails before any shader."""
    with tempfile.TemporaryDirectory(prefix="rojorhi-probe-") as scratch:
        probe = str(Path(scratch) / "DxilProbe.slang")
        Path(probe).write_text(PROBE_SOURCE)
        result = run(probe_argv(slangc, probe, str(Path(scratch) / "DxilProbe.dxil")))
    if result.returncode != 0:
        lines = [line for line in result.stderr.splitlines() if line.strip()]
        reason = next((line for line in lines if "failed to load" in line), lines[0] if lines else "unknown")
        raise PackageError(
            f"the DXIL probe compile failed ({reason}); a d3d12 target requires DXIL; "
            "place the pinned DXC beside slangc (xmake setup does)"
        )


def check_metal(run: Runner, host: str | None = None) -> None:
    """The rule's `has_metal`: a macOS host where `xcrun -f metal` succeeds. A metal4 target that fails it is refused.

    The host defaults to `sys.platform` read at the call, not at definition, so a test can patch it.
    """
    if (sys.platform if host is None else host) != "darwin":
        raise PackageError("a metal4 target requires a macOS host: the host is not macOS")
    try:
        result = run(["xcrun", "-f", "metal"])
    except PackageError:
        result = Result(1, "")
    if result.returncode != 0:
        raise PackageError(
            "a metal4 target requires the Metal toolchain: `xcrun -f metal` found no Metal toolchain "
            "(`xcodebuild -downloadComponent MetalToolchain` installs it)"
        )


def sets_modules(name: str, entries: Sequence[Entry]) -> list[str]:
    """The sets lowering's modules of a file, as sets_names of xmake/slang.lua names them."""
    per_entry = [f"{name}.{entry.name}.sets.spv" for entry in entries] if len(entries) > 1 else []
    return [f"{name}.sets.spv", *per_entry]


def file_outputs(name: str, entries: Sequence[Entry], sets: bool = False) -> list[str]:
    """Every name an entry file writes, as dxil_names, spirv_names and, with `sets`, sets_names of xmake/slang.lua
    give them."""
    outputs = [
        f"{name}.{extension}"
        for extension in ("metal", "metal.json", "spv", "vklib", "nulllib", "d3d12lib", "metallib", "metal4lib")
    ]
    if len(entries) == 1:
        outputs.append(f"{name}.dxil")
    else:
        outputs += [f"{name}.{entry.name}.spv" for entry in entries]
        outputs += [f"{name}.{entry.name}.dxil" for entry in entries]
    if sets:
        outputs += [*sets_modules(name, entries), f"{name}.sets.vklib"]
    return outputs


def run_outputs(name: str, entries: Sequence[Entry], targets: Sequence[str]) -> list[str]:
    """The names one run writes for a file: the MSL, reflection and SPIR-V always, then each target's own."""
    outputs = [f"{name}.metal", f"{name}.metal.json", f"{name}.spv"]
    if "vulkan" in targets or "null" in targets:
        if len(entries) > 1:
            outputs += [f"{name}.{entry.name}.spv" for entry in entries]
        for suffix, target in (("vklib", "vulkan"), ("nulllib", "null")):
            if target in targets:
                outputs.append(f"{name}.{suffix}")
    if "d3d12" in targets:
        outputs += [f"{name}.dxil"] if len(entries) == 1 else [f"{name}.{entry.name}.dxil" for entry in entries]
        outputs.append(f"{name}.d3d12lib")
    if "metal4" in targets:
        outputs += [f"{name}.metallib", f"{name}.metal4lib"]
    if "vulkan-sets" in targets:
        outputs += [*sets_modules(name, entries), f"{name}.sets.vklib"]
    return outputs


def check_sources(sources: Sequence[str], precise: Sequence[str], sets: bool = False) -> dict[str, list[Entry]]:
    """The entries of each source, after the rule's refusals: shared basenames, no entry, unknown precise name."""
    owners: dict[str, str] = {}
    entries_of: dict[str, list[Entry]] = {}
    for source in sources:
        name = Path(source).stem
        if name.lower() in owners:
            raise PackageError(f"'{owners[name.lower()]}' and '{source}' share output basename '{name}'")
        owners[name.lower()] = source
    for source in sources:
        try:
            text = Path(source).read_text(encoding="utf-8", errors="replace")
        except OSError as error:
            raise PackageError(f"cannot read {source}: {error}") from error
        entries_of[source] = entry_points(text, source)
        if not entries_of[source]:
            raise PackageError(
                f'{source} declares no [shader("...")] entry point; pass only entry files and reach shared '
                "modules through -I"
            )
    names = {Path(source).stem for source in sources}
    for name in precise:
        if name not in names:
            raise PackageError(f"--precise names '{name}', which is not one of the entry files")
    writers: dict[str, str] = {}
    for source in sources:
        for output in file_outputs(Path(source).stem, entries_of[source], sets):
            key = output.lower()
            if key in writers:
                raise PackageError(f"{writers[key]} and {source} both write {output}")
            writers[key] = source
    return entries_of


def package_file(source: str, entries: list[Entry], *, slangc: str, module: str, out: Path, includes: list[str],
                 precise: bool, targets: Sequence[str], run: Runner, python: str = sys.executable,
                 tool: str = str(LIBRARY_TOOL), readonly_tool: str = str(READONLY_TOOL),
                 sets_tool: str = str(SETS_TOOL), waves_tool: str = str(WAVES_TOOL),
                 metal_sdk: str = DEFAULT_METAL_SDK,
                 metal_min_version: str = DEFAULT_METAL_MIN_VERSION) -> None:  # fmt: skip
    """Compiles one entry file and packages its libraries, the rule's commands in the rule's order."""
    name = Path(source).stem
    base = [source, *includes, *(["-fp-mode", "precise"] if precise else [])]

    def output(file: str) -> str:
        return str(out / file)

    def clear() -> None:
        for file in run_outputs(name, entries, targets):
            (out / file).unlink(missing_ok=True)

    def slang(label: str, argv: list[str]) -> None:
        warnings = run_checked(run, label, argv)
        if warnings.strip():
            print(warnings, end="" if warnings.endswith("\n") else "\n", file=sys.stderr)

    # Nothing of an earlier run stays beside what this run writes, and a failure leaves none of it; outputs of
    # a target this run does not build are left alone.
    clear()
    try:
        msl, reflection, spv = output(f"{name}.metal"), output(f"{name}.metal.json"), output(f"{name}.spv")
        slang("slangc", msl_argv(slangc, base, reflection, msl))
        waves_argv = [python, waves_tool, msl, reflection, "--", *msl_flags_argv(slangc, base)]
        slang("metal_wave_entries", waves_argv)
        slang("metal_readonly_buffers", [python, readonly_tool, msl])
        slang("slangc", spirv_argv(slangc, base, spv))
        pairs: list[str] = []
        if "vulkan" in targets or "null" in targets:
            for entry in entries:
                module_file = spv if len(entries) == 1 else output(f"{name}.{entry.name}.spv")
                if len(entries) > 1:
                    slang("slangc", spirv_argv(slangc, base, module_file, entry))
                pairs += ["--spirv-entry", f"{entry.name}={module_file}"]
        sets_spv, sets_pairs = output(f"{name}.sets.spv"), []
        if "vulkan-sets" in targets:

            def sets_module(module_file: str, entry: Entry | None = None) -> None:
                slang("slangc", spirv_sets_argv(slangc, base, module_file, entry))
                slang("check_spirv_sets", [python, sets_tool, module_file])

            sets_module(sets_spv)
            for entry in entries:
                module_file = sets_spv if len(entries) == 1 else output(f"{name}.{entry.name}.sets.spv")
                if len(entries) > 1:
                    sets_module(module_file, entry)
                sets_pairs += ["--spirv-entry", f"{entry.name}={module_file}"]
        if "vulkan" in targets:
            library = output(f"{name}.vklib")
            slang("shader_library", library_argv(python, tool, "vulkan", module, reflection, spv, pairs, library, msl))
        if "vulkan-sets" in targets:
            library = output(f"{name}.sets.vklib")
            slang("shader_library",
                  library_argv(python, tool, "vulkan-sets", module, reflection, sets_spv, sets_pairs, library, msl))
        if "null" in targets:
            library = output(f"{name}.nulllib")
            slang("shader_library", library_argv(python, tool, "null", module, reflection, spv, pairs, library, msl))
        if "metal4" in targets:
            # Keep the rule's name, <name>.metallib: the Metal compiler derives the metallib's UUID from its
            # inputs, the output's basename included, so another name changes the bytes and breaks the identity.
            metallib, library = output(f"{name}.metallib"), output(f"{name}.metal4lib")
            slang("metal", metallib_argv(msl, metallib, precise, metal_sdk=metal_sdk,
                                         metal_min_version=metal_min_version))  # fmt: skip
            slang("shader_library", metal4_library_argv(python, tool, module, reflection, spv, msl, metallib, library))
        if "d3d12" in targets:
            dxil_pairs: list[str] = []
            for entry in entries:
                dxil_name = f"{name}.dxil" if len(entries) == 1 else f"{name}.{entry.name}.dxil"
                dxil = output(dxil_name)
                if entry.stage == "compute":
                    # Stage each pass in a unique temporary directory inside --out under the ordinary .dxil
                    # basename so the final path only ever holds the validated output, os.replace stays on the
                    # same filesystem, and no pre-existing name in --out is touched.
                    staging_dir = Path(tempfile.mkdtemp(prefix=".rojorhi-dxil-", dir=out))
                    staged = str(staging_dir / dxil_name)
                    try:
                        slang("slangc", dxil_argv(slangc, base, entry, staged, precise))
                        # Something the optimizer removed entirely cannot be copied, so deciding from the optimized
                        # build is sound.
                        try:
                            uses_waves = shader_library.dxil_file_uses_wave_ops(entry.name, Path(staged))
                        except shader_library.LibraryError as error:
                            raise PackageError(str(error)) from error
                        if uses_waves:
                            Path(staged).unlink(missing_ok=True)
                            slang("slangc", dxil_argv(slangc, base, entry, staged, precise, wave=True))
                            try:
                                unopt_waves = shader_library.dxil_file_uses_wave_ops(entry.name, Path(staged))
                            except shader_library.LibraryError as error:
                                raise PackageError(str(error)) from error
                            if unopt_waves != uses_waves:
                                raise PackageError(
                                    f"{dxil}: the -O0 DXIL of compute entry '{entry.name}' disagrees with the "
                                    f"optimized pass on D3D_SHADER_REQUIRES_WAVE_OPS "
                                    f"(optimized={uses_waves}, -O0={unopt_waves})"
                                )
                        os.replace(staged, dxil)
                    finally:
                        shutil.rmtree(staging_dir, ignore_errors=True)
                else:
                    slang("slangc", dxil_argv(slangc, base, entry, dxil, precise))
                dxil_pairs += ["--dxil", f"{entry.name}={dxil}"]
            library = output(f"{name}.d3d12lib")
            slang("shader_library",
                  library_argv(python, tool, "d3d12", module, reflection, spv, dxil_pairs, library, msl))
    except BaseException:
        clear()
        raise


def package(slangc: str, module_dir: str, include_dirs: Sequence[str], precise: Sequence[str], targets: Sequence[str],
            out: Path, sources: Sequence[str], run: Runner = run_process, *,
            metal_sdk: str = DEFAULT_METAL_SDK,
            metal_min_version: str = DEFAULT_METAL_MIN_VERSION) -> None:  # fmt: skip
    module = str(Path(module_dir) / "RojoRHI.slang")
    if sys.platform == "win32":
        # Under NoDefaultCurrentDirectoryInExePath, Windows searches for a name without a backslash, such as
        # bin/slangc.exe, and leaves this directory out of the search.
        slangc = str(Path(slangc).absolute())
    elif not os.path.dirname(slangc):
        # A bare name would be looked up on PATH. It stays relative: an absolute path needs search permission on
        # every directory above this one, which the process may not have.
        slangc = os.path.join(".", slangc)
    if not Path(slangc).is_file():
        raise PackageError(f"{slangc} is missing")
    if not Path(module).is_file():
        raise PackageError(f"{module} is missing")
    for directory in include_dirs:
        if not Path(directory).is_dir():
            raise PackageError(f"-I '{directory}' is not an existing directory")
    sources = sorted(sources)
    entries_of = check_sources(sources, precise, "vulkan-sets" in targets)
    if "metal4" in targets:  # the rule's probe order: Metal first, so a refused host runs and writes nothing
        metal_flags(metal_sdk, metal_min_version)
        check_metal(run)
    if "d3d12" in targets:
        check_dxil(run, slangc)
    out.mkdir(parents=True, exist_ok=True)
    includes = include_args(module_dir, include_dirs)
    for source in sources:
        package_file(source, entries_of[source], slangc=slangc, module=module, out=out, includes=includes,
                     precise=Path(source).stem in precise, targets=targets, run=run,
                     metal_sdk=metal_sdk, metal_min_version=metal_min_version)  # fmt: skip


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--slangc", required=True, help="the Slang compiler")
    parser.add_argument("--module-dir", required=True, help="directory holding RojoRHI.slang, the first -I")
    parser.add_argument("-I", dest="include_dirs", action="append", default=[], metavar="DIR", help="include directory")
    parser.add_argument("--precise", action="append", default=[], metavar="NAME", help="entry file kept precise")
    parser.add_argument(
        "--target", action="append", default=[], metavar="{null,vulkan,d3d12,metal4,vulkan-sets}",
        help="library to write, once for each (default: null and vulkan); vulkan-sets is for the `sets` build, "
        "Android's binding and a test configuration elsewhere; with vulkan, as by default, an entry that a Vulkan "
        "library refuses fails the run",
    )  # fmt: skip
    parser.add_argument(
        "--metal-sdk", default=DEFAULT_METAL_SDK, metavar="{macosx,iphoneos,iphonesimulator}",
        help=f"Metal SDK for --target metal4 (default: {DEFAULT_METAL_SDK})",
    )
    parser.add_argument(
        "--metal-min-version", default=DEFAULT_METAL_MIN_VERSION, metavar="MAJOR.MINOR",
        help=f"minimum OS version for --target metal4 (default: {DEFAULT_METAL_MIN_VERSION})",
    )
    parser.add_argument("--out", required=True, type=Path, help="directory to write to")
    parser.add_argument("entries", nargs="+", metavar="ENTRY.slang", help="entry files")
    args = parser.parse_args(argv)
    for target in args.target:
        if target not in TARGETS:
            parser.error(f"--target '{target}' is not one of {', '.join(TARGETS)}")
    if args.metal_sdk not in METAL_SDKS:
        parser.error(f"--metal-sdk '{args.metal_sdk}' is not one of {', '.join(METAL_SDKS)}")
    if not METAL_MIN_VERSION.fullmatch(args.metal_min_version):
        parser.error(f"--metal-min-version '{args.metal_min_version}' is not a version such as 26.0")
    targets = tuple(dict.fromkeys(args.target)) or DEFAULT_TARGETS
    try:
        package(args.slangc, args.module_dir, args.include_dirs, args.precise, targets, args.out, args.entries,
                run_process, metal_sdk=args.metal_sdk, metal_min_version=args.metal_min_version)  # fmt: skip
    except (PackageError, OSError) as error:
        print(f"package_shaders: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
