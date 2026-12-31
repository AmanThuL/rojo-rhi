# 01. Fundamentals, part 2

**Status**: Accepted
**API version**: 1.5.2

This part continues [fundamentals](01-fundamentals.md) with the rectangle type, labels, the message
callback and the version macros. Notation and cost classes follow [conventions](00-conventions.md).

## Entries

### `Rect2D`
```cpp
struct Rect2D { uint32_t x = 0, y = 0, width = 0, height = 0; };
```
A rectangle in framebuffer pixels with its origin at the top-left: a render area or a scissor
rectangle ([command recording](07-command-recording.md), [pipelines](06-pipelines.md)).

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Type | `MTL::ScissorRect`; a render area is the `MTL4::RenderPassDescriptor` render-target size plus a scissor | `D3D12_RECT` | `VkRect2D` |
| Cost | native | native: right and bottom computed from width and height | native |

### `Label`
```cpp
// std::string_view label
// A member of every descriptor, or a parameter of every creation call, that names an object.
```
Every GPU object RojoRHI creates carries a label, applied to the native object and used in
captures, debug groups, timings and messages. A caller-supplied label is copied at creation and
used verbatim, keeping the caller's own prefix; RojoRHI never rewrites, prefixes or truncates it.

An empty label is replaced by a default that follows the naming convention: lowercase,
dot-separated, the `rojorhi.` prefix, the object kind, then its state where one distinguishes it,
then `unnamed`. Examples: `rojorhi.buffer.unnamed`, `rojorhi.texture.placed.unnamed`,
`rojorhi.pipeline.unnamed`, `rojorhi.pass.unnamed`. The kinds are `device`, `buffer`, `texture`,
`view`, `sampler`, `pipeline`, `shaderlibrary`, `heap`, `fence`, `upscaler`, `swapchain`,
`commandlist`, `pass` and `scope`; the state `placed` marks a resource created in a `Heap`. Objects
RojoRHI creates for itself, such as frame arenas, are labelled `rojorhi.<subsystem>.<name>`.

#### Valid usage
- `VU-rojo-core-0006` A label is valid UTF-8.
- `VU-rojo-core-0007` A label contains no NUL character.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `setLabel` on the object or, for pipelines and samplers, on its descriptor before creation; a command list's label goes on its command buffer, which keeps it, so a list acquired again with the same label sends none; on a device created with `debugMarkers` or `enableCapture`, its scopes and passes are debug groups and the encoders it opens take the innermost scope's label, else the list's | `ID3D12Object::SetName` | `vkSetDebugUtilsObjectNameEXT` |
| Cost | native: a short label costs Metal a converted copy and an allocation per call, which an unchanged list label and unlabelled encoders avoid | native: one UTF-16 conversion | native |

### `MessageCallback`
```cpp
enum class MessageSeverity : uint8_t {
    Info,      // routine progress or configuration detail
    Warning,   // a recoverable condition worth reporting
    Error,     // a failure, including the text of a violated valid-usage rule
};
using MessageCallback = void (*)(MessageSeverity severity, std::string_view message, void* user);
```
Every diagnostic RojoRHI emits leaves through one process-wide callback: backend messages,
validation-tracker reports, the text of a violated rule before the process terminates, and the
native API's own messages where the backend can route them. `message` is valid only for the
duration of the call; `user` is the pointer given to `setMessageCallback`. A message reporting a
valid-usage violation begins with its identifier. A message emitted from inside the callback,
including the report of `VU-rojo-core-0008` itself, goes to the default sink instead.

A callback must return normally: an exception or a `longjmp` leaving it unwinds through RojoRHI
frames and is undefined behaviour. It may run on any thread, so it must be thread-safe.

#### Valid usage
- `VU-rojo-core-0008` A message callback calls no RojoRHI entry point, including
  `setMessageCallback`.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Native source | `MTL4::CommitFeedback` errors from `Queue::submit` in Debug builds on a device created with `DeviceDesc::validation` (none in Release or without `validation`), drain-commit warnings at `destroyDevice`, and backend messages; Metal API validation (`MTL_DEBUG_LAYER`) prints to the process log and is not routed (unverified that it cannot be) | `ID3D12InfoQueue1::RegisterMessageCallback` | `vkCreateDebugUtilsMessengerEXT` |
| Cost | native | native | native |

### `setMessageCallback`
```cpp
void setMessageCallback(MessageCallback callback, void* user) noexcept;
```
Installs the process-wide message sink. `nullptr` restores the default, which writes each message
to stderr. The new callback receives every message emitted after the call returns. A message the
shared core aborts after (a failed valid-usage check, an internal error or a fatal core failure)
goes to stderr as well once the callback returns, and so does one a backend aborts after (a
debug-layer error or a fatal native failure). Free-threaded. The caller keeps every callback passed
to `setMessageCallback`, and its `user`, valid until the process ends, even after another callback
or `nullptr` replaces it; no check can observe that lifetime, so it is a requirement of this entry
and not a rule. A replaced callback may still be called with its `user` after this call returns,
from any thread: `setMessageCallback` does not wait for a thread that already copied them, and that
thread may be one the native API owns. Install one callback for the life of the process, with `user`
pointing at something that lives as long. Destroying the device is not the end either: on Metal 4,
in a Debug build on a device created with `DeviceDesc::validation`, the message for a failed commit
may arrive after the device is destroyed.

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | none: RojoRHI state | none: RojoRHI state; the backend's `RegisterMessageCallback` forwards to it | none: RojoRHI state; the messenger forwards to it |
| Cost | native | native | native |

### `ROJORHI_VERSION_*`
```cpp
// <rojoRHI/RHI.h>
#define ROJORHI_VERSION_MAJOR 1
#define ROJORHI_VERSION_MINOR 5
#define ROJORHI_VERSION_PATCH 2
```
The version of the interface the headers declare. RojoRHI is built from source, so no binary
compatibility is promised. Before `1.0.0` the interface shipped as `0.y.z`, and a breaking change
bumped the minor version. `1.0.0` was released once the Metal 4 backend and the D3D12 backend both
passed conformance on hardware and the driving consumer had moved to the interface; from then on a
break needs a major version and a superseding decision record. Within a major version a release may
add to the interface in its second number or, from 1.4.1, in its third, which is where this differs
from Semantic Versioning 2.0. Releases are tagged `vX.Y.Z`, so a consumer can pin a tag rather than
a commit. `CHANGELOG.md` records what each release changes, and from 1.4.1 an entry opens with what
the release adds to the interface and whether the shader ABI version moved.

The shader ABI is versioned separately by `ROJORHI_SHADER_ABI_VERSION`, specified in
[shader ABI](05-shader-abi.md).

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Native counterpart | none: compile-time constants | none | none |
| Cost | native: no run-time work | native: no run-time work | native: no run-time work |
