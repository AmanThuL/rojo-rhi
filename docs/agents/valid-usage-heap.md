# Valid usage rules: `heap`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Defined in |
| --- | --- | --- |
| `VU-rojo-heap-0001` | `size` is greater than zero. | [`HeapDesc`](../spec/03-memory-and-buffers-part2.md#heapdesc) |
| `VU-rojo-heap-0002` | `desc` satisfies the rules of its descriptor ([`BufferDesc`](../spec/03-memory-and-buffers.md#bufferdesc) or [`TextureDesc`](../spec/04-textures-and-heaps.md#texturedesc)), and its usage does not contain `Sparse`. | [`Device::placementRequirements`](../spec/03-memory-and-buffers-part2.md#deviceplacementrequirements) |
| `VU-rojo-heap-0003` | When `heap` is not null, `offset` plus `req.size` is at most the heap's size. | [`Placement`](../spec/03-memory-and-buffers-part2.md#placement) |
| `VU-rojo-heap-0004` | When `heap` is not null and `req.size` is not 0, `offset` is a multiple of `req.alignment`. | [`Placement`](../spec/03-memory-and-buffers-part2.md#placement) |
| `VU-rojo-heap-0005` | When `heap` is not null, the resource's memory class equals the heap's; a texture is placed only in a `Memory::Gpu` heap. | [`Placement`](../spec/03-memory-and-buffers-part2.md#placement) |
| `VU-rojo-heap-0006` | When `heap` is not null, the resource is not created with `Sparse` usage. | [`Placement`](../spec/03-memory-and-buffers-part2.md#placement) |
| `VU-rojo-heap-0007` | For a `TextureDesc`, `desc.usage` does not contain `Transient`. | [`Device::placementRequirements`](../spec/03-memory-and-buffers-part2.md#deviceplacementrequirements) |
| `VU-rojo-heap-0008` | When `heap` is not null, a texture is not created with `Transient` usage. | [`Placement`](../spec/03-memory-and-buffers-part2.md#placement) |
