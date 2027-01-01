# Changelog

## 1.6.0 (2027-01-01)

- Interface: `Capabilities::linearSrgbResolve` is added. `ROJORHI_VERSION_*` is 1.6.0.
- Shader ABI: unchanged.
- `ROJORHI_SHADER_ABI_VERSION` stays 4, so shader libraries packaged with 1.5.2 still load; the pins
  of Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK (1.619.6) have not moved.
- **1.6.0 is the last minor release of 1.x.** After it the 1.x line gets critical fixes only.
- Added `Capabilities::linearSrgbResolve`, informational: `true` where a multisample resolve of an
  sRGB format averages linear values and `false` where no space is promised. D3D12 and Metal 4
  report `true`; Vulkan reports it where the optional `VK_KHR_maintenance10` shows that the device
  applies the conversion or lets the backend ask for it, which it then does on each sRGB resolve;
  Null reports `false`. Read on an RTX 3080 Ti through D3D12 and Vulkan, and on an Apple M4 Pro
  through Metal 4 at 2 and 4 samples; other GPUs and iOS are unverified.
- **Changed, and may need action:** on Metal 4, `Device::createTexture` now returns
  `ErrorCategory::Unsupported` for a `Tex1D` or `Tex1DArray` texture whose usage contains
  `TextureUsage::RenderTarget`, and `Device::placementRequirements` returns a size and alignment of
  0 for it. This affects a program that sets that usage on a 1D texture on Metal 4, even if it never
  renders to it. Drop the usage, or use a `Tex2D` of height 1 as the render target; a 1D texture
  that is only cleared takes `Storage` instead, where the format supports it. The reason: Metal has
  no render pass attachment of a 1D type (observed on one Apple M4 Pro, through Metal's validation
  layer; other Apple GPUs and iOS are unverified). D3D12 and Vulkan do not change. The refusal's
  message now also names a BC format, where it said "unknown".
- Correction: the reference now names the depth formats in `Tex1D`, `Tex1DArray` and `Tex3D` among
  what Metal 4 refuses; it refused them already, and its behaviour does not change. The reference's
  `FormatCapabilities` sentence is corrected too: a member is `true` only when each operation it
  names works for every texture type the device can create in the format with the usage that
  operation needs, where valid usage allows that type.
- On Vulkan, `createDevice` now counts the memory a `Memory::Gpu` heap needs when it picks the GPU.
  A GPU on which buffers and the floor's image formats share no memory type, or share none that a
  `Gpu` allocation takes, is passed over for the next that meets the floor, and with none left
  `createDevice` fails with the first GPU's reason. Before, the first such GPU was picked, and then
  creation failed or, where the shared types were ones `Gpu` does not take, every `Gpu` heap failed.
- On Vulkan, a command list whose recording needed more than one timestamp query pool now destroys
  those pools at its next recording's first timed scope and sizes its pool to the power of two that
  holds every query that recording claimed, at most 2^16, never shrinking. A list that times the
  same scopes each frame then calls `vkResetQueryPool` once at acquisition and
  `vkGetQueryPoolResults` once at the frame wait, instead of once per 128 scopes. Acquisition skips
  resetting pools that the next claim will destroy (keeping the count across recordings without
  timed scopes), and each destroyed pool counts one `Counters::nativeCreateCalls`, while a new pool
  still counts one `nativeCreateCalls` and one `Counters::nativeHostCalls` for its reset.
- In the API reference, blending into an sRGB format (chapter 15) and resolving one where
  `Capabilities::linearSrgbResolve` is reported (chapter 07) promise linear space and treat rounding
  as measured, not bounded; Metal documents no blend rule, so that rests on an Apple M4 Pro (other
  GPUs and iOS unverified). Measured blends stayed within one code of the nearest to the exact
  result, and the measured resolve stored the nearest. No behaviour changes. As advice from that
  measurement, not as a bound, allow at least two codes (twice the measured one code) in a blended
  sRGB target when comparing images across the GPUs measured; unmeasured inputs or GPUs may differ
  by more.
- Correction: chapter 15 part 3 promised that linear filtering of an sRGB format stays within 1/255
  of the exact linear mean. That rested on one RTX 3080 Ti run, and block-compressed BC1 and BC3
  sRGB missed it on the same GPU; no native API bounds a filtered sRGB mean. The reference now
  promises decode to linear before filtering and treats rounding as measured (other vendors
  unverified): uncompressed sRGB results stayed within 1/255 in linear space of the exact mean,
  while BC1 and BC3 on the RTX 3080 Ti lay up to 0.0043 in linear space (1/255 plus 0.0004), and the
  distances of the other block-compressed formats and of the Apple M4 Pro (which passes the test's
  2/255) were not recorded. No behaviour changes. As advice from these measurements, not as a bound,
  allow at least 2/255 in linear space (twice 1/255) for an uncompressed linearly filtered sRGB
  texture and at least 0.009 in linear space (about twice 0.0043) for a block-compressed sRGB one
  when comparing images across the GPUs measured; unmeasured inputs, formats or GPUs may differ by
  more.
- In the API reference, a texture read of a color format that returns more components than the
  format has now promises 0 for a missing red, green or blue and 1 for a missing alpha, in the
  read's numeric class (`1.0` for float-class formats, `1` for unsigned-integer formats), across
  sampled, storage and multisample reads, block-compressed formats included. A depth format gives
  its depth in the first component; its other components are undefined, because Metal leaves them
  so. The native APIs supply these values and the shader module adds nothing. No behaviour changes;
  nothing is required of a consumer unless a shader reads the other components of a depth view.
- In the API reference, the `rojoRHI::sampler` entry moved unchanged from chapter 05 part 2 to part
  3; a link to its old anchor no longer finds it.
- Correction: chapter 05 part 5 stated that the Metal Shading Language Specification does not state
  the value of a missing channel. Section 6.13, page 240 of the 2026-06-04 specification
  (<https://developer.apple.com/metal/Metal-Shading-Language-Specification.pdf#page=240>) defines 0
  for missing non-alpha color components and 1 for alpha (integral `0x1` for integer components),
  and leaves unspecified components of depth or stencil formats undefined; the entry now refers to
  the rule above.
- Correction: chapter 04 part 2 stated that a `ClampToBorder` sampler reads missing components as 0
  for green and blue and 1 for alpha next to a sentence including depth views, which could be read
  as a promise for depth formats. That text now refers to the rule above, keeping the promise for
  color formats and leaving a depth format's other components undefined per the Metal Shading
  Language Specification (2026-06-04, section 6.13, page 240), HLSL's "Default Values for Missing
  Components in a Texture"
  (<https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-to-type>) and
  Vulkan 1.4.368, chapter "Images", "Component Substitution".
- On every backend, `Device::address`, `Device::cpuPointer` and both `Device::tileShape` overloads
  now read a handle's record under its pool's lock. In Release builds, on a handle that is no longer
  live, they return a null `Addr`, `nullptr` or an empty `TileShape` instead of reading a null,
  reset or reused record. Calling them on such a handle remains undefined under chapter 01 of the
  reference, and Debug builds keep their valid-usage checks unchanged.
- In CMake builds on Metal 4, the backend's kernels and the shaders packaged with
  `rojorhi_embed_shader` (the ImGui adapter's and the Starter's among them) now depend on the Metal
  compiler and SDK identity read at configure time, so a kept build folder rebuilds them once when
  CMake configures again after a compiler or SDK update. After such an update, or a switch to
  another Xcode, configure again before you build: a build alone may not notice it. This was checked
  with mock tools; no Xcode update has run it. Updating a kept Metal 4 CMake build folder to 1.6.0
  rebuilds those outputs once.
- Added a standalone UIKit triangle example under `Examples/UIKit/` (`UIKitTriangle`), built for iOS
  device (unsigned) and simulator (ad hoc signed) on `metal4` with `--rojorhi_examples=y` and
  sharing `02_Triangle/Triangle.slang`. In the simulator, where `createDevice` refuses because the
  simulator has no Metal 4 GPU, it stays open and displays the refusal message in the safe area. iOS
  is not a supported platform: nothing, this example included, has run on an iOS device, so drawing,
  rotation and background handling are unverified.
- In the iOS 27.3 simulator (iPhone 18 Pro), in Debug, where no Metal 4 device opens, the Null
  backend's suites pass: contract (795 pass, 2 skipped), death (701 pass, 1 skipped, 2 fail as
  expected), ImGui adapter (14 pass, 1 skipped) and ABI (13 pass, 4 skipped). So do the Metal 4
  build's ABI cases (13 pass, 4 skipped) and the cases that need no device (3 pass).
- `Examples/07_Upscaling` now takes the scale range of the first non-`XeSS` upscaler in
  `Capabilities::upscalers`, as `UpscalerKind::Auto` does, clamps its scale to `[minInputScale,
  maxInputScale]`, and rounds its input extent up, so that an odd output size does not fall below
  `minInputScale`.
- **Known issue:** on one Apple M4 Pro under macOS 27.3.1 (a `Mac16,11` Mac mini), 4 test runs
  failed in a pass with a counted mesh draw of `maxCount` 65,536 and count 16,384 while another
  program was drawing, each time with a macOS GPU restart (see 1.5.2). The cause is not known, and
  neither RojoRHI nor the other program is ruled out. The test suite leaves the 65,536-record step
  of the counted mesh case out on that Mac mini; it last passed there on 2026-12-30, the day it also
  failed four times, each time with a GPU restart.
- **How 1.6.0 was measured.** Speed was not measured again for 1.6.0, and no speed claim is made.
  Accurate measurement is paused for now. 1.6.0 changed timed files of all three backends.
  - **Rough checks** compared old against new in turns, in pairs. Clear means slower in at least 10
    of 12 pairs, or at least five in six when more pairs are run, with a median difference above
    both 5% and 0.5 ns an operation. These checks are no evidence for a budget and none of a gain.
    - Vulkan, one timestamp query pool (NVIDIA GeForce RTX 3080 Ti): the six rows of the render pass
      workload, which times its passes, 12 pairs a row, showed no clear slowdown. The change is a
      functional fix, and no gain is claimed.
    - Metal 4, device queries read under the handle's lock (Apple M4 Pro, Release, a loop outside
      the repository, 24 pairs, no GPU work): `Device::address` took 4.39 ns before and 4.35 ns
      after. `Device::cpuPointer` took 7.66 ns before and 7.92 ns after, slower in 23 of 24 pairs,
      with a median difference of +3.2%: below what counts as clear, but consistent.
      `Device::tileShape` was not timed, and neither D3D12 nor Vulkan was.
    - `Capabilities::linearSrgbResolve`: no rough check, because no timed workload resolves.
  - **The latest nightly comparison** of D3D12 and Vulkan, of 2027-01-01, ran at the development
    repository's `e6421a88`, which holds all of 1.6.0's timed changes to both. A margin is a fifth
    of a row's budget, in ns an operation. The reference binaries were built by MSVC 19.52.37029 and
    this release's by 19.52.37032, so the compiler's share of a reading is not separated.
    - **Vulkan:** the dispatch with a root block at 100 a list is not settled, and no cause was
      found. It read -15.00 ns, which could not be judged, then +15.38 and +3.38 ns, both slower
      than its margin of 3.00 ns; the reference read against itself gave +2.25 and -2.25 ns beside
      those two. Native code moved too, the reference and this release come from different
      compilers, and the row's readings since 2026-12-27 lie between -21.1 and +15.4 ns. No rough
      check was run on it. Two more rows are not settled. The indexed draw at 100 a list read +28.25
      and -7.00 ns, native code moving too both times, and then -16.12 ns, which could not be
      judged. The 256-byte buffer copy at 100 a list, not settled in 1.5.2, could not be judged,
      then read -4.25 ns, native code moving too, and then could not be judged again. A fourth
      reading of those two rows did not count, because another project's CI job ran on the machine
      during it; that run did not time the dispatch with a root block. The pipeline switch and draw
      at 1,000 a list, not settled in 1.5.2, read inside its margin. The render pass at 1,000 a list
      read +12.05 ns against a margin of 7.01, inside only by the move of up to 10.30 ns accepted
      for 1.3.0 on 2026-12-10 (the margin is counted on top of the accepted move). The pipeline
      switch and draw and the 256-byte upload, each at 100 a list, read faster than their margins
      twice; no gain is claimed.
    - **D3D12:** no row read slower than its margin. The render pass at 1,000 a list (-22.18 and
      -9.96 ns, native code -1.20 and -0.76 ns) and the submission at 100 a list (-264.12 and
      -457.62 ns, native code +43.38 and -108.00 ns) read faster than their margins twice; no gain
      is claimed. All other rows read inside, the counted indirect draw at 100 and 1,000 draws in
      its second reading.
  - **Metal 4:** the night of 2027-01-01 timed nothing, because a macOS service kept a core busy, so
    no night has timed `e6421a88` on Metal 4. The latest night with readings is that of 2026-12-31,
    at the development repository's `e83ee1d3`. It passed, with all 17 judged rows read; the render
    pass at 100, 1,000 and 10,000 a list is set aside and not judged, because the machine's
    processor clock moves it by far more than its margin. That night does not hold three of 1.6.0's
    changes to Metal 4's library code: the report of linear sRGB resolves, the device queries read
    under the handle's lock and the refusal of 1D render targets. Two other changes count as
    unmeasured for Metal 4 and touched none of its library code: Vulkan's one timestamp query pool,
    which changed a Vulkan check in the benchmark, and the leaving out of the 65,536-record step,
    which changed the test target in the xmake build file. The submission at 100 a list, listed as
    not settled from 1.4.4 to 1.5.2 and read at +6.87 and +3.44 ns on 2026-12-29, is cleared: it
    read -1.25 ns, inside its margin of 3.02, on 2026-12-31.

## 1.5.2 (2026-12-31)

- Interface: unchanged. `ROJORHI_VERSION_*` is 1.5.2.
- Shader ABI: unchanged.
- `ROJORHI_SHADER_ABI_VERSION` stays 4, so shader libraries packaged with 1.5.1 still load; the pins
  of Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK (1.619.6) have not moved.
- iOS is not a supported platform. Nothing ran on an iOS device and no iOS example exists. None of
  1.5.2's Metal 4 changes ran on iOS; they were seen working under macOS on one Apple M4 Pro only.
- In the iOS 27.3 simulator (iPhone 18 Pro), where no Metal 4 device opens, the Null backend's
  suites pass: contract (792 pass, 1 skipped), death (701 pass, 1 skipped, 2 fail as expected),
  ImGui adapter (14 pass, 1 skipped) and ABI (13 pass, 4 skipped). So do the Metal 4 build's ABI
  cases (13 pass, 4 skipped) and the cases that need no device (3 pass).
- **Changed**, for a consumer that shows or sums the rows of `Device::scopeTimings`: on Metal 4,
  with `DeviceDesc::scopeTimings`, a scope inside a render pass is no longer timed. It is still
  listed with zero in both fields, as an untimed scope is, and its debug group follows
  `debugMarkers` as before; skip a row that is zero in both fields. The render pass keeps its own
  time. What such a scope reported before meant nothing: zero or about zero, or about the whole
  pass's time, never the cost of a part (observed on one Apple M4 Pro under macOS 27.3.1; Apple does
  not document it). A pass no longer loses its own time to the scopes inside it, a known issue of
  1.5.1 and earlier: Metal kept only the first four timestamps written after an encoder's draws
  (observed on the same Mac). D3D12 and Vulkan still time a scope inside a pass.
- On Metal 4, `TextureUsage::Transient` textures now use `MTL::StorageModeMemoryless` and
  `Capabilities::memorylessAttachments` reports `true` (before 1.5.2 Metal 4 allocated ordinary
  `Memory::Gpu` storage and reported `false`), so code already using `TextureUsage::Transient` on
  Metal 4 now gets memoryless storage and the risk below. A `Transient` texture may take no backing
  memory, though this is not promised. A pass with very much geometry may run slower or be lost: on
  an Apple M4 Pro, none of the lost pass's output arrived, stored targets and buffers written in the
  pass included, while the fence was signalled as usual and later submissions worked. The error
  Metal reported was a timeout, the cause is not shown, and how much geometry a slower device takes
  is unverified.
- On Metal 4, a counted draw (`drawIndirect`, `drawIndexedIndirect` or `drawMeshTasksIndirect` with
  a count buffer or `maxCount` above 1) recorded after the render pass's encoder opens is encoded
  inside the pass instead of splitting it. The pass keeps one render encoder and resolves each
  resolving attachment once, and `Counters::encodersOpened` falls by the encoders a split used to
  open. Leading counted draws recorded before the encoder opens keep their compute kernels ahead of
  the pass.
- With `DeviceDesc::scopeTimings` on Metal 4, the setup work of a later counted draw counts inside
  the pass's GPU time; the compute kernels of leading counted draws remain outside the pass's time.
  A pass with later counted draws can report a longer span than in 1.5.1 for the same work; a span
  is not the pass's cost.
- On Metal 4, a capture of a pass with a later counted draw is written on an Apple M4 Pro;
  replaying it, other Apple GPUs, iOS and shader validation are unverified.
- In Debug builds, a Metal 4 device created with `DeviceDesc::validation` now emits an `Error`
  message through the message callback when commit feedback reports a GPU error on a `Queue::submit`
  submission, naming the queue, that its results are undefined, and the error's domain, code and
  description. Release builds and devices without `validation` commit as before and report nothing.
- On D3D12, the known issue stated for 1.2.0 is narrowed: a Compute-queue barrier from `Undefined`
  on an acquired swapchain image now rests on a write on the Graphics queue. Where the first Compute
  submission that barriers the acquired image starts from `Undefined`, it first clears the image on
  the Graphics queue, then makes the Compute queue wait for that clear, so that the barrier follows
  the display's release of the image. The barrier from `Undefined` already discards the image's
  contents, so the clear loses nothing. That submission costs one extra Graphics execution with one
  clear and two barriers, a fence signal and a wait, and on the GPU it waits for all earlier
  Graphics-queue work; every other submission is unchanged. In the reference, `Queue::submit` and
  `Swapchain::acquire` on D3D12 now have cost class `cheap` instead of `native`. Still open: a
  Graphics list that only barriers the image, drawing nothing, followed by a Compute barrier that is
  not from `Undefined`, a case whose ordering we could not establish. The workaround stated for
  1.2.0, rendering to the image in a render pass on a Graphics list first and ordering the Compute
  submission after it with a fence, covers it.
- Correction: the reference promised that a callback replaced by `setMessageCallback` could have
  its `user` freed once its running call ended. The library never guaranteed that, on any backend,
  in any release: a replaced callback may still be called from any thread after
  `setMessageCallback` returns, as the known issue in 1.5.1 says. This correction changes no
  behaviour. Keep every callback passed to `setMessageCallback` and its `user` valid until the
  process ends, even after another callback or `nullptr` replaces it; install one callback for the
  life of the process. Destroying the device is not the end either: on Metal 4, the message for a
  failed `Queue::submit` submission, new in this release (above), may arrive after the device is
  destroyed.
- Replacing the DXC installed with Slang (beside `slangc` on Windows, in `../lib` elsewhere) now
  rebuilds the shaders of a build with DXIL; every build compiles its shaders once after this
  update, because the rule changed.
- **Known issue: GPU restart with a large counted mesh draw on Metal 4.** On one Apple M4 Pro under
  macOS 27.3.1, 4 of our test runs failed in the same step, a pass with a counted mesh draw with a
  `maxCount` of 65,536 and a count of 16,384, while another program was drawing. Each time macOS
  restarted the GPU, for every program using it: the pass's output was wrong, and its fence was
  signalled as usual. 1.5.1's Metal 4 code fails in the same way; earlier releases were not tested.
  The cause is not known, and neither RojoRHI nor the other program is ruled out. No workaround is
  known: the test's other draws, smaller and larger, did not fail, which does not show that they are
  safe. A Release build reports nothing when this happens.
- **How 1.5.2 was measured.** Speed was not measured again for 1.5.2, and no speed claim is made.
  Accurate measurement is paused for now. 1.5.2 changed timed files of all three backends. On Vulkan
  only shared files changed: the version macros and comments in the public header, two build files,
  and the benchmark's own device report. Encoding counted draws inside the pass changes what a
  render pass costs on Metal 4. Its full measurement against native code has not been made and waits
  until accurate measurement resumes.
  - **Rough checks** compared old against new in turns, 12 pairs a row, on machines in normal use.
    On Metal 4 the build that ran first alternated; on D3D12 every pair ran the old build first,
    where the check's rule asks for an alternating order. Clear means slower in at least 10 of 12
    pairs, with a median difference above both 5% and 0.5 ns an operation. These checks are no
    evidence for a budget.
    - Metal 4 (Apple M4 Pro), counted draws inside the pass: 25 rows of the draw with a root block,
      indexed draw, pipeline switch and draw, submission and counted indirect draw workloads. 23
      showed no clear slowdown. Two were marked, the counted indirect draw at 100 and at 1,000
      draws. Repeated across many positions of the program's stack, the two builds' medians were
      close and each build was slow at some positions, not the same ones. By a rule fixed
      beforehand, the marks count as an effect of memory layout, not of the change. A small cost is
      not ruled out, since the new build was the slower one in more than half of the pairs.
    - Metal 4, `Transient` attachments without memory: no rough check. A comparison of the compiled
      code found that only device and texture creation differ, which no benchmark times.
    - Metal 4, scopes inside a pass no longer timed: 56 rows of all ten workloads, no clear
      slowdown. No benchmark records a scope inside a pass, so the check says nothing about the cost
      of one.
    - D3D12 (NVIDIA GeForce RTX 3080 Ti), the clear before a compute discard: checked on an earlier
      branch that holds the same change, not on 1.5.2's tree. The dispatch and global barrier at
      1,000 a list, a path the change does not touch, was marked at first and not on the repeat.
  - **The latest nightly comparison** of D3D12 and Vulkan, of 2026-12-30, ran at the development
    repository's `4aa8db2b`. It holds the counted-draw change and D3D12's clear, not the memoryless
    attachments, the change to scopes, or anything later. A margin is a fifth of a row's budget, in
    ns an operation.
    - **Vulkan:** the pipeline switch and draw at 1,000 a list read slower than its margin (+10.10
      ns against 2.00) in the night's full run. The first repeat could not judge it (+8.65 ns); a
      second (+10.60 ns) does not count, because another program's build ran on the machine during
      it. The night before, at 1.5.0's own commit, it read +6.11 ns, where native code moved too,
      and then inside (-1.20 ns). It is not settled, and no cause is known. The 256-byte buffer copy
      at 100 a list read +9.88 ns in the full run and -5.50 ns in the repeat, outside its margin of
      1.53 ns in both directions, so nothing is concluded. The pipeline switch and draw and 256-byte
      upload at 100 a list, and the counted indirect draw at 100 draws, could not be read. The
      counted indirect draw at 1,000 draws, listed for 1.5.1 as slower twice, read inside (-0.11 ns
      against 1.00). The dispatch and global barrier at 1,000 a list, listed for 1.4.4 to 1.5.1,
      read inside (+2.06 ns against 4.52). The render pass at 100 and 1,000 a list read +3.25 and
      +5.22 ns, inside their margins of 7.63 and 7.01 without the move accepted for 1.3.0.
    - **D3D12:** the dispatch and global barrier at 100 a list read faster than its margin of 3.92
      ns twice (-5.50 and -5.25 ns, native code +2.38 and +0.00 ns); no gain is claimed. The counted
      indirect draw at 1,000 draws read -0.37 ns, inside its margin without the move accepted for
      1.4.1. All other rows read inside, two of them not at once: the submission at 100 a list could
      not be judged in its first reading and read inside in its second; the render pass at 1,000 a
      list could not be judged in its first reading (-7.07 ns), read faster than its margin of 7.00
      in its second (-9.90 ns) and inside in its third (+1.26 ns).
    - **Metal 4:** the night of 2026-12-30 timed nothing, because the machine was busy with other
      work. The latest night with readings is that of 2026-12-29 at 1.5.0's commit, so no night has
      timed 1.5.1's or 1.5.2's code. In it the submission at 100 a list read +6.87 and +3.44 ns
      against a margin of 3.02, as 1.5.1's entry says; it is still not settled.

## 1.5.1 (2026-12-30)

- Interface: appends fourteen `Format` enumerators (`ASTC4x4Unorm`, `ASTC4x4Unorm_sRGB`,
  `ASTC5x5Unorm`, `ASTC5x5Unorm_sRGB`, `ASTC6x6Unorm`, `ASTC6x6Unorm_sRGB`, `ASTC8x8Unorm`,
  `ASTC8x8Unorm_sRGB`, `ETC2RGB8Unorm`, `ETC2RGB8Unorm_sRGB`, `ETC2RGBA8Unorm`,
  `ETC2RGBA8Unorm_sRGB`, `EACR11Unorm` and `EACRG11Unorm`), retires `VU-rojo-format-0004` and adds
  `VU-rojo-format-0007`. `ROJORHI_VERSION_*` is 1.5.1.
- Shader ABI: unchanged.
- `ROJORHI_SHADER_ABI_VERSION` stays 4, so shader libraries packaged with 1.5.0 still load; the pins
  of Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK (1.619.6) have not moved.
- iOS is not a supported platform. The iOS changes below were compiled and never run on a device. No
  iOS example exists, and no presentation on iOS is claimed.
- In the iOS 27.3 simulator (iPhone 18 Pro), where no Metal 4 device opens, the Null backend's
  suites pass: contract (792 pass, 1 skipped), death (701 pass, 1 skipped, 2 fail as expected),
  ImGui adapter (14 pass, 1 skipped) and ABI (13 pass, 4 skipped). So do the Metal 4 build's ABI
  cases (13 pass, 4 skipped) and the cases that need no device (3 pass).
- On iOS, Metal 4 no longer requires BC textures: `Device::formatCapabilities` reports them per
  device, and all ten BC formats report nothing where the device has none. macOS still requires BC.
- On iOS, a Metal 4 swapchain refuses `ColorSpace::HDR10` with `Unsupported`: Apple names 16-bit
  float and 10-bit BGRA buffers for extended range there, not its format, `RGB10A2Unorm`.
- The fourteen ASTC, ETC2 and EAC formats are reported per device through
  `Device::formatCapabilities`, with no floor requirement and no new capability bit. They are
  sampled and linearly filtered only, never sparse. Metal 4 reports all fourteen and returns
  `Unsupported` for 1D and 1D array textures in any of them (and in BC formats, in Release builds
  too, where a Debug check already stopped them) and for 3D textures in ETC2 and EAC (ASTC is
  accepted in 3D); Vulkan reports each family where its optional feature
  (`textureCompressionASTC_LDR`, or `textureCompressionETC2` for ETC2 and EAC) is enabled; D3D12 has
  none and reports every capability `false`. Copy row math and `VU-rojo-cmd-0040` use each format's
  block size; `VU-rojo-format-0007` replaces `VU-rojo-format-0004` and binds BC alone.
- For the fourteen new formats, no phone and no iOS device has run them. Metal 4 (Apple M4 Pro,
  macOS 27.3.1) passes every conformance case that uses them (Debug and Release); Vulkan (RTX 3080
  Ti) and D3D12 skip. On Vulkan they are *unverified*: only a local build sampled them, on Intel UHD
  Graphics 770 (driver 101.7088, Windows), a GPU the floor refuses (no
  `shaderStorageImageReadWithoutFormat`): six cases pass, no validation message. The `x86_64`
  Android emulator (2026-12-29, RTX 3080 Ti host) reports them, but creating one freezes it or ends
  its process, so an app using them may hang it. It decodes them in software; the cause is not
  known. Its other cases pass, and with the `floor` feature set these skip. The `arm64` image was
  not tried.
- The xmake build on Linux with GCC no longer prints `-Wmissing-field-initializers` warnings for the
  library and the ImGui adapter, as the CMake build already did not.
- The reference states where Metal 4 has placement sparse resources: from macOS 26.4 and iOS 26.4.
  It promised them on every Apple8 device, which was wrong on macOS 26.0 to 26.3 too, where
  `Capabilities::placementSparse` should read `false`; no run has been on macOS 26.0 to 26.3 or on
  iOS. No behaviour changes.
- Known issue, in this and earlier releases: on Metal 4, on a device created with
  `DeviceDesc::scopeTimings`, a render pass that holds several timed scopes may report no time for
  its later scopes and for itself. A scope opened after a pass's first draw may report a duration of
  zero, even in a pass with few scopes (seen on one Apple M4 Pro). The picture is right.
- Known issue, in this and earlier releases: on every backend, after `setMessageCallback` returns,
  the callback it replaced may still be called. Keep that callback and its `user` valid until the
  process ends; the reference is wrong on this.
- **How 1.5.1 was measured.** Speed was not measured again for 1.5.1, and no speed claim is made.
  Accurate measurement is paused for now. 1.5.1 changed timed files: the format tables of the core
  and all three backends, and the build files. The device object holds the format table, so the
  fields behind it moved, in functions a benchmark times too.
  - **A rough check** of the formats' change found no clear slowdown on any backend. It ran the ten
    workloads on Metal 4 (Apple M4 Pro), D3D12 and Vulkan (both NVIDIA GeForce RTX 3080 Ti), 12
    pairs a row, on machines in normal use. Every pair ran the old build before the new one, where
    the project's record asks for an alternating order; on Metal 4, one build checked against itself
    on three rows gave no mark in either order. Clear means slower in at least 10 of 12 pairs, with
    a median difference above both 5% and 0.5 ns an operation. On Metal 4 one row, the render pass
    at 100 a list, was marked at first; the mark did not hold when repeated with fresh copies of
    both programs. The check is no evidence for a budget.
  - **The other changes** were not timed. The iOS change differs on macOS only in device and
    swapchain creation, by a comparison of the compiled code, and no benchmark times those. The GCC
    change affects Linux builds alone.
  - **The latest nightly comparison**, of 2026-12-29, ran at 1.5.0's own commit and holds none of
    1.5.1's changes. A margin is a fifth of a row's budget, in ns an operation. Two rows read slower
    than their margins twice. No cause is known, and they are not settled:
    - Metal 4's submission at 100 a list read +6.87 and +3.44 ns against a margin of 3.02. Native
      code, with no RojoRHI in it, slowed more, by +14.01 and +11.20 ns.
    - Vulkan's counted indirect draw at 1,000 draws read +1.01 and +2.56 ns against 1.00. The code
      this benchmark runs had not changed since 1.4.4, whose night read it inside (+0.21 ns).
  - Vulkan's dispatch and global barrier at 1,000 a list, listed for 1.4.4 and 1.5.0, read above its
    margin of 4.52 ns once (+5.56) and then inside it by 0.01 ns (+4.51). It is not counted either
    way.
  - **Inside only by a slower move accepted earlier:** Vulkan's render pass at 100 a list (+8.25 ns,
    margin 7.63, up to 10.62 ns accepted for 1.3.0) and at 1,000 a list (+14.31 ns, margin 7.01, up
    to 10.30 ns accepted for 1.3.0); and D3D12's counted indirect draw at 1,000 draws (+3.39 ns,
    margin 1.00, up to 3.5 ns accepted for 1.4.1). The margin is counted on top of the accepted
    move.
  - Vulkan's 256-byte upload at 100 a list, listed for 1.4.4 and 1.5.0, read inside (+0.75 ns
    against 1.00). Two Vulkan rows and two D3D12 rows read faster than their margins; no gain is
    claimed. Metal 4's render pass at 100 a list and above was not read.

## 1.5.0 (2026-12-28)

- Interface: unchanged.
- Shader ABI: unchanged.
- `ROJORHI_VERSION_*` is 1.5.0. `ROJORHI_SHADER_ABI_VERSION` stays 4, so shader libraries packaged
  with 1.4.4 still load. The pins of Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK
  (1.619.6) have not moved.
- The library, the ImGui adapter and the shader packaging build for iOS devices and the iOS
  simulator (minimum deployment target iOS 26.0), with xmake and CMake, on the Null and Metal 4
  backends. The default backend for an iOS build is `null`.
- The Null backend's test suites pass in the iOS 27.3 simulator (iPhone 18 Pro): contract (789 pass,
  1 skipped), death (700 pass, 1 skipped, 2 fail as expected), ImGui adapter (14 pass, 1 skipped)
  and ABI (13 pass, 4 skipped).
- iOS is not a supported platform. Nothing has run on an iOS device. The Metal 4 backend was
  compiled for iOS, and no Metal 4 device has opened and no GPU work has run there: in the iOS 27.3
  simulator `createDevice` returns `Unsupported`, naming `GPUFamilyMetal4`, which a test checks, and
  the ABI cases pass (13 pass, 4 skipped). No presentation on iOS is claimed, and no iOS example
  exists.
- On iOS (never run): a Metal 4 swapchain takes `PresentMode::Fifo` and refuses `Mailbox` and
  `Immediate` with `Unsupported`, since iOS has no display-sync switch; the simulator build has no
  MetalFX and is built to report no upscaler.
- No behaviour, interface or build default changes on macOS, Windows, Linux or Android for a program
  that updates from 1.4.4. A kept macOS CMake build tree rebuilds the Metal 4 kernels once.
- **How 1.5.0 was measured.** Speed was not measured again for this release, and no speed claim is
  made. Accurate measurement is paused for now. By the project's list of timed files, 1.5.0 changed
  timed files: the build files and the Metal 4 backend. The latest nightly comparison, of 2026-12-28
  at the development repository's `cd2940ca`, is 1.4.4's and holds none of these changes. A
  comparison of the compiled Release library before and after them found no difference in the code a
  benchmark times: none on D3D12 and Vulkan, and on Metal 4 one function, swapchain creation, which
  no benchmark times. So the rows not settled in 1.4.4 stay not settled: Metal 4's submission at 100
  a list (+6.35 and +6.82 ns against a margin of 3.02), and Vulkan's dispatch and global barrier at
  1,000 a list (+5.21 and +4.59 ns against 4.52) and 256-byte upload at 100 a list (+2.38 ns against
  1.00). The Vulkan render pass at 100 and 1,000 a list stays inside only by the move accepted for
  1.3.0. See 1.4.4's entry for the full account.

## 1.4.4 (2026-12-28)

- Interface: adds `TextureUsage::Transient` and `Capabilities::memorylessAttachments`.
- Shader ABI: unchanged.
- `TextureUsage::Transient` marks a single-mip `Tex2D` attachment whose contents exist only inside
  render passes ([chapter 04, part 3](docs/spec/04-textures-and-heaps-part3.md#transient-textures)).
  Every backend accepts it with the same rules; combining it with `AttachmentRead` stays behind
  `Capabilities::colorAttachmentRead`. A pass loads it with `Clear` or `DontCare` and stores it with
  `DontCare`; it cannot be copied, cleared outside a pass, viewed, sampled or used as a resolve
  target. It is dedicated and cannot be placed or queried for placement requirements. On Vulkan,
  both floors report `Capabilities::memorylessAttachments` true where an eligible lazily allocated
  type exists (excluding protected and AMD debug types) and try a dedicated unmapped allocation
  there, falling back on absence or `OutOfMemory` to ordinary `Memory::Gpu` storage (block or
  dedicated); Metal 4 and D3D12 report `false` and allocate ordinary `Memory::Gpu` storage, and Null
  reports `false` and keeps only the texture record. No device has run the lazily allocated path,
  and no phone has run these changes, so no saving of memory, bandwidth or time is shown.
- On Vulkan, the Android-floor (`sets`) build now enables `VK_KHR_unified_image_layouts` (and its
  feature, as reported) when the device lists it, matching the desktop build; image layouts remain
  unchanged. Textures with an sRGB or linear partner now set `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`
  and a two-format list only when created with `Sampled` or `Storage` usage, leaving attachment
  textures without `Sampled` or `Storage` immutable; copies between sRGB and linear partners and
  valid partner views work as before, with each format's capabilities still applying.
- A new guide, [tile-based GPUs](docs/guides/tile-based-gpus.md), covers pass structure, load and
  store actions, resolving and reading in the pass, and `TextureUsage::Transient`.
- **How 1.4.4 was measured.** Speed was not measured again for this release: no benchmark run was
  made for it, and no speed claim is made. Accurate measurement is paused for now. All three
  backends' timed code changed since 1.4.3, so the figures are those of the nightly comparison on
  each machine, on 2026-12-28, of the development repository's `cd2940ca` against that backend's
  reference binary; that commit holds all of this release's timed changes, and 1.4.3's, on every
  backend. A margin is a fifth of a row's budget, in ns an operation. Where a row was read more than
  once, the figure is the last reading that could be judged, unless it says otherwise.
  - **Metal 4**, on an Apple M4 Pro. **One row was slower than its margin twice:** the submission at
    100 a list read +6.35 and +6.82 ns against a margin of 3.02. Native code, with no RojoRHI in it,
    read slower too, and in the second reading what is left beyond native code's move, +2.40 ns, is
    inside the margin. A direct comparison of 1.4.3 with this release found no clear slowdown. So it
    is not settled. No other row is slower than its margin, and none is inside only by an accepted
    move. The render pass's three rows were not read: they are set aside, since the Mac test
    machine's processor changes its clock under that workload by far more than their margins.
  - **D3D12**, on an NVIDIA GeForce RTX 3080 Ti. No row is slower than its margin, none is inside
    only by an accepted move, and every judged row was read. A render pass at 1,000 a list read
    faster than its margin, twice; no gain is claimed.
  - **Vulkan**, on the same GPU. **One row was slower than its margin twice:** a dispatch and a
    global barrier, at 1,000 a list, read +5.21 and +4.59 ns against a margin of 4.52. A direct
    comparison of 1.4.3 with this release found no clear slowdown. So it is not settled. Another row
    was slower than its margin in its one counted reading that could be judged: a 256-byte upload at
    100 a list, +2.38 ns against 1.00, where native code read outside its own bound too; it is not
    settled. Two rows are inside only by a slower move accepted for 1.3.0 on 2026-12-10: a render
    pass at 100 a list read +15.25 ns against a margin of 7.63 (up to 10.62 ns was accepted), and at
    1,000 a list +14.35 ns against 7.01 (up to 10.30 ns was accepted); the margin is counted on top
    of the accepted move. A dispatch with a root block at 100 a list read outside its margin in each
    of four readings, three faster, the last two among them, and one slower; nothing is claimed from
    it. One row was not shown: a pipeline switch and draw at 100 a list.
  - On the Windows test machine the references were built with the MSVC compiler 19.52.37029 and
    this release's code with 19.52.37032, so on D3D12 and Vulkan the compiler's effect and the
    library's are not separated.

## 1.4.3 (2026-12-27)

- Interface: adds `TextureUsage::AttachmentRead`, `ColorAttachment::readInPass`,
  `Layout::AttachmentRead`, `Capabilities::colorAttachmentRead` and `CommandList::colorReadBarrier`.
- Shader ABI: version 4 (`ROJORHI_SHADER_ABI_VERSION`); rebuild every packaged shader library.
- A fragment entry may read color attachments 0 to 3 of its open render pass at its own pixel with
  `rojoRHI::readColorAttachment<Index>()`
  ([chapter 05](docs/spec/05-shader-abi-part5.md#rojorhireadcolorattachment)). Textures need
  `TextureUsage::AttachmentRead` (with `RenderTarget`) and transition through
  `Layout::AttachmentRead`; the pass marks single-sampled, float-class attachments without a resolve
  target using `ColorAttachment::readInPass`, a reading pipeline sets `writeMask` to `None` on each
  target its fragment entry reads, and `CommandList::colorReadBarrier` orders prior color writes
  before later reads. `Capabilities::colorAttachmentRead` is true on Metal 4 and Null, and on Vulkan
  where the device has dynamic rendering local read and its views have room for the feature above
  the floor's count. It is false on D3D12.
- `ROJORHI_SHADER_ABI_VERSION` is now 4, so every shader library must be packaged again: a reading
  fragment adds a `colorreads <name> <mask>` line, and a `.nulllib` compute entry without a
  threadgroup size is refused. `Tools/shader_library.py` now requires `--msl` for every library with
  a fragment entry and for every `.metal4lib`, so packaging can record which color attachments each
  fragment entry reads (`colorreads`) and which vertex entries return nothing (`noposition`). A
  vertex entry missing from the MSL fails packaging.
- On Vulkan, a device that reports `Capabilities::colorAttachmentRead` may report a lower
  `Limits::maxViews` than 1.4.2 did, never below the floor (996,926 on a desktop). The feature takes
  4,096 slots of the resource heap.
- On Metal 4, `Device::createPipeline` no longer creates a refused vertex pipeline without a
  fragment entry once more with the other rasterization setting: `.metal4lib` names each vertex
  entry that returns nothing (`noposition <name>`). A recording device's two creations remain.
  Libraries rebuild for ABI 4.
- **How 1.4.3 was measured.** Speed was not measured again for this release: no benchmark run was
  made for it, and no speed claim is made. Accurate measurement is paused for now. All three
  backends' timed code changed since 1.4.2. The last nightly comparison, on 2026-12-27, was of the
  development repository's `f100975f`, before any of this release's changes, so no figure covers
  them; its results are in 1.4.2's entry.

## 1.4.2 (2026-12-27)

- Interface: adds `enum class Backend`, `Capabilities::backend`, `Capabilities::backendName`,
  `Capabilities::waveOps`, `Limits::minWaveSize` and `Limits::maxWaveSize`.
- Shader ABI: unchanged.
- `Capabilities` gains `backend` and `backendName`, last in the struct. They say which backend the
  build was configured with: the new `enum class Backend { Null, Metal4, D3D12, Vulkan }`, and
  "Null", "Metal 4", "D3D12" or "Vulkan". They are for display, logs and bug reports. A program
  branches on the capability bits and limits, as before.
- A compute entry may use seven wave operations (`WaveGetLaneCount`, `WaveGetLaneIndex`,
  `WaveIsFirstLane`, `WaveReadLaneFirst`, `WaveActiveCountBits`, `WaveActiveSum` and
  `WavePrefixSum`) on 32-bit integer and float scalars and vectors
  ([chapter 05](docs/spec/05-shader-abi-part5.md#wave-operations)). The three basic operations need
  no bit; the ballot and arithmetic ones need the new `Capabilities::waveOps` (always true on Metal
  4, D3D12 and Null; on Vulkan where the device has compute subgroup basic, ballot and arithmetic
  operations), and a compute pipeline whose entry needs a class the device lacks breaks
  `VU-rojo-pipeline-0034`. `Limits` appends `minWaveSize` and `maxWaveSize`, bounding a compute
  pipeline's wave size in lanes. A `.vklib` or `.nulllib` with a compute entry that needs ballot or
  arithmetic operations carries a new `waves` line, which an earlier RojoRHI refuses: rebuild such
  libraries with the RojoRHI that loads them. Any other `.vklib` or `.nulllib` keeps its bytes.
- On Metal 4, in a shader file of several entries, an entry could read a lane count or lane index
  that nothing had set, because the pinned Slang declares each input only on the first entry that
  reads it. The shader rule and `Tools/package_shaders.py` now compile such a file's entries alone,
  each in its own namespace, so each gets its own. Package such a library again; every other
  `.metal4lib` keeps its shader code.
- On D3D12 the shader rule compiles each compute entry whose DXIL uses a wave operation with DXC's
  optimizer off, since DXC v1.9.2607 copies a wave operation between two branches on one value into
  both arms of the first, where each arm's threads take part alone.
  Its `.precision` record gains one `dxil-entry` line per entry, so the first build after updating
  rebuilds every DXIL and `.d3d12lib` once. A `.d3d12lib` an earlier rule built is loaded unchecked:
  rebuild it.
- A `.d3d12lib` gives a compute, task or mesh entry the threadgroup size of its own DXIL. Before, a
  shader with other `[numthreads]` under `ROJORHI_TARGET_HLSL` got the SPIR-V's, so a Debug build
  checked the wrong compute size. Package such a shader again; this changes no other library's
  bytes. Where the DXIL does not tell its size, the packager warns and works as before.
- On Vulkan, `Device::loadShaderLibrary` refuses a library that gives a compute, task or mesh entry
  another threadgroup size than its module does. RojoRHI's packager never wrote such a library.
- 32-bit integer atomics on group-shared memory (`groupshared Atomic<uint>` and `Atomic<int>`,
  scalars and arrays, relaxed order) are now covered on every backend and floor for `add`, `or`,
  `and`, `xor`, `min`, `max` and `exchange`, with `load` and `store` covered for non-racing
  synchronized phases; `compareExchange` is not covered
  ([chapter 05](docs/spec/05-shader-abi-part5.md#group-shared-atomics)); the shader ABI version is
  unchanged.
- **How 1.4.2 was measured.** Speed was not measured again for this release: no benchmark run was
  made for it, and no speed claim is made. Accurate measurement is paused for now. All three
  backends' timed code changed since 1.4.1, so the figures are those of the nightly comparison on
  each machine, on 2026-12-27, of the development repository's `f100975f` against that backend's
  reference binary; that commit holds all of this release's timed changes on every backend. A margin
  is a fifth of a row's budget, in ns an operation.
  - **Metal 4**, on an Apple M4 Pro. No row is slower than its margin, and none is inside only by an
    accepted move. The render pass's three rows were not read: they are set aside, since the Mac
    mini's processor changes its clock under that workload by far more than their margins.
  - **D3D12**, on an NVIDIA GeForce RTX 3080 Ti. No row is slower than its margin without an
    accepted move. Two rows are inside only by a slower move accepted earlier: a pipeline switch and
    draw, at 1,000 operations a list, read +2.12 ns against a margin of 2.00 (up to 3.98 ns was
    accepted for 1.3.0 on 2026-12-11), and a counted indirect draw, at 1,000 draws, read +2.31 ns a
    draw against a margin of 1.00 (up to 3.5 ns was accepted for 1.4.1 on 2026-12-26). A render pass
    at 100 a list read faster than its margin, twice; no gain is claimed. Every judged row was read.
  - **Vulkan**, on the same GPU. **Two rows were slower than their margins in the night's counted
    reading:** a dispatch with a root block, at 100 a list, read +4.12 ns against a margin of 3.00,
    and a 256-byte buffer copy, at 1,000 a list, read +1.50 ns against 1.00, where native code read
    outside its own bound too. A second reading that night had both inside (+0.88 and −0.01 ns), but
    it does not count, because another program's build ran on the machine during it. So neither is
    settled, and no cause was looked for yet. One row is inside only by an accepted move: a render
    pass at 1,000 a list read +8.09 ns against 7.01 (up to 10.30 ns was accepted for 1.3.0 on
    2026-12-10). Six rows were not shown, meaning that the night could not read them closely enough
    to judge: a draw with a root block at 1,000 a list, a pipeline switch and draw at 100, a
    256-byte upload at 100 and at 1,000, a 256-byte buffer copy at 100, and a counted indirect draw
    at 100.
  - On the Windows test machine the references were built with the MSVC compiler 19.52.37029 and
    this release's code with 19.52.37032, so on D3D12 and Vulkan the compiler's effect and the
    library's are not separated.

## 1.4.1 (2026-12-26)

- Interface: adds `Capabilities::float16`, `enum class LatencyBound { Display, Images }` and
  `SwapchainDesc::latencyBound`, `LatencyBound::Display` by default and last in the struct, so an
  initializer written before keeps its meaning.
- Shader ABI: unchanged.
- On Metal 4, a device that records its pipelines (`DeviceDesc::pipelineCacheData`, the default) no
  longer compiles them again at every start, the known issue stated for 1.4.0. From the second start
  on, Metal's shader cache serves them: 12 compute pipelines took 0.7 ms in place of about 200 ms on
  an Apple M4 Pro under macOS 27.3.1. `Device::createPipeline` creates each pipeline that the saved
  blob does not serve twice, the first time unrecorded, which was observed to add 0.02 to 0.11 ms a
  pipeline once the cache holds it. Apple documents none of this, so it may change with the system.
- On Metal 4, a saved blob was observed never to serve the pipeline of a vertex entry that returns
  nothing (Apple M4 Pro, macOS 27.3.1). It was so before this release, and a plain Metal program
  shows the same. Rendering is correct, but each such pipeline is a miss at every start, so a
  program that has some saves its blob only when the misses exceed their number.
- A start that creates pipelines and does not save them was observed to leave no folder in the
  user's cache directory any more. Each call of `Device::pipelineCacheData` on a recording device
  still leaves one, so [chapter 06](docs/spec/06-pipelines-part2.md#devicepipelinecachedata) advises
  saving only when `Counters::pipelineCacheMisses` is above zero. Upscalers are created as before.
- The reference says when an entry of the `native` cost class may make one of its native calls
  again: where the best hand-written native code would too for the same work, with the repeated
  call, its occasion and its measured cost stated in the entry's cell
  ([chapter 00](docs/spec/00-conventions.md)). This rule changes no entry's class by itself.
- On Metal 4, a device that does not record its pipelines (`DeviceDesc::pipelineCacheData` set to
  `false`) now uses each pipeline served by `DeviceDesc::pipelineCache` directly instead of creating
  it again. A recording device still creates a hit again so that the next blob holds it; that
  creation was observed to add a median of 0.004 to 0.012 ms (Apple M4 Pro, macOS 27.3.1).
- The reference now gives `Device::createPipeline` the cost class `costly` on Metal 4, in place of
  `native`, for a vertex pipeline without a fragment entry whose first creation Metal refuses. The
  behaviour is unchanged: RojoRHI creates it again with rasterization the other way, and the refused
  creation takes a median of 4 to 7 ms at every start (Apple M4 Pro, macOS 27.3.1).
- The reference now gives `Device::createPipeline` the class `cheap` on Metal 4, in place of
  `native`, where the saved blob holds more than one archive. The behaviour is unchanged: RojoRHI
  asks each archive for the pipeline, which with 16 archives takes 0.13 ms for a compute pipeline
  and 0.25 ms for a render pipeline, against 0.03 and 0.06 ms for native code (the same machine). A
  program that calls `Device::pipelineCacheData` once in a run keeps one archive, where a hit costs
  about what it costs native code.
- A shader may compute in `half`, and load and store it, where the new `Capabilities::float16` is
  true: always on Metal 4 and Null, on Vulkan where the device has `shaderFloat16`, and on D3D12
  where it has native 16-bit shader operations. A pipeline with an entry that does needs the bit
  (`VU-rojo-pipeline-0032`, `VU-rojo-pipeline-0033`;
  [chapter 05](docs/spec/05-shader-abi-part5.md#16-bit-floating-point)). A `.vklib`, `.d3d12lib` or
  `.nulllib` with such an entry carries a new `float16` line, which an earlier RojoRHI refuses:
  rebuild such libraries with the RojoRHI that loads them. Any other library keeps its bytes, and the
  shader ABI version is unchanged.
- On D3D12 the same two rules cover 16-bit integers. They forbid a pipeline with an entry that keeps
  a 16-bit integer, as a `uint16_t` it loads or stores, on a device without native 16-bit shader
  operations, once its library is packaged with this version. Such a pipeline could not run there
  before. Read `Capabilities::float16` before creating it, and do not rely on its creation returning
  an error. Metal 4 and Vulkan need no bit for 16-bit integers in memory and arithmetic.
- The packaging of a `.vklib` now fails on an entry with a 16-bit stage input or output, a `half` or
  a 16-bit integer. Such a library built before and was never valid: it needs a Vulkan feature that
  the backend does not enable. Metal 4 and D3D12 libraries build as before, and an xmake build
  configured for another backend than Vulkan leaves such a `.vklib` out with a warning.
- Packaging a shader warns where a fragment entry's `SV_Target<n>` writes another attachment than
  its number says, the known issue stated for 1.4.0, and says how to fix it: any such target on
  Vulkan, and a plain return value above `SV_Target0` that is the entry's only output on Metal 4.
  The build does not fail, and no library's bytes change.
- The Vulkan backend can present where the device or surface has no present waits, which most
  Android phones lack, to a swapchain that asks for `LatencyBound::Images`
  ([chapter 11, part 2](docs/spec/11-presentation-part2.md#latency-bound)). There `maxLatency` is
  not a promise: it sizes the swapchain's images, and the images bound the queue. It needs present
  fences (`VK_KHR_swapchain_maintenance1` or its EXT form), a second queue in the graphics queue
  family and `PresentMode::Fifo`. With the default nothing changes.
- On Vulkan, a device that has present fences, in either form, and could not present before now
  reserves a second queue of the graphics family for presentation, which its `Compute`, `Copy` and
  upload queues share where the family has no more.
- The Android `x86_64` build, which 1.4.0 only compiled, has run: every test entry and the twelve
  examples, on an emulator on a Windows PC
  (results). Android is not a supported platform.
- With CMake on Android, a program or shared library that links RojoRHI is aligned for 16 KB pages.
  By default an NDK before r28 aligned it to 4 KB, and it crashed as it started on a device with
  16 KB pages.
- The conformance case for a frame after the GPU idled changes what it asserts. Each scope's time,
  and the time from the later frame's first scope to its last, is now held to the host's own time
  from the submission to the return of its wait, plus 1 ms, on every backend. This replaces the
  Metal 4 check that the first fill takes at most twice its twin, which failed now and then on a
  busy Mac where the first fill took longer and the host's time grew with it. A scope that took in
  part of the idle fails once that part exceeds 1 ms and the host's own overhead. The bound of half
  the idle gap applies only where the frame itself took less than that, so a slow device can pass.
  The case no longer fails where Metal writes a scope's begin time late, the known issue stated for
  1.4.0, which remains.
- All twelve examples build as Android apps, `NativeActivity`s, where only `02_Triangle` did
  ([how](Examples/README.md#android)). Flags come in the intent's string extra `args`. Where a
  device has no indirect draw count, 04, 09, 10 and 12 draw every record, and 05 ends with a message
  where there are no mesh shaders. They ask for `LatencyBound::Images`, so they also present where
  there are no present waits. Android is not a supported platform.
- The CMake build works with Ninja where one configure fetches both Slang and the files of the
  `metal4`, `d3d12` or `vulkan` backend, as a first build of the Starter or of a program with the
  ImGui adapter does. In 1.4.0 Ninja refused that build, because `xmake/setup.lua` was named by two
  paths.
- **How 1.4.1 was measured.** No benchmark run was made for this release. All three backends' timed
  code changed since 1.4.0, so the figures are those of the last nightly comparison on each machine,
  on 2026-12-26, of the development repository's `229eb0eb` against that backend's reference binary.
  A margin is a fifth of a row's budget, in ns an operation.
  - **Metal 4**, on an Apple M4 Pro. The night holds part of this release's timed changes: what came
    after it, how a device that does not record its pipelines uses a saved blob, was not measured.
    No row is slower than its margin. A submit of one command list, at 100 submits, is inside only
    by the faster move accepted for 1.4.0: it read −4.64 ns against a margin of 3.02. No faster
    submit is claimed. The render pass's three rows were not read: they are set aside, since the Mac
    mini's processor changes its clock under that workload by far more than their margins.
  - **D3D12**, on an NVIDIA GeForce RTX 3080 Ti. The night holds part of this release's timed
    changes: what came after it, the version that RojoRHI tells NGX, was not measured. **One row
    was slower than its margin twice:** a counted indirect draw, at 1,000 draws, read +1.20 ns and
    then +3.36 ns a draw against a margin of 1.00, where a draw costs about 92 ns in native code.
    Native code, with no RojoRHI in it, read slower in the same two readings, by 2.56 and 1.15 ns.
    No change of this release was found in the code that such a draw runs, and the cause is not
    known. A slowdown of up to 3.5 ns a draw on this row was
    accepted for this release on 2026-12-26. No other row is slower than its margin, none is inside
    only by an accepted move, and every judged row was read.
  - **Vulkan**, on the same GPU. The night holds all of this release's timed changes. No row is
    slower than its margin, none is inside only by an accepted move, and every judged row was read.
  - On the Windows test machine the references were built with the MSVC compiler 19.52.37029 and
    this release's code with 19.52.37032, so on D3D12 and Vulkan the compiler's effect and the
    library's are not separated.

## 1.4.0 (2026-12-25)

- `ROJORHI_VERSION_*` is 1.4.0. RojoRHI builds for Android and passes on the emulator. Its tests
  also passed on one phone chip, a Samsung Exynos 2400e (Xclipse 940 GPU, driver 25.3.3), without
  the validation layer, so that run is not acceptance: eight cases that need the layer did not run
  there, three of them the ones that watch a real present loop. Three more, which make a native wait
  that no RojoRHI program may make, did not run there either. Android `x86_64` is compiled only.
  Android is not a supported platform.
- The public headers gain no entries and lose none. `Capabilities` gains six fields, described
  below. `ROJORHI_SHADER_ABI_VERSION` stays 3, as in 1.3.3: no binding or built-in value changed, so
  no consumer packages a shader library again for the ABI. The pins of Slang (v2026.14.1), DXC
  (v1.9.2607) and the Agility SDK (1.619.6) have not moved.
- The Starter has a Gradle project, `Templates/Starter/Android/`, that builds its CMake project into
  an Android app for `arm64-v8a` and `x86_64`, on `vulkan` or `null`, behind the CMake option
  `STARTER_ANDROID_APP`, off by default. Android is not a supported platform.
- Known issue, stated in the reference and very likely not new in this release: with the pinned
  Slang, a fragment shader's `SV_Target<n>` number is ignored for Vulkan, where a struct's members
  are numbered in the order they are declared, and for a plain return value on Metal 4, which goes
  to attachment 0. A shader that writes only attachment 1, skips one or declares them out of order
  writes the wrong attachment there, with no message. Return the targets in a struct, in order from
  `SV_Target0`, or give each member `[[vk::location(n)]]` as well. Chapter 05 now says so.
- Known issue, stated in the reference and not new in this release: on Metal 4 a debug scope outside
  a render pass, or an upscale, can report too little GPU time, sometimes almost none. Metal may
  write its begin time after its work has started. Seen on an Apple M3 Max. Render passes are timed
  another way and are not affected. Chapter 14 now says so; no entry's behaviour changes.
- Known issue, stated in the reference and not new in this release: on Metal 4, a device that
  records its pipelines (`DeviceDesc::pipelineCacheData`, the default) keeps them out of the
  system's shader cache. Unless they are served by a saved `DeviceDesc::pipelineCache`, every start
  compiles them again and leaves a folder of about 0.5 MB in the user's cache directory. A program
  that does not save the data should set the field to `false`. Chapter 02 now says so; no entry's
  behaviour changes.
- A compute entry's threadgroup is at most `Limits::maxGroupSize` on each axis and
  `Limits::maxThreadsPerGroup` in total (`VU-rojo-pipeline-0030`). Every backend checks it in Debug
  builds at `Device::createPipeline`, so a program that happened to run may now stop there: it was
  never valid. `maxGroupSharedMemory` stays the program's to keep. Example 06 now runs 128 threads a
  group, not 256: Vulkan on the Android floor guarantees only 128.
- A `.nulllib` states each compute entry's threadgroup size, `entry <name> compute <x> <y> <z>`. A
  library packaged before keeps loading, and its compute entries are not judged until it is rebuilt.
  An earlier RojoRHI refuses the new files. The shader ABI version is unchanged. The xmake rule
  rebuilds its libraries once when a packaging script's content changes, whatever the file times say.
- `Capabilities` gains `meshTasks`, `wireframe` and `scopeTimings`. A pipeline with a mesh or task
  entry and `CommandList::drawMeshTasks` are valid only where `meshTasks` is true
  (`VU-rojo-pipeline-0027`, `VU-rojo-cmd-0077`); where it is false, `meshTasksIndirect` is false and
  both mesh task limits are 0. `FillMode::Wireframe` is valid only where `wireframe` is true
  (`VU-rojo-pipeline-0028`). `scopeTimings` gates no entry: a device that cannot time scopes is
  created all the same and `Device::scopeTimings` returns nothing. Every desktop floor
  has all three, so no desktop program changes; only Vulkan on the Android floor may report one
  false.
- `Capabilities` gains `vertexStageWrites` and `indirectDrawCount`. Where `vertexStageWrites` is
  false, a graphics pipeline's vertex entry writes through no `Addr`, performs no `atomicAdd` and
  uses no `Storage` view (`VU-rojo-pipeline-0029`); where `indirectDrawCount` is false, the `count`
  of each indirect draw is null (`VU-rojo-indirect-0024`, `0025`, `0026`). Every desktop floor and
  Null reports both true and their limits are unchanged, so no program changes. Only Vulkan on the
  Android floor may report either false, or a `Limits::maxDrawIndirectCount` of 1, on a device
  without `multiDrawIndirect`. A `.vklib` or `.nulllib` with a vertex entry that writes, or that only
  reads or queries a `Storage` view, carries a new `vertexwrites` line, which an earlier RojoRHI
  refuses: rebuild such libraries with the RojoRHI that loads them. A library keeps its bytes only
  where the line names no vertex entry. The shader ABI version is unchanged.
- On Vulkan on the Android floor, a graphics pipeline with a vertex stage and
  `PrimitiveClass::Point` needs a vertex entry that writes a point size (`SV_PointSize`)
  (`VU-rojo-pipeline-0031`), since the floor lacks maintenance 5. No desktop program changes. A
  `.nulllib` with a vertex entry that stores a point size carries a new `pointsize` line, which an
  earlier RojoRHI refuses: rebuild such libraries with the RojoRHI that loads them. A desktop
  `.vklib` keeps its bytes, and the shader ABI version is unchanged.
- The Vulkan backend can bind through one descriptor set and push constants in place of descriptor
  heaps, as Vulkan on the Android floor does
  ([chapter 05](docs/spec/05-shader-abi-part4.md#vulkan-on-the-android-floor)). The build option
  `rojorhi_vulkan_binding` chooses `heap`, the default except on Android, or `sets`, the default
  there. Android needs `sets`; on a desktop system it is a test configuration. Each takes its own
  shader libraries, `.vklib` or `.sets.vklib`, and refuses the other's. The interface and the
  desktop default's libraries are unchanged. Under `sets` the view index of `texture2DMS` and
  `texture2DMSArray` is dynamically uniform: `rojoRHI::nonUniform` may not mark it, and the shader
  rule fails the build where it can trace a mark that reaches one.
- The xmake build compiles Metal shaders and kernels again after an Xcode update. A kept build
  folder held the metallibs of the old compiler. Each file is rebuilt once when the Metal compiler's
  version or the macOS SDK's changes. A CMake build folder is not covered.
- The Metal 4 backend's embedded kernels target macOS 26, the backend's floor, whatever macOS builds
  them; they took the building machine's macOS. The xmake and CMake builds fail on a kernel library
  that targets another. xmake's `rojorhi.metal` rule compiles for macOS 26 too, and
  `MACOSX_DEPLOYMENT_TARGET` no longer changes either. A kept xmake or CMake build folder compiles
  them again, under CMake's Xcode generator on the second build after the update.
- A `ColorSpace::SRGB` swapchain may state `RGBA8Unorm` as well as `BGRA8Unorm`, which stays the
  default of `SwapchainDesc::format`. A surface that cannot take the stated format makes
  `Device::createSwapchain` return `Unsupported` naming it.
- `Capabilities::sdrSwapchainFormat` is the format to state for `ColorSpace::SRGB` on the device's
  platform. It gates nothing. It is `BGRA8Unorm` on Metal 4, D3D12, Null and Vulkan on Windows, and
  `RGBA8Unorm` on Vulkan on Android; a portable program states it, since a surface may take only one
  of the two formats. The examples do.
- The ImGui adapter's platform windows present in `Capabilities::sdrSwapchainFormat`, where they
  presented in `BGRA8Unorm` on every backend and stopped the program on Vulkan on Android. Nothing
  changes on Metal 4, D3D12 or Vulkan on Windows. `InitDesc::colorFormat` keeps its default.
- The CMake build has a target for the ImGui adapter, `RojoRHIImGui` (alias
  `RojoRHI::RojoRHIImGui`), declared where `ROJORHI_IMGUI_TARGET` names the project's own Dear ImGui
  target. The [CMake guide](docs/guides/cmake-consumer.md#the-imgui-adapter) gives the options.
  The Starter's Slang fetch moved from its `cmake/Slang.cmake` to the library's `CMake/Slang.cmake`,
  beside `CMake/EmbedShader.cmake`, which packages and embeds a shader; its `STARTER_SLANGC` and
  `STARTER_FETCH_SLANG` options are unchanged. The adapter and the Starter's CMake build need Python
  3.9 or later, and the Starter's needs a RojoRHI from its own revision.
- The ImGui adapter needs the docking branch of Dear ImGui at `IMGUI_VERSION_NUM` 19275 (1.92.8
  WIP) or later. With an older one, or one without docking, `<rojoRHI/ImGuiAdapter.h>` now fails to
  compile with a message that says so.
- Example `02_Triangle` runs as an Android app, a `NativeActivity`, and `Tools/android_apk.py`
  packages an example's shared library into a signed debug APK
  ([how](Examples/README.md#android)). The example now destroys its swapchain when the system takes
  the window, and its triangle fits a portrait window. On Android the static libraries `RojoRHI`
  and `RojoRHIImGui` are now built position independent, so a shared library can link them.
- A Vulkan device opens on Android, under a second floor beside the desktop one: Vulkan 1.3 and no
  device extension. A limit's floor there, and a format's guaranteed capability, is what Vulkan 1.3
  requires where that is below the desktop floor, with three exceptions: at least 65,536 views, 996
  samplers, and `D32Float` and `D32FloatS8` as depth attachments, the latter's depth aspect sampled.
  No BC format and no 16-bit unorm is guaranteed, `Limits::maxDrawIndirectCount` is 1 on a device
  without `multiDrawIndirect`, and `Limits::maxBufferSize` stays within the device's largest memory
  allocation; a larger memory object is `OutOfMemory`. It has run on an emulator
  and on one phone, there without the validation layer, and Android is not a supported platform. The
  desktop floors are unchanged. [Chapter
  15](docs/spec/15-formats-and-limits-part2.md#the-android-floor) states the Android floor's limits.
- The Vulkan backend presents on Android, to an `ANativeWindow*` ([chapter 11, part
  2](docs/spec/11-presentation-part2.md)). Creating a swapchain needs present waits, which most
  phones do not report: `Device::createSwapchain` returns `Unsupported` there, naming what is
  missing. `ColorSpace::SRGB` alone is offered, the swapchain asks for the identity pre-transform,
  and a suboptimal result does not create it again. It has run on the Android emulator and, without
  the validation layer, on one phone. On every platform, an `SRGB` format the surface does not list
  is refused with an error that names `Capabilities::sdrSwapchainFormat`.
- Known issue: on Metal 4, under Metal shader validation (`MTL_SHADER_VALIDATION=1`), graphics
  pipelines read a program-scope constant array indexed at run time as zero. `03_BindlessTextures`,
  `06_AsyncCompute` and `07_Upscaling` held such arrays and drew nothing under it; their vertex
  functions declare them locally. The [getting-started guide](docs/guides/getting-started.md) says
  how to work round this, and what else shader validation changes.
- `Tools/package_shaders.py` runs a relative `--slangc` from the working directory. On Windows, in a
  shell that sets `NoDefaultCurrentDirectoryInExePath`, a path written with forward slashes, such as
  `bin/slangc.exe`, failed with `WinError 2`. The xmake and CMake builds were not affected.
- The CMake build builds the Vulkan backend on Windows, x64 with MSVC, and the Starter's CMake build
  takes `vulkan` there too. The [CMake guide](docs/guides/cmake-consumer.md#the-vulkan-backend)
  gives its `ROJORHI_VULKAN_HEADERS_DIR` and `ROJORHI_VULKAN_DEBUG` options.
- The CMake build compiles the Vulkan backend for Android, `arm64-v8a` and `x86_64`, with the NDK's
  toolchain file, as it already did the Null backend. Its `ROJORHI_VULKAN_BINDING` takes `heap` or
  `sets`, as xmake's option does, `sets` by default on Android, and packages the adapter's and the
  Starter's shaders for the binding; a project's own shader libraries for a `sets` build are
  `.sets.vklib`. The [Android guide](docs/guides/cmake-android.md) gives the configure command.
- The xmake build cross-builds for Android, `arm64-v8a` and `x86_64`, on `null` or `vulkan`.
  `xmake setup --android` fetches the pinned NDK, the Khronos validation layer for Android and the
  Vulkan headers; the [getting-started guide](docs/guides/getting-started.md) gives the configure
  command.
- The reference's `PrimitiveClass` section (chapter 06) now says what a point's size is on each
  backend, which changes no behaviour. The one rule in that section, `VU-rojo-pipeline-0031`, is for
  Vulkan on the Android floor alone and is described above.
- The reference also says that texture atomics are outside it (chapter 05), when a scope's time
  includes a wait, and what the pipeline cache counters count where a driver reports no feedback
  (chapter 14). No behaviour changed.
- On Vulkan, `maxViews` is at most 1,048,576 and `maxSamplers` at most 4,096. On a GPU whose driver
  allows very large descriptor heaps, such as the AMD Radeon GPU this was seen on, device creation
  failed with an out-of-memory error.
- Known issue, not new in this release, in wave operations, which the reference does not cover: on
  Metal 4, in a shader file with several compute entry points, only the first gets the wave lane
  count and lane index (`WaveGetLaneCount`, `WaveGetLaneIndex`); the others read undefined values,
  and the compiler says nothing. This was found in the compiler's output, not in a run on a GPU.
  Put each compute entry that reads them in a file of its own. A fix is planned for 1.4.2.
- **Known issue: mesh draws on AMD under D3D12.** On the one AMD Radeon GPU we tested (driver
  26.10.1, Windows, RojoRHI 1.3.3), indirect mesh draws under D3D12 could hang the device or draw
  wrong pixels, and a direct mesh draw after an indirect one could read the wrong `drawId`. The
  cause is not known. The same tests pass on an NVIDIA GeForce RTX 3080 Ti and on WARP. On that AMD
  GPU, the mesh tests passed under Vulkan with the descriptor heap limits that 1.4.0 introduces.
  D3D12 and Vulkan both remain unverified on AMD.
- **How 1.4.0 was measured.** No full round against native code was run for this release. Each
  backend's Release build at the release's tree was compared with that backend's reference binary,
  the one its last full round timed, row by row, in ns an operation, against a margin of a fifth of
  the row's budget, wider on the slower side for three rows that carry a move accepted for 1.3.0
  (below). A row reads inside its margin, outside it, or not shown, where the reference timed
  against itself did not agree within the margin. A row that was outside or not shown was read again
  by itself at thirty turns, and every reading of such a row is given here. Fixed costs of a list
  are not compared.
- Metal 4, on an Apple M4 Pro: 16 of the 17 judged rows read inside their margins, each in one
  reading, and one read faster (next item). The references were rebuilt with the installed compiler
  (Xcode 27.3; the rounds used 27.2), and each rebuild was first compared with its round's own
  binary: 17 of 20 rows inside, none confirmed outside, and the render pass's three rows not settled
  (below). The Mac mini was not shown quiet of its system indexer.
- **Metal 4's submit, at 100 submits of one command list each, read faster than its margin, twice:**
  −6.35 ns at ten turns and −5.36 ns at thirty, against a margin of 3.02 ns. Native code, with no
  RojoRHI in it, read −5.05 and −5.00 ns in the same binary, so RojoRHI's cost above native code
  moved by −1.30 and −0.36 ns, inside the margin. The code this row times is unchanged since the
  reference, and the cause is not known. **No faster submit is claimed.** The move was accepted, as
  a confirmed faster reading may be where native code moved as far, the timed code is unchanged and
  the conformance cases pass, so it does not hold this release.
- **Metal 4's render pass was not compared.** The Mac mini's processor changes its clock while that
  workload runs, between about 1.8 and 4.1 GHz, and macOS has no setting that holds it. In native
  code the workload at 1,000 operations a list read a median of 2,233 ns an operation in the
  processes at 3.7 GHz or more and 5,729 ns in those at 2.3 GHz or less, with instruction counts
  within 0.3%. The rows' margins are 32.34, 30.84 and 30.09 ns, so the machine cannot time them, and
  they were set aside for this release.
  - Read before the cause was known, rebuilt reference against the round's binary: at 100 operations
    −348.44 and −89.58 ns, neither shown; at 1,000, −96.73 ns outside, then −69.19 not shown; at
    10,000, −32.65 ns outside, then −760.68 not shown. The clock was neither held nor recorded, and
    these carry no weight.
  - The Release code the workload times is unchanged since the reference, apart from comments, by a
    comparison of the source; machine code was not compared. The Metal 4 library changed elsewhere:
    the capabilities a device reports, the order in which retired objects are released, shader
    library loading and pipeline creation, and the swapchain's format check.
  - Whole-process instructions, the release's build beside the rebuilt reference, in billions: at
    100 operations 2.9828 and 2.9846 (−0.06%), at 1,000, 27.5872 and 27.5928 (−0.02%), at 10,000,
    274.2847 and 274.7801 (−0.18%); medians of 5, 3 and 2 processes. They judge nothing: they would
    show added work and cannot see a change in waiting.
  - The tests still bound the workload's native calls for each operation and its allocations for
    each pass. They cannot see time.
- D3D12, on an NVIDIA GeForce RTX 3080 Ti: all 19 judged rows read inside, 17 of them in the first
  reading. A dispatch with a barrier at 100 operations was not shown at ten turns (−3.75 ns, margin
  3.92) and read −2.50 ns, inside, at thirty. The counted indirect draw at 1,000 operations read
  +1.05 ns, outside its margin of 1.00, with native code at +1.16, and then +0.19 ns, inside, at
  thirty turns.
- Vulkan, on the same GPU: all 19 judged rows read inside by their last reading, 16 of them in the
  first, and two of them only by an accepted move (next item). A draw with a root block at 100
  operations read −4.75 ns, outside on the faster side (margin 3.00), then −0.62, inside. A 256-byte
  buffer copy at 100 operations read −4.88 ns, outside on the faster side (margin 1.53) with native
  code at −2.25, then +0.25, inside. **The counted indirect draw at 100 operations took four
  readings** against a margin of 1.13 ns: −3.00 and −1.00, neither shown; +1.38, outside on the
  slower side; then +1.00, inside. It passes on the last, by 0.13 ns, and its native code read
  between −3.88 and +11.12 ns across the four. Every reading that was shown, here and in three runs
  of the same library code before the candidate (+1.25, +0.63 and +0.50 ns), is on the slower side,
  so this row may be about 1 ns an operation slower than the reference. Its budget is 5.64 ns.
- **Three rows carry a slower move that was accepted for 1.3.0, which widens their margin on the
  slower side by that move, and two are inside only because of it.** Vulkan's render pass read
  +17.38 ns at 100 operations (margin 7.63, accepted move 10.62, so inside up to +18.25) and +7.39
  ns at 1,000 (margin 7.01, accepted move 10.30), with native code at +2.38 and −2.24. At 100
  operations the same library code read +6.75, +19.13 (outside) and +11.50 ns in three runs before
  the candidate. The four readings are between 0.6% and 1.8% of the row's time, and the move
  accepted for 1.3.0 was 1.0%: they spread too widely to show a new move, and too widely to show the
  row within what was accepted. D3D12's pipeline switch with a draw at 1,000 operations, with an
  accepted move of 3.98 ns, read +1.17 ns, inside its margin of 2.00 without it.
- **The Windows machine's compiler moved after the references were built,** from toolset 19.52.37029
  to 19.52.37032 on 2026-12-15 (UTC). Those references were not rebuilt for this release, so on
  D3D12 and Vulkan the compiler's effect and the library's are not separated: a slower change in the
  library could hide behind a faster compiler, and the reverse.
- **Two findings about the instrument, not the library,** from runs before the candidate. D3D12's
  counted indirect draw at 1,000 operations read +0.78 ns inside, +2.66 ns outside and −2.84 ns not
  shown in three runs of the same machine code; about a fifth of its times fall more than 10% below
  a session's median, and the cause is not known. The same workload at 100 operations read 1.50 ns
  apart in two sessions of one binary, against a margin of 1.485 ns, though each session's own check
  agreed within the margin: that check is made inside one session and does not bound what two
  sessions differ by.
- T1, the conformance cases run unchanged on hardware, on each backend, at the commit that set the
  version, which the release's tree differs from by documents alone. Each backend also passes its
  contract and conformance entries in Debug with validation forced on
  (`rojorhi_force_validation`), which leaves out the cases that test a device without validation:
  - **Metal 4**, on an Apple M4 Pro under macOS 27.3.1 and `MTL_DEBUG_LAYER=1`: 226 of 238
    conformance cases pass, 12 skip, 0 fail in Debug and in each of four Release runs (declaration
    order and three random orders); contract 774 pass and 4 skip in Debug, 644 and 134 in Release,
    one expected failure in each; no failed case in any entry. With validation forced on: contract
    772 pass, 4 skip and one expected failure; conformance 226 and 12. It was built, tested and
    measured with the Metal toolchain of Xcode 27.3 (27C47), Metal compiler 32023.928.
  - **D3D12**, on an NVIDIA GeForce RTX 3080 Ti with driver 621.14 under Windows 11, in Debug under
    GPU-based validation and in Release: 227 of 238 conformance cases pass, 11 skip, 0 fail in each.
    With validation forced on, under the debug layer: contract 683 pass and 14 skip; conformance 227
    and 11.
  - **Vulkan**, on the same GPU under Windows 11, with the `heap` binding: 238 conformance cases in
    each of five runs (Debug under the Khronos validation layer three times, Release, and Debug
    under synchronization validation), 208 pass, 30 skip, 0 fail; shared queues, 204 pass and 34
    skip; contract 574 pass and 43 skip in Debug, 455 and 162 in Release. With validation forced on:
    contract 572 and 43; conformance 208 and 30. No failed case in any entry and no validation
    message in any run. Its device-free cases, built under x86-64 Linux, pass (75 cases, 0 failed).
- The Android emulator, which is not hardware and counts for no tier: Android 17 (API 37, arm64) on
  an Apple M3 Max, `vulkan` in Debug under the Khronos validation layer (1.4.363), at the same tree.
  With all features 181 of 238 conformance cases pass and 57 skip; with
  `rojorhi_vulkan_features=floor`, 170 pass and 68 skip. No entry has a failed case, and no test
  draws a validation message.

## 1.3.3 (2026-12-13)

- `ROJORHI_VERSION_*` is 1.3.3. The public headers gain no entries and lose none, and
  `ROJORHI_SHADER_ABI_VERSION` stays 3, as in 1.3.2. The pins of Slang (v2026.14.1), DXC
  (v1.9.2607) and the Agility SDK (1.619.6) have not moved. Beyond the version line, no executable
  line of the library changed since 1.3.2: every other changed line under `Include/`, `Source/`,
  `Adapters/` and `Shaders/` is a comment. 1.3.3 carries no measurement against native code. The
  figures [docs/performance.md](docs/performance.md) holds are 1.3.0's, and 1.3.2's entry said so
  too briefly: for D3D12 and Vulkan they are the figures 1.3.0 carried forward from measurements
  made at the trees of 1.2.0 and 1.2.1.
- The Starter's CMake build now fetches the Slang compiler that `xmake/setup.lua` pins, checking its
  hash as the xmake setup does, and, on Windows, DXC beside it, into the build directory. A project
  that builds with CMake alone no longer needs a compiler of its own on the path;
  `STARTER_FETCH_SLANG=OFF` opts out. RojoRHI's own CMake build is unchanged, and the
  [CMake guide](docs/guides/cmake-consumer.md) says where the fetch lives.
- `11_SparseStreaming` opens its window before it creates its device, as the other examples that
  open a window do. On the D3D12 WARP adapter, a window opened after a WARP device existed aborted
  inside Windows at startup, before the example printed anything; the hardware adapter was not
  affected, and the library was not involved.
- The README names `Templates/Starter/` and the `Skills/` pack and counts the eleven examples after
  the first. The getting-started guide lists the backends of the configure step once instead of one
  command each, and explains the two ways to supply `rojorhi_thirdparty`, a submodule or a separate
  clone.
- The performance page defines its terms before its tables, lists the workloads it measures, and
  states in the order the rule applies it how two sessions make a call on a row. No figure and no
  call changed. The reference drops the last internal workload names and the phrase "design
  oracle" from its chapters.
- The published tree's guides no longer carry the internal `**Status**:` line, and comments under
  `Source/` and in `xmake/targets.lua`, and one message in the D3D12 test support, no longer name
  documents, CI runs, a workload code or a machine that the published tree does not explain.
- T1, the conformance cases run unchanged on hardware, on each backend, at the commit that set the
  version, which the release's tree differs from by documents alone:
  - **Metal 4**, on an Apple M4 Pro under macOS 27.2.1 and `MTL_DEBUG_LAYER=1`: 226 of 237
    conformance cases pass, 11 skip, 0 fail in Debug and in each of four Release runs (declaration
    order and three random orders).
  - **D3D12**, on an NVIDIA GeForce RTX 3080 Ti with driver 621.14, in Debug under GPU-based
    validation and in Release: 226 of 237 conformance cases pass, 11 skip, 0 fail in each; contract
    682 pass and 14 skip in Debug, 566 and 130 in Release; no failed case in any entry.
  - **Vulkan**, on the same GPU under Windows 11: 237 conformance cases in each of five runs (Debug
    under the Khronos validation layer three times, Release, and Debug under synchronization
    validation), 207 pass, 30 skip, 0 fail, and no validation message in any run; shared queues, 237
    cases with 203 pass and 34 skip. Its device-free cases, built under x86-64 Linux, pass (70 cases,
    0 failed), and the published tree's Null contract run passes (732 cases, 731 passed, 1 skipped by
    design, 0 failed).

## 1.3.2 (2026-12-12)

- `ROJORHI_VERSION_*` is 1.3.2. The public headers gain no entries and lose none, and
  `ROJORHI_SHADER_ABI_VERSION` stays 3, as in 1.3.1: no binding or built-in value changed, so no
  consumer packages a shader library again for the ABI. The pins of Slang (v2026.14.1), DXC
  (v1.9.2607) and the Agility SDK (1.619.6) have not moved. Beyond the version line, no executable
  line of a Release build of the library changed since 1.3.1: every other changed line under
  `Include/`, `Source/`, `Adapters/` and `Shaders/` is a comment, a README, or sits inside a
  Debug-only block (`#ifndef NDEBUG`). The shader build rule in `xmake/slang.lua` and one new tool,
  both below, are the only other code. 1.3.2 carries no measurement against native code; the
  figures [docs/performance.md](docs/performance.md) holds are 1.3.0's, and on Metal 4 they were
  read with shader libraries built before the change below.
- A failed valid-usage check in a Debug build now says more. Besides the identifier and the message
  it prints the reference's statement of the rule, its fix where it has one, and where to read it.
  The text is generated from `docs/spec/`. Release builds check nothing, as before, and are
  unchanged.
- On Metal 4 the shader build rule keeps the four reserved buffers read-only. The pinned Slang
  (2026.14.1) lowers them to a writable pointer without `const`, and the Metal compiler then warned
  "writable resources in non-void vertex function" for every vertex function. A small tool,
  `Tools/metal_readonly_buffers.py`, rewrites the generated Metal source to put `const` back, and it
  fails the build on any other writable `[[buffer(N)]]` parameter, since the module owns every
  binding. Every Metal shader library the rule or the packager builds changes with it in one
  respect: the four buffers are declared read-only where they were read-write. The compiled
  functions are otherwise identical, checked on the project's fourteen benchmark shaders. The first
  build after upgrading rebuilds each library. It needs Python 3 on the host, as the rule's layout
  check already did. A Slang pin bump must re-prove the rewrite.
- Shader libraries can be packaged outside xmake: `Tools/package_shaders.py` compiles a project's
  Slang entry files to the library of each backend it is asked for (`null`, `vulkan`, `d3d12` or
  `metal4`), and on Metal 4 its libraries are byte-identical to the ones the xmake rule writes. A
  starter project, `Templates/Starter/`, is the smallest program that builds with xmake and with
  CMake and runs one compute dispatch without a window.
- A pack of three skills for a coding agent that uses the library is new under `Skills/`: starting a
  project, drawing GPU-driven, and reading a failed valid-usage rule. It is shipped at each release
  tag with that tag's version.
- Two examples are new: `11_SparseStreaming`, a texture streamed by feedback, and
  `12_ComposedFrame`, the culled landscape composed across the graphics and compute queues, with an
  upscale at the end and the GPU scope timings on screen; `--one-queue`, `--vertex` and
  `--no-upscale` change it. Vulkan lists no upscaler, so there it draws at the output size and says
  so. The gallery in `Examples/README.md` holds frames of 10, 11 and 12 on D3D12 as well as on
  Metal 4.
- A sentence in the reference says that a texture's memory, for a barrier, is a subresource. The
  reference and the guides no longer point at records the published tree does not carry, name early
  measurements and workloads in words, and define the test tiers T1 to T3. Two statements a reader
  may have relied on are corrected: Appendix A no longer calls the Vulkan column a design oracle, and
  the precision case's sentence says what it requires off the software adapter. The getting-started
  guide names v1.3.2.
- The tests check more. Every test directory except the D3D12 one, which follows in 1.3.3 (Core,
  ImGui, Metal 4, Conformance and Contract), checks each creation result, so a refused device, heap
  or resource fails its case at the line that made it instead of dereferencing an empty result;
  Metal 4's timing checks no longer sit inside assertions; and a Core test ends an open frame before
  the drain guard runs. No case was weakened. `run.py --summarize` recomputes a published timing
  file's figures from its samples.
- Correction to the 1.3.1 entry: it said the layout-check rule gained three optional values. Two are
  new, `slang.layout_namespace` and `slang.layout_matrix_type`; `slang.layout_include` already
  existed. The rule's skip stamp also began to record the check's whole argument list, so the first
  build after upgrading to 1.3.1 ran the layout check once more.
- Known issues, new in this entry, both seen on one machine (an NVIDIA GeForce RTX 3080 Ti, driver
  621.14, Windows 11):
  - Two faults in Debug conformance runs of the Vulkan backend under the Khronos validation layer,
    both in the format cases. One run ended in an access violation in a two-sample resolve case. A
    later run crashed Windows with a bugcheck, and Windows' error report names the NVIDIA graphics
    driver as possibly related; the dump has not been analyzed. Nine other full runs under the
    Khronos layer (six before the bugcheck and three for this release), one under
    synchronization validation, and 200 runs of the resolve case alone were clean. The cause is not
    established, and the library is not ruled out.
  - On Vulkan, `12_ComposedFrame --unpaced` on two queues is held near 1,000 frames a second. The
    time is spent in `Swapchain::acquire`, waiting for earlier frames in two calls into the driver's
    presentation layer; the library sleeps nowhere on that path, and whether the driver or Windows
    sets the 1 ms step is not established. The same loop with `--one-queue`, and on D3D12 and Metal
    4, is not held there, and display-paced frames are not affected. That figure is not the
    library's overhead.
- T1, the conformance cases run unchanged on hardware, on each backend, at the commit that set the
  version, which the release's tree differs from by documents alone:
  - **Metal 4**, on an Apple M4 Pro under macOS 27.2.1 and `MTL_DEBUG_LAYER=1`: 226 of 237
    conformance cases pass, 11 skip, 0 fail in Debug and in each of four Release runs (declaration
    order and three random orders); Debug contract 771 pass and 3 skip; the case that failed in
    Release in 1.3.0 passes 20 of 20 times on its own.
  - **D3D12**, on an NVIDIA GeForce RTX 3080 Ti with driver 621.14, in Debug under GPU-based
    validation and in Release: 226 of 237 conformance cases pass, 11 skip, 0 fail in each; contract
    682 pass and 14 skip in Debug, 566 and 130 in Release; no failed case in any entry.
  - **Vulkan**, on the same GPU under Windows 11: 237 conformance cases in each of five runs (Debug
    under the Khronos validation layer three times, Release, and Debug under synchronization
    validation), 207 pass, 30 skip, 0 fail, and no validation message in any run; shared queues, 237
    cases with 203 pass and 34 skip. Its device-free cases, built under x86-64 Linux, pass (70 cases,
    0 failed), and the published tree's Null contract run passes (732 cases, 731 passed, 1 skipped by
    design, 0 failed).

## 1.3.1 (2026-12-12)

- `ROJORHI_VERSION_*` is 1.3.1. The public headers gain no entries and lose none, and
  `ROJORHI_SHADER_ABI_VERSION` stays 3, as in 1.3.0: no binding or built-in value changed, so no
  consumer packages a shader library again for the ABI. The pins of Slang (v2026.14.1), DXC
  (v1.9.2607) and the Agility SDK (1.619.6) have not moved. The library's behavior is the same as
  1.3.0's; what changed is its examples, its tests and its documents.
- Three examples are new: `08_HeapsAndAliasing` (two render targets aliased in one heap),
  `09_GpuDrivenScene` (a procedural scene of 65,025 objects culled into one counted indirect draw)
  and `10_OcclusionCulling` (the same scene culled against a depth pyramid in two phases, with a
  meshlet path). All ten examples now build on Metal 4, on D3D12 and, under Windows, on Vulkan. They
  share one frame loop, camera and math under `Examples/Common/`, several of them draw an overlay of
  the GPU scope timings and counters, and `Examples/README.md` carries a gallery of their frames on
  Metal 4 and on D3D12. The build checks each example's root block against its shaders' layout.
- The build rule that checks the layout of the shared structs gains three optional values,
  `slang.layout_namespace`, `slang.layout_matrix_type` and `slang.layout_include`, so a consumer's
  own root structs can be checked the same way; a project that sets none of them builds as before.
- The public README is rebuilt around one table of what is supported and what has been run, the
  getting-started guide covers Vulkan and names the current tag, and the performance page is written
  for a reader who has not seen the project's internal records. Three issue forms are new: a hardware
  report, a small fix and a feature request, with `CONTRIBUTING.md` saying how each is answered.
- Comments in the library's sources say what the code does where they had said less or more: the
  statements about locks and loads, and the stale comments in the Vulkan build files.
- The tests are stricter, and no case was weakened. The tests' shared fixtures and the Null and
  Vulkan test files check each creation result, so a refused device or heap fails its case at the
  line that made it instead of dereferencing an empty result; a case that ends with its fixture's
  device alive fails; a multi-list submission's timing span is checked to end at its last list; and the Auto
  upscaler case accepts the refusal the reference allows.
- The Release failure 1.3.0 published on Metal 4 is settled in the test, not the library. The case
  "a frame after the GPU idled begins on the queue's clock no earlier than the frame before it ended"
  compared the durations of two fills at a factor of three, and the GPU's clock moves across the
  idle, so the ratio depended on which cases ran before it (3.01 to 3.18 on 1.2.1 and on 1.3.0).
  Each duration must now be under half the idle the CPU measured between the two frames, which a
  duration that took in the idle cannot be, whatever rate the GPU's clock runs at; the ratio is
  reported, and a second identical fill, ordered after
  the first by a copy barrier, bounds the first. A conformance run takes its cases in declaration
  order, so two trees compare case for case.
- Beyond the version line, no executable line of `Source/`, `Adapters/`, `Include/` or `Shaders/`
  changed since 1.3.0: the
  changes there are comments and the READMEs of the source directories, and the library's code is
  1.3.0's. So 1.3.1 carries no measurement against native code; the figures
  [docs/performance.md](docs/performance.md) holds are 1.3.0's.
- T1, the conformance cases run unchanged on hardware, on each backend, at the commit that set the
  version, which the release's tree differs from by documents alone:
  - **Metal 4**, on an Apple M4 Pro under macOS 27.2.1 and `MTL_DEBUG_LAYER=1`, in Debug and in
    Release: 226 of 237 conformance cases pass, 11 skip, 0 fail in each. The case that failed in
    Release in 1.3.0 passes in all four Release runs (declaration order and three random orders) and
    20 of 20 times on its own.
  - **D3D12**, on an NVIDIA GeForce RTX 3080 Ti with driver 621.14, in Debug under GPU-based
    validation and in Release: 226 of 237 conformance cases pass, 11 skip, 0 fail in each; contract
    682 pass and 14 skip in Debug, 566 and 130 in Release; no failed case in any entry.
  - **Vulkan**, on the same GPU under Windows 11: 237 conformance cases in each of five runs (Debug
    under the Khronos validation layer three times, Release, and Debug under synchronization
    validation), 207 pass, 30 skip, 0 fail, and no validation message in any run. Its device-free
    cases, built under x86-64 Linux, pass (70 cases, 0 failed).

## 1.3.0 (2026-12-11)

- `ROJORHI_VERSION_*` is 1.3.0. The public headers gain no entries and lose none, and
  `ROJORHI_SHADER_ABI_VERSION` stays 3, as in 1.2.1: no binding or built-in value changed, so no
  consumer packages a shader library again for the ABI. The pins of Slang (v2026.14.1), DXC
  (v1.9.2607) and the Agility SDK (1.619.6) have not moved.
- The library's sources moved. The files under `Source/` are regrouped by area: `Source/Base/` and
  `Source/Core/` hold the shared code, and each backend has its own directory under
  `Source/Backends/` (`Null`, `Metal4`, `D3D12`, `Vulkan`), with a README in each directory. A
  release of this kind is published only when a consumer sees no change and each backend's costs are
  shown unmoved at the release's tree. Nothing a consumer builds against changed: the include root
  is still `<rojoRHI/...>`, the public headers are the same files under the same paths, and every
  xmake and CMake target name, option and default is the same. The only differences between 1.2.1
  and 1.3.0 in the interface files are the version lines and a comment in the shader module. A
  consumer's build files need no edit, and Luminex, the required consumer, built and ran against the
  release candidate on Metal 4 and on Null with no file of its own changed.
- The comments in the library's sources no longer cite private records: where a comment pointed at a
  decision the published tree does not carry, it now states the rule itself, and the export refuses
  a reference that would dangle.
- T1 of Metal 4 on an Apple M4 Pro under `MTL_DEBUG_LAYER=1`, at the release candidate `59e92ccb`,
  which differs from the tree the rounds timed only by its version number (the release adds
  documents alone): in Debug, 226 of 237 conformance cases pass, 11 skip, 0 fail. In Release, every
  case passes or skips as in Debug but one: "a frame after the GPU idled begins on the queue's clock
  no earlier than the frame before it ended" fails under some orders of the suite's cases, on 1.2.1
  as on 1.3.0. Its subject, the order of begin times on the queue's clock, holds in every run. What
  fails is a further check that the same fill takes within three times as long after a 50 ms idle as
  before it: after some cases the first fill runs fast, and the ratio reads 3.01 to 3.18. The case
  is unchanged, the owner decided to publish with the failure stated, and 1.3.1 settles it.
- T1 of D3D12 on the NVIDIA GeForce RTX 3080 Ti, driver 621.14, at the release candidate `59e92ccb`:
  in Debug under GPU-based validation and in Release, 226 of 237 conformance cases pass, 11 skip, 0
  fail, as in 1.2.0 and 1.2.1. T1 of Vulkan on the same GPU, in Debug under the Khronos validation
  layer, in Release, and in Debug under synchronization validation: 237 cases in each run, 207 pass,
  30 skip, 0 fail, with no validation message in either Debug run, as in 1.2.1.
- Metal 4, the comparison: the regroup's binary against 1.2.1's, in four sessions on an Apple M4 Pro
  under macOS 27.2.1. Every judged RojoRHI cell is inside its bound, 54 of them, and no native cell
  is outside. 28 of the 31 configurations are shown unmoved as the comparison was registered. The
  other three, a pipeline switch and draw and a 256-byte upload each at `K` 1, and a render pass at
  100 a list, are not shown by it, because their first-window timings grouped differently in the
  comparison than in the probe it was read against; read after the data, by order over every
  grouping, each is unmoved.
- Metal 4, its tenth round against native code, at the tree 1.3.0 was cut from, in two sessions:
  budgets are missed. One miss was not predicted: a 256-byte upload's fixed cost per command list,
  timed as a batch of 64 lists, reads 48.75 and 57.03 ns above native code against a budget of 17.5.
  Round 9 read the same medians, 56 and 56, and met only because its intervals reached below the
  budget, and the comparison shows the upload unmoved; 1.3.0 is published with the miss stated, by
  the owner's decision, and it is tracked for 1.4.0. A render pass's fixed cost, timed as a batch of
  64 lists, misses as predicted, 75.9 and 82.3 ns against budgets of 12 and 11, within the
  registered bound of 234. The fixed costs of a draw with a root block, an indexed draw, a pipeline
  switch and draw, a dispatch with a root block, a dispatch and a global barrier, and a counted
  indirect draw are not above the control, round 6's build timed in the same session; a dispatch and
  a global barrier and a counted indirect draw read over budget against native code in both
  sessions, the other four in one, and none is counted as meeting the budget. A 256-byte buffer
  copy's fixed cost is not settled. Every cost per operation meets its budget in both sessions but
  two not settled, a dispatch with a root block and a buffer copy, each within budget in both
  sessions with the sessions further apart than the rule allows. The composed frame makes 146 heap
  allocations a frame against native code's 145, round 9's miss unchanged; RojoRHI's own are 0. Its
  GPU time is 0.43% below native code, and native calls and pipelines meet their budgets.
- D3D12, the comparison: the regroup's binary against the binary of D3D12's fifth round, built at
  the tree 1.2.0 was cut from (1.2.1 carried no D3D12 round), in four sessions on the PC, read after
  a stop at C9-k100 by the owner's decision. That configuration takes two speeds by process, so its
  cells are not judged, and C10 at `K` 1,000 is not shown, since a CPU clock drop left too few
  processes in three sessions. Every other judged cell is inside its bound but one: C3-k1000,
  RojoRHI's arm 3.71% (3.98 ns an operation) slower against a 3% margin, with native code unmoved.
  The owner accepted it for 1.3.0, and it is tracked for 1.4.0. C3's cost per operation has a budget
  of 10 ns, and 1.2's round read 5.78 and 4.69, not settled; 1.3.0 does not read it against the
  budget. A command list's fixed cost at `K` 1 is not shown by the comparison on the PC, by the
  owner's decision to read the PC by an unmoved comparison. The performance page keeps D3D12's fifth
  round, measured at the tree 1.2.0 was cut from.
- Vulkan, the comparison: the regroup's binary against 1.2.1's, in four sessions on the PC, with an
  Intel Core i9-14900K under Windows 11 build 26300 and the RTX 3080 Ti, driver 621.14. Every judged
  RojoRHI cell at 100 and 1,000 operations a list is inside its bound, 33 of them. A render pass's
  cost per operation reads 0.64% to 0.97% slower, inside the 1.0% the owner accepted before the
  comparison ran, and it is tracked for 1.4.0. A 256-byte buffer copy at 100 a list is not shown by
  the comparison, since neither of its RojoRHI cells was resolved; at 1,000 a list it reads inside,
  0.22% and 0.78% slower. One native cell is outside its margin, a 256-byte upload at 100 a list,
  and is read as the machine, since RojoRHI's cells of that workload are inside. A command list's
  fixed cost at `K` 1 is not shown by the comparison on the PC, by the owner's decision to read the
  PC by an unmoved comparison. The performance page keeps Vulkan's first round, measured at the tree
  1.2.1 was cut from.
- Performance: [`docs/performance.md`](docs/performance.md) carries Metal 4's tenth round, at the
  tree 1.3.0 was cut from. 1.3.0 carries no round against native code on the PC, by the owner's
  decision to release on the unmoved comparison: the figures the page keeps for D3D12 and Vulkan are
  those of the rounds it already holds, measured at the trees named there, and each backend's
  regrouped binary was compared with its last round's binary instead: 1.2.1's for Metal 4 and
  Vulkan, the fifth round's, built at 1.2.0's tree, for D3D12. The release was published with the
  PC's budget half not run.
- Known issue, carried from 1.2.0 and 1.2.1: on D3D12 a Compute-queue barrier on an acquired
  swapchain image may run before the image is released for rendering. A program that records its
  swapchain-image barriers on Graphics lists is not affected. Workaround: render to the image in a
  render pass on a Graphics list first, and order the Compute submission after that submission with
  a fence.
- Known issue, carried from 1.2.1: on Vulkan each command list carries GPU time that hand-written
  code does not, from the barrier to the host that ends every list, as [chapter
  10](docs/spec/10-queues-and-frames.md) promises. It is tracked for a future release.

## 1.2.1 (2026-12-09)

- `ROJORHI_VERSION_*` is 1.2.1. The public headers gain no entries, and `ROJORHI_SHADER_ABI_VERSION`
  stays 3, as in 1.2.0: no binding or built-in value changed, so no consumer packages a shader
  library again for the ABI. The pins of Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK
  (1.619.6) have not moved.
- The Vulkan backend is published. It implements every entry of the interface, and refuses with
  `Unsupported` only what the reference lets it refuse. It is conformant (T1) on one GPU, an NVIDIA
  GeForce RTX 3080 Ti on driver 621.14 under Windows 11, presenting to Win32 windows, with other
  vendors, Linux and the other window systems unverified: T1 ran in Debug under the Khronos
  validation layer, in Release, and in Debug under synchronization validation, 237 cases in each
  run, 207 pass, 30 skip, 0 fail, with no validation message in either Debug run. The device reports
  absent, and the suite skips, placement sparse resources, the upscalers, conservative rasterization
  and some format capabilities, each refused with `Unsupported` as the reference allows. The Windows
  default backend stays `null`, so `--rojorhi_backend=vulkan` selects it; under Linux `createDevice`
  refuses, since the floor is Windows 11 x64.
- Not on Vulkan: a mesh stage under a task stage that reads `drawId()`. `Device::createPipeline`
  returns `Unsupported` for it and names the portable form: the task entry calls `drawId()` and
  passes the value in its payload ([chapter 05](docs/spec/05-shader-abi-part3.md)). The rule is
  Vulkan's own; a mesh stage with no task stage is unaffected.
- Vulkan presents to Win32 windows through `Device::createSwapchain`, `Swapchain::resize` and
  `acquire`, `Queue::present` and destroying a swapchain. Presentation runs on the graphics queue,
  and frames are paced by present waits. A device whose graphics family has a single queue refuses
  presentation with `Unsupported`.
- T1 of the other backends, at the freeze tree: Metal 4 on an Apple M4 Pro under
  `MTL_DEBUG_LAYER=1`, in Debug and Release, 226 of 237 conformance cases pass, 11 skip, 0 fail;
  D3D12 on the RTX 3080 Ti in Debug under GPU-based validation and in Release, 226 pass, 11 skip, 0
  fail in each build. The release commit differs from the freeze tree at the measured paths by its
  version number alone, and conformance ran again at the release commit in Debug on each backend
  (release guide).
- Fixed: a swapchain resize past `Limits::maxTextureDimension2D` no longer ends the process on
  D3D12, and no longer makes each `Swapchain::acquire` wait a second on Metal 4. The resize is not
  taken: the swapchain is left with no images, with no native call and no wait, and `acquire`
  returns a null `Texture` at once until a resize back within the limit. This was 1.2.0's second
  known issue.
- Fixed: acquiring a swapchain image no longer counts a GPU allocation. `gpuAllocations` counts the
  native memory objects the library creates, and the window system creates a swapchain's images.
- Fixed: the two `Unsupported` refusals of an upscaler's creation and the refusal to begin a capture
  now name the object's label, as chapter 01 says every error's message does.
- Corrected: the README published with 1.1.0 and 1.2.0 stated Metal 4's sixth round's results, where
  the performance page carried the seventh's. Its Metal 4 row now links the performance page and
  states no figure or verdict, so the two cannot disagree.
- Known issue, carried from 1.2.0: on D3D12 a Compute-queue barrier on an acquired swapchain image
  may run before the image is released for rendering. A program that records its swapchain-image
  barriers on Graphics lists is not affected. Workaround: render to the image in a render pass on a
  Graphics list first, and order the Compute submission after that submission with a fence.
- Known issue, new: on Vulkan each command list carries GPU time that hand-written code does not.
  The backend ends every list with a memory barrier to the host, so that GPU writes to `Readback`
  memory are visible to the CPU once a fence the submission signals is observed, as [chapter
  10](docs/spec/10-queues-and-frames.md) promises. The interface cannot know which list wrote such
  memory, so the backend pays in every list what native code pays once. In Vulkan's first overhead
  round the composed frame's GPU time read 2.17% (about 18.7 µs) above native code on the test GPU,
  against a 1% budget; in an untimed build without the barrier it read 0.34% above. It is tracked
  for a future release.
- Performance: [`docs/performance.md`](docs/performance.md) carries Metal 4's round for 1.2 and
  Vulkan's first round, each at the freeze tree, and D3D12's fifth, measured at 1.2.0. 1.2.1 carries
  no D3D12 round: no change in 1.2.1 reaches code a D3D12 round times in a Release build. The
  backend's one changed file is the swapchain's, which the rounds do not use, and the shared code's
  other changes are the swapchain's, Debug-only checks and the text of refusals.
- Metal 4, the round 1.2.0 did not carry, at the freeze tree on an Apple M4 Pro under macOS 27.2.1,
  in two sessions. The round ran clean, and nothing in it shows 1.2.1's code slower than 1.1.0's.
  One miss was not predicted: a render pass's fixed cost per command list, timed as a batch of 64
  lists, reads 193 and 104 ns above native code against a budget of 10. Its cause is not known. In
  one of the two sessions it meets its budget when RojoRHI is timed first and misses when native
  code is, so the reading rests on the order of the two as well as on the subtraction. It is the
  first Metal round in which that cost could be judged. 1.2.1 is published with it stated, by the
  owner's decision (ADR 0042), and it is tracked for a
  future release. The composed frame makes 146 heap allocations a frame on the threads the harness
  owns, against native code's 145, the predicted count: the wait on the queue's carry fence;
  RojoRHI's own are 0. The composed frame's GPU time is 0.57% below native code, and native calls
  and pipelines meet their budgets.
- Metal 4, fixed costs: those of a draw with a root block, an indexed draw, a pipeline switch and
  draw, a dispatch with a root block, a dispatch and a global barrier, and a counted indirect draw
  each read over budget against native code in at least one session, and none reads above the
  control, an earlier round's build of RojoRHI rebuilt and timed in the same session; that is not
  counted as meeting the budget. A 256-byte buffer copy's fixed cost is not settled: it misses by
  7.02 ns in one session and is not above the control in the other. Every cost per operation meets
  its budget in both sessions, a render pass's against its own native cost (15.43 and 63.94 ns
  against 157.88 and 155.81).
- Vulkan, its first round, with an Intel Core i9-14900K under Windows 11 build 26300 on the RTX 3080
  Ti, in two sessions: its budgets are missed, two of them as the round's registration predicted. A
  backend's first round holds no release for CPU time (ADR
  0059); each CPU miss
  is reported with what it costs a frame and is judged again from the next round. Predicted: the
  composed frame's GPU time, 2.17% [2.10%, 2.20%] above native code against a 1% budget and a
  predicted at most 4.3%, from the barrier to the host that ends every list; and a render pass's
  15.016 native calls against a budget of 15, in both sessions, from the timestamp query pools'
  reset and readback (native code makes 8).
- Vulkan, CPU time per operation, missed and not predicted (ns above native code against the budget,
  in the two sessions; with what it adds to one composed frame): a render pass, 327.97 and 329.25
  against 35, about 2.9 µs; a pipeline switch and draw, 81.64 and 80.72 against 10, about 0.43 µs; a
  counted indirect draw, 5.97 against 5 in one session and within budget in the other, about 4 ns.
  Together about 3.4 µs of CPU time a frame. Each is tracked for a future release. An indexed draw's
  and a 256-byte upload's cost per operation are within budget in both sessions, but the sessions
  lie further apart than the registered spread, so the round calls neither a pass.
- Vulkan met: every fixed cost per command list, in both sessions; the cost per operation of a draw
  with a root block, a dispatch with a root block, a dispatch and a global barrier, and a 256-byte
  buffer copy; zero allocations in every frame, RojoRHI's own included; no pipeline created after
  warm-up; and the submission, judged at 100 a list. The fixed costs' two sessions lie further apart
  than the registered spread in 8 of 9 workloads, which the round does not explain, and a 256-byte
  buffer copy's passes in one session on an interval that includes zero.

## 1.2.0 (2026-12-06)

- `ROJORHI_VERSION_*` is 1.2.0. `ROJORHI_SHADER_ABI_VERSION` stays 3, as in 1.1.0: no binding or
  built-in value changed, so no consumer packages a shader library again for the ABI. The pins of
  Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK (1.619.6) have not moved.
- Performance: [`docs/performance.md`](docs/performance.md) carries D3D12's fifth round against
  native code. D3D12's round missed one budget that was not predicted: a counted indirect draw's
  fixed cost per command list, 510.4 and 506.4 ns above native in the two sessions against budgets
  of 415.8 and 420.9, of which the core's list begin accounts for 81.6 ns. It is the miss 1.1.0
  published, and no bound was registered for it this round, because one of its configurations could
  not be timed in the round's profile, where the processor's clock fell below its floor. 1.2 is
  published with it stated, by the owner's decision (ADR
  0042), and it is tracked for a future release. Every
  other miss was predicted before timing and came in within its bound: the fixed cost of a draw with
  a root block (491.6 and 491.7 ns, at most 850), of an indexed draw (491.4 and 590.7, at most
  1,100) and of a render pass (453.7 and 453.6, at most 900), and a render pass's cost per pass
  (45.53 and 44.86 against 35.00, at most 48). The causes placed before timing cover each of these
  but the indexed draw's, where 47 ns of the 176 above its budget are not placed. The fixed costs of
  a pipeline switch and draw (519.4 and 495.4 ns against 450.5) and of a dispatch with a root block
  (391.6 and 392.8 against 360.7 and 358.2) are not settled, and neither is counted as met: each
  reads about 100 ns, one tick of the machine's clock, above 1.1.0's own build timed in the check
  that opens each session, which the rule does not resolve. A check of the two changes made since
  1.1.0 to what a command list runs once, its opening and its first claim of frame data, timed both
  versions in an instrumented build and read them the same to about 1 ns. So the difference is not
  placed in those changes, and the check does not say where it is or whether it is real. Three costs
  per operation, a pipeline switch and draw's, a dispatch and global barrier's and a counted
  indirect draw's per draw, are within their budgets in both sessions and not settled, because the
  sessions differ by more than the registered spread. The composed frame's GPU time meets its
  budget, +284 ns [−236, 1,356], +0.04%, and every allocation, native-call and pipeline budget is
  met.
- Metal 4: 1.2.0 carries no Metal 4 round. Metal 4's figures are its seventh round's, at 1.1.0's
  tree. Its round for 1.2 stopped at the test machine's own check, before anything of the release
  was timed: the check, extended for this round, compared its readings with references taken from a
  run of a different composition, and it needs a new form before the round can run. Two changes
  since 1.1.0 reach a timed path on Metal 4, both in the first allocation from a command list's
  frame-data page, and their cost is not measured: frame data aligned by its offset from the page's
  start, and the alignment fix below. Metal 4's round for 1.2 is planned for a patch release.
- A Vulkan backend is in development and is not part of this release. It has not passed the
  conformance suite, and it will be published in the release that does.
- New rule: `VU-rojo-cmd-0076`, a non-null `ColorAttachment::resolve` is not a 3D texture. The
  reference already said that 3D textures are not attachments, and the rules did not check the
  resolve target.
- New, additive: eight block-compressed formats, appended to `Format` after `D16Unorm`:
  `BC3Unorm`, `BC3Unorm_sRGB`, `BC4Unorm`, `BC5Unorm`, `BC6HUfloat`, `BC6HFloat`,
  `BC7Unorm` and `BC7Unorm_sRGB`. All use 4×4 texel blocks, with 8 bytes for BC4 and
  16 bytes for BC3, BC5, BC6H and BC7. BC3 and BC7 pair their linear and sRGB forms.
  Null reports their ceilings. D3D12 maps them to DXGI formats and reports what the
  device supports. Metal 4 maps all eight to their native pixel formats and reports sampling and
  linear filtering for each, with sparse residency reported per device.
- New, additive: nine normalized, float and depth formats, appended to `Format` after `RGBA32Uint`:
  `RG8Unorm`, `R16Unorm`, `RG16Unorm`, `RGBA16Unorm`, `RG32Float`, `RGBA32Float`, `RG11B10Float`,
  `RGB9E5Float` and `D16Unorm`. The seven uncompressed color formats share the float color class,
  `RGB9E5Float` takes a shared-exponent class that never allows storage reads, and `D16Unorm`
  shares the depth class with `D32Float` and has no stencil plane; none is an upscaler format
  (`VU-rojo-upscale-0003`). The Null backend reports their ceilings, and Metal 4 and D3D12 map them
  to native formats and report what the device supports. On D3D12 an `RGB9E5Float` color target sets
  all four write-mask bits, whatever the mask's A bit, since D3D12 updates the shared exponent only
  then.
- New, additive: `SamplerDesc` gains `magFilter`, `addressV`, `addressW`, `minLod`,
  `maxLod` and `border`, alongside `SamplerAddress::ClampToBorder` and `SamplerBorder`.
  `VU-rojo-texture-0043` and `0044` check the magnification filter with anisotropy and the LOD
  range. Null accepts the new fields, and D3D12 and Metal 4 map every member.
- New, additive: `WindowSystem` (`Platform`, `Xlib`, `Xcb`, `Wayland`), with
  `SwapchainDesc::nativeDisplay` and `SwapchainDesc::windowSystem` appended last in that order so an
  initializer written against 1.0 or 1.1 keeps its meaning (`nativeDisplay` defaults to `nullptr`,
  `windowSystem` to `WindowSystem::Platform`). New `VU-rojo-present-0020`: `nativeDisplay` is null
  when `windowSystem` is `WindowSystem::Platform` and not null otherwise. `VU-rojo-present-0006`
  keys on the pair of surface and display where `windowSystem` is not `Platform`.
  `Device::createSwapchain` returns `ErrorCategory::Unsupported` and creates nothing when the
  compiled backend does not present to `desc.windowSystem` (in 1.2.0 Metal 4, D3D12 and Null present
  to `Platform` only), and a swapchain on a surface with no extent
  of its own starts with no images until the first `Swapchain::resize`. Chapter 11 states it.
- **Corrected:** the reference published with 1.1.0 dated to 1.1.0 members that the release did not
  have. They are the formats `RG8Unorm`, `R16Unorm`, `RG16Unorm`, `RGBA16Unorm`, `RG32Float`,
  `RGBA32Float`, `RG11B10Float`, `RGB9E5Float`, `D16Unorm`, `BC3Unorm`, `BC3Unorm_sRGB`, `BC4Unorm`,
  `BC5Unorm`, `BC6HUfloat`, `BC6HFloat`, `BC7Unorm` and `BC7Unorm_sRGB`;
  `SamplerAddress::ClampToBorder`, `SamplerBorder` and the seven `SamplerDesc` members after
  `label`; and the shader functions `atomicMin`, `atomicMax`, `atomicAnd`, `atomicOr`,
  `atomicExchange` and `atomicCompareExchangeWeak`. 1.1.0's header, shader module and changelog were
  right, and its reference was not. This release's reference dates each member to the release that
  has it, and no longer describes the six shader functions, which no release has, or the sampler's
  `lodBias`, which no release has either: Metal offers a sampler's level-of-detail bias from the
  Apple10 family, above the Apple7 floor. Its rule, `VU-rojo-texture-0045`, stays in the reference
  as retired.
- **Corrected in the reference:** the depth bias `clamp` of `CommandList::setDepthBias` bounds the
  bias from one side by its sign, where the text called it a limit on magnitude; `setViewport`
  states the bounds D3D12 and Vulkan put on a viewport's rectangle, which no rule checks; and a
  sampler's `border` gives only the components the view's format has.
- **Fixed:** on D3D12, a texture descriptor that meets every rule but names a type the device
  cannot create for its format (for example, a sampled-only `Tex3D` in a format sampled only in
  2D) no longer aborts. `Device::placementRequirements` returns a size and alignment of 0, and
  `Device::createTexture` returns `ErrorCategory::Unsupported`. Chapter 03 states the rule.
- **Fixed:** on Metal 4, a depth format in a `Tex1D`, `Tex1DArray` or `Tex3D` texture no longer
  aborts in Metal's validation; it is refused as above.
- **Fixed:** an `uploadFrameData` alignment above 256 bytes now holds in the returned address on
  every backend. An alignment that a new page cannot meet within `Limits::maxBufferSize`, or that
  would put part of an upload of at most `Limits::maxAddrOffset` bytes beyond its address's reach,
  is fatal, as a failure to grow the arena is.
- **Debug builds:** `VU-rojo-present-0018` no longer requires `Layout::Present` of a swapchain
  image's subresources that no barrier touched since the acquire. The present's checks and the
  release of the image now run under one lock, so another queue's submission cannot change the
  image between them.
- The build requires xmake 3.0.5 or later; an older xmake stops when it loads the build, standalone
  or in a host project that includes `xmake/targets.lua`, and asks to be updated. The build passes
  the `realtime_output` test option, which xmake 3.0.5 is the first release to support. Requiring
  3.0.5 also covers `os.cp` `copy_if_different` and Visual Studio 2026 detection, which xmake 3.0.0
  to 3.0.2 lack, so those versions cannot find MSVC on a machine with only Visual Studio 2026.
- Documentation: the public repository now carries the upscaler runtimes' redistribution duties in
  [the redistribution guide](docs/guides/upscaler-redistribution.md).
- Known issue: on D3D12, a Compute-queue barrier on an acquired swapchain image may run before the
  image is released for rendering. The reference allows a texture barrier on an acquired image on
  any queue. The D3D12 backend adds no ordering between Compute-queue work and the display's release
  of the image, and relies on the runtime to order a command list that renders to it. A barrier on a
  Compute list, submitted before a Graphics list has rendered to that image, may therefore not be
  ordered after the display's last use of it. This holds in every release so far. A program that
  records its swapchain-image barriers on Graphics lists is not affected, and since a swapchain
  image can only be a color attachment, no Compute work needs one. On Metal 4 the question does not
  arise: a barrier there changes no layout and writes nothing to the image. Workaround: render to
  the image in a render pass on a Graphics list first, and order the Compute submission after that
  submission with a fence.
- Known issue: a swapchain resize past `Limits::maxTextureDimension2D` ends the process on D3D12.
  DXGI refuses the new buffers, and the backend aborts on the refusal: under the debug layer at its
  error message, and without it when `ResizeBuffers` fails. The same holds for any resize DXGI
  refuses. On Metal 4 the layer ignores the resize, and every `Swapchain::acquire` waits its
  one-second deadline and returns a null `Texture` until a resize back within the limit. Workaround:
  keep both axes of a resize at or below `Limits::maxTextureDimension2D`. A later release returns a
  null `Texture` at once, without the waits, for such an extent or one the window system reports it
  refuses.

## 1.1.0 (2026-11-30)

- `ROJORHI_VERSION_*` is 1.1.0. `ROJORHI_SHADER_ABI_VERSION` stays 3, as in 1.0.4: no binding or
  built-in value changed, so no consumer packages a shader library again for the ABI. A `.d3d12lib`
  or `.nulllib` packaged by 1.1 carries a `drawid` line that a 1.0.x backend refuses, as the two
  entries below say. The pins of Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK (1.619.6)
  have not moved. `xmake setup` also fetches the Vulkan headers on Windows and Slang on x86-64
  Linux, and the DLSS and XeSS SDKs only when their options are on.
- **Changed**, outside what a minor release promises (ADR 0054): every public entry is `noexcept`,
  and so are the ImGui adapter's. A host allocation of RojoRHI's own that fails now ends the process
  through `std::terminate`, on every backend and in every build, instead of leaving an entry as
  `std::bad_alloc` with the device in a state no caller could repair; install a terminate handler
  for a message or a dump. `ErrorCategory::OutOfMemory` never reports RojoRHI's own host
  allocations: it is a native allocation failure, or a full table, heap or limit of the device.
  Calls, pointers to entries and deduction from them compile as before; a partial specialization, a
  `std::is_same` or a `static_assert` on an entry's exact type no longer matches, since `noexcept`
  is part of the type. ADR 0054 records why a minor release may change it.
- Performance: [`docs/performance.md`](docs/performance.md) carries Metal 4's seventh round and
  D3D12's fourth against native code. Every budget D3D12's round missed was predicted with its cause
  before timing and came in within its predicted bound. Metal 4's round missed seven fixed costs per
  command list that were not predicted. Round 6's own binary, timed in turn with 1.1's on the same
  machine that day, read the same costs, so they are not a change in 1.1; their cause is the state
  of the test machine, by a mechanism not yet found. 1.1 is published with them stated (ADR
  0042), and each is tracked for a future release.
  - Metal 4, on an Apple M4 Pro under macOS 27.2.1 (26B131), in two sessions: the fixed cost per
    command list is above its budget in seven of eight workloads, in both sessions. A draw with a
    root block reads 241.9 and 242.5 ns above native against budgets of 212.6 and 212.1; an indexed
    draw 231.3 and 271.8 against 212.0 and 210.0; a pipeline switch and draw 304.5 and 292.9 against
    211.7 and 209.6; a dispatch with a root block 126.1 and 164.4 against 101.5; a dispatch and a
    global barrier 236.6 and 247.7 against 126.1 and 123.0; a 256-byte buffer copy 123.1 and 123.0
    against 117.2 and 116.1; and a counted indirect draw 565.8 and 445.1 against 300.2 and 300.6.
    Round 6 met all seven. On the same boot, round 6's binary read 249, 258, 292, 198, 237, 108 and
    490 ns on these seven and 1.1's read 227, 262, 312, 146, 227, 92 and 471, where round 6 had
    judged 82, 81, 82, 20, 91, −53 and 135 on 2026-11-19: RojoRHI's side of a list rose by about 150
    ns in both binaries, and native code's did not. That comparison reads medians only and judges
    nothing. A composed frame pays about 719 ns of CPU for the three of these workloads it uses.
    Every cost per operation meets its budget in both sessions. A render pass, judged at each batch
    size, meets its budget at 100, 1,000 and 10,000 a list, where round 6 missed at 10,000. A
    256-byte upload's fixed cost, timed as a batch of 64 lists, reads 24.1 and 25.0 ns against 17.5
    and 17.4 and passes, since its interval includes zero; round 6 read 83. The composed frame makes
    146 heap allocations on its recording thread against native's 145, as predicted, for the wait on
    the queue's carry fence in a compute encoder that dispatches. The composed frame's GPU time is
    0.48% below native's, and the native calls and the pipelines after warm-up meet their budgets.
  - D3D12, conformant (T1) on one GPU, an NVIDIA GeForce RTX 3080 Ti on driver 621.14, with its
    overhead budgets not yet met and other vendors unverified, measured with an Intel Core i9-14900K
    under Windows 11 build 26300 in two sessions: CPU time misses in five rows, each predicted. The
    fixed cost per command list of a draw with a root block, 566.2 and 441.6 ns above native against
    budgets of 416.8 and 419.3 (predicted at most 870), and of an indexed draw, 641.1 and 491.7
    against 419.3 (at most 870), is the core's list begin and the root constant `drawId` needs. That
    of a counted indirect draw, 444.4 and 493.0 against 418.3 and 420.8 (at most 860), is the core's
    list begin. A render pass's fixed cost, 550.9 and 548.0 against 403.7 and 398.7 (at most 900),
    is the pass's scope and the pass itself. Its cost per pass, 47.36 and 46.89 ns more than native
    against 35.00 (at most 56), is the scope's bookkeeping, the core's work for a barrier the
    lowering leaves out and a part that moves with where the executable is loaded; the starting
    state of a pass, part of this cost in round 3, is gone. A counted indirect draw's cost per draw
    is not settled: 5.17 ns against 5.00 in one session and 4.39 in the other. Every other cost
    meets its budget in both sessions, the fixed cost of a dispatch with a root block included,
    which round 3 left not settled. The composed frame's GPU time is 0.12% above native's, the
    paired difference +904 ns [418, 1,710], and the allocations, the native calls and the pipelines
    after warm-up meet their budgets. The two GPU figures 1.0.4 reported outside the composed frame
    are small in 1.1, with the GPU's clock held for the round: a dispatch and a global barrier reads
    +1.24% at 100 a list, +0.25% at 1,000, +0.00% at 10,000 and +0.65% at 100,000, where 1.0.4 read
    5.49% to 5.81%, and 1.1's shader-read barrier no longer names constant-buffer access; a dispatch
    with a root block at 100,000 a list reads +0.13%, where 1.0.4 read +5.32%. The round does not
    separate the barrier's change from the clock's hold. Both are reported, not judged.

- New rule: `VU-rojo-queue-0009`. A submission that signals a fence whose last signal was submitted
  on another queue is ordered after that signal, by a fence wait or by a completion the CPU
  observed, as `VU-rojo-queue-0005` orders two uses of the same memory, through that fence's own
  value or a value a later submission on that queue signalled. Another fence the same submission
  signalled does not count, since a submission's signals are not ordered among themselves (ADR
  0057). A program that signals one fence from two queues with nothing between the signals had no
  single result: the fence's value could fall, and Vulkan calls the signal invalid. A Debug build on
  a device created with `DeviceDesc::validation` now stops on it. ADR 0053 records why a minor
  release may add this rule.

- Fix, Metal 4: a `nullptr` from a `new*` call now returns `ErrorCategory::OutOfMemory`, as chapter
  01's table maps it, instead of `DriverFailure`. That covers `createBuffer`'s, `createTexture`'s and
  `createUpscaler`'s staging buffer for initial contents, `createView`'s view, `createSampler`'s
  sampler state, `createPipeline`'s depth-stencil state, and, in `createDevice`, the upload queue's
  command allocator and command buffer, the untested depth-stencil state and the pipeline data set
  serializer.

- Fix, every backend: a fence destroyed on one thread while another thread's `Device::wait` or
  `Device::completedValue` runs on it no longer has its native fence released under the call, and a
  Debug build no longer fails the wait's closing check with `VU-rojo-core-0002`. The call holds the
  fence until it returns, so the frames that retire the destroy release the native fence only after
  it, as chapters 01 and 02 already promise. On a validating device, a wait that returns true after
  the destroy still orders the work it waited for ahead of later submissions on other queues.

- Changed, no declaration: the shader rule writes chapter 05 part 4's `drawid` line into each
  `.d3d12lib`, from each entry's `PSV0` bindings, and each `.nulllib`, from the SPIR-V that the
  `.vklib` takes it from. The D3D12 and Null backends read it, and a library without it, as 1.0.x
  packaged, loads unchanged with every entry taken to read the draw identifier. A 1.0.x backend
  refuses a library that carries the line, so a consumer repackages with the release it links.
  D3D12 records the same calls either way: its `b1` slot is set once per root signature.

- Changed, no declaration: Metal 4 takes each vertex, task and mesh entry's use of the draw
  identifier from the loaded library's reflection, whether the function uses its buffer binding at
  index 3, and takes an entry of a library without reflection to read it; a `.metal4lib` carries no
  `drawid` line, so libraries 1.0.x packaged load unchanged. A draw under a pipeline none of whose
  entries reads it binds no record at `buffer(3)`: a lone indirect draw or a counted one of
  `maxCount` 1 leaves out the caller's record, and the next direct draw the zero record, one native
  call each where the table held another record; a counted draw's indirect command buffer binds its
  commands' records, as before. A reading draw after it binds its own record, as before.
- Changed, no declaration: a Metal 4 render encoder binds the list's argument table at the vertex
  and fragment stages only before a draw of a pipeline with an entry, of any stage, that uses one of
  `buffer(0)` to `buffer(3)` by the library's reflection, and at the object and mesh stages only when
  such a mesh pipeline is set (chapter 07 part 2). A pipeline that uses none reads nothing through
  the table, so an encoder whose draws are all of such pipelines saves its bind: one native call,
  as each of C8's passes does, and two where it draws a mesh pipeline; an encoder that only executes
  indirect command buffers bound none before. The root and record writes keep their scope.

- Changed, no declaration: a pooled command list keeps one frame-arena page per frame slot, so its
  first upload of a frame claims no page and takes no lock. A slot holds up to one 1 MiB page more
  per pooled list that has uploaded: eight lists of which one writes, a different one each frame,
  hold eight pages where one served. Pages are freed at `destroyDevice`, and `gpuAllocations` and
  `frameArenaGrowths` count each.

- New, additive: `Device::minInputContent(Upscaler) const`, the last entry of `Device`. It returns the
  smallest `UpscaleParams::inputContent`, per axis, that the upscaler reconstructs, fixed at
  creation: on Metal 4 the smallest content MetalFX's range takes, which `upscale` raises a smaller
  content to, and on D3D12's FSR 1 by 1. A kind's `UpscalerSupport` range covers every mode the kind
  has; this entry gives one upscaler's.

- New, additive: `ScopeTiming::gpuBeginMilliseconds`, the last member of `ScopeTiming`, is a scope's
  begin time on its queue's clock, so a scope ends at `gpuBeginMilliseconds + gpuMilliseconds`.
  Begin times order the scopes of one queue across frames and counter heaps; the time between two is
  GPU wall time only where the GPU stayed busy, and may read short across an idle gap, as chapter 14
  states. They compare with nothing on another queue or a CPU clock, and a scope that reports no
  time reports zero in both fields. Chapter 14 states how a consumer leaves out a scope's wait for
  earlier work, by serial attribution. Metal 4 and D3D12 count a queue's begin times from a base
  tick fixed at its first timed frame, and warn once per frame and queue if a begin falls at or
  below it; Null reports zero.

- New, Debug only: on a device created with `DeviceDesc::validation`, the tracker advises at
  warning severity where a list over-synchronizes: a buffer barrier, or a texture barrier that keeps
  its layout, that orders no observed hazard, and a run of three or more independent dispatches
  split by barriers. Advice is never valid usage: it names no identifier, never aborts and is absent
  from Release. `Queue::submit` emits it after releasing the tracker's lock, once per list label,
  finding and device, and stops for new labels past a fixed number; every message begins `tracker
  advice:`, and the rest of the text may change in any release, as chapter 14 states. It reads
  declared and observed accesses only, so a partly declared draw or dispatch can draw wrong advice.
  No public declaration changes.

- New, additive, shader module: `rojoRHI::readSample` reads one sample of a `Texture2DMS` or
  `Texture2DMSArray`, and `rojoRHI::multisampleSize` returns either's size and sample count, each
  generic over the element type, as chapter 05 states. They are the portable forms: under the pinned
  Slang, `Load`, the `sample` subscript and `GetDimensions` on these types do not build for Metal.
  On Metal the read narrows MSL's four-component `read` to the element's width. No binding or
  built-in changes, so `ROJORHI_SHADER_ABI_VERSION` stays 3.

- New, additive: `DeviceDesc::pipelineCacheData`, set by default and the last member of
  `DeviceDesc`, says whether the device records its pipelines for `Device::pipelineCacheData`.
  Cleared, the call returns an empty blob, which is not an error, while `DeviceDesc::pipelineCache`
  still serves hits; chapter 06 states it. On Metal 4 the consumer's compiler then has no pipeline
  data set serializer and leaves no `gpuarchiver-*` directory in the user's cache; on Null the blob
  is empty; D3D12 accepts the field and still records, until its half lands. A complete positional
  initializer of `DeviceDesc` written against 1.0 leaves the new member to its default, `true`, and
  clang reports nothing for it, since the member has a default initializer; ADR 0045 leaves
  positional initializers outside the promise.
- Fix, build: the shader rule removes the outputs of an entry or entry file that no longer exists,
  such as a removed entry's per-entry DXIL, and keeps no output of a compile that fails: each step
  writes under `Shaders/.partial/` and moves its output into place on success. New failure: two
  entry files that would write one output name, such as `Foo.slang` with an entry `bar` beside
  `Foo.bar.slang`, now fail the build before any compile, where one silently overwrote the other.
- Change, D3D12: `Access::ShaderRead` on a global or buffer barrier lowers to
  `D3D12_BARRIER_ACCESS_SHADER_RESOURCE` alone and no longer names `ACCESS_CONSTANT_BUFFER`, since no
  read of the interface goes through a constant-buffer view; chapter 09 states it. On an NVIDIA
  GeForce RTX 3080 Ti the extra bit cost about 0.083 µs a global barrier on the GPU.
- Fix, Metal 4: the backend's own kernels no longer leave a `gpuarchiver-*` directory, about
  0.6 MB, in the user's cache at each `createDevice` where Metal's shader cache misses them. They
  compile on a second compiler without the pipeline cache's serializer; a serialized compiler that
  compiles a shader-cache miss leaves one for good. A device whose own pipelines miss the shader
  cache still leaves one, since the serializer must capture them for `pipelineCacheData`. A device
  that records pipelines and created no pipeline and no upscaler now returns a blob of the header
  alone, which a later device accepts as an empty cache.
- New, additive: eight unsigned-integer formats, appended to `Format` after `RGB10A2Unorm`:
  `R8Uint`, `R16Uint`, `R32Uint`, `RG16Uint`, `RG32Uint`, `RGBA8Uint`, `RGBA16Uint` and
  `RGBA32Uint`. Each is sampled (read with `Load` or a subscript, never through a sampler), a
  storage write, a color attachment and, except `RG16Uint` and `RG32Uint`, a storage read; none is
  linearly filtered, blended or resolved. A shader reads and writes them through the module's
  accessors with an unsigned element type, `rojoRHI::texture2D<uint4>(view)`, and the shader ABI is
  unchanged. Chapter 15 states their class and guaranteed capabilities.
- New, additive: `ClearColorUint`, as `ColorAttachment::clearUint` and `ClearValue::colorUint`, each
  the last member of its struct, so an initializer written against 1.0 keeps its meaning. A complete
  positional initializer of `ClearValue` or `ColorAttachment` written against 1.0 now leaves the new
  member to its default, which clang's `-Wmissing-field-initializers` (in `-Wextra`) reports; a
  designated initializer does not, and ADR 0045 leaves positional initializers outside the promise.
  An unsigned-integer format is cleared through them, exactly, and ignores the float clear. New
  `VU-rojo-cmd-0074`: each component is at most its channel's largest value; new `VU-rojo-cmd-0075`:
  a render target's unsigned clear, in a render pass or in `clearTexture`, is at most 16,777,216,
  which D3D12's float clear holds exactly. A texture with neither `RenderTarget` nor `DepthStencil`
  usage is cleared to any value. Chapter 07 states them.
- `VU-rojo-upscale-0003` now also refuses a format added after API version 1.0 as an upscaler's
  `color`, `depth` or `outputFormat`.
- Metal 4: the eight formats map to their `MTL::PixelFormat`s, and a storage clear of one runs
  one of seven new kernel pipelines, made at device creation, that write `uint` texels.
- D3D12: the eight formats map to their `DXGI_FORMAT_*_UINT` formats and report what the device
  queries, within the class's ceiling. An unsigned render target is cleared with `clearUint` in a
  render pass and `colorUint` in `clearTexture`, passed as floats, exact under `VU-rojo-cmd-0075`; an
  unsigned storage texture with `ClearUnorderedAccessViewUint`. A render pass that differs from the
  last only in `clearUint` is described again.

- D3D12: the backend creates DLSS (NGX, DLSS SDK v310.9.16) and XeSS (XeSS SDK v3.0.2) upscalers
  beside FSR, each compiled in only with `--rojorhi_dlss=y` or `--rojorhi_xess=y`, both off by
  default; `xmake setup` fetches an SDK only when its option is on, and an executable loads
  `nvngx_dlss.dll` or `libxess.dll` from beside itself. `Capabilities::upscalers` lists DLSS first
  on NVIDIA, then FSR, and XeSS last, each kind with the input scales its quality modes cover
  without a gap (upscalers). The upscale conformance cases
  run on every listed kind. DLSS is listed on one device of the process at a time: a device created
  while another holds NGX lists none.

- New rule: `VU-rojo-upscale-0017`. While an XeSS upscaler exists in the process, every call that
  reaches XeSS (`createDevice`, `createUpscaler` and `upscale` of XeSS, and the `beginFrame` or
  `destroyDevice` that releases one) runs on the thread that created the first of them, as Intel's
  guide asks; a Debug build stops on another. `UpscalerKind::Auto` never selects XeSS, so a
  consumer that creates with `Auto` keeps chapter 01's threading classes. A DLSS upscale takes
  NGX's lock of the process across its evaluation, in every build: the one recording entry that may
  wait on native work. ADR 0056 records both.

- New: `DeviceDesc::applicationId`, appended last, names the application to vendor SDKs as a GUID;
  D3D12 passes it to NGX as its project identifier. Empty, every application shares RojoRHI's own,
  and with it one NGX profile. `VU-rojo-device-0011` checks its form. A positional initializer of
  `DeviceDesc` compiles as before.

- New rule: `VU-rojo-upscale-0018`. On a DLSS or XeSS upscaler, a non-zero
  `UpscaleParams::inputContent` is at least `Device::minInputContent` in each axis, which D3D12
  returns as the smallest render extent of the mode chosen at creation; a Debug build stops on a
  smaller one, which the backend no longer raises. Neither kind has been in a release.

- Licence: neither SDK is in the repository or a release, and a default build fetches neither.
  Turning an option on accepts that SDK's licence, and an application shipped with it owes the
  licence's terms: for DLSS, whether or not it ships the DLL, NVIDIA's attribution with its marks
  on the splash screen, in the about box and in a game's credits, each use approved by NVIDIA in
  writing after a sample sent two weeks ahead, and a notice to NVIDIA before a commercial release;
  for XeSS, Intel's copyright notice and terms, and the notices of `third-party-programs.txt`, with
  the DLL. `xmake setup` prints the path of each licence it fetches, and
  [the redistribution guide](docs/guides/upscaler-redistribution.md) lists the terms.

## 1.0.4 (2026-11-26)

- `ROJORHI_VERSION_*` is 1.0.4. The public headers and the shader ABI, `ROJORHI_SHADER_ABI_VERSION`
  3, are unchanged, as are the pins of Slang (v2026.14.1), DXC (v1.9.2607) and the Agility SDK
  (1.619.6).
- Fix, build: the shader rule's per-file `.precision` record also names whether the Metal toolchain
  and DXIL were found, so a toolchain that appears or disappears between builds rebuilds every
  output of each entry file under one policy, rather than only the outputs it gates.
- D3D12: a pooled command list keeps the pair of the last two pipelines it bound across
  recordings, so a recording's first `setPipeline` no longer reads the handle pool's table. The
  pair's key is a handle's whole bits, its generation included, so an entry whose pipeline was
  destroyed between recordings matches only that destroyed handle.
- D3D12: a command list whose scopes are not timed decides so once for its life, since what decides
  it, the device, the list's ordinal and its queue type, does not change for a pooled list; a scope
  on it no longer claims, pushes and pops an empty timestamp pair. A list whose scopes are timed
  decides again at each recording, as before.
- Performance: [`docs/performance.md`](docs/performance.md) carries D3D12's third round against
  native code, on a new machine, so no figure of it is compared with round 2's. Every budget it
  missed was predicted with its cause before timing, came in within its predicted bound, and is
  tracked for a future release.
  - D3D12, conformant (T1) on one GPU, an NVIDIA GeForce RTX 3080 Ti on driver 621.14, with its
    overhead budgets not yet met and other vendors unverified, measured with an Intel Core i9-14900K
    under Windows 11 build 26300 in two sessions: CPU time misses in three rows. The fixed cost per
    command list of a draw with a root block, 592.3 and 493.6 ns above native against budgets of
    414.2 and 414.3 (predicted at most 970), is the work of a list outside its entries: the core's
    list begin, the root constant `drawId` needs and the frame arena's first claim. A render pass's
    fixed cost, 529.9 and 624.4 ns against 398.6 and 398.4 (at most 1,200), is the pass's scope
    and the pass itself; its cost per pass, 68.56 and 70.22 ns more than native against 35.00
    (at most 90), is the scope's bookkeeping, the starting state chapter 06 asks of every pass, the
    core's work for a barrier the lowering leaves out, and a part that moves with where the
    executable is loaded, whose mechanism is not yet known. The fixed cost of a dispatch with a root
    block is not settled, 294.2 ns against 360.8 in one session and 392.2 against 360.5 in the
    other. Every other cost meets its budget in both sessions, the pipeline switch and draw and the
    counted indirect draw included; a 256-byte upload reads 0.00 ns above
    native against 5.00, now that the native code writes its frame data to the same GPU upload heap
    as RojoRHI. The composed frame's GPU time, 741.09 µs against 740.85 µs, the allocations, the
    native calls and the pipelines after warm-up meet their budgets. Two GPU figures outside the
    composed frame are reported with causes found after the round: a dispatch and barrier, 5.49% to
    5.81% above native from 100 a list, and a dispatch with a root block at 100,000 a list, +5.32%.
    The first is RojoRHI's shader-read barrier also naming constant-buffer access on a global
    barrier, about 0.083 µs a barrier on this GPU and driver, kept in 1.0.4 and dropped in the next
    minor release; the second, found in that configuration alone, follows the GPU's idle time before
    each frame, which is longer for RojoRHI because it spends 0.66 ms more recording the frame, and
    is 0.11% with the GPU's clock held. Nothing is claimed for frames that keep the GPU busy while
    recording.
- Known issue, D3D12: the rare block in `destroyDevice` under GPU-based validation, recorded with
  1.0.3, is not fixed in this release and is still tracked for a future one.

## 1.0.3 (2026-11-20)

- `ROJORHI_VERSION_*` is 1.0.3. The public headers and the shader ABI are unchanged.
- Fix, Metal 4: a compute encoder that kept a barrier batch and ran a command after it now orders
  its earlier work before later encoders and lists. The kept batch's `barrierAfterEncoderStages`
  orders only the encoder's own later commands, so a write, a barrier, another command in the same
  encoder, then a read in a later list with no second barrier could race. Such an encoder now emits
  one `barrierAfterStages` before `endEncoding`, from the kept sources it ran to the destinations
  spent, unless the barrier pending at its end already names them; at a list's `end` that work
  joins the carry's calls instead of adding one. Chapter 09 states it.
- Fix, Metal 4: an encoder that emits two barriers before its first command records no coverage
  for them, so a later batch from the first barrier's sources to the second's destinations ends the
  encoder and is ordered at the next one. It stayed in the encoder, which emits nothing for a source
  stage it lacks, so a blit could run after fragment work no barrier ordered it after. The second
  barrier now also waits for what the first waited for. Chapter 09 states it.
- Metal 4: a barrier in a compute encoder that has already run a command in its destination stages
  stays in the encoder as a queue-level and an encoder-level barrier, rather than ending it, unless
  another batch is pending or the barrier needs visibility the encoder's opening barrier lacks. In
  the composed frame's ambient-occlusion list this makes 2 native calls fewer, two barriers more
  and one allocation fewer. Chapter 09 states it.
- Metal 4: the `Copy` stage of a texture barrier whose `newLayout` is `CopySrc` is the blit stage
  alone, since that layout is only read by copies, which this backend runs as blits; a list that
  ends after such a copy no longer carries the dispatch and fragment stages to later lists. Chapter
  09 states it.
- Metal 4: the root reaches `buffer(0)` of the list's argument table before the first draw that is
  not an execute of an indirect command buffer, or the first dispatch, that reads it, rather than at
  `pushRoot`, so an encoder that only executes indirect command buffers writes none. Chapters 05 and
  07 state it.
- Metal 4: Release recording takes no lock but the frame-arena page claim's. A new arena page joins
  the residency set through a lock-free list that each submission drains before it commits the set,
  so the page is resident before the first submission that uses it, and a submission whose set is
  unchanged reads two atomics instead of one. A timestamp heap that Metal refuses is reported once
  per device, by the next `beginFrame`, rather than when a list claims it.
- D3D12: a texture barrier that keeps `ColorAttachment` and names only color-attachment access in
  the `ColorAttachment` stage on both sides sends no native call, since render-target access needs
  no flush between sequential writes; a batch of only such barriers makes no `Barrier` call and
  counts no `nativeBarriers`. Chapter 09 states it.
- D3D12: `acquireCommandList` sends `Reset` and nothing more. The descriptor heaps are set at a
  list's first graphics `setPipeline`, dispatch or storage clear, the graphics root signature at its
  first graphics `setPipeline` and the compute one at its first dispatch, so a list that only
  copies, uploads or fills sets none of them. After an upscale, the next dispatch or graphics
  `setPipeline` sets its side's root signature again. Chapters 07 and 12 state it.
- D3D12: a draw tests the reasons its graphics state must be flushed as one word; the native calls
  of every sequence are unchanged.
- Reference: chapter 09 states that a fence orders two uses of the same memory, on one queue as
  between two: a pair a fence orders needs no barrier, `VU-rojo-sync-0021` and `VU-rojo-sync-0024`
  bind only the pairs no fence orders, and a barrier that only changes a texture's layout may name
  no destination, `Stage::None`, when a fence orders every later use of what it covers. The
  validation tracker already judged pairs this way.
- Reference: chapters 01 and 07 list each frame-arena page claim Release recording may lock for:
  frame data (`uploadFrameData`, `pushRoot`), a debug scope's label and, on Metal 4, the kernel
  parameters of a counted draw, a kernel `fillBuffer` and a kernel `clearTexture`, which Metal 4 has
  claimed since 1.0.0 (ADR 0041). The
  rule holds with native validation off; while D3D12's debug layer or GPU-based validation, or
  Metal's validation layer, is active, the layer and RojoRHI's relay of its messages may lock (ADR
  0043).
- Performance: [`docs/performance.md`](docs/performance.md) carries Metal 4's sixth round and
  D3D12's second against native code. Every budget either round missed was predicted with its cause
  before timing, came in within its predicted bound, and is tracked for a future release.
  - Metal 4, on an Apple M4 Pro under macOS 27.2.1: a 256-byte upload's fixed cost per command list,
    timed as a batch of 64 lists, is 83 ns against a budget of 18 (predicted at most 115), the cost
    of a list outside its entries: the pool's mutex and the label compare at acquisition, the first
    frame-arena claim and the autorelease pool `end` opens. A render pass at 10,000 a list costs
    195.79 ns more than native against a budget of 189.67 (predicted at most 300), RojoRHI's own
    work in its seven entries a pass, about 80 ns of it in the two native calls native code does not
    make, the argument table's bind and the winding. The composed frame makes 146 heap allocations
    on its recording thread against native's 145, for the wait on the queue's carry fence in a
    compute encoder that dispatches, which the backend keeps because the fence saves GPU time.
    Every other budget is met, the composed frame's GPU time 0.67% below native's, and RojoRHI's own
    allocations are zero in every frame.
  - D3D12, conformant (T1) on one GPU, an NVIDIA GeForce RTX 3080 Ti on driver 621.14, with its
    overhead budgets not yet met and other vendors unverified: CPU time misses in seven rows. The
    fixed cost per command list of a draw with a root block, an indexed draw, a pipeline switch and
    draw, and a render pass, 1,488, 1,386, 1,241 and 1,295 ns against budgets of 1,019, 1,014, 1,082
    and 981 (predicted at most 2,000, 1,900, 1,800 and 1,900), is the work of a list outside its
    entries: the core's list begin, the first draw's flush, the core's pass begin and the scope's
    begin, and `setPipeline`'s resolve and topology. A pipeline switch and draw costs 10.89 ns more
    than native against 10.00 (at most 16), in the pipeline's resolve, the topology and the draw's
    flush; a render pass 108.64 ns more against 43.86 (at most 130), in the scope's and the pass's
    bookkeeping, the starting state chapter 06 asks of every pass and the core's work for a barrier
    the lowering leaves out; and a counted indirect draw 12.00 ns more against 6.01 (at most 24), in
    the draw's flush, the checks of its cached indices and its call count. The composed frame's GPU
    time, the allocations, the native calls and the pipelines after warm-up meet their budgets.
- Known issue, D3D12: on the RTX 3080 Ti with driver 621.14, a Debug process with GPU-based
  validation has three times blocked forever in `destroyDevice`, at the device's final release
  inside the driver, each on a full test run that created a fresh D3D12 shader cache entry; 20
  further such runs, with and without validation, did not hang. It has never been seen with
  validation off. It is tracked for a future release.

## 1.0.2 (2026-11-18)

- `ROJORHI_VERSION_*` is 1.0.2. The interface and the shader ABI are unchanged.
- A command list's frame-arena page claim, for `uploadFrameData` or a scope label, no longer costs
  more for each list of the frame that claimed before it, on every backend. The claim searched the
  frame slot's pages from the first, under the arena's lock, so the j-th list of a frame stepped
  over the j - 1 pages already claimed; it now starts at the slot's first page that may be free.
- Metal 4: a `Point` pipeline sends no `setFrontFacingWinding`, since Metal decides a primitive's
  face from the order of its vertices and a point has one; chapter 07 part 2 states it.
- Metal 4: `acquireCommandList` no longer writes the zero record back into the list's table. A
  direct draw binds it only where the table holds another record, as it did; chapter 05 part 3
  states it.
- Metal 4: a render encoder binds the list's table before its first draw that is not an indirect
  command buffer's execute, rather than when it opens, so a pass that only executes or draws
  nothing binds none; chapter 07 part 2 states it.
- D3D12: a command list whose recording needed more than one timestamp query heap releases them at
  its next recording's first timed scope and makes one heap that holds every query that recording
  claimed, rounded up to a power of two, at most 2^16. A list that times the same scopes each frame
  thus resolves its timestamps once at `end`, rather than once per 128 scopes. The releases count in
  `nativeCreateCalls`, and a list's heaps never shrink.
- Documentation: the README leads with what RojoRHI offers, a first compute dispatch and measured
  CPU costs against hand-written Metal 4, and states each backend's tested hardware in its platform
  table. [`docs/performance.md`](docs/performance.md) publishes each backend's latest measured round
  against native code, with every budget it missed.

## 1.0.1 (2026-11-17)

- `ROJORHI_VERSION_*` is 1.0.1. The interface and its behaviour are unchanged.
- The public repository's continuous integration runs again. Its workflow named the Null backend's
  job `null`, which YAML reads as a null key, so GitHub rejected the file and the 1.0.0 snapshot
  started no job. The job is now `null-backend`, shown as `null (<os>)`, and still builds the Null
  backend and runs its contract cases on macOS and Windows.
- Documentation: the README gives the supported platforms and the API features per backend, the
  examples explain their key steps, and source comments are cut to the contracts they state. No
  code changes.
- Correction, after the release: pipeline caches saved by 1.0.0 become misses, after one warning,
  because a blob's header carries the RojoRHI version. The cache refills.

## 1.0.0 (2026-11-16)

- `ROJORHI_VERSION_*` is 1.0.0 (ADR 0022):
  from this release a breaking change needs a major version and a superseding decision record.
  Pipeline-cache blobs of 0.2.0 embed that version and become misses. Metal 4 passes T1 on an Apple
  M4 Pro, and D3D12 is implemented and conformant (T1) on one GPU, an NVIDIA GeForce RTX 3080 Ti on
  driver 621.14, with its overhead budgets not yet met and other vendors unverified (ADR
  0031).
- **Breaking**: new `Limits::maxStorageClearsPerFrame` and `VU-rojo-cmd-0073`: the mips
  `clearTexture` clears on textures with neither `RenderTarget` nor `DepthStencil` usage, over every
  list of a frame, are at most the limit, 1,024 on D3D12 (one frame slot's block of its transient
  descriptor ring), `UINT32_MAX` on Metal 4 and the floor of 1,024 on Null. D3D12's fill kernel
  writes through a root unordered-access view, one dispatch per 2 GiB window, so a fill takes no
  descriptor and no longer shares the ring with clears.
- **Breaking**: D3D12 reports `Capabilities::conservativeRaster` at conservative-rasterization tier
  1 or higher (tier 3 on an RTX 3080 Ti on driver 621.14), and a pipeline with
  `RasterState::conservative` covers every pixel a triangle touches; chapter 02 states the
  overestimation each tier allows, and a `[conformance]` case checks it. New
  `VU-rojo-pipeline-0026`: `conservative` only with `PrimitiveClass::Triangle`, since D3D12 rejects
  a conservative line or point pipeline.
- **Breaking**: D3D12 reports `Limits::maxDrawIndirectCount` as 16,777,216 (2^24), the largest count
  verified on an RTX 3080 Ti on driver 621.14, instead of `UINT32_MAX`; a counted draw at the limit
  is a `[conformance]` case. Each indirect draw checks its `maxCount` rule before its buffer-size
  rule (`VU-rojo-indirect-0003` before `0002`, `0009` before `0008`, `0015` before `0014`), so a
  count above the limit is reported as such whatever buffer it names.
- Behaviour change: debug markers are opt-in (ADR
  0034): a device emits debug groups (PIX events
  on D3D12) for its scopes, render passes and upscales, and on Metal 4 encoder labels, only when
  created with the new `DeviceDesc::debugMarkers` or with `enableCapture`. Scopes are still checked,
  timed with `scopeTimings` and reported with their labels. A scope with neither markers nor timings
  sends the driver nothing, and on Metal 4 no longer ends the open encoder, so
  `Counters::encodersOpened` and `nativeRecordCalls` of the same recording differ with and without
  markers. To keep groups in captures, set `debugMarkers`, or `enableCapture`.
- D3D12 orders the writes of a texture barrier's source stages before a discard from `Undefined`:
  the lowering adds, in the same `Barrier` call, a global barrier from those stages' writes to the
  barrier's destination. Without it an NVIDIA GeForce RTX 3080 Ti on driver 621.14 in Release let a
  later write race the earlier one.
- D3D12 recording is cheaper on the timed paths. `uploadFrameData` copies a small block inline and
  keeps its last address for `setRoot`; a repeated one-record barrier batch reuses its lowering; a
  list widens a scope's event label only when it changes, and acquires no compute root signature
  before its first dispatch; a pass sends its starting stencil reference and blend factor with the
  first draw whose pipeline reads them; an indexed or indirect draw of the list's last buffers skips
  their lookup. Without `scopeTimings` the core no longer copies scope labels into the frame arena,
  on every backend.
- Metal 4 removes the pipeline cache's archive files a crashed process left in the per-user
  temporary directory. A device holds `flock(LOCK_SH)` on each of its files, now named
  `rojorhi-pipelines-locked-<pid>-*.metallib`, and every `createDevice` removes the files of that
  prefix at least a minute old that no process holds. Files of earlier versions, named
  `rojorhi-pipelines-<pid>-*`, are not removed.
- D3D12 passes T1 on one GPU, an NVIDIA GeForce RTX 3080 Ti on driver 621.14, in Debug under
  GPU-based validation and in Release (ADR
  0031). `rojorhi_backend` stays `null` by
  default on Windows.
- A command list bumps a frame-arena page only up to `Limits::maxAddrOffset` and then claims a new
  page, so frame data on a page larger than the reach of an `Addr`, 512 MiB at the portable floor,
  no longer lands where its address cannot reach it. An upload larger than the reach still lands at
  offset zero of a page of its own.
- D3D12 scopes and render passes widen the caller's label for their PIX event instead of reading the
  core's copy back from the frame arena, upload memory the CPU reads uncached; the read cost about
  590 ns per scope on an RTX 3080 Ti.
- **Breaking**: the portable `maxViews` floor is 996,926, resource binding tier 3's view heap of
  1,000,000 less the D3D12 backend's largest reservation (ADR
  0030). D3D12 admits a device
  whose `OPTIONS19` maximum is exactly 1,000,000, which it refused before; Metal 4 still reports
  1,000,000, and the Null backend reports the floor, as it does for every numeric limit (ADR
  0033).
- `Examples/` holds seven standalone programs on the Metal 4 and D3D12 backends, built with `xmake f
  --rojorhi_examples=y` ([examples](Examples/README.md)); the option is off by default, so neither a
  plain build nor a host fetches GLFW.

## 0.2.0 (2026-11-08)

- **Breaking**: the frozen v1 interface is deleted with `Legacy/`
  (ADR 0029): the targets
  `RojoRHILegacy`, `RojoRHILegacyMetal4ImGui` and `RojoRHILegacyTests`, the v1 shader rule
  `rojorhi_slang2metallib` of `xmake/shaders.lua`, the v1 adapter's ImGui patch and buffer probe
  under `Tools/`, and the `glm` package requirement. A v1 build pins `v0.1.0`.
- A host that sets `rojorhi_imgui_target` builds `RojoRHIImGui` in its plain build, beside
  `RojoRHI`.
- The API reference names `ROJORHI_VU` as the Debug-tier check where it named v1's
  `ROJORHI_ASSERT`.
- The optional `RojoRHIImGui` adapter renders Dear ImGui, including platform windows, on every
  backend through the public interface (architecture).
- **Breaking**: `Capabilities::upscalers` is a span of `UpscalerSupport`, each kind with its input
  scale range ([upscaling](docs/spec/12-upscaling.md)); code that read `UpscalerKind` elements
  reads `.kind`.
- `Capabilities::capture` reports whether `Device::beginCapture` can start a capture in the process
  ([device](docs/spec/02-device.md)); it gates no entry.
- `ROJORHI_VERSION_MINOR` is 2: the interface is 0.2.0
  (ADR 0022). Pipeline-cache blobs of
  0.1.0 embed that version and become misses.
- Chapter 10 states that a submission with no lists is valid with no frame open.
- The shader ABI module has `uint atomicAdd(Addr base, uint index, uint value)`
  ([shader ABI](docs/spec/05-shader-abi-part2.md)): it adds modulo 2^32 to the word at `index` and
  returns the original word, atomic per location with relaxed ordering and no memory fence.
- The Metal 4 backend writes a message it aborts after to stderr as well when a message callback
  took it.
- The Metal 4 backend's per-frame scope warning counts claimed timestamp pairs the GPU never wrote
  apart from untimed scopes.
- The Metal 4 backend times a render pass or scope that records nothing, about zero, without the
  warning for timestamp pairs never written; chapter 14 states what such a scope reports.
- The ImGui adapter sizes a platform window's swapchain from the platform's current window size,
  not the viewport's, which lags an OS resize by a frame.
- The ImGui adapter copies a texture update of several rectangles as one bounding rectangle, which
  a validating device accepts.
- The shader rule's `slang.precise_files` compiles the entry files it names with precise floating
  point on every target ([shader ABI](docs/spec/05-shader-abi-part4.md#precise-floating-point)).
- D3D12 stays implemented, verified on WARP only, not on hardware; a run on a Windows GPU verifies
  it next.
- **Breaking**: `ROJORHI_SHADER_ABI_VERSION` is 3. On Metal 4 a vertex shader's `rojoRHI::drawId`
  reads the record bound at `buffer(3)`, as task and mesh shaders do, instead of the base instance
  (ADR 0028); shader libraries are
  rebuilt, and one stamped 2 is refused with `ErrorCategory::ShaderAbiMismatch`.
- The Metal 4 backend draws a `drawIndirect` or `drawIndexedIndirect` of one record with a null
  count as one native indirect draw on the render encoder, with no kernel, compute encoder or pass
  split ([GPU-driven rendering](docs/spec/08-gpu-driven.md)). The commands its kernel encodes for a
  count or several records bind their own buffers, and a direct draw binds the device's zero record
  only after an indirect draw bound another.
- The Metal 4 backend writes a render pass's begin timestamp on its first render encoder, so the
  pass's time no longer takes in the kernels of counted draws ahead of it, whose compute encoder may
  overlap earlier work ([diagnostics](docs/spec/14-diagnostics.md)).

## 0.1.0 (2026-10-22)

- The v2 interface begins beside the frozen v1 interface
  (ADR 0017).
- The shader ABI module `Shaders/RojoRHI/RojoRHI.slang`, with compile-only conformance shaders for
  MSL, SPIR-V and HLSL (ADR 0018).
- The public types `Addr` and `IndirectArgs`, shared with the shader ABI module.
- A build-time check of shared struct layouts against Slang reflection on every target.
- The Null backend: devices with frame slots and deferred destruction, generation-checked handles,
  capabilities, format capabilities, limits and the message callback, over a backend-neutral core
  (architecture).
- The Debug-tier `ROJORHI_VU` check, and death tests for the valid-usage rules of those entries.
- Buffers and addresses on the Null backend: `Device::createBuffer`, `address` and `cpuPointer`,
  with `Addr` arithmetic checked against `maxAddrOffset`.
- Heaps and placement: `Device::createHeap`, `placementRequirements` and placed buffers and
  textures, checked against the heap's size, alignment and memory class.
- Textures and views: `Device::createTexture` with initial data, `createView` and `ViewIndex`.
- Samplers and slot ranges: `Device::createSampler`, `reserveViews`, `reserveSamplers`,
  `writeView`, `writeSampler` and release of slots, with reuse deferred until the releasing frame
  retires.
- Queues and fences: `Device::queue`, `createFence`, `Queue::submit`, `completedValue` and `wait`;
  a Null submission completes inside the call.
- API reference changes in those chapters: `VU-rojo-buffer-0010` is retired in favour of
  `VU-rojo-buffer-0019`, which is limited to work recorded with an address and is checked by the
  validation tracker; `VU-rojo-texture-0039` (layer limit), `VU-rojo-texture-0040` (no initial data
  for `D32FloatS8`) and `VU-rojo-texture-0041` (a range starts inside the texture) are added, and
  the stride rules of `TextureData` state the size `bytes` must hold; `VU-rojo-queue-0004` and
  `VU-rojo-queue-0006` are retired in favour of `VU-rojo-queue-0007` and `VU-rojo-queue-0008`, which
  compare against the greatest value submitted; `VU-rojo-texture-0031` is a Debug-tier rule, and a
  released `IndexRange` equal to a later reservation of the same slots cannot be told apart.
- Command lists and frame data on the Null backend: `Device::acquireCommandList`,
  `CommandList::end`, `uploadFrameData` and the list rules of `Queue::submit`, with per-slot list
  pools and a frame arena whose pages a list claims whole
  (recording).
- Shader libraries and pipelines: `Device::loadShaderLibrary` over a text format with an ABI
  version, `createPipeline` for graphics, mesh and compute, and `PipelineCache` with
  `pipelineCacheData`, which round-trips through `DeviceDesc::pipelineCache`.
- Passes and dynamic state: `beginRenderPass`, `endRenderPass`, scopes, `setPipeline`, viewport,
  scissor, stencil reference, blend constants, topology and depth bias.
- Draws, dispatches and indirect commands: `setRoot`, `pushRoot`, `draw`, `drawIndexed`,
  `drawMeshTasks`, `dispatch` and the four indirect forms, with one address resolution site.
- Copies and clears: buffer, buffer-texture and texture copies, `fillBuffer` and `clearTexture`.
- Barriers: the Debug-tier rules of `CommandList::barrier`; the rules that follow resource state
  belong to the validation tracker.
- Recording takes no locks in Release builds except when a list claims a new frame-arena page, and
  a Debug-tier check may take the lock of the pool it reads
  (ADR 0019, which supersedes that clause of ADR 0013);
  chapters 01 and 07 state the rule.
- API reference changes in those chapters: `VU-rojo-cmd-0063` is added (a command is recorded on a
  list that has not ended), and `acquireCommandList` says a list handle is valid until its frame
  retires; `VU-rojo-buffer-0018` is retired in favour of `VU-rojo-buffer-0020`, the recording-time
  form, whose limits chapter 03 states; frame data may serve as indirect arguments;
  `VU-rojo-pipeline-0014` is retired and becomes a requirement of `DeviceDesc::pipelineCache`;
  `VU-rojo-pipeline-0004`, `0005` and `0012` are retired in favour of `VU-rojo-format-0003`, and
  `VU-rojo-cmd-0006` is retired and re-issued as `VU-rojo-cmd-0071` without the resolve capability,
  which `VU-rojo-format-0003` owns; `VU-rojo-cmd-0017` is retired, since each command it named has
  its own outside-pass rule; `VU-rojo-indirect-0021` to `0023` require a viewport and scissor for
  the indirect draws; `VU-rojo-cmd-0045` is retired in favour of `VU-rojo-buffer-0001` and `0002`,
  and `VU-rojo-cmd-0047` and `0050` are retired and split into `VU-rojo-cmd-0064` and `0065`
  (bounds) and the buffer rules; `VU-rojo-cmd-0048` and `0051` are retired and split into
  `VU-rojo-cmd-0066` and `0068` (one sample, Debug tier) and `VU-rojo-cmd-0067` and `0069`
  (layouts, validation tracker); `VU-rojo-cmd-0062` is retired and re-issued as `VU-rojo-cmd-0070`,
  its layout half; `VU-rojo-sync-0012` is retired in favour of `VU-rojo-texture-0016`, `0017` and
  `0041`; chapter 07 counts color bytes per sample as the sum of each format's bytes per texel.
- Swapchains and presentation on the Null backend: `Device::createSwapchain`, `Swapchain::acquire`
  and `resize`, and `Queue::present`, with a fresh image record for each acquire
  (edges).
- Upscalers: `Device::createUpscaler` for every kind the device reports and `CommandList::upscale`.
- Sparse resources: `Device::tileShape` over the D3D12 standard tile shapes and `Queue::mapTiles`,
  with the mapping kept per resource and checked by `VU-rojo-device-0009` at heap destruction.
- Diagnostics: `CommandList::declareAccess`, `Device::scopeTimings` (labels of scopes, render
  passes and upscales, with zero durations on Null), `beginCapture` and `endCapture` (Null has no
  capture tool and reports `Unsupported`) and `Device::counters`.
- Scope labels are copied into the frame arena while recording, so a list may claim a frame-arena
  page for a label as well as for `uploadFrameData`
  (ADR 0020, which supersedes ADR 0019);
  chapters 01 and 07 state both causes.
- API reference changes in chapters 11 to 14 and 02: `VU-rojo-sparse-0011` is retired, since each
  element of a `mapTiles` call reports its own rule; `VU-rojo-sparse-0004` states a nonzero extent
  and a layer range inside the texture, and `VU-rojo-sparse-0005` a non-empty layer range inside
  the texture; `VU-rojo-present-0012` counts the resolve target of a color attachment as an
  allowed use; destroying a sparse texture or buffer unmaps all its tiles, which chapters 13 and
  02 state.
- The validation tracker, layout part: on a device created with `DeviceDesc::validation`, Debug
  builds log each recording entry's uses and barriers and replay them at `Queue::submit` under one
  device mutex, with one layout per texture subresource. It checks `VU-rojo-cmd-0007`, `0010`,
  `0054`, `0067`, `0069` and `0070`, `VU-rojo-sync-0004`, `0006` and `0013`,
  `VU-rojo-present-0014` and `0018` and `VU-rojo-upscale-0016`, each reported under the most
  specific identifier it breaks
  (ADR 0021,
  architecture); Release
  recording is unchanged.
- API reference changes for the tracker: `VU-rojo-sync-0022` is retired, since read literally it
  rejected a chain of transitions that `VU-rojo-sync-0013` permits; the claim that the tracker
  checks heap-slot typing is removed from chapters 01, 02, 04 and 14, since no rule states it and a
  shader's reads through a heap index are invisible to the CPU; chapter 12 states that `upscale`
  reads and writes mip level 0 of array layer 0 of each texture.
- The validation tracker, hazard, aliasing and lifetime part: on a validating Debug device the
  Null backend checks same-queue hazards and barrier coverage (`VU-rojo-sync-0021` and
  `VU-rojo-sync-0024`), indirect reads of argument and count bytes (`VU-rojo-indirect-0005`,
  `0011`, `0017` and `0020`), placed resources that alias memory (`VU-rojo-sync-0009` and `0017`)
  and the references of unsubmitted lists (`VU-rojo-abi-0003`, `buffer-0019`, `device-0007` and
  `present-0019`)
  (architecture).
- `VU-rojo-sync-0023` is retired for `VU-rojo-sync-0024`: a source covers a use by its stages and
  the use's write accesses, so reads and a barrier from `Undefined` need no source access, a
  destination covers a use by its stages and, after a write, its accesses, a layout transition is
  a write, and a later barrier whose source stage shares a stage with the destination stage of an
  earlier barrier that orders a use extends that execution chain, for barriers and transitions
  alike.
- Chapter 09 states how a barrier from `Undefined` lowers: Vulkan widens `srcAccessMask` to the
  write accesses of its source stages, and D3D12 pairs `D3D12_BARRIER_ACCESS_NO_ACCESS` with the
  source stages, which is unverified.
- The validation tracker, cross-queue part: on a validating Debug device the Null backend orders
  the queues with vector clocks over fences, the host clock and `beginFrame`, so a fence wait is a
  full dependency and a pair the later use's clock covers needs no barrier. It checks hazards
  between queues (`VU-rojo-queue-0005`, transitions and aliased heap bytes included), the layout
  each queue sees and its handoff (`VU-rojo-sync-0025`), `VU-rojo-present-0018` from the graphics
  queue's view, placed-texture transitions and discards as heap writes, frame joins
  (`VU-rojo-device-0006`) and tile-mapping order (`VU-rojo-sparse-0013`)
  (architecture).
- `VU-rojo-sync-0018` is retired for `VU-rojo-sync-0025`: a discard from `Undefined` on the
  acquiring queue needs no accepted layout.
- API reference clarifications that keep their identifiers: ordering through an earlier submission
  on the same queue, and completion the CPU observed through a fence, count as orderings by a
  fence for `VU-rojo-queue-0005` and `VU-rojo-sparse-0013`, and uses of the same heap bytes by two
  placed resources are uses of the same memory; `VU-rojo-device-0006` counts the graphics-queue
  submissions of a frame together.
- Every valid-usage rule of the API reference now has a death test.
- The v2 public interface is the single header `<rojoRHI/RHI.h>`, in sections by API-reference
  chapter; the 77 per-type headers it used to include, `<rojoRHI/Addr.h>` and
  `<rojoRHI/IndirectArgs.h>` among them, are gone, and an include of one of them becomes an include
  of `<rojoRHI/RHI.h>`. The declarations are unchanged; the header keeps only short notes, and the
  API reference holds the documentation. The v1 headers under `Legacy/` keep their own layout.
- ADR 0022 supersedes ADR 0015: the version macros are defined in `<rojoRHI/RHI.h>`, and the
  rest of the versioning decision is unchanged.
- The Metal 4 backend begins (`xmake f --rojorhi_backend=metal4`, macOS only): `createDevice` with
  its floor check, capabilities and limits, format capabilities, the three queues, `beginFrame` and
  `endFrame`; buffers, heaps, placement, `address` and `Addr` arithmetic; textures, views, samplers
  and the view and sampler ID tables; fences, `Queue::submit` with fence waits and signals,
  `completedValue` and `Device::wait`; and command lists as far as `acquireCommandList`, `end` and
  `uploadFrameData` over real frame-arena pages. The recording, pipeline, presentation, upscaling
  and sparse entries are not implemented yet (architecture).
- The native table and slot payloads in the core: `HandlePool::native` reads a record's backend
  payload with one lock-free load, a pool clears the entry before the retire hook runs, the slot
  allocators carry a view or sampler payload through `replace`, `retire` and `drain`, and a
  `waitFrame` hook lets a native backend wait for a frame's work before its slot is reused. The
  entries that create views and samplers are split into a check and a placement.
- Counting is the backend's: `nativeRecordCalls`, `nativeBarriers` and `encodersOpened` are
  noted on the list by the backend at each recording site and folded in by the core at submission,
  and `nativeSubmitCalls` counts native queue
  calls only, so Metal 4 counts its own commits and the Null backend its one per submission. The
  `Counters` table of chapter 14 changes its `Source` row to say so.
- API reference changes for the Metal 4 backend: `VU-rojo-texture-0042` is added (`Tex1D` and
  `Tex1DArray` take exactly one mip level, because Metal has no mipmapped 1D textures); the Metal 4
  format capabilities narrow what the class ceiling allows (`BGRA8Unorm` and `RGB10A2Unorm` report
  no storage read or write, `R32Float` filtering and resolve follow 32-bit float filtering, and
  depth formats filter linearly from Apple9); the Metal 4 floor check in chapter 02 names the
  argument-buffer sampler count, `maxBufferLength`, the threadgroup size and memory limits and BC
  texture compression, every floor item of chapters 02 and 15 that Metal reports; chapter 15's
  Metal 4 `maxAddrOffset` is `maxBufferLength` − 1, the furthest byte of the largest buffer, not
  2^64 − 1.
- The first conformance cases: `[conformance]` cases in `Tests/Conformance/` that check fence values
  and CPU-visible buffer memory on a GPU, compiled on every backend and skipped where no GPU runs, and `[metal4]` cases for what only the Metal 4
  backend makes (testing).
- Metal 4 command recording: command lists record into their own `MTL4::CommandAllocator`, command
  buffer and argument tables, committed in one `commit` per submission; a lazily opened compute
  encoder records every copy path, equal-byte fills and the backend's kernels; unequal fills and
  `Storage`-only clears run backend kernels written in MSL under `Backends/Metal4/Kernels/`,
  compiled by the build (`xmake/kernels.lua`) into a library embedded in the binary, so a `metal4`
  build needs the Metal toolchain; render targets and depth-stencil textures clear through load
  actions; barrier batches lower to Metal 4 stage barriers, with the trailing barrier at `end` and
  the queue masks of chapter 09; scopes are debug groups; native calls, barriers and encoders are
  counted at every site; a private, test-only seam reports each commit's GPU time. Passes,
  pipelines, dispatches, draws, timestamps and presentation are not implemented
  (architecture). The `acquireCommandList`, `end`,
  `beginScope`, `endScope`, `clearTexture`, fill and copy rows of chapter 07, the Batch, Cost and
  `Copy` stage rows of chapter 09 and the `Counters` row of chapter 14 describe the mapping. The
  conformance cases read copies, initial data, barriers, fills, clears and queue handoff back from
  the GPU.
- `RojoRHILegacy` and the Metal 4 backend link one metal-cpp implementation unit,
  `RojoRHIMetalCpp`, so a host that links both has one definition of metal-cpp's tables.
- Metal shader libraries (`.metal4lib`) with the ABI stamp and each entry's stage and threadgroup
  size, built for macOS 26; conformance shaders for the fragment stage, readback-ready vertex and
  per-type texture kernels.
- API reference changes in chapters 05 and 06: `Device::loadShaderLibrary` returns
  `ErrorCategory::ShaderAbiMismatch` for another ABI version and `ErrorCategory::DriverFailure` for
  a blob built for another backend or carrying no stamp.
- The Metal 4 backend implements swapchains and presentation on a `CAMetalLayer` (acquire with a
  one-second deadline and a latency limit kept by presented handlers, present, resize, deferred
  destruction, the layer's residency set on the graphics queue), placement sparse resources
  (formats and tile shapes measured from the device, `Queue::mapTiles` over the native mapping
  updates, with a work-around for a driver fault) and programmatic capture through the capture
  manager. Chapters 11, 13 and 15 gain their Metal 4 mapping rows, chapter 03's `Sparse` row names
  the page size and length of a sparse buffer, and `Swapchain::acquire` returns a null texture for
  a zero-extent swapchain. On Metal 4, `Queue::mapTiles` and `Swapchain::acquire` move from `native`
  to `cheap` in chapters 11 and 13 and in appendix A
  (architecture).
- Metal 4 drawing: `Device::loadShaderLibrary` reads the RojoRHI shader library container and
  checks the ABI stamp and each entry's stage; `createPipeline` makes render, mesh and compute
  pipelines with shared depth-stencil states; `pipelineCacheData` and `DeviceDesc::pipelineCache`
  round-trip a Metal 4 archive, and `Counters` reports `pipelineCacheHits`; render passes open
  their encoder at the first draw that needs one; dynamic state is set only where it differs; and
  the direct draws, dispatches, indirect dispatch and counted indirect draws (kernels that encode
  indirect command buffers, at `maxCount` 1 a native record) and mesh tasks record on Metal 4.
  The `[conformance]` cases run the ABI shaders, render passes, draws, dispatches, mesh tasks,
  indirect and counted draws and the graphics barrier kinds on the GPU under API validation, and
  the contract files of passes, pipelines, draws and dispatches now run on Metal 4
  (architecture).
- API reference changes for Metal 4 drawing: the Metal 4 mapping rows of chapters 02, 05, 06, 07
  and 08 say that no render encoder opens until a draw, that a counted draw's kernel runs ahead of
  the encoder and a split pays a store and a load, that a graphics pipeline with neither a fragment
  entry nor a depth format is created with rasterization off, that a mesh pipeline with color
  targets, a depth format and no fragment entry is `DriverFailure`, that the pipeline cache blob is
  a RojoRHI header around a Metal 4 archive, and that a direct mesh draw reads a zero `drawId`
  record; chapter 08's mesh indirect row names `buffer(3)` and 1,536 bytes per command; chapter
  14's `Counters` row lists pipeline-cache hits.
- Test support: `Tests/Support/Backend.h` supplies a standard library, a re-stamped one and a
  foreign one for every backend, so the pipeline contract cases run on Metal 4; the Null library
  builder moved to `Tests/Support/Null/`.
- Metal 4 scope timings: every scope, render pass and upscale is timed with per-slot counter heaps,
  claimed without a lock while recording and resolved at the frame wait, so `scopeTimings` reports
  durations (architecture).
- The Metal 4 upscaler: `createUpscaler` and `upscale` through MetalFX, with a cleared reactive
  mask and a fence owed to the encoder kind that follows
  (architecture).
- Write-only storage accessors in the shader ABI module, so a Metal 4 shader writes a storage
  texture without a read access.
- The Metal 4 backend implements every entry of chapters 01 to 15; it refuses with `Unsupported`
  only what the reference lets it refuse. New conformance files cover sparse tiles, scope timings,
  upscaling, formats and write-only accessors, and every contract file runs on Metal 4. Oracles
  for formats, sparse tiles, scopes and upscales compare exact values or reference bounds on the
  GPU.
- The default backend is `metal4` on macOS and `null` elsewhere (`xmake/targets.lua`). A consumer's
  hosted macOS CI, which has no GPU, passes `--rojorhi_backend=null`. The chapter 05, 07, 12, 14
  and 15 mapping text describes the Metal 4 upscaler, timings, write-only accessors and formats.
- Metal 4 fixes found by the new cases: `pipelineCacheData` holds the pipeline cache's lock
  exclusively while pipeline compiles and MetalFX scaler creation hold it shared, which ends a
  crash in the serializer; scalers are created one at a time under a process-wide mutex, because
  MetalFX fills an unsynchronized table of Metal's; `Queue::mapTiles` orders its updates against
  the queue's earlier and later work (chapter 13 states the order); and `Swapchain::resize` runs
  inside an autorelease pool.
- API reference change for the planned D3D12 backend: the floor of `maxAddrOffset` is
  2^29 − 1, down from 2^32 − 1, because a D3D12 raw view holds at most 2^27 four-byte
  elements, so one `Addr` base reaches 512 MiB. `VU-rojo-buffer-0011` keeps its identifier
  and rule and states the new value. The Null device reports 2^29 − 1; Metal 4 still reports
  `maxBufferLength` − 1. Portable code that reaches past the first 512 MiB of a buffer through
  one `Addr` places that data in another buffer.
- API reference change for the planned D3D12 backend: `VU-rojo-cmd-0070` is retired and
  re-issued as `VU-rojo-cmd-0072`, so `clearTexture` takes its subresources in
  `Layout::CopyDst` only, no longer in `Layout::General`. A D3D12 clear is bracketed by
  barriers that name the exact layout before and after it, and a backend tracks no layouts. A
  caller holding a `General` texture records one barrier to `CopyDst` first. Chapter 09's
  table of accesses, its `General` layout and its `Copy` stage row say so; the Null and Metal 4
  backends are unchanged.
- The HLSL lowering of `rojoRHI::load` and `rojoRHI::store` emits one raw access for a 2- or
  4-component vector, alone or as a struct member at a multiple of its size, and `store` marks its
  heap index non-uniform itself, because DXC drops the qualifier through the `+ 1`
  (ADR 0023).
- API reference change for the planned D3D12 backend: `VU-rojo-sync-0026` is added, so a texture
  barrier recorded on a `Copy` list has `General` as both its old and new layout and discards
  nothing from `Undefined`. A D3D12 copy queue takes no layout barrier, and such a barrier lowers to
  a global one. A caller moves a texture another queue used, or a placed or `Sparse` one, to
  `General` on the graphics or compute queue before the copy queue uses it; `VU-rojo-sync-0006`
  still reports a use on a Copy list in another layout.
- API reference change for the planned D3D12 backend: `VU-rojo-sync-0027` is added, so a texture
  moves to `DepthStencilRead` only when it was created with `Sampled` as well as `DepthStencil`.
  D3D12 lowers the layout to `LAYOUT_SHADER_RESOURCE`, which a texture created without
  shader-resource access cannot take; the layout permits only `Sampled` view reads, so a texture
  without `Sampled` could not use it.
- API reference change for the planned D3D12 backend: a texture created without initial data that
  is neither placed nor `Sparse` is in `General` for its first use or barrier on a `Copy` list, so
  the copy queue uploads into a new texture with no graphics or compute barrier first. A placed or
  `Sparse` texture is still discarded from `Undefined` on the graphics or compute queue first, and
  `VU-rojo-sync-0006` reports one a Copy list uses before that.
- Interface change: GPU scope timing is opt-in through the new `DeviceDesc::scopeTimings`, false by
  default. A device created without it keeps the debug group and label of every scope, render pass
  and upscale but writes no timestamp, makes no counter heap, query heap or readback buffer,
  resolves nothing at the frame wait, and returns an empty `Device::scopeTimings`; with it, scopes
  are timed as before. No valid-usage rule is added. The version stays 0.1.0, unreleased
  (ADR 0022).
- The D3D12 backend presents through DXGI flip-model swapchains, maps tiles of reserved
  resources on any queue, captures through the PIX GPU capturer and creates FSR upscalers through
  the FidelityFX runtime that sits beside the executable. Implemented, verified on WARP only, not
  on hardware (architecture).
- The D3D12 backend records FSR upscales on graphics lists, and its test run on WARP covers every
  contract, death and `abi` entry and every conformance file except three,
  in Debug under the debug layer and GPU-based validation, and the contract and conformance
  entries in Release, with a third Debug configure for the upscale cases WARP cannot complete under
  validation. Implemented, verified on WARP only, not on hardware
  (the run).
  `createUpscaler` refuses an FSR input under 2 texels in an axis with `Unsupported`.
- API reference changes: `VU-rojo-sparse-0014` is added (chapter 13), so the first use of a tile
  that `Queue::mapTiles` newly mapped is, for a texture, a barrier from `Undefined` that discards
  it, and, for a buffer, ordered after the mapping by a global barrier; the tracker now checks the
  rule. On Metal 4 a discard of a `Sparse` texture is lowered with alias visibility, which
  chapter 09's Visibility row states.
- `rojoRHI::vertexIndex` excludes the first vertex and base vertex on every target, as D3D12's
  `SV_VertexID` does, and the shader ABI version is 2
  (ADR 0024).
- The D3D12 backend implements every entry of chapters 01 to 15, refusing with `Unsupported` only
  what the reference lets it refuse; DLSS and XeSS are not compiled in. Implemented, verified on
  WARP only, not on hardware: the T1 conformance cases pass on WARP in Debug under the debug layer
  and GPU-based validation, except the upscale files, which run in a third Debug configure with the
  layer alone (`conformance` 173 cases, `contract` 578, `death` 555, `abi` 10), and WARP is not T1
  acceptance. `rojorhi_backend` stays `null` by default on Windows until a hardware run
  (ADR 0026).
- The Metal 4 backend's CPU, GPU, allocation, pipeline and native-call overhead against hand-written
  native Metal 4 code is within its budgets on an Apple M3 Max in its fourth measured round, CPU
  time judged against the larger of 5% of native time and 5 ns per RojoRHI call
  (ADR 0025).
