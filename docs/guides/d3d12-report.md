# The D3D12 report: one screen from another GPU

**Status**: Accepted

`Tools/d3d12_report.py` runs RojoRHI's D3D12 tests on a Windows machine's GPU from a release tree
and prints one screen of results, sized to fit a single photograph. It is for a machine that can
download the release but cannot send anything back, so its results reach the maintainers as a
photograph. The screen names the vendor family of the GPU the contract cases ran on, and each
installed GPU's family and driver version, and nothing else about the machine: no machine name,
user name or path.

A photographed report is an informal check that finds defects. It is not the conformance run that
the project records for a GPU, and a photograph changes no line of the README's platform table.

## The machine

- Windows 11 x64, build 22000 or later.
- A GPU at feature level 12_2 with shader model 6.6, resource binding tier 3 and enhanced
  barriers: `createDevice` refuses one below that floor and names what is missing (chapter 01 of
  the [API reference](../spec/00-conventions.md)). Install the GPU vendor's current driver.
- Visual Studio 2026 with the C++ desktop workload, [xmake](https://xmake.io), Python 3 and Git on
  `PATH`: `xmake setup` fetches Dear ImGui with Git.
- The Windows optional feature Graphics Tools, which the debug layer and GPU-based validation
  need. Install it from an elevated prompt:
  `dism /online /add-capability /capabilityname:Tools.Graphics.DirectX~~~~0.0.1.0`.

Download the release's source archive and extract it; the tree needs no clone of its own.

## What crosses the network

The run only downloads, and sends nothing. `xmake setup` fetches release files from github.com
(Slang, DXC), raw.githubusercontent.com (FidelityFX) and api.nuget.org (the Agility SDK, WARP), and
clones Dear ImGui and the Vulkan headers from github.com. The first configure fetches xmake's
package index and the source of Catch2, also from github.com. The builds, the tests and the screen
use no network. Every log stays under `build/d3d12-report/` on the machine, and only the photograph
leaves it.

## The run

From the root of the extracted tree:

```
python Tools/d3d12_report.py
```

The command runs `xmake setup`, which downloads what the D3D12 build needs (Slang, the Agility SDK,
DXC and others) into `ThirdParty/`. It then makes two builds of `RojoRHITests` for the D3D12
backend on the hardware adapter:

1. **Debug + GBV**: the debug layer with GPU-based validation.
2. **Release**: no validation.

In each it runs the five entries `abi`, `contract`, `capture`, `death` and `conformance`, with the
cases `xmake test RojoRHITests/<entry>` runs. A Release build compiles the death cases out, so they
show as skipped there, as do the Release contract cases that check Debug-only validation. The whole
run, builds included, took 48 and 71 minutes in two runs on an RTX 3080 Ti. Most of it is the
conformance cases under GPU-based validation, which took 20 to 40 minutes there; expect up to
about twice that on a Radeon. The machine must not sleep during the run: set its power plan so it
does not. The Debug + GBV conformance entry is stopped if still running after 150 minutes, and
every other entry after 60. A stopped entry is stopped with every process it started and shown as
stopped.

`--skip-setup` leaves out `xmake setup` on a second run. `--show` shows the last finished run's
screen again, for a photograph retaken, and runs nothing. It renders the screen from
`build/d3d12-report/results.json`, which a run replaces only once it has finished, so a run
stopped partway leaves the one before it to show. It refuses a file holding anything a run does
not write. In a tree mounted inside another project, pass the tree with `-P`, as
`python RojoRHI/Tools/d3d12_report.py -P RojoRHI`.

## The screen

When the runs end, the command clears the console window, sets its title to `RojoRHI D3D12
report` and shows the screen alone, holding it until Enter. The command line above it and the
prompt after it would show the tree's path, which can hold the user name:

```
RojoRHI 1.3.1  D3D12 report
==============================================================================
Debug + GBV, contract cases' GPU: AMD Radeon (discrete)
Release, contract cases' GPU: AMD Radeon (discrete)
GPU installed: AMD Radeon, driver 32.0.21013.1000

entry       Debug + GBV                      Release
abi         14 pass 2 skip 0 fail            14 pass 2 skip 0 fail
contract    636 pass 2 skip 0 fail           535 pass 103 skip 0 fail
...
no failed case
==============================================================================
photograph the screen, then press Enter
```

- **The contract cases' GPU** is the one a contract case created its device on, by family and
  by kind, as Windows' DXCore states it: integrated, discrete, software, or `kind unknown` where
  DXCore can't say. That GPU is the first, in Windows' high-performance order, that meets the
  floor. The other entries are not observed, so a GPU attached or removed during the run can
  differ from it. `not observed` means the case printed nothing: the build failed or the entry
  didn't run it.
- **A GPU line** names each installed PCI GPU's vendor family and its Windows driver version.
- **The counts** are test cases, one per Catch2 `TEST_CASE` whatever its sections. `xfail` counts
  the death harness's two `[!shouldfail]` cases, which fail as Catch2 expects them to.
- **A failed case** appears below the table by build, entry and name, up to twelve of them, with
  the number left out. A name that isn't printable ASCII, or that names a path, is replaced.
- **An entry with no counts** shows why:
  - `setup failed` or `build failed`;
  - `no report` or `report cut short`, with the exit code, when the process stopped before the
    report was complete;
  - `exit <code>, no case failed` when the exit code contradicts the report, a crash at exit
    among those;
  - `no case ran`, or `stopped after 60 min` or `stopped after 150 min`.

Photograph the console's text at a size where the counts are legible; leave out the rest of the
desktop. The command exits 0 only when no case failed and every entry reported.

Each entry's full Catch2 output stays in `build/d3d12-report/`, as `<mode>-<entry>.log`, with the
XML report and the process's other output beside it. `report.txt` holds the screen and
`results.json` what it was rendered from. Those files carry paths, so keep them on the machine; the
screen is what to send.
