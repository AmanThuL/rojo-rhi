//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Split.h
/// @brief Declares the split of a render pass that a Metal 4 case makes without a counted draw.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Metal4Recording.h"

#include <Metal/Metal.hpp>

namespace rojoRHI::test {
    // Splits the open render encoder and orders its stores before the resumed encoder's loads, as a counted draw does:
    // Metal 4 tracks no hazard between render encoders, so a split alone leaves the load racing the store. The resumed
    // encoder emits the barrier as it opens, one native call more than a split alone.
    inline void splitPassOrdered(CommandList list)
    {
        CommandListImpl& impl = CommandListImpl::of(list);
        metal4::splitPass(impl);
        impl.encoders.barriers().merge(MTL::StageFragment, MTL::StageFragment, MTL4::VisibilityOptionDevice);
    }
} // namespace rojoRHI::test
