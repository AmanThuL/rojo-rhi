# Source

This directory is the library's private implementation tree and private include root.

## What lives here

- `Source/` holds `Base`, `Core` and `Backends`, and no source file of its own.
- Each file under it holds one area rather than one type.

## The rule

The private code is the base, the core and one backend per build, chosen at configure time with
`--rojorhi_backend=` in xmake or `ROJORHI_BACKEND` in CMake.

## What must hold

- Nothing in `Source/` is installed or included by a consumer, and `Include/` never includes it.
- The build compiles `Base` and `Core` recursively, and a backend without its subdirectories, so
  a source file in a new backend subdirectory is not compiled until the build names it.
- A new C++ directory needs a row in `Tools/cpp_file_counts.txt`; any count mismatch fails the
  layout check, and a new file updates its row with the reason beside it.
- Files are included as `"Base/<Name>.h"` and `"Core/<Name>.h"`, and a backend includes its own
  headers by bare name.

## What is not here

- The public interface header lives under `Include/rojoRHI/`.
- Tests are in `Tests/`, shaders in `Shaders/`, examples in `Examples/` and the ImGui adapter in
  `Adapters/ImGui`.
