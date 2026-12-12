# Valid usage rules: `core`

Generated from `docs/spec/`; do not edit by hand.

| Rule | Statement | Defined in |
| --- | --- | --- |
| `VU-rojo-core-0001` | A resource handle is not null, unless the entry it is passed to accepts the null handle. | [`ResourceHandle`](../spec/01-fundamentals.md#resourcehandle) |
| `VU-rojo-core-0002` | A non-null resource handle's generation matches the current generation of its slot. | [`ResourceHandle`](../spec/01-fundamentals.md#resourcehandle) |
| `VU-rojo-core-0003` | A non-null resource handle's type tag matches its C++ handle type. | [`ResourceHandle`](../spec/01-fundamentals.md#resourcehandle) |
| `VU-rojo-core-0004` | An object handle used to call a member function or passed to an entry point is not default-constructed. | [`ObjectHandle`](../spec/01-fundamentals.md#objecthandle) |
| `VU-rojo-core-0005` | A `Queue`, `CommandList` or `Swapchain` is used only with the `Device` that produced it. | [`ObjectHandle`](../spec/01-fundamentals.md#objecthandle) |
| `VU-rojo-core-0006` | A label is valid UTF-8. | [`Label`](../spec/01-fundamentals-part2.md#label) |
| `VU-rojo-core-0007` | A label contains no NUL character. | [`Label`](../spec/01-fundamentals-part2.md#label) |
| `VU-rojo-core-0008` | A message callback calls no RojoRHI entry point, including `setMessageCallback`. | [`MessageCallback`](../spec/01-fundamentals-part2.md#messagecallback) |
