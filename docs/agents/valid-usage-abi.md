# Valid usage rules: `abi`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Fix | Defined in |
| --- | --- | --- | --- |
| `VU-rojo-abi-0001` | `root` is not a null address. |  | [`CommandList::setRoot`](../spec/05-shader-abi.md#commandlistsetroot) |
| `VU-rojo-abi-0002` | The byte offset of `root` within its buffer is a multiple of 256. |  | [`CommandList::setRoot`](../spec/05-shader-abi.md#commandlistsetroot) |
| `VU-rojo-abi-0003` | `root` names a buffer that stays alive until every draw and dispatch reading it completes, or frame data produced in the frame being recorded. Checked by the validation tracker. | Submit every command list that uses the root before destroying its buffer, whose release then waits for the frame to retire, or put the root in frame data. | [`CommandList::setRoot`](../spec/05-shader-abi.md#commandlistsetroot) |
