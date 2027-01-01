# 14. Diagnostics

**Status**: Accepted
**API version**: 1.6.0

This chapter specifies four diagnostic channels: the validation tracker with its access
declarations, counters and scope timings here, and programmatic capture in
[part 2](14-diagnostics-part2.md). The others live with the entries
they extend: every object carries a label ([fundamentals](01-fundamentals.md)), debug scopes from
`CommandList::beginScope` ([command recording](07-command-recording.md)) appear as debug groups in
captures on a device created with `DeviceDesc::debugMarkers`, and messages leave through the single
callback `setMessageCallback` ([fundamentals](01-fundamentals.md)), taking a severity and a message.
What the device supports, including upscalers, tile shapes and format support, is reported by
`Device::capabilities` ([device](02-device.md)).

## Validation tracker

The validation tracker is the Validation tier. It and `CommandList::declareAccess` are compiled only
into non-Release (Debug) builds; a Release build contains neither, and `createDevice` with
`DeviceDesc::validation` set returns `ErrorCategory::Unsupported` there ([device](02-device.md)).
Within a non-Release (Debug) build the tracker is selected at run time by `DeviceDesc::validation`
and stays fixed for the device's lifetime. It is backend-neutral code shared by every backend, so a
violation is reported identically wherever it occurs. Rules only the tracker checks go unchecked
on a device created without it, and a violation of one is then undefined behaviour.

| Check | Rules it enforces |
|---|---|
| Every observable access and every barrier: a missing barrier, a stage or access that does not cover the use, a wrong old layout, a layout that does not permit the use | [synchronization](09-synchronization.md) |
| Cross-queue texture handoff, per queue | [synchronization](09-synchronization.md) |
| Cross-queue ordering: two uses of the same memory on two queues, at least one a write, with no fence between | [queues and frames](10-queues-and-frames.md) |
| Frame joins: compute and copy submissions of a frame that its graphics submissions do not wait on | [device](02-device.md) |
| Tile-mapping order: a mapping change and a use of its tiles on another queue with no fence between | [sparse resources](13-sparse.md) |
| Present layout: an image presented in a layout other than `Present` on the graphics queue | [presentation](11-presentation.md) |
| Lifetime: destroying a resource that recorded but unsubmitted work references | [device](02-device.md) |

The observable accesses are attachments, copy and clear endpoints, index reads, indirect-argument
reads, upscaler inputs and outputs, presented images, and the shader accesses declared through
`CommandList::declareAccess`. A shader access through a heap index or an `Addr` that is not
declared is untracked. The tracker checks necessity as well as sufficiency: an observable access
that happens to be ordered on one GPU without a barrier is still reported. Handle generations are
not the tracker's: a stale or destroyed resource handle is rejected by the Debug tier through
`ROJORHI_VU`, with or without the tracker ([fundamentals](01-fundamentals.md)).

A violation is reported through the message callback at error severity, naming its valid-usage
identifier, and is then fatal like a failed `ROJORHI_VU`; a contract test asserts the identifier.

### Barrier advice

The tracker also advises, at warning severity, where a list synchronizes more than its observed
accesses need. Advice is not valid usage: it names no identifier, is never fatal, changes no check
and is absent from a Release build. `Queue::submit` emits it after judging the submission, outside
any lock of the tracker's; a submission a violation ends emits none. The two findings are:

- A barrier record that orders no observed hazard: a `BufferBarrier`, or a `TextureBarrier` with
  equal layouts other than `Layout::Undefined`, without which every later use of its memory in the
  submission, on its queue, passes the same checks. A layout transition, a discard from `Undefined`
  and a `GlobalBarrier` are never advised.
- A run of independent dispatches split by barriers: three or more dispatches of one list, each
  declaring an access and followed by one barrier call that transitions no layout, none conflicting
  with another, and none whose uses need a barrier call of the run before it. With two, the one
  barrier may still be owed to a later reader; from three, two or more calls would become one.

Advice is silent where the tracker cannot judge: memory no earlier use or barrier of the same
submission names, so a record that orders only another submission's work, memory another queue
used, a placed or sparse resource, a record only a later submission's use could need, a draw or
dispatch that declares no access since the memory's last observed write, and past a fixed amount
of state per submission. It reads declared and observed accesses only, so a command that declares
some of its accesses and not others can draw wrong advice. Each finding is reported once per list
label and per device, with the count of the first submission that finds it under that label; a
later, larger count is not reported. Past a fixed number of labels a finding says once that it
stops advising new ones. Every advice message begins `tracker advice:`, which a caller may filter
on; the rest of its text may change in any release.

### `ResourceAccess`
```cpp
struct ResourceAccess {
    Buffer buffer = {}; uint64_t offset = 0, size = kWholeSize;
    Texture texture = {}; SubresourceRange range;
    Stage stage; Access access;
};
```
One shader access the next draw or dispatch makes through a heap index or an `Addr`, declared so
the tracker can check it. Stages and accesses are those of [synchronization](09-synchronization.md);
`SubresourceRange` is defined in [textures and heaps](04-textures-and-heaps.md).

| Field | Meaning |
|---|---|
| `buffer`, `offset`, `size` | Buffer and byte range accessed; `kWholeSize` ([synchronization](09-synchronization-part2.md)) runs to the end of the buffer |
| `texture`, `range` | Texture and subresources accessed |
| `stage` | Shader stage that makes the access |
| `access` | Shader read, shader write, or both |

#### Valid usage
- `VU-rojo-diag-0001` Exactly one of `buffer` and `texture` is not null.
- `VU-rojo-diag-0002` The declared range lies inside the resource: `offset` inside the buffer and
  `offset + size` at most its size unless `size` is `kWholeSize`, or `range` inside the texture's
  mip levels and layers.
- `VU-rojo-diag-0003` `stage` is exactly one of `Stage::VertexShader`, `TaskShader`, `MeshShader`,
  `FragmentShader` and `ComputeShader`, and `access` holds only `Access::ShaderRead` and
  `Access::ShaderWrite`.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Use | read by the tracker only | read by the tracker only | read by the tracker only |
| Cost | native: no native counterpart is needed | native: no native counterpart is needed | native: no native counterpart is needed |

### `CommandList::declareAccess`
```cpp
void CommandList::declareAccess(std::span<const ResourceAccess> accesses) noexcept;
```
Declares shader accesses for the next draw, indexed draw, mesh-task draw or dispatch recorded on
the list, including their indirect forms; several calls before one command accumulate. The tracker
then checks those accesses like any observable access. With validation off the call returns at
once, and in a Release build it is an empty inline function, so declarations cost nothing there;
the consumer and the library are therefore built with the same `NDEBUG` setting. A command that
declares some of its accesses and not others can draw wrong [barrier advice](#barrier-advice).

#### Valid usage
- `VU-rojo-diag-0004` The command list is recording: acquired and not yet ended.
- `VU-rojo-diag-0005` The resource's usage permits the access: a buffer write needs
  `BufferUsage::ShaderWrite`, a read-only texture access needs `TextureUsage::Sampled` or
  `TextureUsage::Storage`, and a texture access containing a write needs `TextureUsage::Storage`.
- `VU-rojo-diag-0006` Each declared `stage` is one the next command runs: `Stage::ComputeShader`
  for a dispatch, a graphics shader stage for a draw.
- `VU-rojo-diag-0007` A draw or dispatch follows the declaration before `CommandList::end`.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | none: recorded for the tracker | none: recorded for the tracker | none: recorded for the tracker |
| Cost | cheap: a tracker record, no native call | cheap: a tracker record, no native call | cheap: a tracker record, no native call |

## Counters and timings

### `Counters`
```cpp
struct Counters {
    uint64_t nativeCreateCalls = 0, nativeRecordCalls = 0, nativeSubmitCalls = 0;
    uint64_t nativeHostCalls = 0;
    uint64_t cpuAllocations = 0, gpuAllocations = 0;
    uint64_t frameDataUploads = 0, frameArenaBytes = 0, frameArenaGrowths = 0;
    uint64_t descriptorWrites = 0;
    uint64_t globalBarriers = 0, bufferBarriers = 0, textureBarriers = 0, nativeBarriers = 0;
    uint64_t pipelinesCreated = 0, pipelineCacheHits = 0, pipelineCacheMisses = 0;
    uint64_t pipelineCompileNanoseconds = 0;
    uint64_t encodersOpened = 0;
    uint64_t deferredDestructionsRetired = 0;
};
```
Plain integer counters, always compiled in, each maintained by a single increment. They count from
device creation and never reset; a caller measures an interval by subtracting two snapshots. They
are backend-neutral, so the measurement methodology scores them on every backend.

| Field | Counts |
|---|---|
| `nativeCreateCalls` | Native calls that create or release objects, views and memory |
| `nativeRecordCalls` | Native calls recorded into command buffers: state, draws, dispatches, copies, barriers |
| `nativeSubmitCalls` | Native queue calls: submission, presentation, tile mapping, fence signals and waits |
| `nativeHostCalls` | Other native calls on the CPU: residency commits, fence queries, timestamp reads |
| `cpuAllocations` | CPU heap allocations RojoRHI makes |
| `gpuAllocations` | Native memory objects created: buffers, textures, heaps and frame-arena pages; on Vulkan, `VkDeviceMemory` objects, which suballocated buffers and textures share. A swapchain's images are not counted: the window system creates them. A `Transient` texture is counted even where it has no memory, like any other texture (on Vulkan, one `VkDeviceMemory` object for a dedicated lazy allocation or dedicated `Gpu` fallback, or the block created for a suballocated fallback); `Counters` reports no texture byte count, and Vulkan's budget-headroom check uses `VkMemoryRequirements::size` for dedicated allocations, the block size for a new block, and none when reusing a block. |
| `frameDataUploads` | `CommandList::uploadFrameData` calls |
| `frameArenaBytes` | Bytes those calls copied, excluding alignment padding |
| `frameArenaGrowths` | Frame-arena growth events |
| `descriptorWrites` | Heap-slot writes: Metal 4 ID-table entries, descriptors on the D3D12 backend |
| `globalBarriers`, `bufferBarriers`, `textureBarriers` | Barrier records passed to `CommandList::barrier`, by kind |
| `nativeBarriers` | Native barrier commands a list records: those `CommandList::barrier` emits after batching and those other commands record; a barrier that creation stages for initial data is not counted |
| `pipelinesCreated` | Pipelines created, including any variant a backend creates on its own; on Metal 4, the discarded unrecorded creation on a recording device is not counted here, in `pipelineCacheHits`, or in `pipelineCacheMisses` |
| `pipelineCacheHits` | Pipeline creations the backend knows the pipeline cache served; on Vulkan, those whose creation feedback is valid and carries the hit |
| `pipelineCacheMisses` | The other pipelines created. On a Vulkan device that returns no valid feedback, every creation counts here, whether or not the cache served it |
| `pipelineCompileNanoseconds` | CPU time spent in pipeline creation; the one timed field, not exact. On Metal 4, covers both the discarded unrecorded creation and the recorded one |
| `encodersOpened` | Native encoders on Metal 4; render passes begun elsewhere |
| `deferredDestructionsRetired` | Deferred destructions that have completed: the native release has run or, where a view or a sampler has no native object, its slot has returned to its heap |

`nativeCreateCalls` is not yet counted alike on every backend. Each backend counts the creations a
caller asks for and the releases a retiring frame makes; a backend's internal objects, and releases
at device destruction or on a failure path, are counted only in places. Compare its values between
two runs on one backend, not between backends. With Vulkan on the Android floor, a buffer counts a
native creation only when it needs a new memory block or memory of its own, which `gpuAllocations`
also counts.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Source | shared code increments each counter at its cause: object and heap-slot creation and release, a submission's fence waits and signals, presentation, tile mapping and fence queries; it also folds in, at submission, the record, barrier and encoder counts a backend notes on a list. The backend adds each list's allocator, command buffer and argument tables, staging buffers, the commit of a submission's lists, the staged upload's commit, the frame-event signal, the queue-progress signal of a compute or copy submission with no lists or several signals, frame-event and fence waits, allocator resets, queue-progress reads, residency commits, counter heaps, timestamp reads and invalidations, and pipeline-cache hits | increments in shared code, except the native calls only the backend makes, which it counts at each native call site | increments in shared code, except the native calls only the backend makes, which it counts at each native call site |
| Cost | cheap: one CPU increment per event, no native call | cheap: one CPU increment per event, no native call | cheap: one CPU increment per event, no native call |

### `Device::counters`
```cpp
Counters Device::counters() const noexcept;
```
Returns a snapshot of the counters by value. Recording counters accumulate in each command list and
fold into the device when the list is submitted, so recording stays lock-free; creation counters
increment on the creating thread, and a list acquired and never submitted contributes none. The call
is free-threaded; a snapshot taken while other threads create objects or submit may miss their
latest increments.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | copy of the device's counters | copy of the device's counters | copy of the device's counters |
| Cost | cheap: a CPU copy, no native call | cheap: a CPU copy, no native call | cheap: a CPU copy, no native call |

### `ScopeTiming`
```cpp
struct ScopeTiming {
    std::string_view label;
    uint64_t frame = 0;
    QueueType queue = QueueType::Graphics;
    uint32_t depth = 0;
    double gpuMilliseconds = 0.0;
    double gpuBeginMilliseconds = 0.0;
};
```
The GPU duration of one debug scope, measured by timestamps the backend writes at the scope's
boundaries; every render pass and every upscale forms its own scope. Timestamps are written only on
a device created with `DeviceDesc::scopeTimings` ([device](02-device.md)); a device without it
writes no timestamp, holds no timestamp storage and reports no scope. Its debug groups and labels
follow `DeviceDesc::debugMarkers` instead.

| Field | Meaning |
|---|---|
| `label` | The scope's label, or the render pass's or upscale's, with the default label substituted for an empty one |
| `frame` | Number of the frame the scope was recorded in, counting `Device::beginFrame` calls from one |
| `queue` | Queue type of the command list that recorded the scope |
| `depth` | Nesting depth; zero for an outermost scope |
| `gpuMilliseconds` | GPU wall time between the scope's two timestamps |
| `gpuBeginMilliseconds` | The scope's begin timestamp on its queue's clock, in milliseconds from a point before the queue's first timestamp, fixed for the device's life, the same for every scope on the queue and otherwise unspecified, so a scope that reports a time begins above zero; the scope ends at `gpuBeginMilliseconds + gpuMilliseconds` |

Durations are wall time, not a sum of shader costs: a nested scope begins no earlier and ends no
later than its parent, so it reports no more than its parent (Metal 4 has one exception, with a late
begin, below), and scopes on different queues overlap each other. On a tile-based GPU a scope inside
a render pass brackets the fragment work finished at its boundaries, not its draws' share of the
pass, and may report a few microseconds inside a much longer pass; a render pass's own load and
store work may fall partly outside its duration. A render pass, or a scope outside one, that records
nothing is still reported, with a duration of about zero, and is not an untimed scope. A backend may
leave a scope inside a render pass untimed, an empty one included; it is still reported, with zero
in both fields.

Begin times order the scopes of one queue, in one frame or in different frames: a timestamp the GPU
wrote later is never the smaller. The time between two of them is GPU wall time where the GPU stayed
busy between them. Where it idled, the queue's clock may have stopped, and the time reads short by
up to the idle time; D3D12 says so of its counter, and then a queue's span lies between the time the
GPU was busy and its wall time. The shares below do not change, since they measure no idle time. A
time compares with nothing on another queue or a CPU clock. A scope that reports no time, because it
is untimed, its timestamps were never written, the device reports no timestamp frequency or, on
Vulkan, its queue's clock wrapped unseen, reports zero in both fields.

A scope's wall time includes the time its work waits for earlier work, at a barrier or for the GPU,
where that wait falls after its begin timestamp, and one scope may begin before the scope ahead of
it ends, as a render pass may on a tile-based GPU, where its begin timestamp can be written while
its fragment stage still waits. Whether it does is the GPU's scheduling, and the same pass may do so
in one run and not in the next. A scope may also begin late: on Metal 4 the begin timestamp of a
scope outside a render pass, and of an upscale, may be written after that scope's own work has
started or even finished. The scope then reports less than its work took, at worst almost nothing,
and the shares below give the missing time to no scope but an ancestor; its end is written no
earlier than its work ends. A render pass nested in such a scope may then begin before it and report
more than it, the one exception to the nesting above. To give each scope its share of a queue's time
without counting that overlap twice, a consumer takes the scopes in the span's order and, for each,
its end less the later of its begin and the latest end of any earlier scope on the queue that is not
its ancestor, carried from frame to frame and never below zero. This is serial attribution: overlap
goes to the earlier scope, a scope keeps its children's time, and the outermost scopes' shares sum
to no more than the queue's span, its latest end less its earliest begin over the scopes that report
a time. It removes no wait for untimed work or for another queue.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Timestamps | with `scopeTimings` only, `MTL4::CounterHeap`s of timestamps the device owns per frame slot: up to eight of 4,096 timestamps, each created when a scope first needs it, so 16,384 scopes a frame. A render pass writes its pair on its single render encoder, at `MTL4::TimestampGranularityPrecise`: the begin timestamp first on that encoder, with `MTL4::RenderCommandEncoder::writeTimestamp` after `MTL::RenderStageVertex`, so its time leaves out the kernels of leading counted draws that run ahead of that encoder ([GPU-driven](08-gpu-driven.md)), whose compute encoder waits for no earlier work and may overlap it, while the setup work of later counted draws runs on that encoder and counts inside the pass's time; the end timestamp after `MTL::RenderStageFragment` on that same encoder, which stays open after the pass. A pass with later counted draws can report a longer span than in 1.5.1 for the same work, and a span is not the pass's cost. The encoder of a pass that records nothing, opened at `endRenderPass`, writes both. A pass's load, store and resolve work may fall partly outside its pair, so a pass that records nothing may report about zero. Inside a pass only the pass is timed: a scope there writes a debug group on the render encoder with `debugMarkers` and no timestamp, claims no pair and reports zero in both fields (observed on one Apple M4 Pro under macOS 27.3.1, not documented by Apple: a scope's time there was zero or about zero, or about the whole pass's, never a part's cost). Metal may never write a timestamp after the fragment stage of a render encoder that draws nothing, so the end of a pass whose encoder holds no draw, a pass that records nothing included, goes after `MTL::RenderStageVertex` instead, at the encoder's start. `MTL4::CommandBuffer::writeTimestampIntoHeap` between encoders writes the pair of a scope outside a render pass and of an upscale (around its carrier encoder and MetalFX's encoders). Metal captures such a timestamp once the work ahead of it in the command buffer is complete, and says that the work after it may or may not have started by then, so the begin of such a scope can be late, as above (seen on an Apple M3 Max; a render pass's pair is not affected, since Metal writes an encoder's timestamp before the named stage begins). A scope past that capacity, or whose heap Metal refuses (Metal allows 32 counter heaps per process or on the system; a refused heap is requested again after its frame slot's reuse), reports no time, and `Device::beginFrame` logs one warning naming the frame | with `scopeTimings` only, `D3D12_QUERY_TYPE_TIMESTAMP` queries, each sampled once the GPU has finished the work ahead of it on the queue, so a scope's begin follows the ends of the earlier scopes that are not its ancestors and the derivation above returns its wall time; a scope inside a render pass is timed too | with `scopeTimings` only, `VK_QUERY_TYPE_TIMESTAMP` queries in pools of one size that each command list owns, at first 256 queries, made when a recording first needs one more and kept, so recording takes no lock. After a recording that needed more than one pool, acquisition skips resetting them and the next recording's first claim destroys them and sizes the pool to the power of two that holds every query that recording claimed, at most 65,536, never shrinking. A scope inside a render pass is timed too. `vkCmdWriteTimestamp2` at `VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT` writes each end of a scope. A recording holds 65,536 queries, 32,768 scopes; the scopes past them go untimed, with one warning a frame. A graphics family, where every queue is, that reports a `timestampValidBits` of 0 makes `Capabilities::scopeTimings` false, and no query is made. A pool is reset from the host with `vkResetQueryPool` when it is made and, unless the next claim will destroy the pools, when its list is next acquired, and read at the frame wait by `vkGetQueryPoolResults` with `VK_QUERY_RESULT_WITH_AVAILABILITY_BIT`; a query the GPU has not written reports no time |
| Conversion | GPU ticks, converted through `MTL::Device::queryTimestampFrequency`, read once at device creation; a begin time is counted from a base tick the device keeps for each queue, subtracted before the conversion; that entries of different heaps and frames share one origin is not documented, and is checked by the conformance case on the GPUs it runs; an entry Metal resolves as unwritten gives 0 | the queue's `GetTimestampFrequency`; a begin time is counted from the queue's base tick. Two timestamps of one command list always compare; across lists Direct3D 12 promises it only with stable power, which RojoRHI never sets, because the counter may stop while the GPU idles. That times of different lists and frames keep their order and one origin is not documented, and is checked by the conformance case on the GPUs it runs, as on Metal 4 | `VkPhysicalDeviceLimits::timestampPeriod`, the nanoseconds of a tick; a begin time is counted from the queue's base tick. Vulkan orders the timestamps of different submissions only with calibrated timestamps enabled, which the desktop floor requires and without which, on the Android floor, `Capabilities::scopeTimings` is false. A clock of fewer than 64 bits wraps to zero: a duration is taken modulo the clock's range, and each begin is carried past the wraps into one count that only grows, a tick being placed within half the range of the highest seen. A queue that writes no timestamp for more than half the range, about 34 s on a 36-bit clock of a nanosecond a tick, can lose a wrap, and its later begins then report no time, with a warning |
| Cost | cheap: without `scopeTimings` none, the claim returning at once; with it a pair claimed with one atomic add and two timestamp writes (none for a scope inside a pass); while Metal refuses a heap, one failed `MTL::Device::newCounterHeap` per frame for each refused heap the frame needs (more only when threads race to create it); outside a pass a scope boundary ends the open encoder, and a pass's writes add no encoder. Measured on an Apple M3 Max (2026-10-19): a command buffer's `writeTimestampIntoHeap` costs about 1.5 µs of CPU and two allocations per write, and a pair of them around a render encoder made its draws about four times slower on the GPU (10,000 one-pixel draws in a pass); an encoder's `writeTimestamp`, precise or relaxed, costs neither measurably, so a pass's pair goes on its encoder. Moving the pair there took a frame of 10,000 such draws from 836 to 384 µs of GPU time (the native arm's 385) and a frame of one draw from 10.5 to 7.3 µs of CPU and from 21 to 18 allocations (Release, validation off, six processes each). On an Apple M4 Pro under macOS 27.2.1 (2026-11-18) a command buffer's write costs about one allocation: moving passes' pairs onto their encoders saved 204 allocations a frame for 200 writes, 2,006 for 2,000 and 21 for 20 (Release, validation off, the median of 200 frames after 50 warm-up frames); its CPU and GPU cost there was not measured | native: timestamp queries; none without `scopeTimings` | native: timestamp queries; none without `scopeTimings` |

### `Device::scopeTimings`
```cpp
std::span<const ScopeTiming> Device::scopeTimings() noexcept;
```
Returns the scopes of the frame the most recent `Device::beginFrame` waited for, the frame
`framesInFlight` frames before the one it opened. Timestamps become readable only once their frame
retires, and that wait is the one point where retirement is already proven, so reading them never
stalls. Records are in submission order per queue, and within a command list in the order the
scopes began, a parent before its children. The span is empty until a frame has retired, empty
for a frame with no scopes, and always empty on a device created without `DeviceDesc::scopeTimings`
or whose `Capabilities::scopeTimings` is `false` ([device](02-device-part2.md#capabilities)).
That bit gates no entry: `DeviceDesc::scopeTimings` asks before it can be read, so such a device is
created all the same and reports nothing. The span is owned by the device, labels included, and
invalidated by the next `Device::beginFrame`.

#### Valid usage
- None.
#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::CounterHeap::resolveCounterRange` once per heap the retired frame used, at `beginFrame`, then `invalidateCounterRange` over the used range; nothing without `scopeTimings` | each list resolves its queries at `CommandList::end` with `ResolveQueryData` into its own readback buffers, read at the frame wait in `beginFrame`; nothing without `scopeTimings` | `vkGetQueryPoolResults` at `beginFrame`; nothing without `scopeTimings` |
| Cost | native: timestamps resolved at the frame wait | native: timestamps resolved at each list's `end`, read at the frame wait | native: timestamps resolved at the frame wait |
