//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Split.h
/// @brief Declares the split of a render pass that a Metal 4 case makes without a counted draw.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Metal4Recording.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

namespace rojoRHI::test {
    // Orders the stores of the encoder a split ended before the loads of the one that resumes, as a counted draw does:
    // Metal 4 tracks no hazard between render encoders, so a split alone leaves the load racing the store. The resumed
    // encoder emits the barrier as it opens, one native call more than a split alone. Call it right after the split.
    inline void orderNextEncoder(CommandListImpl& impl)
    {
        impl.encoders.barriers().merge(MTL::StageFragment, MTL::StageFragment, MTL4::VisibilityOptionDevice);
    }

    // Splits the open render encoder and orders the next one after it. A render encoder must be open: the split of a pass
    // with none does nothing, and a case that names a split then checks less than it says, so it fails here. Without debug
    // markers or scope timings the first scope inside a pass opens no encoder; a command, or a scope on a device with
    // markers or timings, opens it.
    inline void splitPassOrdered(CommandList list)
    {
        CommandListImpl& impl = CommandListImpl::of(list);
        REQUIRE(impl.encoders.renderEncoder() != nullptr);
        metal4::splitPass(impl);
        orderNextEncoder(impl);
    }
} // namespace rojoRHI::test
