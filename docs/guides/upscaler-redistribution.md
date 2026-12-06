# Redistributing the Upscaler Runtimes

**Status**: Accepted

A build may load FidelityFX FSR, and DLSS and XeSS only when their build options are on. Both
options are off by default, and a default build fetches neither DLSS nor XeSS. Turning an option on
accepts that SDK's licence. The SDKs are fetched by `xmake setup` and never vendored: no vendor
file is in the repository or a release, and `xmake setup` prints the path of each licence it
fetches.

Running a local build that copies a runtime DLL beside a test binary is use, not distribution. A
consumer that ships the DLLs owes each vendor its terms, and the DLSS terms also bind an
application that links the static NGX library even when it ships no DLL.

## Terms by SDK

### FidelityFX

Licence file: `ThirdParty/fidelityfx/license.md`.

- Reproduce AMD's notice.

### DLSS

Licence file: `ThirdParty/dlss/LICENSE.txt` (the NVIDIA RTX SDKs licence).

The terms bind an application that links the static NGX library even when it ships no DLL:

- Distribution only inside an application with material additional functionality, under terms at
  least as protective; no standalone redistribution.
- DLSS only for systems with NVIDIA GPUs.
- Notify NVIDIA before a commercial release.
- Attribute DLSS with NVIDIA's marks where the licence names — on the splash screen, in the about
  box and in a game's credits — after submitting a sample of each use at least two weeks ahead for
  NVIDIA's written approval (§7.2(c); silence for ten business days is no approval).
- Where a DLL is shipped, ship the `rel` DLL, not the `dev` one.
- A modified distribution of NVIDIA source code carries "This software contains source code
  provided by NVIDIA Corporation."; RojoRHI copies none, it includes the headers `xmake setup`
  fetches.

### XeSS

Licence file: `ThirdParty/xess/LICENSE.txt` (Intel Simplified Software License, October 2022).

- Redistribution in binary form, unmodified, reproducing Intel's copyright notice and the terms.
- No reverse engineering.
- The notices `third-party-programs.txt` lists travel with `libxess.dll`.

## Governing text

This summary does not replace the licences, whose text governs.
