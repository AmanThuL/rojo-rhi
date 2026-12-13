# Source/Base

This directory holds the library's check macros, logging macros and process-wide message sink.

## What lives here

- `ROJORHI_VU` checks valid usage and `ROJORHI_INTERNAL_ASSERT` checks invariants.
- The logging macros and the process-wide message sink live here.
- `ValidUsageTable.inc` holds each rule's text, generated from `docs/spec/`, never edited by hand.

## The rule

The base is the only home of the library's checks and logging, and nothing else joins it; a helper
with one caller stays with that caller.

## What must hold

- In Release builds both check macros expand to nothing and evaluate neither the condition nor the
  arguments.
- A failed check reports its identifier, text and rule through the message sink and to standard
  error, then aborts.
- `ROJORHI_INTERNAL_ASSERT` is for an invariant no caller can break and carries no identifier.
- The sink is one callback behind a mutex, and a message emitted from inside the callback goes to
  standard error.

## What is not here

- The valid-usage rules themselves live in `Source/Core`.
- The callback's public type lives in the public header under `Include/rojoRHI/`.
- No third-party logging library lives here, because the library has no dependency.
