# Valid usage rules: `upscale`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Defined in |
| --- | --- | --- |
| `VU-rojo-upscale-0001` | `input.width` and `input.height` are greater than zero. | [`UpscalerDesc`](../spec/12-upscaling.md#upscalerdesc) |
| `VU-rojo-upscale-0002` | `output.width` is at least `input.width`, and `output.height` is at least `input.height`. | [`UpscalerDesc`](../spec/12-upscaling.md#upscalerdesc) |
| `VU-rojo-upscale-0003` | `color` and `outputFormat` are color formats, `depth` is a depth format, and `motion` is a two-channel floating-point format; each is a format of API version 1.0, a `Format` enumerator up to `RGB10A2Unorm`. | [`UpscalerDesc`](../spec/12-upscaling.md#upscalerdesc) |
| `VU-rojo-upscale-0004` | `preExposure` is greater than zero. | [`UpscaleParams`](../spec/12-upscaling.md#upscaleparams) |
| `VU-rojo-upscale-0005` | `sharpness` is at least 0 and at most 1. | [`UpscaleParams`](../spec/12-upscaling.md#upscaleparams) |
| `VU-rojo-upscale-0006` | The command list was acquired for `QueueType::Graphics`. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0007` | No render pass is open on the command list. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0008` | The upscaler is used by at most one `CommandList::upscale` per frame. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0009` | `color`, `depth`, `motion` and `output` are not null. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0010` | `color`, `depth` and `motion` have the formats of the upscaler's descriptor and an extent of exactly its `input`. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0011` | `output` has the descriptor's `outputFormat` and an extent of exactly its `output`, and is none of the input textures. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0012` | A non-null `exposure` is a 1x1 `Format::R16Float` texture; a non-null `reactive` is a `Format::R8Unorm` texture with an extent of exactly the descriptor's `input`. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0013` | Every input was created with `TextureUsage::Sampled`. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0014` | `output` was created with `TextureUsage::Storage` and `TextureUsage::RenderTarget`. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0015` | `inputContent` is zero in both axes, or its width and height are each at least one texel and at most the descriptor's `input` in that axis. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0016` | At execution every input is in `Layout::ShaderRead` and `output` is in `Layout::ShaderWrite`. Checked by the validation tracker. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
| `VU-rojo-upscale-0017` | While an XeSS upscaler exists in the process, every call that reaches XeSS runs on the thread that created the first of the live XeSS upscalers: `createDevice`, `Device::createUpscaler` of an XeSS upscaler, `CommandList::upscale` of one, and the `Device::beginFrame` or `destroyDevice` that releases one. The thread is free again once the last is released; `Device::destroy` of the upscaler is free-threaded. | [`Device::createUpscaler`](../spec/12-upscaling.md#devicecreateupscaler) |
| `VU-rojo-upscale-0018` | On a DLSS or XeSS upscaler, a non-zero `inputContent` is at least the upscaler's `Device::minInputContent` in each axis. | [`CommandList::upscale`](../spec/12-upscaling.md#commandlistupscale) |
