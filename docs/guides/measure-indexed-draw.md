# Measuring an Indexed Draw Against Native Code

**Status**: Accepted

`Measure/IndexedDraw/` is a standalone paired measurement of one workload: recording an indexed
draw with a 64-byte root block through RojoRHI and directly through the native graphics API on the
same machine. It compiles and runs without the rest of the test suite, so you can time the library
yourself on your own hardware.

For the project's own measurements across all workloads and backends, see
[docs/performance.md](../performance.md).

## What is measured and why

Each frame records one render pass into an offscreen 256x256 `RGBA8Unorm` colour target:

1. Acquire a graphics command list (or begin a command buffer) and begin the render pass, clearing
   the target to zero and storing the result.
2. Bind the graphics pipeline, viewport and scissor rectangle once.
3. Repeat `K` times: push a 64-byte root block, then record an indexed draw of 3 `UInt16` indices.
4. End the render pass and end the command list.

The native D3D12 arm binds the pipeline, viewport and scissor rectangle before it begins the
render pass, as the project's own measurement of this workload does and D3D12 allows; the calls
are the same.

Only the host recording span (steps 1 to 4) is timed, using the host monotonic clock
(`mach_absolute_time` on macOS, `QueryPerformanceCounter` on Windows). After the clock stops, the
command list is submitted and the frame is waited on so one frame completes before the next begins.

On D3D12 the project's own measurement of this workload records two timestamp queries and a
resolve inside the span of both its arms, its RojoRHI arm through submission timing; neither arm
here records them.

This workload represents the common recording path of a renderer: a tight CPU loop that pushes
per-draw root data and emits indexed draws with minimal state change. Because each repetition does
only a root push and one draw, any extra host work inside the wrapper appears directly in the
recording time per draw.

Both arms use the same Slang shader (`Measure/IndexedDraw/IndexedDraw.slang`) and record the same
pass, shaders, root data and indexed draws; any extra native call RojoRHI makes to record them,
such as state it sets once per pass, is part of what the measurement times. Draw `i` places a
one-pixel triangle at pixel `i mod 65,536`, row-major from the top-left, coloured with the low
three bytes of `i` and an opaque alpha, which lets `--check` verify every rendered pixel on
readback.

The interface reports no GPU execution error, so the RojoRHI arm learns of a failed submission
through `--check`'s readback, except where the backend itself stops: on D3D12, a fence that reports
a removed device makes the backend check the reason and abort. The native Metal 4 arm
(`Measure/IndexedDraw/NativeMetal4.cpp`) uses metal-cpp on macOS and checks each command buffer's
completion. The native D3D12 arm (`Measure/IndexedDraw/NativeD3D12.cpp`) checks the device-removed
reason after each frame's fence wait.

## Prerequisites and building

Fetch the vendored dependencies once if you have not already (`xmake setup`), then configure a
Release build with the standalone measurement option enabled and build the target. On macOS the
default backend is `metal4`; on Windows the default backend is `null`, so select `d3d12`:

```sh
# macOS (Metal 4)
xmake f -m release -y --rojorhi_measure=y
xmake build RojoRHIMeasureIndexedDraw

# Windows (Direct3D 12)
xmake f -m release -y --rojorhi_backend=d3d12 --rojorhi_measure=y
xmake build RojoRHIMeasureIndexedDraw
```

Release builds compile with link-time optimization and leave RojoRHI validation off. You can also
configure a Debug build (`-m debug`) to run `--check` with RojoRHI validation enabled, but timing
requires a Release build and `run.py` refuses a Debug one.

## Verifying and running

Run the driver with `--check` first so both arms render one frame at each distinct requested `K`,
read back the target and verify every pixel before any timing starts:

```sh
python3 Measure/IndexedDraw/run.py --check
```

If either arm disagrees with the expected pixels or exits non-zero, the script stops before timing;
if both pass, the same command goes on to time. To check an arm without timing anything:

```sh
# macOS
cd build/macosx/arm64/release/measure/indexed-draw
./RojoRHIMeasureIndexedDraw --arm rojorhi --k 1000 --check
./RojoRHIMeasureIndexedDraw --arm native --k 1000 --check

# Windows
cd build/windows/x64/release/measure/indexed-draw
./RojoRHIMeasureIndexedDraw.exe --arm rojorhi --k 1000 --check
./RojoRHIMeasureIndexedDraw.exe --arm native --k 1000 --check
```

Once the checks succeed, `run.py` times `K = 1,000` and `K = 10,000`. For each `K`, it launches 20
processes per arm, interleaving RojoRHI and native process by process (`rojorhi`, `native`,
`rojorhi`, `native`, ...). Each process runs 50 warm-up frames followed by 200 measured frames.

All raw per-frame nanoseconds, per-process medians, summaries, driver git tree metadata, the
measured executable's path (relative to the repository root, or just its file name when it lies
outside it), SHA-256 digest and build mode, backend name and host hardware details
are written to `indexed-draw-results.json` by default (override with `--out PATH`, or point to a
specific binary with `--executable PATH`).

## What the machine must be doing

Recording one draw takes little host time, so background work can easily hide the difference
between the arms. Before timing:

- **Use a Release build with validation off.** Timing requires a Release build, and `run.py`
  refuses a Debug one. RojoRHI's own validation is off in Release builds; also ensure native
  validation layers are unset in your environment (for example, `MTL_DEBUG_LAYER` must not be
  set).
- **Run on AC power.** Run plugged in, with Low Power Mode off, so CPU clocks stay steady.
- **Keep the machine quiet.** Close other GPU programs, builds, browsers and background indexers,
  and let the system settle thermally before starting.
- **Run both arms on the same machine in the same run.** `run.py` interleaves arms process by
  process so slow thermal or frequency drift affects both arms together rather than one arm alone.

## Reading the figures

For each process, the script takes the median of its 200 measured frames. For each `K`, it reports:

- **RojoRHI median and native median:** the median of each arm's 20 process medians, shown both
  per draw (divided by `K`) and per command list.
- **Paired difference (`RojoRHI - native`):** process `i` of RojoRHI minus process `i` of native,
  summarized by the median of those 20 paired differences together with a 95% percentile bootstrap
  confidence interval (10,000 resamples with a fixed seed).
- **Process-median interquartile range (IQR):** the spread between the 25th and 75th percentiles of
  each arm's process medians.

Read the paired difference per draw together with its 95% interval. A positive difference means
RojoRHI spent more host CPU time per draw than native code; a negative difference means less. An
interval that spans zero means the run did not separate the two arms within its uncertainty.
Comparing `K = 1,000` with `K = 10,000` also shows whether any added cost sits per draw (scales
with `K`, steady in the per-draw line) or once per command list (shrinks by roughly ten in the
per-draw line).

If, for either arm at a given `K`, the interquartile range of its process medians exceeds 5% of
that arm's median, `run.py` prints a note that the machine was not quiet during the run and the
figures may not repeat, while still saving all raw samples to the JSON file. The spread is judged
against each arm's own median, so two arms that cost the same on a quiet machine still read as
quiet.

Your figures are yours: absolute nanoseconds and the difference between arms depend on your CPU,
GPU, driver, OS version, compiler and thermal state. For the project's published figures and
methodology across all workloads, read [docs/performance.md](../performance.md).

## Published timings

Raw timings measured from a release live in `Measure/IndexedDraw/Results/`, one file per backend.
Each is the unchanged output of `run.py`, measured from a clean checkout of the release tag its
`driverTree` names, on the machine its `machine` fields describe. You can compare your own run's
paired difference with one, reading it the same way as your own: the difference per draw together
with its 95% interval. This guide quotes no figure from them. The figures the project states about
performance are on [the performance page](../performance.md). A backend with no file there has not
yet been measured from a release.

Every figure in such a file follows from its raw samples. Each process's median is the median of
its `cpuNs`. For each `K`, the paired differences are RojoRHI minus native, process by process.
The arms' medians, the paired differences' median, the interquartile ranges and the quiet flag
come from the process medians directly. Only the 95% interval comes from the bootstrap, with the
resample count and seed in `config`. Each per-draw figure is the per-list figure divided by `K`.
You can recompute them all without a GPU or a build:

```
python3 Measure/IndexedDraw/run.py --summarize Measure/IndexedDraw/Results/metal4.json
```

It prints the figures as a run does and times nothing. For each stored figure that differs from its
recomputation, it names `K`, the statistic, and the stored and recomputed values, and it exits
non-zero.
