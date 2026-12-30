//----------------------------------------------------------------------------------------------------------------------
/// @file Formats.h
/// @brief Declares the per-class capability rules of chapter 15 and the table a device keeps.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <array>
#include <cstdint>

namespace rojoRHI::core {
    inline constexpr uint32_t kFormatCount = static_cast<uint32_t>(Format::EACRG11Unorm) + 1;

    // The formats of API version 1.0, `Undefined` to `RGB10A2Unorm`; the formats later versions append follow them.
    inline constexpr uint32_t kVersion10FormatCount = static_cast<uint32_t>(Format::RGB10A2Unorm) + 1;

    using FormatTable = std::array<FormatCapabilities, kFormatCount>;

    // Every capability the reference allows the format's class; a backend reports its intersection with the hardware, never
    // more.
    FormatCapabilities formatCeiling(Format format);

    FormatTable formatCeilings();

    struct FormatLayout
    {
        uint32_t blockWidth = 1;
        uint32_t blockHeight = 1;
        uint32_t blockBytes = 0; // Bytes of one block; `D32FloatS8` has none, because the reference gives it no packed size.
    };

    FormatLayout formatLayout(Format format);

    bool isBlockCompressed(Format format);

    bool isBcFormat(Format format);

    bool isDepthFormat(Format format);

    // Chapter 15's unsigned class: each channel holds an unsigned integer of its width.
    bool isUnsignedInteger(Format format);

    struct UintChannels
    {
        uint32_t count = 0; // 0 for a format outside the unsigned class.
        uint32_t max = 0;   // The largest value each channel holds.
    };

    UintChannels uintChannels(Format format);

    // A render target's unsigned clear, which D3D12 takes as floats, holds every integer up to this (VU-rojo-cmd-0075).
    inline constexpr uint32_t kMaxRenderTargetClearUint = 16'777'216;

    // Checks each component of `value` that clears a channel of `format`, an unsigned-integer format; `renderTarget` when the
    // texture has `RenderTarget` usage. `entry` names the caller in the message.
    void checkClearUint(Format format, const ClearColorUint& value, bool renderTarget, const char* entry);

    // `capabilities.sampleCounts` sets bit log2(`samples`) for each supported count.
    bool samplesSupported(uint32_t samples, const FormatCapabilities& capabilities);

    bool hasStencilPlane(Format format);

    Format srgbCounterpart(Format format);

    struct TileExtent
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depth = 0; // Texels along z; 1 for every type but `Tex3D`.
    };

    // The D3D12 standard swizzle tile shapes: 64 KiB per tile, the extent following the bits per texel, or per block when
    // compressed; a one-dimensional type tiles as a 64 KiB row. A backend without tile shapes of its own registers it with
    // `DeviceCore::setTileExtents`.
    TileExtent standardTileExtent(Format format, TextureType type);

    void checkQueryFormat(Format format);
} // namespace rojoRHI::core
