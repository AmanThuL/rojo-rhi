# Source/Backends/Metal4/MetalCpp

This directory holds the translation unit that defines metal-cpp's Objective-C tables.

## What lives here

- One source file defines metal-cpp's Objective-C class and selector tables.
- Nothing else: the backend's own code is one directory up.

## The rule

Exactly one translation unit of a program defines those tables; defining the metal-cpp
implementation macros anywhere else breaks the one-definition rule.

## What must hold

- This file is built as its own target, not as part of the backend's sources.
- Every target that uses metal-cpp links that target instead of defining the tables again.
- The directory holds only this one file, and any count difference fails the layout check.

## What is not here

- The Metal 4 backend lives in the parent directory `Source/Backends/Metal4`.
- The headers of metal-cpp are fetched by `xmake setup`.
