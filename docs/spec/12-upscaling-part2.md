# 12. Upscaling (part 2)

**Status**: Accepted
**API version**: 1.3.0
**Entries**: none

This part states the rules the vendor SDKs behind the D3D12 upscalers bring with them: their
threading, and the application identity they take. The upscaler types and entries are in
[part 1](12-upscaling.md). Notation and cost classes follow [conventions](00-conventions.md).

## Vendor threading rules

Two vendor SDKs state threading rules of their own, met by a lock, or by the caller where no
lock can:

- **DLSS: a lock.** NGX says its methods "are NOT thread safe". Every call into NGX is made under
  one lock of the process, and `CommandList::upscale` of a DLSS upscaler takes it across the
  evaluation, in every build: one uncontended acquire for each DLSS upscaler a frame
  (`VU-rojo-upscale-0008`). The upscale waits while another thread is inside NGX: a DLSS
  upscaler's creation or release, or another list's DLSS upscale; and, for a read of which device
  holds NGX, another device's creation or destruction. How long those hold the lock is unmeasured.
  It is the one recording entry that may block on native work ([fundamentals](01-fundamentals.md)).
- **DLSS: one device of the process.** NGX serves one device at a time. A device created while no
  other holds NGX takes it when it initializes NGX or lists DLSS, and holds it until it is
  destroyed: the first on its adapter initializes NGX at its creation and holds it even when DLSS
  then proves unavailable; a later one, on an adapter where NGX found DLSS available, takes it at
  its creation and initializes NGX at its first DLSS upscaler; a later one on an adapter where NGX
  found none makes no NGX call and takes no hold. A device created while another holds it makes no
  NGX call and lists no DLSS for its life, even after the holder is destroyed. The lock does not
  lift this limit: on an NVIDIA GeForce RTX 3080 Ti on driver 621.14, an evaluation on one device
  failed with `NVSDK_NGX_Result_FAIL_NotInitialized` while another thread initialized NGX for a
  second device, created a feature and shut it down, each call under the lock. Which of those calls
  broke the evaluation is not established, so the limit is RojoRHI's, drawn wide enough to rule out
  all of them.
- **XeSS: the caller's thread.** Intel's guide has every XeSS call made "from the same thread where
  XeSS-SR was initialized" and does not say whether for each context or for the process, so the
  rule is the process's: one thread makes every call that reaches XeSS while an XeSS upscaler
  exists (`VU-rojo-upscale-0017`). A consumer whose frame thread is not the thread that records its
  XeSS upscale, or that records upscales on worker threads, cannot use XeSS. Recording takes no XeSS
  lock; creation keeps one across each probe and each context's creation, since two devices may be
  created at once before an upscaler exists. `Auto` never selects XeSS, so a consumer that creates
  with `Auto` keeps chapter 01's classes on every vendor's GPU.

## `DeviceDesc::applicationId` and vendor SDKs

`DeviceDesc::applicationId` ([device](02-device.md)) is the application's identity to the vendor
SDKs. D3D12 passes it to NGX as the project identifier of a custom engine; FSR, XeSS and MetalFX
take none. Its limits:

- **Empty, the profile is shared.** The device passes RojoRHI's own GUID, so every application that
  leaves the field empty is one project to NGX, and the driver's per-application DLSS settings and
  overrides apply to all of them together.
- **No numeric identifier.** NVIDIA assigns some applications an application identifier, a number,
  which NGX takes through `NVSDK_NGX_D3D12_Init` in place of a project identifier. RojoRHI has no
  field for it, so such an application names itself by GUID.
