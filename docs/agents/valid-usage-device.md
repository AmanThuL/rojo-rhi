# Valid usage rules: `device`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Fix | Defined in |
| --- | --- | --- | --- |
| `VU-rojo-device-0001` | `framesInFlight` is 2 or 3. |  | [`DeviceDesc`](../spec/02-device.md#devicedesc) |
| `VU-rojo-device-0002` | No frame is open. |  | [`destroyDevice`](../spec/02-device.md#destroydevice) |
| `VU-rojo-device-0003` | No frame is open: every earlier `beginFrame` has been matched by an `endFrame`. |  | [`Device::beginFrame`](../spec/02-device-part2.md#devicebeginframe) |
| `VU-rojo-device-0004` | A frame is open. |  | [`Device::endFrame`](../spec/02-device-part2.md#deviceendframe) |
| `VU-rojo-device-0005` | Every command list acquired during the open frame has been submitted. |  | [`Device::endFrame`](../spec/02-device-part2.md#deviceendframe) |
| `VU-rojo-device-0006` | Every submission of the open frame to a compute or copy queue is ordered before the frame's graphics-queue signal by a caller fence: the graphics-queue submissions of the same frame, together, wait, directly or through other fences, on fence values signalled by or after each of them. Checked by the validation tracker. | Before `endFrame`, make the frame's graphics-queue submissions wait on a fence that this compute or copy submission signals. | [`Device::endFrame`](../spec/02-device-part2.md#deviceendframe) |
| `VU-rojo-device-0007` | The object is not referenced by a command list that has been recorded but not yet submitted. Checked by the validation tracker. | Submit the command list that references the object before destroying it. | [`Device::destroy`](../spec/02-device-part2.md#devicedestroy) |
| `VU-rojo-device-0008` | A `Heap` is destroyed only after every resource placed in it has been destroyed. |  | [`Device::destroy`](../spec/02-device-part2.md#devicedestroy) |
| `VU-rojo-device-0009` | A `Heap` is destroyed only while no tile mapped from it remains mapped. |  | [`Device::destroy`](../spec/02-device-part2.md#devicedestroy) |
| `VU-rojo-device-0010` | A `ViewIndex` or `SamplerIndex` passed to `destroy` was returned by `Device::createView` or `Device::createSampler`, not written into a range from `Device::reserveViews` or `Device::reserveSamplers`. |  | [`Device::destroy`](../spec/02-device-part2.md#devicedestroy) |
| `VU-rojo-device-0011` | `applicationId` is empty, or 36 characters: hexadecimal digits in groups of 8, 4, 4, 4 and 12, joined by hyphens. |  | [`DeviceDesc`](../spec/02-device.md#devicedesc) |
