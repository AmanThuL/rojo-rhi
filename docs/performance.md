# Performance against native code

RojoRHI's CPU and GPU cost is measured against hand-written native code doing the same work. Each
workload is written twice, once with RojoRHI and once directly against the native API, and both run
on the same machine in Release builds with validation off. A measurement is two timed sessions of
every workload through the library and through native code, with budgets and statistics fixed
before any data is read. A configuration is one workload at one count of operations a list, and
each runs as 20 separate processes in each session. Each arm's figure is the median of its process
medians, and the difference is the median of the paired differences, RojoRHI minus native, with its
95% bootstrap interval.

A workload meets its CPU budget when RojoRHI's added cost per operation, and its added fixed cost
per command list, are each at most the larger of 5% of the native figure and 5 ns per RojoRHI call;
a miss needs the interval to exclude zero and the median to exceed the budget. The calls counted
are those of one operation for the cost per operation, and for the fixed cost those a list makes
once, outside its operations. The other budgets:
the composed frame's GPU time is at most 1% above native, RojoRHI makes no more heap allocations per
frame than the native code, at most one more native call than the native code for each RojoRHI call,
and no pipeline or native object after warm-up.

Before a measurement is timed, each miss it expects is registered with its cause and an upper
bound. A predicted miss that comes in within its bound is still a miss: it is published here with
its cause and tracked for a future release. A miss that was not registered is unpredicted. It holds
a release until the project decides, and is published here with what is known of its cause. A
backend's first measurement has no earlier one to predict from: its CPU misses are published with
their cost and hold no release.

This page holds the latest judged measurement of each backend, with every budget it missed, and
for Metal 4 the measurement before it, which the latest is read beside.

## What is measured

Each CPU workload records one kind of command some number of times in a command list. That number is
the list's count: "at 100 a list" means a list of 100 of them. A list's time is read as two costs.
The cost per operation is the slope between lists of 100 and of 1,000 operations. The fixed cost per
command list is the time of a list of one operation, less one operation. A workload whose times do
not split that way is judged whole at each count instead, and its row says so. Where a list of one
operation is too short for the machine's clock, 64 lists are timed back to back as one batch, and
the figure stays a cost per list. The two sides of a comparison, RojoRHI and native, are its arms.

- **A draw with a root block:** a 64-byte root block pushed, then a draw of 3 vertices.
- **An indexed draw:** the same, with an indexed draw of 3 indices.
- **A pipeline switch and draw:** two pipelines that differ in cull mode and depth-stencil state,
  alternated, each followed by a draw.
- **A dispatch with a root block:** a root block pushed, then a dispatch of one group.
- **A 256-byte upload:** 256 bytes of frame data uploaded.
- **A dispatch and a global barrier:** a dispatch, then a global barrier from a compute write to a
  compute read.
- **A 256-byte buffer copy:** between two GPU buffers.
- **A render pass:** a barrier on the target, then a pass of one color attachment with a pipeline,
  a viewport, a scissor and one draw, seven RojoRHI calls.
- **A counted indirect draw:** one draw of 256 records with a count of 256. Its cost per draw is
  its cost per operation.
- **The submission:** one recorded list submitted, signalling a fence. Its count is the number of
  lists submitted, so "the submission at 100 a list" is 100 submissions. It is judged as one cost
  per submission, not split in two. The CPU rows count the nine workloads above.

The **composed frame** is a small fixed renderer of 14 passes over 10,000 boxes at 1920×1080,
written twice like the workloads; its GPU time, allocations and native calls are compared. A CPU
cost over its budget is also given as what a composed frame pays for it: the amount over budget,
times the number of such operations or lists the frame records. Allocations are counted for the
whole frame, the native API's included, and RojoRHI's own are those its own code makes.

A CPU workload's list has a GPU time too, the span from the start of its execution to its end. Two
more workloads time a compute kernel on the GPU, one loading through addresses (`Addr`) and one
sampling textures. Outside the composed frame, GPU time is reported and not judged.

Causes are named in the library's own terms: the core is the code every backend shares, and a scope
is a labelled span of a command list.

Each session opens with a check of the machine, which times a stored build of an earlier release
before anything of the release under measurement. The bounds, spreads and predicted misses named
below are written down before a measurement is timed; those records are not part of this tree.

## How a row is called

A measurement's two sessions are read separately. Each cost of each workload gets one call from the
pair, and a row of a table below, one budget, counts those calls. A figure its section says was
read in one session is called from that session alone.

A session reads **for** a cost when it meets the budget or is not above the control, and
**against** it when it misses the budget or is above the control. Otherwise it does not resolve
the cost: a noisy session shows nothing either way.

- **Met:** both sessions read for the cost, and neither compared it with the control. For a cost
  per operation, the two sessions' medians also lie within the row's spread of each other.
- **Missed:** both sessions read against it. A miss is predicted or not predicted, as above. One
  session is enough when it reads over the row's bound or, for a row with none, over the budget by
  more than the spread; that miss is not predicted.
- **Not above the control:** both sessions read for the cost, and at least one of them compared it
  with the control. It is counted neither as met nor as missed, and holds no release.
- **Not settled:** any other pair. The sessions disagree short of a miss, or one of them does not
  resolve the cost, or, for a cost per operation, both meet the budget with medians further apart
  than the spread. Both readings are published, and the cost is counted neither as met nor as
  missed.

The **control** is used where a machine has come to read a command list's fixed cost higher than
it did, in builds that have not changed. An earlier release's stored build, the control, is timed
first in each session. Where it misses a budget it met when it was measured, the control and the
release are timed in interleaved runs, and the release's cost above native, less the control's, is
compared with the room the control left under the budget. The session reads the cost above the
control when that difference's interval excludes zero and its median is over the room, and not
above the control when the interval's upper end is within the room; otherwise it does not resolve
the cost. Where the control meets its budget and the release misses it, the release is compared
with the control's own reading, and a release not above it is not resolved in that session.

The **spread** is the largest difference two sessions of the same code have shown on that machine,
registered before the measurement. The **bound** of a predicted miss is the upper figure registered
for it. A release is published with a miss that was not predicted, or without a measurement, only
**by the project's decision**, and the section says which.

An **unmoved comparison** times a release's build against the stored build of an earlier
measurement, arm by arm, and judges nothing against native code. It registers a bound for each
**cell**: one arm of one configuration under one timing condition the comparison keeps apart, such
as which arm was timed first. A cell inside its bound has not moved. A cell is judged only when
two other splits of the same sessions, each with both builds on both sides, read inside the bound.
Otherwise the machine moved by more than the bound and the cell is not resolved, and a
configuration with no resolved RojoRHI cell is not shown. The comparison says whether a release's
costs moved, not what they are.

## Metal 4, measured at 1.3.0's tree

Measured on 2026-12-10 on an Apple M4 Pro under macOS 27.2.1 (26B131), at the tree 1.3.0 was cut
from, which the release differs from in measured code by its version number alone, in two sessions.
The build from the measurement of 2026-11-19 is timed again in the check that opens each session, as
the control the measurement at 1.2.1's tree introduced: a fixed cost that misses its budget against
native code in a session where the control misses it too is compared with the control, and "not
above the control" is not counted as meeting the budget. The same binary was first compared with
1.2.1's in four sessions, and nothing in that comparison moved: every judged cell is inside its
bound. One miss was not predicted, a 256-byte upload's fixed cost per command list, and 1.3.0 is
published with it stated, by the project's decision. The render pass's fixed-cost miss and the
allocation miss were predicted.

1.4.0 was not measured against native code. Its build was compared on 2026-12-25 with this
measurement's code and the one before it, rebuilt with the compiler now installed: 16 of the 17
judged rows read inside their margins, each a fifth of the row's CPU budget, a submit read about 6
ns faster with native code faster by as much, and the render pass was not compared. Every reading is
in 1.4.0's changelog entry.

| Budget | Result | Measured |
|---|---|---|
| CPU, per operation | met, 2 not settled | every other workload in both sessions: at most 8.33 ns above native (a counted indirect draw's cost per draw, against a budget of 18.52), apart from a render pass, whose budget follows its native cost: 86.20 and 100.50 against 153.48 and 153.45. Not settled: a dispatch with a root block, 0.75 and −1.09 against 15, and a 256-byte buffer copy, 1.48 and 0.74 against 5, each within budget in both sessions, with the sessions further apart than the spread |
| CPU, fixed cost per command list | **missed** in 2 of 9 workloads, 1 not predicted and 1 as predicted; 6 not above the control and 1 not settled, none of them counted as met | not predicted: a 256-byte upload, timed as a batch of 64 lists, 48.75 and 57.03 ns above native against a budget of 17.5; the measurement at 1.2.1's tree read the same medians, 56 and 56, and met only because its intervals included zero, and the comparison shows it unmoved. Predicted: a render pass, timed as a batch of 64 lists, 75.9 and 82.3 against 12 and 11, within the registered bound of 234. Not above the control in either session, as ns above native against the budget, session by session: a draw with a root block, 264 and 160 against 214 and 212; an indexed draw, 242 and 200 against 212 and 210; a pipeline switch and draw, 293 and 168 against 212; a dispatch with a root block, 163 and 84 against 101 and 103; a dispatch and a global barrier, 248 and 185 against 125 and 128; a counted indirect draw, 454 and 433 against 299 and 298, for which a composed frame pays about 310 ns of CPU. Not settled: a 256-byte buffer copy, 123 against 115 in the first session, over budget and not resolved in the comparison with the control, and 103 against 116 in the second, within budget and not above the control |
| GPU time, composed frame | met | 2,119.21 µs against 2,128.88 µs; the paired difference is −9,125 ns [−15,021, −5,510], −0.43% |
| Heap allocations per frame | **missed** in 1 configuration, as predicted | counted on the threads that record and submit: the composed frame, 146 against 145, as in the measurement at 1.2.1's tree. The cause is the wait on the queue's carry fence in a compute encoder that dispatches, which the backend keeps because the fence saves GPU time. RojoRHI's own allocations are 0 in every frame |
| Native calls | met | within the limit in every judged workload: equal to native in all but a render pass, 13 against 12 with a limit of 19 |
| Pipelines and native objects after warm-up | met | none in any configuration |

## Metal 4, measured at 1.2.1's tree

Measured on 2026-12-08 on an Apple M4 Pro under macOS 27.2.1 (26B131), at v1.2.1's tree, which the
release differs from in measured code by its version number alone, in two sessions; 1.2.0 carried no
Metal 4 measurement. Since 2026-11-30 this machine reads a command list's fixed cost higher than it
did when the measurement of 2026-11-19 was judged, in that measurement's own binary too, by a
mechanism not yet found. So this measurement times the build from the measurement of 2026-11-19
again in the check that opens each session, as a control. A fixed cost that misses its budget
against native code in a session where the control misses it too is compared with the control: "not
above the control" says the measurement sees nothing the release adds to that build's cost, and it
is not counted as meeting the budget. Nothing in the measurement shows 1.2.1's code slower than
1.1.0's. One miss was not predicted, a render pass's fixed cost per command list, and 1.2.1 is
published with it stated and its cause unknown, by the project's decision. The allocation miss was
predicted.

| Budget | Result | Measured |
|---|---|---|
| CPU, per operation | met | every workload in both sessions: at most 9.29 ns above native (a counted indirect draw's cost per draw, against a budget of 18.64), apart from a render pass, whose budget follows its native cost: 15.43 and 63.94 against 157.88 and 155.81. Judged whole at each count as well, a render pass meets at 100, 1,000 and 10,000 a list in both sessions |
| CPU, fixed cost per command list | **missed** in 1 of 9 workloads, not predicted; 6 not above the control and 1 not settled, none of them counted as met | not predicted: a render pass, timed as a batch of 64 lists, 193 and 104 ns above native in the two sessions against a budget of 10. This is the first measurement that can judge that row, since earlier ones read each arm's fixed cost below zero, so no bound was registered for it, and its cause is not known; the batch's own time is within 1% of the previous measurement. Over budget against native in at least one session and not above the control in either, as ns above native against the budget, session by session: a draw with a root block, 243 and 201 against 213 and 211; an indexed draw, 282 and 159 against 214 and 216; a pipeline switch and draw, 270 and 210 against 216 and 213; a dispatch with a root block, 167 and 73 against 103; a dispatch and a global barrier, 206 and 205 against 128; a counted indirect draw, 346 and 451 against 304 and 302, for which a composed frame pays about 298 ns of CPU. Not settled: a 256-byte buffer copy, 93 against 117 in the first session, within its budget and not above the control, and 122 against 115 in the second, over by 7 ns, a difference the measurement does not resolve. A 256-byte upload, timed as a batch of 64 lists, meets: 56 and 56 against 18 and 17, its interval including zero |
| GPU time, composed frame | met | 2,119.42 µs against 2,130.71 µs; the paired difference is −12,240 ns [−12,896, −8,865], −0.57% |
| Heap allocations per frame | **missed** in 1 configuration, as predicted | counted on the threads that record and submit: the composed frame, 146 against 145. The cause is the wait on the queue's carry fence in a compute encoder that dispatches, one call and one allocation, which the backend keeps because the fence saves GPU time. RojoRHI's own allocations are 0 in every frame |
| Native calls | met | within the limit in every judged workload: equal to native in all but a render pass, 13 against 12 with a limit of 19 |
| Pipelines and native objects after warm-up | met | none in any configuration |

## Direct3D 12, measured at 1.2.0's tree

The Direct3D 12 backend passes the conformance suite on one GPU, an NVIDIA GeForce RTX 3080 Ti on
driver 621.14; other vendors' GPUs are not tested. Its CPU cost was above the project's budgets
when last measured, in the measurement below.

1.3.0 carries no D3D12 measurement against native code, by the project's decision to read the
Windows test machine by an unmoved comparison. The figures below are from its fifth measurement, at
the tree 1.2.0 was cut from. 1.3.0's binary was compared with that measurement's binary. The
comparison stopped at one of its own session checks, at the submission at 100 a list, and was read
as far as it had run by the project's decision: every judged cell is inside its
bound but a pipeline switch and draw at 1,000 operations a list, 3.71% (3.98 ns an operation)
slower in RojoRHI's arm; 1.3.0 is published with it stated by the project's decision, and it is
tracked for 1.5.0. That workload's budget is 10 ns an operation, and its fifth measurement read
5.78 and 4.69, not settled; 1.3.0 does not read it against the budget. A submission at 100 a list
and a counted indirect draw at 1,000 a list are not shown. A command list's fixed cost, read from
lists of one operation, is not shown by that comparison.

1.4.0 was not measured against native code either. Its build was compared with this measurement's
binary on 2026-12-25, and all 19 judged rows read inside their margins by their last reading, 17 of
them in the first. Every reading is in 1.4.0's changelog entry.

Measured on 2026-12-05 and 12-06 on an NVIDIA GeForce RTX 3080 Ti, driver 621.14, with an Intel Core
i9-14900K under Windows 11 build 26300, at the tree v1.2.0 was cut from, on the same machine as the
previous measurement. Each timed process ran on one logical CPU with the processor's clock capped at
5,200 MHz, and every cost judged at one configuration was timed in two sessions and read in both.
A fixed cost that misses its budget where 1.1.0's own build met it is compared with that build as
the control, timed in the check that opens each session. One miss was not predicted, a counted
indirect draw's fixed cost per command list, and 1.2 is published with it stated, by the project's
decision. Every other miss was predicted before the measurement was timed and came in within its
predicted bound, and the causes placed before timing cover each but 47 ns of an indexed draw's
fixed cost.

| Budget | Result | Measured |
|---|---|---|
| CPU, per operation | **missed** in 1 of 9 workloads, as predicted | a render pass: 45.53 and 44.86 ns above native in the two sessions against a budget of 35.00 (predicted at most 48), in the scope's bookkeeping, the core's work for a barrier and a part that moves with where the executable is loaded. Three costs are not settled, each within its budget in both sessions with the sessions further apart than its spread: a pipeline switch and draw, 5.78 and 4.69 ns against 10.00; a dispatch and a global barrier, 10.39 and 12.78 against 15.83 and 15.35; and a counted indirect draw's cost per draw, 2.22 and 3.78 against 5.00. Every other workload meets in both sessions, within its spread. The submission meets, judged per submission at 100 a list: 180.5 and 177.2 ns against 936.4 and 937.0 |
| CPU, fixed cost per command list | **missed** in 4 of 9 workloads, 3 as predicted and 1 not predicted | not predicted: a counted indirect draw, 510.4 and 506.4 ns above native against budgets of 415.8 and 420.9, of which the core's list begin accounts for 81.6 ns. It is the miss 1.1.0 published, and no bound was registered for it in this measurement, because one of its configurations could not be timed in the run that precedes a measurement and sets its bounds, where the processor's clock fell below the speed the measurement requires; 1.2 is published with it stated. Predicted, and within their bounds: a draw with a root block, 491.6 and 491.7 against 419.2 and 414.3 (at most 850), and an indexed draw, 491.4 and 590.7 against 414.3 (at most 1,100), in the core's list begin and the root constant `drawId` needs, which leave 47 ns of the indexed draw's 176 above its budget unplaced; a render pass, 453.7 and 453.6 against 398.5 and 398.4 (at most 900), in the pass's scope and the pass itself. Two are not settled, and neither is counted as met: a pipeline switch and draw, 519.4 and 495.4 against 450.5, and a dispatch with a root block, 391.6 and 392.8 against 360.7 and 358.2. Each reads about 100 ns above 1.1.0's own build, timed in the check that opens each session, in both sessions, one tick of the machine's clock, a difference the measurement does not resolve. A check of the two changes made since 1.1.0 to what a command list runs once, its opening and its first claim of frame data, timed both versions in an instrumented build and read them the same to about 1 ns. Every other workload meets in both sessions |
| GPU time, composed frame | met | the paired difference is +284 ns [−236, 1,356], +0.04% |
| Heap allocations per frame | met | counted as C++ `operator new` calls, where the Metal 4 tables count every allocation of the system's heap: 0 against 0 in every judged configuration; RojoRHI's own allocations are 0 in every frame |
| Native calls | met | within the limit in every judged workload |
| Pipelines and native objects after warm-up | met | none in any configuration |

GPU figures outside the composed frame are reported, not judged, and each is read in one session.
This measurement reads a dispatch and a global barrier +20.00%, +4.76%, +1.24%, +0.13%, +0.29% and
+0.06% above native at 1, 10, 100, 1,000, 10,000 and 100,000 a list, the first two one step of the
timer; a draw with a root block and an indexed draw at 100,000 a list +20.42% and +20.11%, about
78 µs of 465 µs, with no cause on record; and a kernel of 2^20 threads, each loading through an
`Addr` at the same base, +87.88%, 29.7 µs of 63.5 µs, where native code reads through a root
descriptor with no descriptor fetch, the cost the API reference states for an `Addr` load on D3D12,
not measured at this size. The last three read the same in 1.1.0's measurement, to within one step
of the timer, and 1.1.0's page did not give them. They are tracked for a future release.

## Vulkan, measured at 1.2.1's tree

The Vulkan backend passes the conformance suite on one GPU, an NVIDIA GeForce RTX 3080 Ti on driver
621.14; other vendors' GPUs and Linux are not tested. Its overhead budgets are not yet met. This
was its first measurement. A first measurement registers no predicted bound for CPU cost, so its
CPU misses are stated here with their cost in a composed frame and hold no release.

1.3.0 carries no Vulkan measurement against native code, by the project's decision to read the
Windows test machine by an unmoved comparison, so the figures below are from its first measurement,
measured at the tree 1.2.1 was cut from. 1.3.0's binary was compared with 1.2.1's in four sessions,
and every judged RojoRHI cell at 100 and 1,000 operations a list is inside its bound. A render
pass's cost per operation reads 0.64% to 0.97% slower, inside the bound of 1.0% that the project's
decision set for it before the comparison ran, and it is tracked for 1.5.0. A 256-byte buffer copy
at 100 a list is not shown by that comparison, since neither of its RojoRHI cells was resolved; it
reads inside at 1,000 a list. A command list's fixed cost, read from lists of one operation, is not
shown by that comparison either.

1.4.0's build was compared with this measurement's binary on 2026-12-25. All 19 judged rows read
inside their margins by their last reading, 16 of them in the first, and the render pass's two only
with the move accepted for 1.3.0: it read 17.38 ns an operation slower at 100 operations a list,
about 1.6%, and 7.39 ns at 1,000. Every reading is in 1.4.0's changelog entry.

Measured on 2026-12-09 on the same machine as the Direct3D 12 measurement: an Intel Core i9-14900K
under Windows 11 build 26300 with the NVIDIA GeForce RTX 3080 Ti, driver 621.14, at v1.2.1's
tree, against native Vulkan code written by hand for each workload. Each timed process ran on one
logical CPU with the processor's clock capped at 5,200 MHz and the GPU's core and memory clocks
locked at 1,920 and 9,501 MHz. Every cost judged at one configuration was timed in two sessions
and read in both, and in some rows the two sessions lie further apart than the measurement's rule
allows it to call settled.

| Budget | Result | Measured |
|---|---|---|
| CPU, per operation | **missed** in 3 of 9 workloads, none predicted, because a first measurement registers no bound | a render pass: 327.97 and 329.25 ns above native in the two sessions against a budget of 35.00, about 2.9 µs of CPU in a composed frame; a pipeline switch and draw: 81.64 and 80.72 against 10.00, about 430 ns a frame; a counted indirect draw's cost per draw: 5.97 and 4.83 against 5.00, over its budget in the first session only, about 4 ns a frame. Together the three cost about 3.4 µs of CPU in a composed frame. Two costs are not settled, each within its budget in both sessions with the sessions further apart than its spread: an indexed draw, 5.28 and 7.28 against 15.00, and a 256-byte upload, 3.75 and 4.33 against 5.00. Every other workload meets in both sessions, within its spread. The submission meets, judged per submission at 100 a list: 332.5 and 208.2 ns against 660.4 and 661.4 |
| CPU, fixed cost per command list | met | in every workload in both sessions. RojoRHI reads below native in 8 of 9 workloads in the first session and in all 9 in the second, by as much as 5,308 ns, and in 8 of 9 workloads the two sessions lie further apart than the 351 ns registered as a fixed cost's spread, up to 5,131 ns apart, which the call of a fixed cost does not weigh; a 256-byte buffer copy reads 1,043 ns above native in the first session against a budget of 118, and meets because its interval, from −649 to 1,477 ns, includes zero. The distance between the sessions is not explained |
| GPU time, composed frame | **missed**, as predicted | +18,674 ns [18,022, 18,892] above native's 858,696 ns, +2.17% against a budget of 1% (predicted at most 4.3%), read in one session. RojoRHI ends every command list with a barrier that makes the GPU's writes to readback memory visible to the CPU once the list's fence is seen, and native code barriers only before what it reads; how the driver spends that time is not established |
| Heap allocations per frame | met | counted as C++ `operator new` calls: 0 against 0 in every judged configuration; RojoRHI's own allocations are 0 in every frame |
| Native calls | **missed** in 1 workload, as predicted | a render pass: 15.016 per operation against native's 8 and a limit of 15, one more for each of its seven RojoRHI calls (predicted at most 15.016), from the query pools a list makes for its timed passes, each costing one reset and one readback a frame. Every other workload is within its limit |
| Pipelines and native objects after warm-up | met | none created in any configuration |

GPU figures outside the composed frame are reported, not judged, and each is read in one session. At
the largest count of each workload they read within +0.3% of native, except a render pass at
10,000 a list, +0.72%, about 130 µs, and the submission at 100 a list, +2.98%. The kernel
workloads read between −4.60% and +15.28%. At lists of one operation the differences are 1.7 to
5.4 µs, which are large against a span of a few microseconds. A 256-byte upload has no GPU span in
native code, and reads 2.7 to 3.0 µs in RojoRHI's.

Work on the CPU cost of all three backends continues, and each backend's next measurement replaces
its table.
