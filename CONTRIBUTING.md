# Contributing

Bug reports, hardware reports and small fixes are welcome. Pull requests are not accepted: this
repository carries release snapshots only, and development happens elsewhere, so a change made here
cannot be merged into the next release. A small fix comes as a diff in the small-fix form.

## Reporting a bug

Open an issue with the bug report form. It asks for:

- **The version**: the release tag you build, such as `v1.0.0`.
- **The backend and build mode**: Metal 4, D3D12, Vulkan or Null, and Debug or Release.
- **The GPU and its driver**: the GPU model, and the driver version where the platform has one.
- **The operating system** and its version.
- **A minimal reproduction**: the smallest program, or the smallest change to one of the programs
  under `Examples/`, that shows the problem, with what you expected and what happened.
- **The messages**: the output of the validation tracker in Debug with `DeviceDesc::validation` set,
  and of the platform's debug layer (`MTL_DEBUG_LAYER=1` on Metal 4, the debug layer on D3D12, the
  Khronos validation layer on Vulkan).

A report against the API reference (`docs/spec/`), where the reference and the library disagree
or the reference is unclear, is a bug too.

For a security vulnerability, do not open an issue; follow [`SECURITY.md`](SECURITY.md).

## Sending a hardware report

Open an issue with the hardware report form when you have run a release's tests on a GPU the
maintainers may not have. It asks for the release tag, the backend, the GPU's family and model, the
driver version (on macOS, the macOS version), the operating system, the build modes you ran, any
non-default `xmake f` options, and for each entry you ran (`contract`, `death` in Debug,
`conformance` and `abi`, as `xmake test RojoRHITests/<entry>`) its summary line and the names of
any failed cases.

On D3D12, the screen that `python Tools/d3d12_report.py` prints carries the results of the five
entries it runs (`abi`, `contract`, `capture`, `death`, `conformance`), the GPU family and the
driver version; see [`docs/guides/d3d12-report.md`](docs/guides/d3d12-report.md).

A report is an informal check that can find defects. It changes no line of the README's platform
table. A defect it finds is fixed as a bug.

## Offering a small fix

A small fix is a few lines that change no interface: a wrong check, a typo in the reference, a build
fix. Anything larger starts as a bug report or a feature request.

1. Check out the release tag you found the problem in, make the change, and run the tests you can.
2. Copy the output of `git diff` into the small-fix form, with the tag, what the change fixes and
   how you checked it.
3. Tick the box that says you wrote the change and offer it under the Apache License, Version 2.0.
   Tick the second box if you want your GitHub handle in the release's CHANGELOG entry.

If the diff is accepted, it is applied in the development repository, reviewed and tested like any
change, and ships in a later release. A comment here says so, and the issue is closed naming that
version. Otherwise the issue is answered with the reason and closed.

## How a fix reaches a release

1. An issue opened here is answered once it is triaged. A bug report, a hardware report with a
   failure and a feature request that is taken up get a comment that it is tracked for a future
   release. A small fix's diff is applied if it is accepted, and then gets that comment; otherwise
   it is answered with the reason and closed. A hardware report with no failure is thanked, naming
   the release, and closed.
2. The fix is made, tested and reviewed in the development repository.
3. It ships in a later release. An addition to the interface may come in a release that raises the
   second number or, from 1.4.1, only the third. The release's entry in
   [`CHANGELOG.md`](CHANGELOG.md) lists it.
4. The issue here is closed with the version that carries the fix.

Replies here name only release versions.

## Feature requests

Open an issue with the feature request form, describing what you need and why. RojoRHI adds a
feature when a consumer has demonstrably needed it, so the use case matters more than the proposed
interface.
