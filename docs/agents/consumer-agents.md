# RojoRHI for a consumer's coding agent

Generated from `docs/spec/`; do not edit by hand.

Paste the block below into your project's `AGENTS.md`.

```markdown
## RojoRHI (1.3.1)
Paths below are inside the RojoRHI checkout (`RojoRHI/` when it is mounted in this project).
- Include `<rojoRHI/RHI.h>`, and `<rojoRHI/ImGuiAdapter.h>` when the ImGui adapter is linked; the
  include root is spelled exactly `rojoRHI/`. Include no backend header.
- Creation returns `Result<T>`. Misuse is unchecked in Release builds. A Debug build stops at a
  broken argument, handle or scope rule and names it `VU-rojo-<family>-<number>`. The rules of
  barriers, ordering across queues and lifetimes are checked only on a device created with
  `DeviceDesc::validation`, which is off by default: turn it on in Debug.
- Look a named rule up in `docs/agents/valid-usage.md` (322 rules) before changing code.
- There are no binding slots, descriptor sets or vertex layouts. A shader imports the `RojoRHI`
  Slang module and reads one root block (`pushRoot` or `setRoot(Addr)`), addresses inside it and
  heap indices inside it. Declare no bindings.
- One backend per build, chosen when xmake or CMake configures.
- Read `llms.txt` first; it indexes the 34 files of the API reference in `docs/spec/`.
- Give every GPU object a label.
```
