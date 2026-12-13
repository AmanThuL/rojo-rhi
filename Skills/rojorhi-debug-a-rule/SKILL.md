---
name: rojorhi-debug-a-rule
description: Use when a RojoRHI Debug build stops naming a valid-usage rule such as VU-rojo-cmd-0001.
metadata:
  version: "1.3.2"
---

# Debug a RojoRHI Valid-Usage Failure

## When to use

Use this skill when a Debug build using RojoRHI halts and reports a valid-usage identifier of the
form `VU-rojo-<family>-<number>` (such as `VU-rojo-cmd-0001`), whether raised by `ROJORHI_VU` or by
the validation tracker enabled through `DeviceDesc::validation`.

## Steps

1. Record the full identifier `VU-rojo-<family>-<number>` from the error message, and read the
   three lines a failed check prints under it: `Rule:` states the rule, `Fix:` says how to satisfy
   it where the reference has a fix, and `Read:` gives the entry's place as
   `docs/spec/<chapter>.md#<anchor>`.
2. Open the file `Read:` names and read the entry's precondition or ordering contract in full. The
   printed lines are a summary of the reference, which stays the authority.
3. When the message carries no such lines (a message of the validation tracker, or a build of a
   release before 1.3.2), note the `<family>` name (`cmd` in `VU-rojo-cmd-0001`), open
   `docs/agents/valid-usage-<family>.md` (listed in `docs/agents/valid-usage.md`), find the rule,
   and follow its link to the entry in `docs/spec/`.
4. Identify which check tier reported the failure:
   - The Debug tier checks arguments, handle generations (stale or destroyed handles), and scope
     rules through `ROJORHI_VU`, whether or not `DeviceDesc::validation` is set.
   - The validation tracker runs when `DeviceDesc::validation` is enabled in a Debug build. It
     checks barriers, cross-queue ordering (two uses of the same memory on two queues, at least one
     a write, with no fence between), frame joins (compute and copy submissions of a frame that its
     graphics submissions do not wait on), a texture's handoff between queues, tile-mapping order
     across queues, `Layout::Present` before `Queue::present`, and lifetimes (destroying a resource
     that recorded but unsubmitted work references).
5. Fix the caller to satisfy the spec entry. Typical fixes include adding a missing
   `BufferBarrier`, `TextureBarrier`, or `GlobalBarrier` outside any render pass, declaring shader
   accesses through `Addr` or heap indices with `CommandList::declareAccess`, joining compute or
   copy work onto `QueueType::Graphics` with a `FenceValue` wait before `device.endFrame()`, moving
   a swapchain image to `Layout::Present` before `Queue::present`, or delaying `device.destroy`
   until after submission. For example, transitioning a color attachment before presentation:

```cpp
const std::array toPresent{ TextureBarrier{ .texture = image,
                                            .srcStage = Stage::ColorAttachment,
                                            .srcAccess = Access::ColorAttachmentWrite,
                                            .oldLayout = Layout::ColorAttachment,
                                            .newLayout = Layout::Present } };
list.barrier({}, {}, toPresent);
```

6. Rebuild in Debug mode with `DeviceDesc::validation` enabled and re-run to confirm the violation
   is resolved. In a RojoRHI checkout, verify the test suite with:

```
xmake
xmake build RojoRHITests
xmake test RojoRHITests/contract
```

   On macOS, test entries enable `MTL_DEBUG_LAYER=1` themselves. The `death` entry checks that
   misuse stops with its valid-usage identifier.

## Rules that are easy to break

- Never silence, bypass, or disable a check to work around a `VU-rojo-<family>-<number>` failure,
  and never turn off `DeviceDesc::validation` in Debug builds to hide tracker violations.
- Release builds leave every Debug and validation-tracker check out; passing only in Release does
  not mean the call is valid.
- The validation tracker checks necessity as well as sufficiency: an observable access that happens
  to be ordered on one GPU without a barrier is still a violation and must be synchronized.
- Shader accesses through `Addr` or a heap index are untracked unless declared through
  `CommandList::declareAccess`. Observable accesses are attachments, copy and clear endpoints,
  index reads, indirect-argument reads, upscaler inputs and outputs, presented images, and declared
  shader accesses.
- Do not treat barrier advice as a `VU-rojo-*` failure. `Queue::submit` emits barrier advice at
  warning severity, beginning "tracker advice:", with no identifier, and never halts; it flags a
  `BufferBarrier` or same-layout `TextureBarrier` (other than `Layout::Undefined`) that orders no
  observed hazard, or three or more independent dispatches in one list split by non-transitioning
  barriers. A layout transition, a discard from `Layout::Undefined`, and a `GlobalBarrier` are never
  advised.

## Where to read

- `docs/agents/valid-usage.md` and `docs/agents/valid-usage-<family>.md`
- `docs/spec/01-fundamentals.md`, `docs/spec/02-device.md`, `docs/spec/10-queues-and-frames.md`,
  `docs/spec/11-presentation.md`, `docs/spec/13-sparse.md`, and `docs/spec/14-diagnostics.md`
- `docs/guides/getting-started.md`, `Examples/04_GpuDrivenCulling/main.cpp`, and `llms.txt`
