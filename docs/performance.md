# Performance against native code

RojoRHI's CPU and GPU cost is measured against hand-written native code doing the same work. Each
workload is written twice, once with RojoRHI and once directly against the native API, and both run
on the same machine in Release builds with validation off. A round's budgets and statistics are
fixed before anything is timed. Each configuration runs as 20 separate processes. Each arm's figure
is the median of its process medians, and the difference is the median of the paired differences,
RojoRHI minus native, with its 95% bootstrap interval.

A workload meets its CPU budget when RojoRHI's added cost per operation, and its added fixed cost
per command list, are each at most the larger of 5% of the native figure and 5 ns per RojoRHI call;
a miss needs the interval to exclude zero and the median to exceed the budget. The other budgets:
the composed frame's GPU time is at most 1% above native, RojoRHI makes no more heap allocations per
frame than the native code, at most one more native call than the native code for each RojoRHI call,
and no pipeline or native object after warm-up.

Before a round is timed, each miss it expects is registered with its cause and an upper bound. A
predicted miss that comes in within its bound is still a miss: it is published here with its cause
and tracked for a future release. A miss that was not registered is unpredicted. It holds a release
until the project's owner decides, and is published here with what is known of its cause.

This page holds the latest judged round of each backend, with every budget it missed.


## Metal 4: round 7

Measured on 2026-11-30 on an Apple M4 Pro under macOS 27.2.1 (26B131), at the tree v1.1.0 was cut
from, in two sessions. The seven fixed-cost misses below were not predicted before the round was
timed. Round 6's own binary, timed in turn with this round's on the same boot, read the same costs
(the table below), so the round shows no change in them from round 6's code to 1.1's. What changed
is the state of the test machine, by a mechanism not yet found, and round 6's lower readings of
2026-11-19 are not claimed for this machine today. The allocation miss was predicted.

| Budget | Result | Measured |
|---|---|---|
| CPU, per operation | met | every workload in both sessions, at most 8.55 ns above native; a render pass, judged at each batch size, meets at 100, 1,000 and 10,000 a list |
| CPU, fixed cost per command list | **missed** in 7 of 8 workloads, not predicted | ns above native in the two sessions against the budgets of each: a draw with a root block, 241.9 and 242.5 against 212.6 and 212.1; an indexed draw, 231.3 and 271.8 against 212.0 and 210.0; a pipeline switch and draw, 304.5 and 292.9 against 211.7 and 209.6; a dispatch with a root block, 126.1 and 164.4 against 101.5; a dispatch and a global barrier, 236.6 and 247.7 against 126.1 and 123.0; a 256-byte buffer copy, 123.1 and 123.0 against 117.2 and 116.1; a counted indirect draw, 565.8 and 445.1 against 300.2 and 300.6. A composed frame pays about 719 ns of CPU for the three of these workloads it uses. A 256-byte upload, timed as a batch of 64 lists, passes: 24.1 and 25.0 ns against 17.5 and 17.4, its interval including zero |
| GPU time, composed frame | met | 2,113.45 µs against 2,125.00 µs, −0.48% |
| Heap allocations per frame | **missed** in 1 configuration, as predicted | counted on the thread that records and submits: the composed frame, 146 against 145. The cause is the wait on the queue's carry fence in a compute encoder that dispatches, one call and one allocation, which the backend keeps because the fence saves GPU time. Equal to native in every other configuration |
| Native calls | met | within the limit in every workload |
| Pipelines and native objects after warm-up | met | none in any workload |

Round 6's binary against this round's, in turn on one boot, as the fixed cost per command list in
ns above native; it judges nothing:

| Workload | Round 6's binary, 2026-11-30 | This round's binary, 2026-11-30 | Round 6, judged 2026-11-19 |
|---|---:|---:|---:|
| A draw with a root block | 249 | 227 | 82 |
| An indexed draw | 258 | 262 | 81 |
| A pipeline switch and draw | 292 | 312 | 82 |
| A dispatch with a root block | 198 | 146 | 20 |
| A dispatch and a global barrier | 237 | 227 | 91 |
| A 256-byte buffer copy | 108 | 92 | −53 |
| A counted indirect draw | 490 | 471 | 135 |

Medians of 20 processes an arm on one boot, each binary's two runs averaged; it judges nothing.
RojoRHI's side of a list rose by about 150 ns in both binaries, and native code's did not.

## Direct3D 12: round 4

The Direct3D 12 backend passes the conformance suite on one GPU, an NVIDIA GeForce RTX 3080 Ti on
driver 621.14; other vendors' GPUs are not tested. Its CPU cost was above the project's budgets
when last measured, in the round below.

Measured on 2026-11-30 on an NVIDIA GeForce RTX 3080 Ti, driver 621.14, with an Intel Core
i9-14900K under Windows 11 build 26300, at the tree v1.1.0 was cut from, on the same machine as
round 3; no figure here is judged against round 3's. Each timed process ran on one logical CPU with
the processor's clock capped at 5,200 MHz, and every cost judged at one batch size was timed in two
sessions and read in both. Every miss below was predicted, with its cause, before the round was
timed, and each came in within its predicted bound.

| Budget | Result | Measured |
|---|---|---|
| CPU, per operation | **missed** in 1 of 9 workloads, as predicted | a render pass: 47.36 and 46.89 ns above native in the two sessions against a budget of 35.00 (predicted at most 56), in the scope's bookkeeping, the core's work for a barrier the lowering leaves out and a part that moves with where the executable is loaded; the starting state of a pass, part of this cost in round 3, is gone. A counted indirect draw's cost per draw is not settled: 5.17 ns against 5.00 in one session and 4.39 in the other. Every other workload meets in both sessions, within its spread. The submission meets, judged at 100 a list by its per-call floor: 185.2 and 126.5 ns against 937.4 and 933.2 |
| CPU, fixed cost per command list | **missed** in 4 of 9 workloads, as predicted | a draw with a root block, 566.2 and 441.6 ns above native against budgets of 416.8 and 419.3 (predicted at most 870), and an indexed draw, 641.1 and 491.7 against 419.3 (at most 870), in the core's list begin and the root constant `drawId` needs; a counted indirect draw, 444.4 and 493.0 against 418.3 and 420.8 (at most 860), in the core's list begin; a render pass, 550.9 and 548.0 against 403.7 and 398.7 (at most 900), in the pass's scope and the pass itself. Every other workload meets in both sessions, a dispatch with a root block included, which round 3 left not settled |
| GPU time, composed frame | met | the paired difference is +904 ns [418, 1,710], +0.12% |
| Heap allocations per frame | met | counted as C++ `operator new` calls, not the Metal measure: 0 against 0 in every judged configuration; RojoRHI's own allocations are 0 in every frame |
| Native calls | met | within the limit in every judged workload |
| Pipelines and native objects after warm-up | met | none in any configuration |

Two GPU figures outside the composed frame are reported, not judged. 1.0.4 read a dispatch and a
global barrier 5.49% to 5.81% above native from 100 a list, and a dispatch with a root block at
100,000 a list +5.32%. This round, with the GPU's clock held at 1,920 MHz and its memory clock at
9,501 MHz, reads the first +1.24% at 100 a list, +0.25% at 1,000, +0.00% at 10,000 and +0.65% at
100,000, and the second +0.13%. 1.1's shader-read barrier no longer names constant-buffer access,
the first figure's cause in 1.0.4; the round does not separate that change from the clock's hold.

Work on the CPU cost of both backends continues, and each backend's next round replaces its table.
