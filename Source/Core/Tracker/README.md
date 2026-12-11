# Source/Core/Tracker

This directory holds the validation tracker that replays and judges command lists at submission.

## What lives here

- Per-list event logs, byte-range state, vector clocks, hazards and aliasing live here.
- The replay that judges lists at submission, barrier advice and counts of objects referenced by
  unsubmitted lists live here.

## The rule

The tracker is compiled into every build, but it runs only in Debug on a device created with
`DeviceDesc::validation`; in Release its hooks are empty.

## What must hold

- The tracker's lock is taken before a fence's or a pool's and never while holding a pool's.
- A hook logs after the entry's own checks have passed.
- A rule the tracker reports keeps its identifier as a literal at the `ROJORHI_VU` site.
- Because the device header includes the tracker's, no tracker header includes the device header,
  except for the reference counts in their own header.

## What is not here

- Backend code lives under `Source/Backends/`, where each backend's queue calls the tracker at
  submission.
- The rules' text lives in `docs/spec/`.
- The tracker's tests live in `Tests/Core`.
