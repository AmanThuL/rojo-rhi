# Valid usage rules: `sparse`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Fix | Defined in |
| --- | --- | --- | --- |
| `VU-rojo-sparse-0001` | The texture or buffer was created with `TextureUsage::Sparse` or `BufferUsage::Sparse`. |  | [`Device::tileShape`](../spec/13-sparse.md#devicetileshape) |
| `VU-rojo-sparse-0002` | Exactly one of `texture` and `buffer` is not null. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0003` | The texture or buffer was created with `TextureUsage::Sparse` or `BufferUsage::Sparse`. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0004` | Without `mipTail`, `region` lies in one mip level below `mipTailFirst`, has a nonzero extent and a layer range inside the texture, its origin is a multiple of the tile shape, and its extent is a multiple of the tile shape or reaches the edge of the level. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0005` | With `mipTail`, the texture has a mip tail and `region`'s layer range is not empty and lies inside the texture. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0006` | `mipTail` is false when `buffer` is set. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0007` | For a buffer, `bufferOffset` is a multiple of `bytes`, `bufferSize` is greater than zero and a multiple of `bytes` or reaches the end of the buffer, and the range lies inside the buffer. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0008` | Without `unmap`, `heap` is not null, `heapOffset` is a multiple of `bytes`, and every mapped tile lies inside the heap. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0009` | Without `unmap`, `heap` was created with `Memory::Gpu`, the only memory class that backs sparse tiles. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0010` | With `unmap`, `heap` is null and `heapOffset` is zero. |  | [`TileMapping`](../spec/13-sparse.md#tilemapping) |
| `VU-rojo-sparse-0011` | Retired in 0.1.0: Every element of `mappings` satisfies the `TileMapping` rules. |  | [`Queue::mapTiles`](../spec/13-sparse.md#queuemaptiles) |
| `VU-rojo-sparse-0012` | No two elements of `mappings` name the same tile. |  | [`Queue::mapTiles`](../spec/13-sparse.md#queuemaptiles) |
| `VU-rojo-sparse-0013` | Work on another queue that accesses a tile whose mapping changes is complete, or ordered against the mapping by fences, before the mapping executes. Ordering through an earlier submission on the same queue, and completion the CPU observed through a fence, count as orderings by a fence. Checked by the validation tracker. | Order the mapping and the other queue's work on the tile with a fence, the earlier before the later, or wait for the earlier one to complete. | [`Queue::mapTiles`](../spec/13-sparse.md#queuemaptiles) |
| `VU-rojo-sparse-0014` | The first use of a tile that `Queue::mapTiles` newly mapped onto heap memory is, for a texture, a texture barrier from `Layout::Undefined` over the subresource that holds it, and, for a buffer, ordered after the mapping by a global barrier, recorded on the use's queue, whose destination covers that use. Checked by the validation tracker. | Before the newly mapped tile's first use, record for a texture a barrier from `Undefined` over the subresource that holds it, on a Graphics or Compute list, and upload that subresource's other tiles again; for a buffer, a global barrier after the mapping, on the use's queue, whose destination covers the use. | [`Queue::mapTiles`](../spec/13-sparse.md#queuemaptiles) |
