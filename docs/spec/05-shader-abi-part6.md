# 05. Shader ABI (continued)

**Status**: Accepted
**API version**: 1.6.0
**Entries**: none

This part defines the Vulkan bindings for a fragment's read of a color attachment in its pass and
the Metal 4 `noposition` header line;
[part 1](05-shader-abi.md) defines the model and the global bindings,
[part 4](05-shader-abi-part4.md) defines packaged libraries and Vulkan's Android-floor bindings,
and [part 5](05-shader-abi-part5.md#rojorhireadcolorattachment) defines the shader function. It
adds no entry to the interface.

## Color attachment reads on Vulkan

A fragment's read of a color attachment of its pass is an input attachment on Vulkan, the one
descriptor of the ABI with a set and a binding. The module declares four on both Vulkan targets,
and a consumer declares none:

| Set | Binding | Descriptor type | Input attachment index | Holds |
|---|---|---|---|---|
| 1 | `i`, from 0 to 3 | `VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT`, one descriptor | `i` | the view of color attachment `i` of the open pass |

An entry's module holds only the ones it reads, because an input attachment index at or above a
pipeline's color attachment count is invalid (`VUID-VkGraphicsPipelineCreateInfo-renderPass-09652`,
Vulkan 1.4.368). Only a pipeline whose fragment entry reads has set 1; every other pipeline is
created and bound as before, on both floors. The image is in
`VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ` as attachment and as descriptor, and the device enables
`dynamicRenderingLocalRead` where it reports `Capabilities::colorAttachmentRead`.

These bindings and the `colorreads` line moved `ROJORHI_SHADER_ABI_VERSION` from 3 to 4 in 1.4.3.
A library packaged for an earlier release carries 3 and is refused with `ShaderAbiMismatch`,
whether or not it reads, as an earlier RojoRHI refuses one of this release, on every backend:
without the move, a reading library would fail on an unknown header line under one backend and
load under another. A consumer rebuilds its libraries with the module of the release it pins.

**On the desktop floor** there is still no pipeline layout and no descriptor set object. A reading
pipeline passes one descriptor mapping for each index its entry reads,
`VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT` over `VK_SPIRV_RESOURCE_TYPE_ALL_EXT`,
each with its own offset into the 16 bytes of push data that follow the 20: `beginRenderPass`
pushes up to four heap indices there. The descriptors are in the resource heap, written when the
texture is created ([textures](04-textures-and-heaps.md#textureusage)), so recording writes none.

**On the Android floor** set 0 cannot hold an input attachment: its bindings are update-after-bind,
which the type forbids (`VUID-VkDescriptorSetLayoutBindingFlagsCreateInfo-None-03011`). Set 1 is
not update-after-bind and is visible to the fragment stage only. Where the device reports the bit
it has a second set layout and a second pipeline layout, of set 0, set 1 and the same push constant
range, and a reading pipeline is created with that layout. The two pipeline layouts are compatible
for set 0 and for the push constants, so a list binds set 0 once and pushes as before. Each command
list owns the descriptor pool its sets come from, made at its first reading pass and reset when
the list is reused: `beginRenderPass` allocates one set for a pass with a `readInPass` attachment
and writes those attachments' views, and `setPipeline` binds it for a reading pipeline. Recording
takes no lock for it. The view count leaves room for the four
([limits](15-formats-and-limits-part2.md#the-android-floor)). The rule's module check passes an
input attachment at set 1, binding 0 to 3, whose input attachment index equals its binding, and
fails anything else in set 1.

The conformance cases run both bindings through RojoRHI and pass on one GPU (NVIDIA GeForce RTX 3080
Ti, driver 621.14, under the validation layer); on Android nothing has run.

## The `noposition` line

Since 1.4.3 a `.metal4lib`, and no other container, carries one `noposition <name>` line for each
vertex entry whose Metal Shading Language function returns `void`, so it outputs no position; the
Metal compiler refuses any other vertex function without a position. The lines stand after the
`entry` lines and before every `colorreads` line and `metallib <bytes>`. The writer emits them in
entry order, and a reader accepts them in any order. A `.metal4lib` with no `noposition` line is
valid and means every vertex entry outputs a position.

`Tools/shader_library.py` requires `--msl` for a `.metal4lib` and ignores comments, string literals
and preprocessor directives when reading the MSL. A vertex entry missing from the MSL fails
packaging naming the entry. The readers of `.d3d12lib`, `.vklib`, `.sets.vklib` and `.nulllib`
refuse `noposition` with `ErrorCategory::DriverFailure` naming the line.

Malformed in a `.metal4lib`, and `ErrorCategory::DriverFailure` naming the line, are a `noposition`
line before any `entry` line, a line not of the form `noposition <name>` (bare `noposition`, empty
name, extra spaces or multiple names), a name that repeats, is no entry of the library or is not a
vertex entry, an `entry` or unknown line after it, and a `noposition` line after a `colorreads`
line.

Without a fragment entry, `Device::createPipeline` on Metal 4 enables rasterization exactly when no
`noposition` line names the vertex entry ([pipelines](06-pipelines-part2.md#devicecreatepipeline)).
With a fragment entry, rasterization stays on. A `void` vertex entry that no line names is created
with rasterization on, and Metal refuses it with `ErrorCategory::DriverFailure`. The line came with
ABI value 4, so a reader of an earlier release never meets it: it refuses the library with
`ErrorCategory::ShaderAbiMismatch`.
