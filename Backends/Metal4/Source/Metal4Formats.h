//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4Formats.h
/// @brief Declares the Metal 4 pixel format of each `Format`, its inverse, and the format table a Metal 4 device reports.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include "Core/Formats.h"

#include <Metal/Metal.hpp>

namespace rojoRHI::metal4 {
    MTL::PixelFormat pixelFormat(Format format);

    Format formatOf(MTL::PixelFormat pixelFormat);

    core::FormatTable metalFormatTable(MTL::Device* device);

    // The clear a texture of an unsigned-integer format (`unsignedInteger`) or of another takes: `clearUint` for the first,
    // whose values a double holds exactly, `clear` for the second. The held attachment state compares this value, so a
    // pass that changes only the member its format uses sets the clear again. Any load but `Clear` ignores the value.
    MTL::ClearColor clearColorOf(bool unsignedInteger, LoadOp load, const ClearColor& clear, const ClearColorUint& clearUint);

    // The same for `texture`, whose format only a `Clear` load reads.
    MTL::ClearColor clearColorOf(const MTL::Texture* texture, LoadOp load, const ClearColor& clear, const ClearColorUint& clearUint);
} // namespace rojoRHI::metal4
