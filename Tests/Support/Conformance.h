//----------------------------------------------------------------------------------------------------------------------
/// @file Conformance.h
/// @brief Declares the guards that conformance cases, the cases that submit an upscale and the cases that need a capability start with.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include "Support/Backend.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <sys/sysctl.h>
#endif
#endif

namespace rojoRHI::test {
    inline void requireGpu()
    {
        if (!runsOnGpu())
        {
            SKIP("this case observes GPU results, and the compiled backend runs no GPU");
        }
    }

    inline constexpr std::string_view kNoMeshTasksIndirect = "the device reports no meshTasksIndirect";

    // For a death body, on the device it already has: the child exits on the skip, so nothing is torn down. A case that
    // runs in the test process takes the form below, since a kit it left alive would abort the run.
    inline void requireMeshTasksIndirect(Device device)
    {
        if (!device.capabilities().meshTasksIndirect)
        {
            SKIP(kNoMeshTasksIndirect);
        }
    }

    // Asks a device of its own and destroys it before it skips.
    inline void requireMeshTasksIndirect()
    {
        Device device = requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const bool indirect = device.capabilities().meshTasksIndirect;
        destroyDevice(device);
        if (!indirect)
        {
            SKIP(kNoMeshTasksIndirect);
        }
    }

    // Asks a device of its own and destroys it before it skips, for a case that holds its device bare.
    inline void requireScopeTimings()
    {
        Device device = requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const bool times = device.capabilities().scopeTimings;
        destroyDevice(device);
        if (!times)
        {
            SKIP("the device reports no scopeTimings");
        }
    }

    inline constexpr std::string_view kNoMeshShading = "the device reports no meshTasks";

    // A device without `Capabilities::meshTasks` refuses a mesh pipeline and a mesh draw. A case that mixes
    // mesh and other work asks this and leaves only the mesh part out.
    inline bool hasMeshShading(Device device)
    {
        return device.capabilities().meshTasks;
    }

    // For a death body or a case whose kit destroys its own device, on the device it has.
    inline void requireMeshShading(Device device)
    {
        if (!hasMeshShading(device))
        {
            SKIP(kNoMeshShading);
        }
    }

    // Asks a device of its own and destroys it before it skips.
    inline void requireMeshShading()
    {
        Device device = requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const bool mesh = hasMeshShading(device);
        destroyDevice(device);
        if (!mesh)
        {
            SKIP(kNoMeshShading);
        }
    }

    inline constexpr std::string_view kNoIndirectDrawCount = "the device reports no indirectDrawCount";

    // For a death body, or a case whose kit destroys its own device, on the device it has.
    inline void requireIndirectDrawCount(Device device)
    {
        if (!device.capabilities().indirectDrawCount)
        {
            SKIP(kNoIndirectDrawCount);
        }
    }

    // Asks a device of its own and destroys it before it skips.
    inline void requireIndirectDrawCount()
    {
        Device device = requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const bool counted = device.capabilities().indirectDrawCount;
        destroyDevice(device);
        if (!counted)
        {
            SKIP(kNoIndirectDrawCount);
        }
    }

    // As `requireIndirectDrawCount(Device)`, for a vertex entry that writes.
    inline void requireVertexStageWrites(Device device)
    {
        if (!device.capabilities().vertexStageWrites)
        {
            SKIP("the device reports no vertexStageWrites");
        }
    }

    // As `requireIndirectDrawCount(Device)`, for an entry that needs float16.
    inline void requireFloat16(Device device)
    {
        if (!device.capabilities().float16)
        {
            SKIP("the device reports no float16");
        }
    }

    // As `requireIndirectDrawCount(Device)`, for a compute entry that needs wave operations.
    inline void requireWaveOps(Device device)
    {
        if (!device.capabilities().waveOps)
        {
            SKIP("the device reports no waveOps");
        }
    }

    // As `requireIndirectDrawCount(Device)`, for a case about a format a device need not sample, as a BC format is.
    inline void requireSampled(Device device, Format format)
    {
        if (!device.formatCapabilities(format).sampled)
        {
            SKIP("the device does not sample the format");
        }
    }

    // Asks a device of its own and destroys it before it skips.
    inline void requireSampled(Format format)
    {
        Device device = requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const bool sampled = device.formatCapabilities(format).sampled;
        destroyDevice(device);
        if (!sampled)
        {
            SKIP("the device does not sample the format");
        }
    }

    // Skips the 65,536-record counted mesh case on Mac16,11, matching Tests/machine_exclusions.txt.
    // No environment variable or option overrides this check.
    inline void requireNotExcludedCountedMeshModel()
    {
#if defined(__APPLE__) && TARGET_OS_OSX
        std::size_t size = 0;
        if (sysctlbyname("hw.model", nullptr, &size, nullptr, 0) != 0 || size == 0)
        {
            SKIP("could not read hw.model to check the machine exclusion list");
        }
        std::string model(size, '\0');
        if (sysctlbyname("hw.model", model.data(), &size, nullptr, 0) != 0 || size == 0)
        {
            SKIP("could not read hw.model to check the machine exclusion list");
        }
        model.resize(size);
        while (!model.empty() && model.back() == '\0')
        {
            model.pop_back();
        }
        if (model.empty())
        {
            SKIP("could not read hw.model to check the machine exclusion list");
        }
        if (model == "Mac16,11")
        {
            SKIP("excluded on Mac16,11: the GPU of this Mac mini restarted several times while the 65,536-record step ran, and the cause is not known");
        }
#endif
    }

    inline void requireUpscaleCompletion()
    {
        const std::string_view reason = upscalesNeverComplete();
        if (!reason.empty())
        {
            SKIP("this case waits for an upscale, and " << reason);
        }
    }
} // namespace rojoRHI::test
