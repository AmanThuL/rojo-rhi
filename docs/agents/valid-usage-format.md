# Valid usage rules: `format`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Defined in |
| --- | --- | --- |
| `VU-rojo-format-0001` | Every `Format` value passed to RojoRHI is one of the enumerators above. | [`Format`](../spec/15-formats-and-limits.md#format) |
| `VU-rojo-format-0002` | `Format::Undefined` appears only in a field whose entry defines it as "no format" or "the texture's own format". | [`Format`](../spec/15-formats-and-limits.md#format) |
| `VU-rojo-format-0003` | A format is used for a capability (sampling, linear filtering, storage read or write, color attachment, blending, depth attachment, resolve, a sample count, sparse residency) only when `Device::formatCapabilities` reports that capability for it. | [`Format`](../spec/15-formats-and-limits.md#format) |
| `VU-rojo-format-0004` | Retired in 1.5.1: A texture with a block-compressed format has a level-0 width and height that are multiples of 4. | [`Format`](../spec/15-formats-and-limits.md#format) |
| `VU-rojo-format-0005` | `format` is not `Format::Undefined`. | [`Device::formatCapabilities`](../spec/15-formats-and-limits-part3.md#deviceformatcapabilities) |
| `VU-rojo-format-0006` | A `ColorTarget` whose `format` is `Format::RGB9E5Float` has a `writeMask` that includes all of `R`, `G` and `B`. | [`Format`](../spec/15-formats-and-limits.md#format) |
| `VU-rojo-format-0007` | A texture with a BC format has a level-0 width and height that are multiples of 4. | [`Format`](../spec/15-formats-and-limits.md#format) |
