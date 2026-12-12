# Valid usage rules: `buffer`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Fix | Defined in |
| --- | --- | --- | --- |
| `VU-rojo-buffer-0001` | A buffer is the destination of a copy command only when its memory is `Gpu` or `Readback`. |  | [`Memory`](../spec/03-memory-and-buffers.md#memory) |
| `VU-rojo-buffer-0002` | A buffer is the source of a copy command only when its memory is `Gpu` or `Upload`. |  | [`Memory`](../spec/03-memory-and-buffers.md#memory) |
| `VU-rojo-buffer-0003` | `ShaderWrite` and `Sparse` are set only on a `Memory::Gpu` buffer. |  | [`BufferUsage`](../spec/03-memory-and-buffers.md#bufferusage) |
| `VU-rojo-buffer-0004` | `Index` and `IndirectArgs` are not set on a `Memory::Readback` buffer. |  | [`BufferUsage`](../spec/03-memory-and-buffers.md#bufferusage) |
| `VU-rojo-buffer-0005` | `Sparse` is set only when `Device::capabilities` reports sparse resources. |  | [`BufferUsage`](../spec/03-memory-and-buffers.md#bufferusage) |
| `VU-rojo-buffer-0006` | `size` is greater than zero and at most the maximum buffer size in [limits](../spec/15-formats-and-limits-part2.md#limits). |  | [`BufferDesc`](../spec/03-memory-and-buffers.md#bufferdesc) |
| `VU-rojo-buffer-0007` | `initial.size()` is at most `desc.size`. |  | [`Device::createBuffer`](../spec/03-memory-and-buffers.md#devicecreatebuffer) |
| `VU-rojo-buffer-0008` | `initial` is empty when `desc.usage` contains `Sparse` or `desc.memory` is `Readback`. |  | [`Device::createBuffer`](../spec/03-memory-and-buffers.md#devicecreatebuffer) |
| `VU-rojo-buffer-0009` | The byte position named by `base + offset` lies inside the buffer `base` names. |  | [`Addr`](../spec/03-memory-and-buffers.md#addr) |
| `VU-rojo-buffer-0010` | Retired in 0.1.0: Work that dereferences an address is submitted before the buffer it names is destroyed. |  | [`Addr`](../spec/03-memory-and-buffers.md#addr) |
| `VU-rojo-buffer-0011` | Every address `operator+` produces, and every byte reached through an address, lies less than [`Limits::maxAddrOffset`](../spec/15-formats-and-limits-part2.md#limits) bytes from the start of the buffer it names; the portable value is 2^29 − 1, the reach of one D3D12 raw view ([limits](../spec/15-formats-and-limits-part2.md#limits)). |  | [`Addr`](../spec/03-memory-and-buffers.md#addr) |
| `VU-rojo-buffer-0012` | `offset` is less than the size of `buffer`. |  | [`Device::address`](../spec/03-memory-and-buffers.md#deviceaddress) |
| `VU-rojo-buffer-0013` | `buffer` was not created with `Memory::Readback`. |  | [`Device::address`](../spec/03-memory-and-buffers.md#deviceaddress) |
| `VU-rojo-buffer-0014` | `buffer` was created with `Memory::Upload` or `Memory::Readback`. |  | [`Device::cpuPointer`](../spec/03-memory-and-buffers.md#devicecpupointer) |
| `VU-rojo-buffer-0015` | `bytes` is not empty. |  | [`CommandList::uploadFrameData`](../spec/03-memory-and-buffers.md#commandlistuploadframedata) |
| `VU-rojo-buffer-0016` | `alignment` is a power of two. |  | [`CommandList::uploadFrameData`](../spec/03-memory-and-buffers.md#commandlistuploadframedata) |
| `VU-rojo-buffer-0017` | A frame is open: `Device::beginFrame` has been called and the matching `Device::endFrame` has not. |  | [`CommandList::uploadFrameData`](../spec/03-memory-and-buffers.md#commandlistuploadframedata) |
| `VU-rojo-buffer-0018` | Retired in 0.1.0: Only work submitted before the `Device::endFrame` that closes the producing frame reads the returned address. The Debug tier sees only the commands that take the address, not the shader reads through memory, so it checks the recording-time form, `VU-rojo-buffer-0020`. |  | [`CommandList::uploadFrameData`](../spec/03-memory-and-buffers.md#commandlistuploadframedata) |
| `VU-rojo-buffer-0019` | Work recorded with an address passed to a recorded command is submitted before the buffer the address names is destroyed. Checked by the validation tracker. | Submit the work that uses the address before destroying the buffer. | [`Addr`](../spec/03-memory-and-buffers.md#addr) |
| `VU-rojo-buffer-0020` | The address is passed to a command only on a list acquired in the frame that produced it. |  | [`CommandList::uploadFrameData`](../spec/03-memory-and-buffers.md#commandlistuploadframedata) |
