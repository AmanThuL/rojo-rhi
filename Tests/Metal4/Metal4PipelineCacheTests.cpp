//----------------------------------------------------------------------------------------------------------------------
/// @file Metal4PipelineCacheTests.cpp
/// @brief Tests the Metal 4 pipeline cache: blobs carried between devices, hits and misses, refused blobs and temporary files.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "Metal4Device.h"
#include "Support/Backend.h"
#include "Support/RequireCreated.h"

#include <catch2/catch_test_macros.hpp>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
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

    ShaderLibrary loadStandard(Device& device)
    {
        return test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
    }

    Pipeline createRender(Device& device, ShaderLibrary library)
    {
        return test::requireCreated(
            device.createPipeline(
                GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .fragment = { library, "fsMain" }, .colors = kColor, .label = "test.render" }
            ),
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

    Pipeline createCompute(Device& device, ShaderLibrary library)
    {
        return test::requireCreated(
            device.createPipeline(ComputePipelineDesc{ .compute = { library, "csMain" }, .label = "test.compute" }), "compute pipeline"
        );
    }

    std::vector<std::byte> harvest(Device& device)
    {
        return test::requireCreated(device.pipelineCacheData(), "pipeline cache data");
    }

    Device deviceWith(std::span<const std::byte> blob)
    {
        return test::requireCreated(createDevice(DeviceDesc{ .pipelineCache = blob }), "device");
    }

    Device deviceWarnings(std::span<const std::byte> blob, std::vector<std::string>& warnings)
    {
        {
            const std::lock_guard lock(gMessageMutex);
            gWarnings.clear();
        }
        setMessageCallback(collectWarning, nullptr);
        // The callback is cleared before requireCreated can throw.
        const Result<Device> created = createDevice(DeviceDesc{ .pipelineCache = blob });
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
    createMesh(first, library);
    createCompute(first, library);
    const Counters created = first.counters();
    CHECK(created.pipelineCacheHits == 0);
    CHECK(created.pipelineCacheMisses == 3);
    const std::vector<std::byte> blob = harvest(first);
    destroyDevice(first);

    std::vector<std::string> warnings;
    Device second = deviceWarnings(blob, warnings);
    CHECK(warnings.empty());
    const ShaderLibrary again = loadStandard(second);
    createRender(second, again);
    createMesh(second, again);
    createCompute(second, again);
    const Counters counters = second.counters();
    CHECK(counters.pipelinesCreated == 3);
    CHECK(counters.pipelineCacheHits == 3);
    CHECK(counters.pipelineCacheMisses == 0);
    destroyDevice(second);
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
    Device first = test::requireCreated(createDevice(), "device");
    const ShaderLibrary library = loadStandard(first);
    createRender(first, library);
    const std::vector<std::byte> early = harvest(first);
    createCompute(first, library);
    const std::vector<std::byte> late = harvest(first);
    // A harvest with no pipeline created since the last still covers both.
    const std::vector<std::byte> idle = harvest(first);
    destroyDevice(first);

    // The idle harvest is the late blob again, with one archive section for each serialization.
    CHECK(idle == late);
    const size_t earlyLines = archiveLines(early);
    const size_t lateLines = archiveLines(late);
    CHECK(earlyLines == 1);
    CHECK(lateLines == 2);

    // The first blob holds the render pipeline alone.
    Device second = deviceWith(early);
    const ShaderLibrary again = loadStandard(second);
    createRender(second, again);
    createCompute(second, again);
    CHECK(second.counters().pipelineCacheHits == 1);
    CHECK(second.counters().pipelineCacheMisses == 1);
    destroyDevice(second);

    // The later ones hold both, though the first serialization came between them.
    for (const std::vector<std::byte>* bytes : { &late, &idle })
    {
        std::vector<std::string> warnings;
        Device third = deviceWarnings(*bytes, warnings);
        CHECK(warnings.empty());
        const ShaderLibrary last = loadStandard(third);
        createRender(third, last);
        createCompute(third, last);
        CHECK(third.counters().pipelineCacheHits == 2);
        CHECK(third.counters().pipelineCacheMisses == 0);
        destroyDevice(third);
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
    createRender(first, loadStandard(first));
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
    const std::vector<std::byte> harvested = harvest(device);
    CHECK(harvested.empty());
    destroyDevice(device);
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

TEST_CASE("a pipeline compiled again with rasterization the other way is a hit", "[metal4]")
{
    // A vertex entry that returns a position with nothing to rasterize is refused without rasterization and compiled again
    // with it, so the hit is the second compile's.
    const auto vertexOnly = [](Device& device) {
        const ShaderLibrary library = loadStandard(device);
        (void)test::requireCreated(
            device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .colors = kColor, .label = "test.vsOnly" }), "vertex pipeline"
        );
    };
    Device first = test::requireCreated(createDevice(), "device");
    vertexOnly(first);
    const std::vector<std::byte> blob = harvest(first);
    destroyDevice(first);

    Device second = deviceWith(blob);
    vertexOnly(second);
    CHECK(second.counters().pipelineCacheHits == 1);
    CHECK(second.counters().pipelineCacheMisses == 0);
    destroyDevice(second);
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
