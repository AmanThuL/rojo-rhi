# Valid usage rules: `diag`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Defined in |
| --- | --- | --- |
| `VU-rojo-diag-0001` | Exactly one of `buffer` and `texture` is not null. | [`ResourceAccess`](../spec/14-diagnostics.md#resourceaccess) |
| `VU-rojo-diag-0002` | The declared range lies inside the resource: `offset` inside the buffer and `offset + size` at most its size unless `size` is `kWholeSize`, or `range` inside the texture's mip levels and layers. | [`ResourceAccess`](../spec/14-diagnostics.md#resourceaccess) |
| `VU-rojo-diag-0003` | `stage` is exactly one of `Stage::VertexShader`, `TaskShader`, `MeshShader`, `FragmentShader` and `ComputeShader`, and `access` holds only `Access::ShaderRead` and `Access::ShaderWrite`. | [`ResourceAccess`](../spec/14-diagnostics.md#resourceaccess) |
| `VU-rojo-diag-0004` | The command list is recording: acquired and not yet ended. | [`CommandList::declareAccess`](../spec/14-diagnostics.md#commandlistdeclareaccess) |
| `VU-rojo-diag-0005` | The resource's usage permits the access: a buffer write needs `BufferUsage::ShaderWrite`, a read-only texture access needs `TextureUsage::Sampled` or `TextureUsage::Storage`, and a texture access containing a write needs `TextureUsage::Storage`. | [`CommandList::declareAccess`](../spec/14-diagnostics.md#commandlistdeclareaccess) |
| `VU-rojo-diag-0006` | Each declared `stage` is one the next command runs: `Stage::ComputeShader` for a dispatch, a graphics shader stage for a draw. | [`CommandList::declareAccess`](../spec/14-diagnostics.md#commandlistdeclareaccess) |
| `VU-rojo-diag-0007` | A draw or dispatch follows the declaration before `CommandList::end`. | [`CommandList::declareAccess`](../spec/14-diagnostics.md#commandlistdeclareaccess) |
| `VU-rojo-diag-0008` | No capture started by this device's `Device::beginCapture` is in progress. | [`Device::beginCapture`](../spec/14-diagnostics-part2.md#devicebegincapture) |
| `VU-rojo-diag-0009` | `path` is not empty. | [`Device::beginCapture`](../spec/14-diagnostics-part2.md#devicebegincapture) |
| `VU-rojo-diag-0010` | A capture started by this device's `Device::beginCapture` is in progress. | [`Device::endCapture`](../spec/14-diagnostics-part2.md#deviceendcapture) |
