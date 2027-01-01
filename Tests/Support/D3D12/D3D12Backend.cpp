//----------------------------------------------------------------------------------------------------------------------
/// @file D3D12Backend.cpp
/// @brief Implements the D3D12 test support: packaged shader libraries and backend queries.
//----------------------------------------------------------------------------------------------------------------------

#include "Support/Backend.h"

#include "Core/DeviceCore.h"
#include "D3D12Device.h"
#include "D3D12Resources.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::test {
    namespace {
        // Fails the running case when the file is missing or empty.
        std::vector<std::byte> readLibrary(const std::filesystem::path& path)
        {
            std::ifstream file(path, std::ios::binary);
            if (!file)
            {
                FAIL("the shader library " << std::filesystem::absolute(path) << " is missing");
            }
            const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            if (text.empty())
            {
                FAIL("the shader library " << std::filesystem::absolute(path) << " is empty");
            }
            const auto* begin = reinterpret_cast<const std::byte*>(text.data());
            return { begin, begin + text.size() };
        }

        // Read on first use and kept for the process.
        const std::vector<std::byte>& standardBytes()
        {
            static const std::vector<std::byte> bytes = readLibrary("Shaders/Standard.d3d12lib");
            return bytes;
        }
    } // namespace

    std::vector<std::byte> standardLibrary()
    {
        return standardBytes();
    }

    // The container's second line is `abi <N>`; replacing it leaves the DXIL byte counts unchanged.
    std::vector<std::byte> libraryStampedWith(uint32_t abi)
    {
        std::vector<std::byte> bytes = standardBytes();
        const auto newline = [&](size_t from) {
            return std::find(bytes.begin() + static_cast<std::ptrdiff_t>(from), bytes.end(), std::byte{ '\n' }) - bytes.begin();
        };
        const size_t start = static_cast<size_t>(newline(0)) + 1;
        const size_t end = static_cast<size_t>(newline(start));
        REQUIRE(end < bytes.size());
        const std::string line = "abi " + std::to_string(abi);
        const auto* text = reinterpret_cast<const std::byte*>(line.data());
        bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.begin() + static_cast<std::ptrdiff_t>(end));
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(start), text, text + line.size());
        return bytes;
    }

    std::vector<std::byte> foreignLibrary()
    {
        const std::string_view text = "rojorhi.null.shaderlibrary\nabi 1\nentry vsMain vertex\n";
        const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
        return { bytes, bytes + text.size() };
    }

    // Fails the running case through Catch2, so it is called from a test thread.
    std::vector<std::byte> shaderLibraryFile(std::string_view name)
    {
        return readLibrary(std::filesystem::path("Shaders") / (std::string(name) + ".d3d12lib"));
    }

    std::vector<std::byte> releasedLibraryFile(std::string_view release, std::string_view name)
    {
        const std::filesystem::path path = std::filesystem::path(ROJORHI_TEST_FIXTURES) / release / (std::string(name) + ".d3d12lib");
        if (!std::filesystem::exists(path))
        {
            FAIL("no fixture at " << path.string() << ": this backend keeps every released library");
        }
        return readLibrary(path);
    }

    Extent2D swapchainImageExtent(Device device, Texture image)
    {
        const auto* payload = static_cast<const d3d12::TexturePayload*>(core::coreOf(device).pool<Texture>().native(image));
        const D3D12_RESOURCE_DESC desc = payload->resource->GetDesc();
        return { static_cast<uint32_t>(desc.Width), desc.Height };
    }

    std::optional<Extent2D> nativeSwapchainExtent(Swapchain swapchain)
    {
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        REQUIRE(SUCCEEDED(SwapchainImpl::of(swapchain).native.swapchain->GetDesc1(&desc)));
        return Extent2D{ desc.Width, desc.Height };
    }

    bool runsOnGpu()
    {
        return true;
    }

    bool refusesOneDimensionalRenderTargets()
    {
        return false;
    }

    bool hostWaitsBlock()
    {
        return true;
    }

    bool buffersAreBlockRanges()
    {
        return false;
    }

    bool colorSpaceMayBeRefused(Device, void*, Format, ColorSpace)
    {
        return true;
    }

    bool presentModeMayBeRefused(Device, void*, PresentMode mode)
    {
        return mode == PresentMode::Immediate;
    }

    bool imageCountMayBeRefused(Device, void*, uint32_t)
    {
        return false;
    }

    bool resizeExtentMayBeRefused(Device, Swapchain, Extent2D)
    {
        return false;
    }

    std::string_view misplacedClearEndsRecording()
    {
#if defined(ROJORHI_D3D12_DEBUG_LAYER) || defined(ROJORHI_D3D12_DEBUG_GBV) || (defined(ROJORHI_D3D12_DEBUG_MODE) && !defined(NDEBUG))
        return "the D3D12 debug layer checks the clear's own barrier out of CopyDst against the layout the list moved the texture "
               "to and ends the process (STATE_SETTING 1334)";
#else
        return {};
#endif
    }

    std::string_view upscalesNeverComplete()
    {
#if defined(ROJORHI_D3D12_ADAPTER_WARP) && defined(ROJORHI_D3D12_DEBUG_GBV)
        return "WARP never completes a FidelityFX upscale dispatch under GPU-based validation (the floor probe's fsr section, CI run "
               "39463099719)";
#else
        return {};
#endif
    }

    std::string_view fusesPreciseArithmetic()
    {
#if defined(ROJORHI_D3D12_ADAPTER_WARP)
        return "WARP 1.0.21, the software adapter, fuses the multiply and add of DXIL that WARP 1.0.13 runs exactly; "
               "WARP's runtime rounds differently, and the exact result needs a hardware adapter";
#else
        return {};
#endif
    }

    std::string_view formatPending(Format)
    {
        return {};
    }
} // namespace rojoRHI::test
