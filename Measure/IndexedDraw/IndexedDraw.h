//----------------------------------------------------------------------------------------------------------------------
/// @file IndexedDraw.h
/// @brief Declares the shared root block, target geometry, host clock and arm entry points for the indexed-draw measurement.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#if defined(ROJORHI_MEASURE_BACKEND_D3D12) &&                                                                                                                  \
    (defined(ROJORHI_D3D12_DEBUG_LAYER) || defined(ROJORHI_D3D12_DEBUG_GBV) || (defined(ROJORHI_D3D12_DEBUG_MODE) && !defined(NDEBUG)))
#define ROJORHI_MEASURE_D3D12_DEBUG_LAYER
#endif

namespace rojoRHI::measure {
    inline constexpr uint32_t kTargetSize = 256;
    inline constexpr uint32_t kTargetPixels = kTargetSize * kTargetSize;
    inline constexpr uint64_t kTargetBytes = uint64_t{ kTargetPixels } * 4;
    inline constexpr uint32_t kFrameSlots = 3;

    // Three UInt16 indices, 0, 1 and 2, padded to 8 bytes.
    inline constexpr std::array<uint16_t, 4> kIndices{ 0, 1, 2, 0 };

    // Mirrored by DrawRoot in IndexedDraw.slang: draw i places a one-pixel triangle at pixel i mod 65,536,
    // row-major from the top-left, and fills it with color.
    struct DrawRoot
    {
        uint32_t index = 0;
        uint32_t reserved0[3] = {};
        float color[4] = {};
        uint32_t reserved1[8] = {};
    };

    static_assert(sizeof(DrawRoot) == 64, "DrawRoot is 64 bytes");

    // Draw i's color in RGBA8Unorm: the low, middle and high bytes of i and an opaque alpha, so draws that share
    // a pixel differ and no draw matches the cleared target.
    inline constexpr std::array<uint8_t, 4> drawColor(uint32_t index)
    {
        return { static_cast<uint8_t>(index & 0xFFu), static_cast<uint8_t>((index >> 8) & 0xFFu), static_cast<uint8_t>((index >> 16) & 0xFFu), 255 };
    }

    // Draw i's root. Each channel is a whole number of 255ths, which RGBA8Unorm stores exactly.
    inline constexpr DrawRoot drawRoot(uint32_t index)
    {
        const std::array<uint8_t, 4> color = drawColor(index);
        DrawRoot root;
        root.index = index;
        for (uint32_t channel = 0; channel < 4; ++channel)
        {
            root.color[channel] = static_cast<float>(color[channel]) / 255.0f;
        }
        return root;
    }

    struct RunConfig
    {
        uint32_t k = 1000;
        uint32_t warmup = 50;
        uint32_t frames = 200;
        bool check = false;
    };

    struct RunOutput
    {
        std::string gpuName;
        std::vector<double> cpuNs;
        std::vector<std::byte> targetBytes;
    };

    uint64_t hostTicks();
    double ticksToNanoseconds(uint64_t ticks);

    std::expected<RunOutput, std::string> runRojoRHI(const RunConfig& config);
#if defined(ROJORHI_MEASURE_BACKEND_METAL4)
    std::expected<RunOutput, std::string> runNativeMetal4(const RunConfig& config);
#elif defined(ROJORHI_MEASURE_BACKEND_D3D12)
    std::expected<RunOutput, std::string> runNativeD3D12(const RunConfig& config);
#endif
} // namespace rojoRHI::measure
