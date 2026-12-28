//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4PipelineCacheTests.cpp
/// @brief Tests the Metal 4 pipeline cache: blobs carried between devices, hits and misses, refused blobs and temporary files.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Metal4Device.h"
#include "Metal4Pipelines.h"
#include "ShaderList.h"
#include "Support/Backend.h"
#include "Support/Metal4/Metal4Readback.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <Metal/Metal.hpp>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <iterator>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace rojoRHI;

namespace {
    constexpr std::array<ColorTarget, 1> kColor = { ColorTarget{ .format = Format::RGBA8Unorm } };

    constexpr size_t kHeaderLines = 6;

    // Guards `gWarnings`; the message callback may run on any thread.
    std::mutex gMessageMutex;
    std::vector<std::string> gWarnings;

    void collectWarning(MessageSeverity severity, std::string_view message, void*)
    {
        if (severity == MessageSeverity::Warning)
        {
            const std::lock_guard lock(gMessageMutex);
            gWarnings.emplace_back(message);
        }
    }

    // Routes messages to `collectWarning` for its scope and clears the callback on every exit, so a failed creation under it cannot
    // leave the callback set for the next case.
    class WarningScope
    {
      public:
        WarningScope()
        {
            setMessageCallback(collectWarning, nullptr);
        }

        WarningScope(const WarningScope&) = delete;

        WarningScope& operator=(const WarningScope&) = delete;

        ~WarningScope()
        {
            setMessageCallback(nullptr, nullptr);
        }
    };

    constexpr uint32_t kOracleGroupX = 8;
    constexpr uint32_t kOracleGroupY = 4;
    constexpr uint32_t kOracleGroupZ = 2;
    constexpr uint32_t kOracleCells = kOracleGroupX * kOracleGroupY * kOracleGroupZ;
    constexpr std::array<uint32_t, 4> kOracleUntouched{ 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu };

    struct GridRoot
    {
        Addr output;
        uint32_t width;
        uint32_t height;
    };

    class DeviceGuard
    {
      public:
        explicit DeviceGuard(Device target) : device(target)
        {
        }

        DeviceGuard(const DeviceGuard&) = delete;

        DeviceGuard& operator=(const DeviceGuard&) = delete;

        ~DeviceGuard()
        {
            destroyDevice(device);
        }

        Device device;
    };

    class FrameGuard
    {
      public:
        explicit FrameGuard(Device target) : m_device(target)
        {
            m_device.beginFrame();
        }

        FrameGuard(const FrameGuard&) = delete;

        FrameGuard& operator=(const FrameGuard&) = delete;

        ~FrameGuard()
        {
            m_device.endFrame();
        }

      private:
        Device m_device;
    };

    ShaderLibrary loadStandard(Device& device)
    {
        return test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    }

    ShaderLibrary loadOracle(Device& device, std::string_view name)
    {
        return test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile(name), name), "shader library");
    }

    Pipeline createRender(Device& device, ShaderLibrary library, std::string_view label = "test.render")
    {
        return test::requireCreated(
            device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = kColor, .label = label }),
            "render pipeline"
        );
    }

    Pipeline createMesh(Device& device, ShaderLibrary library)
    {
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{
                    .task = { library, "tsMain" }, .mesh = { library, "msMain" }, .fragment = { library, "fsMain" }, .colors = kColor, .label = "test.mesh" }
            ),
            "mesh pipeline"
        );
    }

    Pipeline createCompute(Device& device, ShaderLibrary library, std::string_view label = "test.compute")
    {
        return test::requireCreated(device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" }, .label = label }), "compute pipeline");
    }

    Pipeline createOracleCompute(Device& device)
    {
        const ShaderLibrary dispatchLibrary = loadOracle(device, "DispatchOracle");
        return test::requireCreated(
            device.createPipeline(ComputePipelineDesc{ .compute = { dispatchLibrary, "gridMain" }, .label = "test.dispatchOracle" }), "compute pipeline"
        );
    }

    const metal4::PipelineState& pipelineStateOf(Device& device, Pipeline pipeline)
    {
        const auto* state = static_cast<const metal4::PipelineState*>(DeviceImpl::of(device).core.pool<Pipeline>().native(pipeline));
        REQUIRE(state != nullptr);
        return *state;
    }

    Buffer createOracleOutput(Device& device)
    {
        const std::vector<std::array<uint32_t, 4>> initialCells(kOracleCells, kOracleUntouched);
        return test::requireCreated(
            device.createBuffer(
                BufferDesc{
                    .size = initialCells.size() * sizeof(initialCells[0]), .memory = Memory::Gpu, .usage = BufferUsage::ShaderWrite, .label = "test.out" },
                std::as_bytes(std::span(initialCells))
            ),
            "output buffer"
        );
    }

    void recordOracleDispatch(Device& device, CommandList& list, Pipeline compute, Buffer output)
    {
        list.setPipeline(compute);
        list.pushRoot(GridRoot{ device.address(output), kOracleGroupX, kOracleGroupY });
        list.dispatch(1, 1, 1);
    }

    std::vector<std::byte> expectedOracleGrid()
    {
        std::vector<std::array<uint32_t, 4>> expectedGrid(kOracleCells);
        for (uint32_t z = 0; z < kOracleGroupZ; ++z)
        {
            for (uint32_t y = 0; y < kOracleGroupY; ++y)
            {
                for (uint32_t x = 0; x < kOracleGroupX; ++x)
                {
                    expectedGrid[(z * kOracleGroupY + y) * kOracleGroupX + x] = { x, y, z, 1 };
                }
            }
        }
        std::vector<std::byte> expectedCompute(expectedGrid.size() * sizeof(expectedGrid[0]));
        std::memcpy(expectedCompute.data(), expectedGrid.data(), expectedCompute.size());
        return expectedCompute;
    }

    void checkOracleDispatch(Device& device, Pipeline compute)
    {
        const Buffer output = createOracleOutput(device);
        const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
        const FrameGuard frame(device);
        CommandList list = device.acquireCommandList(QueueType::Graphics, "test.oracleDispatch");
        recordOracleDispatch(device, list, compute, output);
        list.end();
        const std::array<CommandList, 1> submitted{ list };
        const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
        device.queue(QueueType::Graphics).submit(submitted, {}, signal);
        REQUIRE(device.wait(signal[0], UINT64_MAX));
        CHECK(test::readBuffer(device, output) == expectedOracleGrid());
    }

    std::vector<std::byte> harvest(Device& device)
    {
        return test::requireCreated(device.pipelineCacheData(), "pipeline cache data");
    }

    Device deviceWith(std::span<const std::byte> blob)
    {
        return test::requireCreated(createDevice(DeviceDesc{ .pipelineCache = blob }), "device");
    }

    Device deviceWarnings(std::span<const std::byte> blob, std::vector<std::string>& warnings, bool record = true)
    {
        {
            const std::lock_guard lock(gMessageMutex);
            gWarnings.clear();
        }
        setMessageCallback(collectWarning, nullptr);
        // The callback is cleared before requireCreated can throw.
        const Result<Device> created = createDevice(DeviceDesc{ .pipelineCache = blob, .pipelineCacheData = record });
        setMessageCallback(nullptr, nullptr);
        const Device device = test::requireCreated(created, "device");
        const std::lock_guard lock(gMessageMutex);
        warnings = gWarnings;
        return device;
    }

    std::vector<std::byte> renderBlob()
    {
        Device device = test::requireCreated(createDevice(), "device");
        createRender(device, loadStandard(device));
        std::vector<std::byte> blob = harvest(device);
        destroyDevice(device);
        return blob;
    }

    std::pair<std::vector<std::string>, size_t> headerOf(const std::vector<std::byte>& blob)
    {
        const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
        std::vector<std::string> lines;
        size_t at = 0;
        while (lines.size() < kHeaderLines)
        {
            const size_t end = text.find('\n', at);
            REQUIRE(end != std::string_view::npos);
            lines.emplace_back(text.substr(at, end - at));
            at = end + 1;
        }
        return { lines, at };
    }

    std::vector<std::byte> joined(const std::vector<std::string>& lines, std::span<const std::byte> payload)
    {
        std::string header;
        for (const std::string& line : lines)
        {
            header += line;
            header += '\n';
        }
        const auto* bytes = reinterpret_cast<const std::byte*>(header.data());
        std::vector<std::byte> blob(bytes, bytes + header.size());
        blob.insert(blob.end(), payload.begin(), payload.end());
        return blob;
    }

    std::vector<std::byte> withLine(const std::vector<std::byte>& blob, size_t index, std::string line)
    {
        auto [lines, at] = headerOf(blob);
        lines[index] = std::move(line);
        return joined(lines, std::span(blob).subspan(at));
    }

    size_t archiveLines(const std::vector<std::byte>& blob)
    {
        const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
        size_t count = 0;
        size_t at = text.find("\narchive ") + 1;
        while (at < text.size())
        {
            const size_t end = text.find('\n', at);
            REQUIRE(end != std::string_view::npos);
            REQUIRE(text.substr(at).starts_with("archive "));
            at = end + 1 + std::stoull(std::string(text.substr(at + 8, end - at - 8)));
            ++count;
        }
        return count;
    }

    std::vector<std::byte> withTail(std::vector<std::byte> blob, std::string_view tail, std::span<const std::byte> payload = {})
    {
        const auto* bytes = reinterpret_cast<const std::byte*>(tail.data());
        blob.insert(blob.end(), bytes, bytes + tail.size());
        blob.insert(blob.end(), payload.begin(), payload.end());
        return blob;
    }

    std::filesystem::path userTemporaryDirectory()
    {
        std::array<char, 1024> path = {};
        const size_t length = confstr(_CS_DARWIN_USER_TEMP_DIR, path.data(), path.size());
        REQUIRE(length > 0);
        REQUIRE(length <= path.size());
        return std::filesystem::path(path.data());
    }

    // The temporary files this process made, named `rojorhi-pipelines-locked-<pid>-*`.
    std::vector<std::string> temporaryFiles()
    {
        const std::string prefix = std::format("rojorhi-pipelines-locked-{}-", getpid());
        std::vector<std::string> files;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(userTemporaryDirectory()))
        {
            const std::string name = entry.path().filename().string();
            if (name.starts_with(prefix))
            {
                files.push_back(name);
            }
        }
        // The directory lists in no set order, so the names are sorted for comparison.
        std::ranges::sort(files);
        return files;
    }

    // Two minutes back is past the age at which an unlocked file counts as abandoned.
    void backdate(const std::filesystem::path& path)
    {
        std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() - std::chrono::minutes(2));
    }

    class StrayFile
    {
      public:
        // Named as the backend names its archives. Holds `flock(LOCK_SH)` when `locked`, as a live device does, and
        // otherwise closes the file, as a crashed process leaves it.
        StrayFile(bool locked, bool old);

        StrayFile(const StrayFile&) = delete;

        StrayFile& operator=(const StrayFile&) = delete;

        ~StrayFile();

        const std::filesystem::path& path() const;

      private:
        std::filesystem::path m_path;
        int m_descriptor = -1;
    };

    StrayFile::StrayFile(bool locked, bool old)
    {
        static std::atomic<int> next = 0;
        m_path = userTemporaryDirectory() / std::format("rojorhi-pipelines-locked-{}-stray{}.metallib", getpid(), next++);
        m_descriptor = open(m_path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
        REQUIRE(m_descriptor >= 0);
        if (locked)
        {
            REQUIRE(flock(m_descriptor, LOCK_SH) == 0);
        }
        else
        {
            close(std::exchange(m_descriptor, -1));
        }
        if (old)
        {
            backdate(m_path);
        }
    }

    StrayFile::~StrayFile()
    {
        unlink(m_path.c_str());
        if (m_descriptor >= 0)
        {
            close(m_descriptor);
        }
    }

    const std::filesystem::path& StrayFile::path() const
    {
        return m_path;
    }
} // namespace

TEST_CASE("a second device created with the first's blob counts a hit for each pipeline", "[metal4]")
{
    Device first = test::requireCreated(createDevice(), "device");
    const ShaderLibrary library = loadStandard(first);
    createRender(first, library);
    CHECK(DeviceImpl::of(first).unrecordedPipelineCreations.load() == 1);
    createMesh(first, library);
    CHECK(DeviceImpl::of(first).unrecordedPipelineCreations.load() == 2);
    createCompute(first, library);
    CHECK(DeviceImpl::of(first).unrecordedPipelineCreations.load() == 3);
    CHECK(DeviceImpl::of(first).compilerPipelineCreations.load() == 3);
    const Counters created = first.counters();
    CHECK(created.pipelinesCreated == 3);
    CHECK(created.pipelineCacheHits == 0);
    CHECK(created.pipelineCacheMisses == 3);
    const std::vector<std::byte> blob = harvest(first);
    destroyDevice(first);

    for (const bool record : { false, true })
    {
        INFO((record ? "recording" : "not recording"));
        std::vector<std::string> warnings;
        Device second = deviceWarnings(blob, warnings, record);
        CHECK(warnings.empty());
        const ShaderLibrary again = loadStandard(second);
        createRender(second, again);
        createMesh(second, again);
        createCompute(second, again);
        const Counters counters = second.counters();
        CHECK(counters.pipelinesCreated == 3);
        CHECK(counters.pipelineCacheHits == 3);
        CHECK(counters.pipelineCacheMisses == 0);
        CHECK(DeviceImpl::of(second).unrecordedPipelineCreations.load() == 0);
        CHECK(DeviceImpl::of(second).compilerPipelineCreations.load() == (record ? 3u : 0u));
        destroyDevice(second);
    }
}

TEST_CASE("a refused pipeline on a recording device returns an error and counts nothing", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    Device device = test::requireCreated(createDevice(), "device");
    const ShaderLibrary standard = loadStandard(device);
    const ShaderLibrary fragment = test::requireCreated(device.loadShaderLibrary(test::shaderLibraryFile("AbiFragment"), "test.abiFragment"), "shader library");
    const Result<Pipeline> refused = device.createPipeline(
        GraphicsPipelineDesc{ .vertex = { standard, "vsMain" }, .fragment = { fragment, "fragmentMain" }, .colors = kColor, .label = "test.mismatch" }
    );
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().category == ErrorCategory::DriverFailure);
    const std::string_view message = refused.error().message;
    constexpr std::string_view kPrefix = "the pipeline \"test.mismatch\" was not created: ";
    INFO(message);
    CHECK(message.starts_with(kPrefix));
    const std::string_view reason = message.starts_with(kPrefix) ? message.substr(kPrefix.size()) : std::string_view();
    CHECK_FALSE(reason.empty());
    CHECK(reason != "no error description");
    // `metal4::describe` formats a present NS::Error as "<description> (<domain> <code>)".
    const size_t domainOpen = reason.rfind(" (");
    CHECK(domainOpen != std::string_view::npos);
    CHECK(domainOpen > 0);
    CHECK(reason.ends_with(')'));
    CHECK(DeviceImpl::of(device).unrecordedPipelineCreations.load() == 1);
    const Counters counters = device.counters();
    CHECK(counters.pipelinesCreated == 0);
    CHECK(counters.pipelineCacheHits == 0);
    CHECK(counters.pipelineCacheMisses == 0);
    destroyDevice(device);
}

TEST_CASE("a blob covers the pipelines it served as hits", "[metal4]")
{
    const std::vector<std::byte> first = renderBlob();

    Device second = deviceWith(first);
    createRender(second, loadStandard(second));
    REQUIRE(second.counters().pipelineCacheHits == 1);
    const std::vector<std::byte> blob = harvest(second);
    destroyDevice(second);

    std::vector<std::string> warnings;
    Device third = deviceWarnings(blob, warnings);
    CHECK(warnings.empty());
    createRender(third, loadStandard(third));
    CHECK(third.counters().pipelineCacheHits == 1);
    CHECK(third.counters().pipelineCacheMisses == 0);
    destroyDevice(third);
}

TEST_CASE("a second pipelineCacheData on one device still covers the pipelines the first covered", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    std::vector<std::byte> early;
    std::vector<std::byte> late;
    std::vector<std::byte> idle;
    {
        DeviceGuard guard{ test::requireCreated(createDevice(), "device") };
        Device& first = guard.device;
        const ShaderLibrary library = loadStandard(first);
        createRender(first, library);
        early = harvest(first);
        // A dispatch oracle gives the second archive a pipeline whose output the GPU verifies.
        (void)createOracleCompute(first);
        late = harvest(first);
        // A harvest with no pipeline created since the last still covers both.
        idle = harvest(first);
    }

    // The idle harvest is the late blob again, with one archive section for each serialization.
    CHECK(idle == late);
    const size_t earlyLines = archiveLines(early);
    const size_t lateLines = archiveLines(late);
    CHECK(earlyLines == 1);
    CHECK(lateLines == 2);

    // The first blob holds the render pipeline alone.
    {
        DeviceGuard guard{ deviceWith(early) };
        Device& second = guard.device;
        const ShaderLibrary again = loadStandard(second);
        createRender(second, again);
        (void)createOracleCompute(second);
        CHECK(second.counters().pipelineCacheHits == 1);
        CHECK(second.counters().pipelineCacheMisses == 1);
    }

    // The later ones hold both, though the first serialization came between them.
    for (const auto& [name, bytes] : { std::pair{ "late", &late }, std::pair{ "idle", &idle } })
    {
        INFO(name);
        for (const bool record : { false, true })
        {
            INFO((record ? "recording" : "not recording"));
            std::vector<std::string> warnings;
            DeviceGuard guard{ deviceWarnings(*bytes, warnings, record) };
            Device& third = guard.device;
            CHECK(warnings.empty());
            const ShaderLibrary last = loadStandard(third);
            createRender(third, last);
            const Pipeline compute = createOracleCompute(third);
            const Counters counters = third.counters();
            CHECK(counters.pipelinesCreated == 2);
            CHECK(counters.pipelineCacheHits == 2);
            CHECK(counters.pipelineCacheMisses == 0);
            CHECK(DeviceImpl::of(third).unrecordedPipelineCreations.load() == 0);
            CHECK(DeviceImpl::of(third).compilerPipelineCreations.load() == (record ? 2u : 0u));
            if (!record)
            {
                checkOracleDispatch(third, compute);
            }
        }
    }
}

TEST_CASE("a pipeline the blob lacks is a miss", "[metal4]")
{
    Device device = deviceWith(renderBlob());
    const ShaderLibrary library = loadStandard(device);
    createRender(device, library);
    createCompute(device, library);
    createMesh(device, library);
    const Counters counters = device.counters();
    CHECK(counters.pipelineCacheHits == 1);
    CHECK(counters.pipelineCacheMisses == 2);
    destroyDevice(device);
}

TEST_CASE("a blob of another RojoRHI version, OS, device or format is one warning and every pipeline a miss", "[metal4]")
{
    const std::vector<std::byte> blob = renderBlob();
    const auto [lines, at] = headerOf(blob);
    REQUIRE(lines[0] == "rojorhi.metal4.pipelinecache");
    REQUIRE(lines[1] == "version 1");
    REQUIRE(lines[2] == std::format("rojorhi {}.{}.{}", ROJORHI_VERSION_MAJOR, ROJORHI_VERSION_MINOR, ROJORHI_VERSION_PATCH));
    REQUIRE(lines[3].starts_with("device "));
    REQUIRE(lines[4].starts_with("os "));
    REQUIRE(lines[5] == std::format("archive {}", blob.size() - at));

    const std::string_view null = "rojorhi.null.pipelinecache\nversion 1\npipelines 2\n";
    const auto* nullBytes = reinterpret_cast<const std::byte*>(null.data());
    const std::array<std::byte, 4> garbage = { std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 }, std::byte{ 4 } };
    const std::span<const std::byte> archive = std::span(blob).subspan(at);
    std::vector<std::byte> truncated = blob;
    truncated.resize(truncated.size() - 16);
    std::vector<std::string> recounted = lines;
    recounted[5] = std::format("archive {}", archive.size() / 2);

    const std::vector<std::pair<std::string, std::vector<std::byte>>> refused = {
        { "another format", withLine(blob, 0, "rojorhi.metal4.pipelinecachf") },
        { "another format version", withLine(blob, 1, "version 2") },
        { "another RojoRHI version", withLine(blob, 2, "rojorhi 99.0.0") },
        { "another device", withLine(blob, 3, "device Another GPU") },
        { "another OS", withLine(blob, 4, "os Version 1.0 (Build 1A1)") },
        { "a wrong byte count", withLine(blob, 5, std::format("archive {}", archive.size() + 1)) },
        { "a Null blob", std::vector<std::byte>(nullBytes, nullBytes + null.size()) },
        { "garbage", std::vector<std::byte>(garbage.begin(), garbage.end()) },
        { "a truncated archive", truncated },
        { "half an archive, counted", joined(recounted, archive.first(archive.size() / 2)) },
    };
    for (const auto& [name, bytes] : refused)
    {
        INFO(name);
        std::vector<std::string> warnings;
        Device device = deviceWarnings(bytes, warnings);
        CHECK(warnings.size() == 1);
        createRender(device, loadStandard(device));
        CHECK(device.counters().pipelineCacheHits == 0);
        CHECK(device.counters().pipelineCacheMisses == 1);
        destroyDevice(device);
    }
}

TEST_CASE("a malformed second section is one warning and every pipeline a miss", "[metal4]")
{
    const std::vector<std::byte> good = renderBlob();
    const std::array<std::byte, 16> garbage = {};
    const std::vector<std::pair<std::string, std::vector<std::byte>>> refused = {
        { "a count past the end", withTail(good, "archive 999999\n", garbage) },
        { "a count that is no number", withTail(good, "archive many\n", garbage) },
        { "a count without its line feed", withTail(good, "archive 16") },
        { "trailing text", withTail(good, "trailing text") },
        { "a damaged second archive", withTail(good, std::format("archive {}\n", garbage.size()), garbage) },
    };
    const std::vector<std::string> before = temporaryFiles();
    for (const auto& [name, bytes] : refused)
    {
        INFO(name);
        std::vector<std::string> warnings;
        Device device = deviceWarnings(bytes, warnings);
        CHECK(warnings.size() == 1);
        // The good first archive was opened and is released with its file, so nothing stays behind.
        CHECK(temporaryFiles() == before);
        createRender(device, loadStandard(device));
        CHECK(device.counters().pipelineCacheHits == 0);
        CHECK(device.counters().pipelineCacheMisses == 1);
        destroyDevice(device);
    }
}

TEST_CASE("each malformed form of a blob has its own warning", "[metal4]")
{
    const std::vector<std::byte> good = renderBlob();
    const std::array<std::byte, 16> garbage = {};
    const std::vector<std::vector<std::byte>> forms = {
        withTail(good, "archive 999999\n", garbage),
        withTail(good, "trailing text"),
        withTail(good, std::format("archive {}\n", garbage.size()), garbage),
        withLine(good, 4, "os Version 1.0 (Build 1A1)"),
    };
    std::vector<std::string> seen;
    for (const std::vector<std::byte>& bytes : forms)
    {
        std::vector<std::string> warnings;
        Device device = deviceWarnings(bytes, warnings);
        destroyDevice(device);
        REQUIRE(warnings.size() == 1);
        seen.push_back(warnings[0]);
    }
    std::ranges::sort(seen);
    CHECK(std::ranges::adjacent_find(seen) == seen.end());
}

TEST_CASE("pipelineCacheData runs beside createPipeline on other threads", "[metal4]")
{
    Device device = deviceWith(renderBlob());
    const ShaderLibrary library = loadStandard(device);
    std::atomic<int> running = 4;
    std::atomic<int> failures = 0;
    std::vector<std::thread> creators;
    for (int t = 0; t < 4; ++t)
    {
        creators.emplace_back([&, t] {
            for (int i = 0; i < 6; ++i)
            {
                const Result<Pipeline> pipeline =
                    (i + t) % 2 == 0 ? device.createPipeline(
                                           GraphicsPipelineDesc{
                                               .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = kColor, .label = "test.render" }
                                       )
                                     : device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" }, .label = "test.compute" });
                if (!pipeline)
                {
                    ++failures;
                }
            }
            --running;
        });
    }
    int harvests = 0;
    int harvestFailures = 0;
    do
    {
        harvestFailures += device.pipelineCacheData().has_value() ? 0 : 1;
        ++harvests;
    } while (running.load() > 0);
    for (std::thread& creator : creators)
    {
        creator.join();
    }
    CHECK(failures.load() == 0);
    CHECK(harvestFailures == 0);
    CHECK(harvests > 0);
    const Counters counters = device.counters();
    CHECK(counters.pipelinesCreated == 24);
    CHECK(counters.pipelineCacheHits == 12);
    CHECK(counters.pipelineCacheMisses == 12);
    const std::vector<std::byte> blob = harvest(device);
    destroyDevice(device);

    std::vector<std::string> warnings;
    Device later = deviceWarnings(blob, warnings);
    CHECK(warnings.empty());
    const ShaderLibrary again = loadStandard(later);
    createRender(later, again);
    createCompute(later, again);
    CHECK(later.counters().pipelineCacheHits == 2);
    destroyDevice(later);
}

TEST_CASE("pipelineCacheData beside the compilation of distinct pipelines loses none of them", "[metal4]")
{
    // Distinct pipelines, so each creation compiles and records into the serializer while the harvests flush it; with
    // repeated descriptors the debug compiler serves most creations itself and the two rarely overlap.
    static constexpr std::array<Format, 8> kFormats = { Format::BGRA8Unorm, Format::RGBA8Unorm, Format::RGBA8Unorm_sRGB, Format::RGBA16Float,
                                                        Format::RG16Float,  Format::R8Unorm,    Format::R16Float,        Format::R32Float };
    static constexpr std::array<Format, 3> kDepths = { Format::Undefined, Format::D32Float, Format::D32FloatS8 };
    const auto desc = [](ShaderLibrary library, std::span<const ColorTarget> color, int n) {
        return GraphicsPipelineDesc{
            .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = color, .depthFormat = kDepths[n / 8], .label = "test.render"
        };
    };
    Device device = test::requireCreated(createDevice(), "device");
    const ShaderLibrary library = loadStandard(device);
    std::atomic<int> running = 4;
    std::atomic<int> failures = 0;
    std::vector<std::thread> creators;
    for (int t = 0; t < 4; ++t)
    {
        creators.emplace_back([&, t] {
            for (int i = 0; i < 6; ++i)
            {
                const int n = t * 6 + i;
                const std::array<ColorTarget, 1> color = { ColorTarget{ .format = kFormats[n % 8] } };
                failures += device.createPipeline(desc(library, color, n)).has_value() ? 0 : 1;
            }
            --running;
        });
    }
    int harvestFailures = 0;
    do
    {
        harvestFailures += device.pipelineCacheData().has_value() ? 0 : 1;
    } while (running.load() > 0);
    for (std::thread& creator : creators)
    {
        creator.join();
    }
    CHECK(failures.load() == 0);
    CHECK(harvestFailures == 0);
    CHECK(device.counters().pipelinesCreated == 24);
    const std::vector<std::byte> blob = harvest(device);
    destroyDevice(device);

    // Each pipeline was recorded before or after a harvest, never across one, so the final blob holds each; one is checked.
    Device later = deviceWith(blob);
    const ShaderLibrary again = loadStandard(later);
    const std::array<ColorTarget, 1> color = { ColorTarget{ .format = kFormats[23 % 8] } };
    (void)test::requireCreated(later.createPipeline(desc(again, color, 23)), "pipeline");
    CHECK(later.counters().pipelineCacheHits == 1);
    destroyDevice(later);
}

TEST_CASE("a device that created no pipeline returns a blob a later device accepts", "[metal4]")
{
    Device first = test::requireCreated(createDevice(), "device");
    const std::vector<std::byte> blob = harvest(first);
    destroyDevice(first);
    // The backend's kernels compile on a compiler of their own, so the blob is the header alone.
    const std::string_view text(reinterpret_cast<const char*>(blob.data()), blob.size());
    CHECK(text.starts_with("rojorhi.metal4.pipelinecache\n"));
    CHECK(std::ranges::count(text, '\n') == 5); // The five header lines.
    CHECK(text.ends_with('\n'));
    CHECK(text.find("\narchive ") == std::string_view::npos);

    std::vector<std::string> warnings;
    Device second = deviceWarnings(blob, warnings);
    CHECK(warnings.empty());
    createRender(second, loadStandard(second));
    CHECK(second.counters().pipelineCacheHits == 0);
    CHECK(second.counters().pipelineCacheMisses == 1);
    destroyDevice(second);
}

TEST_CASE("a device created with pipelineCacheData cleared returns zero bytes, which a later device takes as no cache", "[metal4]")
{
    Device first = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
    // No serializer at all, not one whose blob is withheld: a serializer would leave a gpuarchiver directory.
    CHECK(DeviceImpl::of(first).compiler->pipelineDataSetSerializer() == nullptr);
    const ShaderLibrary library = loadStandard(first);
    createRender(first, library);
    createMesh(first, library);
    createCompute(first, library);
    CHECK(DeviceImpl::of(first).unrecordedPipelineCreations.load() == 0);
    const std::vector<std::byte> blob = harvest(first);
    destroyDevice(first);
    CHECK(blob.empty());

    std::vector<std::string> warnings;
    Device second = deviceWarnings(blob, warnings);
    CHECK(warnings.empty());
    createRender(second, loadStandard(second));
    CHECK(second.counters().pipelineCacheHits == 0);
    CHECK(second.counters().pipelineCacheMisses == 1);
    destroyDevice(second);
}

TEST_CASE("a device created with pipelineCacheData cleared is served hits from a saved blob and records none", "[metal4]")
{
    const std::vector<std::byte> blob = renderBlob();
    {
        const std::lock_guard lock(gMessageMutex);
        gWarnings.clear();
    }
    setMessageCallback(collectWarning, nullptr);
    // The callback is cleared before requireCreated can throw.
    const Result<Device> made = createDevice(DeviceDesc{ .pipelineCache = blob, .pipelineCacheData = false });
    setMessageCallback(nullptr, nullptr);
    Device device = test::requireCreated(made, "device");
    {
        const std::lock_guard lock(gMessageMutex);
        CHECK(gWarnings.empty());
    }
    createRender(device, loadStandard(device));
    CHECK(device.counters().pipelineCacheHits == 1);
    CHECK(device.counters().pipelineCacheMisses == 0);
    CHECK(DeviceImpl::of(device).unrecordedPipelineCreations.load() == 0);
    CHECK(DeviceImpl::of(device).compilerPipelineCreations.load() == 0);
    const std::vector<std::byte> harvested = harvest(device);
    CHECK(harvested.empty());
    destroyDevice(device);
}

TEST_CASE("a device with pipelineCacheData cleared runs archive-hit pipelines on the GPU", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    constexpr uint32_t kEdge = 256;
    constexpr std::array<ColorTarget, 1> kTargetColor = { ColorTarget{ .format = Format::RGBA16Float } };

    const auto halfOf = [](float value) -> uint16_t {
        if (value == 0.0f)
        {
            return 0;
        }
        const auto bits = std::bit_cast<uint32_t>(value);
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const auto exponent = static_cast<uint32_t>(static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15);
        return static_cast<uint16_t>(sign | (exponent << 10) | ((bits >> 13) & 0x3FFu));
    };
    const auto halfTexel = [&](float r, float g, float b, float a) { return std::array<uint16_t, 4>{ halfOf(r), halfOf(g), halfOf(b), halfOf(a) }; };
    const auto texelAt = [&](const std::vector<std::byte>& bytes, uint32_t x, uint32_t y) {
        std::array<uint16_t, 4> texel{};
        const size_t offset = (size_t{ y } * kEdge + x) * sizeof(texel);
        REQUIRE(offset + sizeof(texel) <= bytes.size());
        std::memcpy(texel.data(), bytes.data() + offset, sizeof(texel));
        return texel;
    };
    const auto createOracles = [&](Device& device) {
        const Pipeline compute = createOracleCompute(device);
        const ShaderLibrary drawLibrary = loadOracle(device, "DrawOracle");
        const ShaderLibrary meshLibrary = loadOracle(device, "MeshOracle");
        const Pipeline draw = test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{
                    .vertex = { drawLibrary, "oracleVertexMain" },
                    .fragment = { drawLibrary, "oracleFragmentMain" },
                    .colors = kTargetColor,
                    .label = "test.drawOracle",
                }
            ),
            "draw pipeline"
        );
        const Pipeline mesh = test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{
                    .task = { meshLibrary, "oracleTaskMain" },
                    .mesh = { meshLibrary, "oracleMeshMain" },
                    .fragment = { meshLibrary, "meshFragmentMain" },
                    .colors = kTargetColor,
                    .label = "test.meshOracle",
                }
            ),
            "mesh pipeline"
        );
        return std::array<Pipeline, 3>{ compute, draw, mesh };
    };

    Device first = test::requireCreated(createDevice(), "device");
    (void)createOracles(first);
    const std::vector<std::byte> blob = harvest(first);
    destroyDevice(first);

    std::vector<std::string> warnings;
    Device second = deviceWarnings(blob, warnings, false);
    CHECK(warnings.empty());
    const auto [compute, draw, mesh] = createOracles(second);
    const Counters counters = second.counters();
    CHECK(counters.pipelinesCreated == 3);
    CHECK(counters.pipelineCacheHits == 3);
    CHECK(counters.pipelineCacheMisses == 0);
    CHECK(DeviceImpl::of(second).unrecordedPipelineCreations.load() == 0);
    CHECK(DeviceImpl::of(second).compilerPipelineCreations.load() == 0);

    const Buffer output = createOracleOutput(second);
    const DrawIndirectArgs drawRecord{ .drawId = 17, .vertexCount = 3, .instanceCount = 1, .firstVertex = 0, .firstInstance = 0 };
    const Buffer drawArgs = test::requireCreated(
        second.createBuffer(
            BufferDesc{ .size = sizeof(drawRecord), .memory = Memory::Gpu, .usage = BufferUsage::IndirectArgs, .label = "test.drawArgs" },
            std::as_bytes(std::span(&drawRecord, 1))
        ),
        "draw args buffer"
    );
    const auto createTarget = [&](std::string_view label) {
        return test::requireCreated(
            second.createTexture(
                TextureDesc{ .format = Format::RGBA16Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::RenderTarget, .label = label }
            ),
            "render target"
        );
    };
    const Texture drawTarget = createTarget("test.drawTarget");
    const Texture meshTarget = createTarget("test.meshTarget");
    const Fence fence = test::requireCreated(second.createFence(0, "test.fence"), "fence");

    second.beginFrame();
    CommandList list = second.acquireCommandList(QueueType::Graphics, "test.archiveHits");
    recordOracleDispatch(second, list, compute, output);

    constexpr Viewport kFull{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) };
    constexpr Rect2D kFullRect{ 0, 0, kEdge, kEdge };
    test::transition(list, drawTarget, Layout::Undefined, Layout::ColorAttachment);
    const std::array<ColorAttachment, 1> drawColor{ ColorAttachment{ .texture = drawTarget, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = drawColor, .area = kFullRect, .label = "test.drawPass" });
    list.setPipeline(draw);
    list.setViewport(kFull);
    list.setScissor(kFullRect);
    list.draw(3);
    list.drawIndirect(second.address(drawArgs), 1);
    list.endRenderPass();
    test::transition(list, drawTarget, Layout::ColorAttachment, Layout::CopySrc);

    test::transition(list, meshTarget, Layout::Undefined, Layout::ColorAttachment);
    const std::array<ColorAttachment, 1> meshColor{ ColorAttachment{ .texture = meshTarget, .load = LoadOp::Clear } };
    list.beginRenderPass(RenderPassDesc{ .colors = meshColor, .area = kFullRect, .label = "test.meshPass" });
    list.setPipeline(mesh);
    list.setViewport(kFull);
    list.setScissor(kFullRect);
    list.drawMeshTasks(2, 1, 1);
    list.endRenderPass();
    test::transition(list, meshTarget, Layout::ColorAttachment, Layout::CopySrc);

    list.end();
    const std::array<CommandList, 1> submitted{ list };
    const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
    second.queue(QueueType::Graphics).submit(submitted, {}, signal);
    REQUIRE(second.wait(signal[0], UINT64_MAX));

    const std::vector<std::byte> computeBytes = test::readBuffer(second, output);
    const std::vector<std::byte> drawBytes = test::readTexture(second, drawTarget, 0, 0);
    const std::vector<std::byte> meshBytes = test::readTexture(second, meshTarget, 0, 0);

    CHECK(computeBytes == expectedOracleGrid());

    const std::array<uint16_t, 4> directPixel = halfTexel(1.0f, 1.0f, 1.0f, 1.0f);
    const std::array<uint16_t, 4> indirectPixel = halfTexel(18.0f, 1.0f, 1.0f, 1.0f);
    CHECK(texelAt(drawBytes, 0, 0) == directPixel);
    CHECK(texelAt(drawBytes, 17, 0) == indirectPixel);

    const std::array<uint16_t, 4> meshPixel0 = halfTexel(1.0f, 1.0f, 0.0f, 1.0f);
    const std::array<uint16_t, 4> meshPixel1 = halfTexel(1.0f, 2.0f, 0.0f, 1.0f);
    CHECK(texelAt(meshBytes, 0, 0) == meshPixel0);
    CHECK(texelAt(meshBytes, 0, 64) == meshPixel1);

    std::vector<std::byte> expectedDraw(size_t{ kEdge } * kEdge * sizeof(directPixel), std::byte{ 0 });
    std::memcpy(expectedDraw.data(), directPixel.data(), sizeof(directPixel));
    std::memcpy(expectedDraw.data() + 17 * sizeof(indirectPixel), indirectPixel.data(), sizeof(indirectPixel));
    CHECK(drawBytes == expectedDraw);

    std::vector<std::byte> expectedMesh(size_t{ kEdge } * kEdge * sizeof(meshPixel0), std::byte{ 0 });
    std::memcpy(expectedMesh.data(), meshPixel0.data(), sizeof(meshPixel0));
    std::memcpy(expectedMesh.data() + size_t{ 64 } * kEdge * sizeof(meshPixel1), meshPixel1.data(), sizeof(meshPixel1));
    CHECK(meshBytes == expectedMesh);

    second.endFrame();
    destroyDevice(second);
}

TEST_CASE("two devices alive at once keep their own caches", "[metal4]")
{
    const std::vector<std::byte> blob = renderBlob();
    Device cached = deviceWith(blob);
    Device plain = test::requireCreated(createDevice(), "device");
    createRender(plain, loadStandard(plain));
    createRender(cached, loadStandard(cached));
    CHECK(plain.counters().pipelineCacheHits == 0);
    CHECK(cached.counters().pipelineCacheHits == 1);
    const std::vector<std::byte> fromPlain = harvest(plain);
    const std::vector<std::byte> fromCached = harvest(cached);
    destroyDevice(plain);
    destroyDevice(cached);
    for (const std::vector<std::byte>* bytes : { &fromPlain, &fromCached })
    {
        Device later = deviceWith(*bytes);
        createRender(later, loadStandard(later));
        CHECK(later.counters().pipelineCacheHits == 1);
        destroyDevice(later);
    }
}

TEST_CASE("no temporary file is left behind", "[metal4]")
{
    const std::vector<std::string> before = temporaryFiles();
    const std::vector<std::byte> blob = renderBlob();
    {
        Device device = deviceWith(blob);
        createRender(device, loadStandard(device));
        CHECK(device.counters().pipelineCacheHits == 1);
        // The archive's file lives as long as the device, because the compiler reads it at each look-up.
        CHECK(temporaryFiles().size() == before.size() + 1);
        destroyDevice(device);
    }
    {
        const auto [lines, at] = headerOf(blob);
        std::vector<std::string> recounted = lines;
        const std::span<const std::byte> archive = std::span(blob).subspan(at);
        recounted[5] = std::format("archive {}", archive.size() / 2);
        std::vector<std::string> warnings;
        Device refused = deviceWarnings(joined(recounted, archive.first(archive.size() / 2)), warnings);
        CHECK(warnings.size() == 1);
        destroyDevice(refused);
    }
    CHECK(temporaryFiles() == before);
}

TEST_CASE("counters report hits and misses as creations served or not", "[metal4]")
{
    Device device = deviceWith(renderBlob());
    const ShaderLibrary library = loadStandard(device);
    createRender(device, library);
    createRender(device, library);
    createCompute(device, library);
    const Counters counters = device.counters();
    CHECK(counters.pipelinesCreated == 3);
    CHECK(counters.pipelineCacheHits == 2);
    CHECK(counters.pipelineCacheMisses == counters.pipelinesCreated - counters.pipelineCacheHits);
    destroyDevice(device);
}

TEST_CASE("a vertex-only pipeline with no depth format compiles once and is a hit from the cache", "[metal4]")
{
    // A vertex entry that returns a value is not named on a `noposition` line, so Metal 4 compiles it with
    // rasterization on from the first try, with no refused attempt or retry.
    const auto vertexOnly = [](Device& device) {
        const ShaderLibrary library = loadStandard(device);
        (void)test::requireCreated(
            device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = kColor, .label = "test.vsOnly" }), "vertex pipeline"
        );
    };
    Device first = test::requireCreated(createDevice(), "device");
    vertexOnly(first);
    CHECK(DeviceImpl::of(first).unrecordedPipelineCreations.load() == 1);
    CHECK(DeviceImpl::of(first).compilerPipelineCreations.load() == 1);
    const std::vector<std::byte> blob = harvest(first);
    destroyDevice(first);

    for (const bool record : { false, true })
    {
        INFO((record ? "recording" : "not recording"));
        std::vector<std::string> warnings;
        Device second = deviceWarnings(blob, warnings, record);
        CHECK(warnings.empty());
        vertexOnly(second);
        CHECK(second.counters().pipelineCacheHits == 1);
        CHECK(second.counters().pipelineCacheMisses == 0);
        CHECK(DeviceImpl::of(second).unrecordedPipelineCreations.load() == 0);
        CHECK(DeviceImpl::of(second).compilerPipelineCreations.load() == (record ? 1u : 0u));
        destroyDevice(second);
    }
}

TEST_CASE("a pipeline of a void vertex entry and a depth format leaves depth as it was, served by a blob or not", "[metal4]")
{
    // The `noposition` line tells Metal 4 that `vertexMain` returns nothing, so it outputs no position; even with a
    // depth format it compiles once with rasterization off. No blob is observed to serve a void entry's pipeline
    // (Apple M4 Pro, macOS 27.3.1), so the case reports the hits and checks what must hold either way.
    REQUIRE(kMetalLibrariesBuilt);
    constexpr uint32_t kEdge = 64;
    constexpr uint32_t kVertices = 300;
    constexpr float kCleared = 0.25f;
    constexpr float kDrawn = 0.5f; // The depth of `fullscreenVertexMain`.

    struct VertexRoot
    {
        Addr output;
        uint32_t lowestVertex;
        uint32_t verticesPerInstance;
        uint32_t lowestDraw;
        uint32_t verticesPerDraw;
        uint32_t drawCount;
        uint32_t pad;
    };

    const auto createDepth = [](Device& device, std::string_view library, std::string_view entry, bool write) {
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{
                    .vertex = { loadOracle(device, library), entry },
                    .depthStencil = { .depthTest = true, .depthWrite = write, .depthCompare = CompareOp::Always },
                    .depthFormat = Format::D32Float,
                    .label = entry,
                }
            ),
            "depth pipeline"
        );
    };

    std::vector<std::byte> blob;
    {
        DeviceGuard guard{ test::requireCreated(createDevice(), "device") };
        (void)createDepth(guard.device, "AbiVertex", "vertexMain", true);
        // A second pipeline, so that the blob holds an archive whatever Metal records of the first.
        (void)createDepth(guard.device, "DrawOracle", "fullscreenVertexMain", true);
        blob = harvest(guard.device);
    }

    for (const bool served : { false, true })
    {
        for (const bool record : { false, true })
        {
            INFO((served ? "with the blob, " : "without a blob, ") << (record ? "recording" : "not recording"));
            std::vector<std::string> warnings;
            DeviceGuard guard{ deviceWarnings(served ? std::span<const std::byte>(blob) : std::span<const std::byte>{}, warnings, record) };
            Device& device = guard.device;
            CHECK(warnings.empty());
            const Pipeline storing = createDepth(device, "AbiVertex", "vertexMain", true);
            const uint64_t storingHits = device.counters().pipelineCacheHits;
            INFO("hits after the void entry's pipeline: " << storingHits);
            INFO("compiler creations: " << DeviceImpl::of(device).compilerPipelineCreations.load());
            CHECK(DeviceImpl::of(device).unrecordedPipelineCreations.load() == (record && storingHits == 0 ? 1u : 0u));
            CHECK(DeviceImpl::of(device).compilerPipelineCreations.load() == (record || storingHits == 0 ? 1u : 0u));
            // Drawn before, without writing depth, so a position left over from it would cover the target.
            const Pipeline covering = createDepth(device, "DrawOracle", "fullscreenVertexMain", false);
            const Pipeline writing = createDepth(device, "DrawOracle", "fullscreenVertexMain", true);
            CHECK((device.counters().pipelineCacheHits > 0) == served); // The blob's archive is asked.

            const std::vector<std::array<uint32_t, 4>> untouched(kVertices, kOracleUntouched);
            const Buffer output = test::requireCreated(
                device.createBuffer(
                    BufferDesc{
                        .size = untouched.size() * sizeof(untouched[0]), .memory = Memory::Gpu, .usage = BufferUsage::ShaderWrite, .label = "test.out" },
                    std::as_bytes(std::span(untouched))
                ),
                "output buffer"
            );
            std::array<Texture, 2> depths{};
            for (Texture& depth : depths)
            {
                depth = test::requireCreated(
                    device.createTexture(
                        TextureDesc{ .format = Format::D32Float, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::DepthStencil, .label = "test.depth" }
                    ),
                    "depth texture"
                );
            }
            const Fence fence = test::requireCreated(device.createFence(0, "test.fence"), "fence");
            const FrameGuard frame(device);
            CommandList list = device.acquireCommandList(QueueType::Graphics, "test.voidVertexDepth");
            // The second target is the control: a draw that does write depth changes it.
            for (size_t i = 0; i < depths.size(); ++i)
            {
                test::transition(list, depths[i], Layout::Undefined, Layout::DepthStencilWrite);
                list.beginRenderPass(
                    RenderPassDesc{ .depth = { .texture = depths[i], .load = LoadOp::Clear, .clearDepth = kCleared },
                                    .area = { 0, 0, kEdge, kEdge },
                                    .label = "test.depthPass" }
                );
                list.setPipeline(covering);
                list.setViewport(Viewport{ .width = static_cast<float>(kEdge), .height = static_cast<float>(kEdge) });
                list.setScissor(Rect2D{ 0, 0, kEdge, kEdge });
                list.draw(3);
                list.setPipeline(i == 0 ? storing : writing);
                if (i == 0)
                {
                    list.pushRoot(VertexRoot{ .output = device.address(output), .verticesPerInstance = kVertices });
                }
                list.draw(i == 0 ? kVertices : 3);
                list.endRenderPass();
                test::transition(list, depths[i], Layout::DepthStencilWrite, Layout::CopySrc);
            }
            list.end();
            const std::array<FenceValue, 1> signal{ FenceValue{ fence, 1 } };
            device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signal);
            REQUIRE(device.wait(signal[0], UINT64_MAX));

            std::vector<std::array<uint32_t, 4>> stored(kVertices);
            for (uint32_t vertex = 0; vertex < kVertices; ++vertex)
            {
                stored[vertex] = { vertex, 0, 0, 0 };
            }
            const std::vector<std::byte> outputBytes = test::readBuffer(device, output);
            CHECK(std::ranges::equal(outputBytes, std::as_bytes(std::span(stored))));
            for (size_t i = 0; i < depths.size(); ++i)
            {
                const std::vector<std::byte> bytes = test::readTexture(device, depths[i], 0, 0);
                std::vector<float> values(size_t{ kEdge } * kEdge);
                REQUIRE(bytes.size() == values.size() * sizeof(float));
                std::memcpy(values.data(), bytes.data(), bytes.size());
                const float expected = i == 0 ? kCleared : kDrawn;
                INFO((i == 0 ? "the void entry's target" : "the control's target"));
                CHECK(std::ranges::count_if(values, [expected](float value) { return value != expected; }) == 0);
            }
        }
    }
}

TEST_CASE("an archive whose file disappeared is one warning and every later pipeline a miss", "[metal4]")
{
    const std::vector<std::byte> blob = renderBlob();
    const std::vector<std::string> before = temporaryFiles();
    Device device = deviceWith(blob);
    std::vector<std::string> added;
    std::ranges::set_difference(temporaryFiles(), before, std::back_inserter(added));
    const bool oneFile = added.size() == 1;
    const bool removed = oneFile && std::filesystem::remove(userTemporaryDirectory() / added[0]);
    if (!removed)
    {
        destroyDevice(device);
    }
    REQUIRE(oneFile);
    REQUIRE(removed);

    const ShaderLibrary library = loadStandard(device);
    {
        const std::lock_guard lock(gMessageMutex);
        gWarnings.clear();
    }
    {
        const WarningScope scope;
        createRender(device, library);
        createRender(device, library);
    }
    {
        const std::lock_guard lock(gMessageMutex);
        CHECK(gWarnings.size() == 1);
    }
    const Counters counters = device.counters();
    CHECK(counters.pipelineCacheHits == 0);
    CHECK(counters.pipelineCacheMisses == 2);
    destroyDevice(device);
}

TEST_CASE("a compute pipeline returned from an archive still dispatches after the archive file disappears", "[metal4]")
{
    REQUIRE(kMetalLibrariesBuilt);
    std::vector<std::byte> blob;
    {
        DeviceGuard guard{ test::requireCreated(createDevice(), "device") };
        (void)createOracleCompute(guard.device);
        blob = harvest(guard.device);
    }

    const std::vector<std::string> before = temporaryFiles();
    {
        std::vector<std::string> warnings;
        DeviceGuard guard{ deviceWarnings(blob, warnings, false) };
        Device& device = guard.device;
        CHECK(warnings.empty());
        const Pipeline compute = createOracleCompute(device);
        const Counters counters = device.counters();
        CHECK(counters.pipelinesCreated == 1);
        CHECK(counters.pipelineCacheHits == 1);
        CHECK(counters.pipelineCacheMisses == 0);
        CHECK(DeviceImpl::of(device).unrecordedPipelineCreations.load() == 0);
        CHECK(DeviceImpl::of(device).compilerPipelineCreations.load() == 0);

        std::vector<std::string> added;
        std::ranges::set_difference(temporaryFiles(), before, std::back_inserter(added));
        const bool oneFile = added.size() == 1;
        std::error_code error;
        const bool removed = oneFile && std::filesystem::remove(userTemporaryDirectory() / added[0], error);
        REQUIRE(oneFile);
        INFO(error.message());
        REQUIRE(removed);

        checkOracleDispatch(device, compute);
    }
    CHECK(temporaryFiles() == before);
}

TEST_CASE("pipelines loaded from an archive on a non-recording device keep the new labels", "[metal4]")
{
    constexpr std::string_view kOldCompute = "test.compute.old";
    constexpr std::string_view kOldRender = "test.render.old";
    constexpr std::string_view kNewCompute = "test.compute.new";
    constexpr std::string_view kNewRender = "test.render.new";

    std::vector<std::byte> blob;
    {
        DeviceGuard guard{ test::requireCreated(createDevice(), "device") };
        const ShaderLibrary library = loadStandard(guard.device);
        createCompute(guard.device, library, kOldCompute);
        createRender(guard.device, library, kOldRender);
        blob = harvest(guard.device);
    }

    std::vector<std::string> warnings;
    DeviceGuard guard{ deviceWarnings(blob, warnings, false) };
    Device& second = guard.device;
    CHECK(warnings.empty());
    const ShaderLibrary library = loadStandard(second);
    const Pipeline compute = createCompute(second, library, kNewCompute);
    const Pipeline render = createRender(second, library, kNewRender);

    const Counters counters = second.counters();
    INFO(std::format("pipelineCacheHits = {}, pipelineCacheMisses = {}", counters.pipelineCacheHits, counters.pipelineCacheMisses));
    REQUIRE(counters.pipelineCacheHits + counters.pipelineCacheMisses == 2);

    const metal4::PipelineState& computeState = pipelineStateOf(second, compute);
    const metal4::PipelineState& renderState = pipelineStateOf(second, render);
    REQUIRE(computeState.compute != nullptr);
    REQUIRE(renderState.render != nullptr);
    std::string computeLabel;
    std::string renderLabel;
    {
        // The label getters autorelease their strings.
        const metal4::AutoreleasePool pool;
        computeLabel = metal4::toStdString(computeState.compute->label());
        renderLabel = metal4::toStdString(renderState.render->label());
    }
    CHECK(computeLabel == kNewCompute);
    CHECK(renderLabel == kNewRender);
}

TEST_CASE("createDevice removes an unlocked archive file older than a minute", "[metal4]")
{
    const StrayFile stray(false, true);
    std::vector<std::string> warnings;
    Device device = deviceWarnings({}, warnings);
    CHECK_FALSE(std::filesystem::exists(stray.path()));
    CHECK(warnings.empty());
    destroyDevice(device);
}

TEST_CASE("createDevice keeps an archive file older than a minute while a lock is held on it", "[metal4]")
{
    // The case's own descriptor holds the lock in the process that sweeps: flock locks belong to the open file description,
    // so the sweep's own open of the file still finds it held.
    const StrayFile stray(true, true);
    std::vector<std::string> warnings;
    Device device = deviceWarnings({}, warnings);
    CHECK(std::filesystem::exists(stray.path()));
    CHECK(warnings.empty());
    destroyDevice(device);
}

TEST_CASE("createDevice keeps an unlocked archive file younger than a minute", "[metal4]")
{
    const StrayFile stray(false, false);
    Device device = test::requireCreated(createDevice(), "device");
    CHECK(std::filesystem::exists(stray.path()));
    destroyDevice(device);
}

TEST_CASE("a second device's createDevice keeps the first device's archive file", "[metal4]")
{
    const std::vector<std::byte> blob = renderBlob();
    const std::vector<std::string> before = temporaryFiles();
    Device first = deviceWith(blob);
    std::vector<std::string> added;
    std::ranges::set_difference(temporaryFiles(), before, std::back_inserter(added));
    const bool oneFile = added.size() == 1;
    if (!oneFile)
    {
        destroyDevice(first);
    }
    REQUIRE(oneFile);
    const std::filesystem::path archive = userTemporaryDirectory() / added[0];
    backdate(archive);

    Device second = test::requireCreated(createDevice(), "device");
    CHECK(std::filesystem::exists(archive));
    createRender(first, loadStandard(first));
    CHECK(first.counters().pipelineCacheHits == 1);
    destroyDevice(second);
    destroyDevice(first);
    CHECK(temporaryFiles() == before);
}
