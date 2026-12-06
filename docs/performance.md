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


## Metal 4: round 7, at 1.1.0's tree

Metal 4 was last measured at the tree v1.1.0 was cut from, in the round below; 1.2.0 carries no
Metal 4 round. Its round for 1.2 stopped on 2026-12-05 at the test machine's own check, before
anything of the release was timed: the check, extended for this round, compared its readings with
references taken from a run of a different composition, and it needs a new form before the round
can run. Two changes since 1.1.0 reach code a Metal 4 command list runs in a timed span, both
in the first allocation from a list's frame-data page: frame data aligned by its offset from the
page's start, and a check that refuses padding that would end an upload beyond its address's reach
(the alignment fix of 1.2.0). Their cost is not measured. Metal 4's round for 1.2 is planned for a
patch release, at that patch's tree.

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

## Direct3D 12: round 5

The Direct3D 12 backend passes the conformance suite on one GPU, an NVIDIA GeForce RTX 3080 Ti on
driver 621.14; other vendors' GPUs are not tested. Its CPU cost was above the project's budgets
when last measured, in the round below.

Measured on 2026-12-05 and 12-06 on an NVIDIA GeForce RTX 3080 Ti, driver 621.14, with an Intel Core
i9-14900K under Windows 11 build 26300, at the tree v1.2.0 was cut from, on the same machine as
round 4. Each timed process ran on one logical CPU with the processor's clock capped at 5,200 MHz,
and every cost judged at one batch size was timed in two sessions and read in both. A fixed cost
that misses its budget where 1.1.0's own build met it is read against that build, timed in the check
that opens each session. One miss was not predicted, a counted indirect draw's fixed cost per
command list, and 1.2 is published with it stated, by the owner's decision. Every other miss was
predicted before the round was timed and came in within its predicted bound, and the causes placed
before timing cover each but 47 ns of an indexed draw's fixed cost.

| Budget | Result | Measured |
|---|---|---|
| CPU, per operation | **missed** in 1 of 9 workloads, as predicted | a render pass: 45.53 and 44.86 ns above native in the two sessions against a budget of 35.00 (predicted at most 48), in the scope's bookkeeping, the core's work for a barrier and a part that moves with where the executable is loaded. Three costs are not settled, each within its budget in both sessions with the sessions further apart than its spread: a pipeline switch and draw, 5.78 and 4.69 ns against 10.00; a dispatch and a global barrier, 10.39 and 12.78 against 15.83 and 15.35; and a counted indirect draw's cost per draw, 2.22 and 3.78 against 5.00. Every other workload meets in both sessions, within its spread. The submission meets, judged at 100 a list by its per-call floor: 180.5 and 177.2 ns against 936.4 and 937.0 |
| CPU, fixed cost per command list | **missed** in 4 of 9 workloads, 3 as predicted and 1 not predicted | not predicted: a counted indirect draw, 510.4 and 506.4 ns above native against budgets of 415.8 and 420.9, of which the core's list begin accounts for 81.6 ns. It is the miss 1.1.0 published, and no bound was registered for it this round, because one of its configurations could not be timed in the round's profile, where the processor's clock fell below its floor; 1.2 is published with it stated, by the owner's decision. Predicted, and within their bounds: a draw with a root block, 491.6 and 491.7 against 419.2 and 414.3 (at most 850), and an indexed draw, 491.4 and 590.7 against 414.3 (at most 1,100), in the core's list begin and the root constant `drawId` needs, which leave 47 ns of the indexed draw's 176 above its budget unplaced; a render pass, 453.7 and 453.6 against 398.5 and 398.4 (at most 900), in the pass's scope and the pass itself. Two are not settled, and neither is counted as met: a pipeline switch and draw, 519.4 and 495.4 against 450.5, and a dispatch with a root block, 391.6 and 392.8 against 360.7 and 358.2. Each reads about 100 ns above 1.1.0's own build, timed in the check that opens each session, in both sessions, one tick of the machine's clock, a difference the rule does not resolve. A check of the two changes made since 1.1.0 to what a command list runs once, its opening and its first claim of frame data, timed both versions in an instrumented build and read them the same to about 1 ns. Every other workload meets in both sessions |
| GPU time, composed frame | met | the paired difference is +284 ns [−236, 1,356], +0.04% |
| Heap allocations per frame | met | counted as C++ `operator new` calls, not the Metal measure: 0 against 0 in every judged configuration; RojoRHI's own allocations are 0 in every frame |
| Native calls | met | within the limit in every judged workload |
| Pipelines and native objects after warm-up | met | none in any configuration |

GPU figures outside the composed frame are reported, not judged, and each is read in one session.
This round reads a dispatch and a global barrier +20.00%, +4.76%, +1.24%, +0.13%, +0.29% and +0.06%
above native at 1, 10, 100, 1,000, 10,000 and 100,000 a list, the first two one step of the timer; a
draw with a root block and an indexed draw at 100,000 a list +20.42% and +20.11%, about 78 µs of 465
µs, with no cause on record; and a kernel of 2^20 threads, each loading through an `Addr` at the
same base, +87.88%, 29.7 µs of 63.5 µs, where native code reads through a root descriptor with no
descriptor fetch, the cost the reference states for an `Addr` load on D3D12, not measured at this
size. The last three read the same in 1.1.0's round, to within one step of the timer, and 1.1.0's
page did not give them. They are tracked for a future release.

Work on the CPU cost of both backends continues, and each backend's next round replaces its table.
