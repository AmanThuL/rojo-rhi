//----------------------------------------------------------------------------------------------------------------------
/// @file SharedAtomicTest.slang
/// @brief The shared flat root for the group-shared atomic conformance kernels and layout probe.
//----------------------------------------------------------------------------------------------------------------------
module SharedAtomicTest;

import RojoRHI;

public struct SharedAtomicRoot
{
    public rojoRHI::Addr output;
    public uint pad0;
    public uint pad1;
};
