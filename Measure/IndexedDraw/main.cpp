//----------------------------------------------------------------------------------------------------------------------
/// @file main.cpp
/// @brief Parses options, runs one arm of the indexed-draw measurement and writes JSON or verifies readback.
//----------------------------------------------------------------------------------------------------------------------
#include "IndexedDraw.h"

#if defined(__APPLE__)
#include <mach/mach_time.h>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <chrono>
#endif

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace rojoRHI::measure {
#if defined(__APPLE__)
    uint64_t hostTicks()
    {
        return mach_absolute_time();
    }

    double ticksToNanoseconds(uint64_t ticks)
    {
        static const mach_timebase_info_data_t timebase = [] {
            mach_timebase_info_data_t info{};
            mach_timebase_info(&info);
            return info;
        }();
        return static_cast<double>(ticks) * timebase.numer / timebase.denom;
    }
#elif defined(_WIN32)
    uint64_t hostTicks()
    {
        LARGE_INTEGER ticks{};
        QueryPerformanceCounter(&ticks);
        return static_cast<uint64_t>(ticks.QuadPart);
    }

    double ticksToNanoseconds(uint64_t ticks)
    {
        static const double nanosecondsPerTick = [] {
            LARGE_INTEGER frequency{};
            QueryPerformanceFrequency(&frequency);
            return 1.0e9 / static_cast<double>(frequency.QuadPart);
        }();
        return static_cast<double>(ticks) * nanosecondsPerTick;
    }
#else
    uint64_t hostTicks()
    {
        return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    }

    double ticksToNanoseconds(uint64_t ticks)
    {
        using Period = std::chrono::steady_clock::period;
        return static_cast<double>(ticks) * (1.0e9 * Period::num / Period::den);
    }
#endif

    namespace {
        enum class Arm : uint8_t
        {
            RojoRHI,
            Native,
        };

        struct Options
        {
            std::optional<Arm> arm;
            RunConfig config;
            std::optional<std::string> outPath;
            bool help = false;
        };

        constexpr std::string_view backendName()
        {
#if defined(ROJORHI_MEASURE_BACKEND_METAL4)
            return "metal4";
#elif defined(ROJORHI_MEASURE_BACKEND_D3D12)
            return "d3d12";
#else
            return "unknown";
#endif
        }

        constexpr std::string_view buildMode()
        {
#ifdef NDEBUG
            return "release";
#else
            return "debug";
#endif
        }

#if defined(ROJORHI_MEASURE_BACKEND_D3D12)
        constexpr std::string_view d3d12Validation()
        {
#if defined(ROJORHI_D3D12_DEBUG_GBV)
            return "gbv";
#elif defined(ROJORHI_MEASURE_D3D12_DEBUG_LAYER)
            return "layer";
#else
            return "off";
#endif
        }
#endif

        std::optional<uint32_t> parseUint32(std::string_view text)
        {
            if (text.empty())
            {
                return std::nullopt;
            }
            uint32_t value = 0;
            const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc{} || ptr != text.data() + text.size())
            {
                return std::nullopt;
            }
            return value;
        }

        std::string escapeJson(std::string_view text)
        {
            std::string escaped;
            escaped.reserve(text.size() + 2);
            escaped.push_back('"');
            for (const unsigned char ch : text)
            {
                switch (ch)
                {
                case '"': escaped += "\\\""; break;
                case '\\': escaped += "\\\\"; break;
                case '\b': escaped += "\\b"; break;
                case '\f': escaped += "\\f"; break;
                case '\n': escaped += "\\n"; break;
                case '\r': escaped += "\\r"; break;
                case '\t': escaped += "\\t"; break;
                default:
                    if (ch < 0x20u)
                    {
                        char buf[7];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", ch);
                        escaped += buf;
                    }
                    else
                    {
                        escaped.push_back(static_cast<char>(ch));
                    }
                    break;
                }
            }
            escaped.push_back('"');
            return escaped;
        }

        double medianOf(const std::vector<double>& values)
        {
            if (values.empty())
            {
                return 0.0;
            }
            std::vector<double> sorted = values;
            std::sort(sorted.begin(), sorted.end());
            const size_t mid = sorted.size() / 2;
            if (sorted.size() % 2 == 1)
            {
                return sorted[mid];
            }
            return 0.5 * (sorted[mid - 1] + sorted[mid]);
        }

        void printUsage(FILE* stream)
        {
            std::fprintf(stream, "Usage: RojoRHIMeasureIndexedDraw --arm rojorhi|native [--k N] [--warmup W] [--frames F] [--check] [--out PATH]\n");
        }

        std::expected<Options, std::string> parseArgs(int argc, char** argv)
        {
            Options options;
            for (int i = 1; i < argc; ++i)
            {
                const std::string_view arg(argv[i]);
                if (arg == "--help" || arg == "-h")
                {
                    options.help = true;
                    return options;
                }
                if (arg == "--check")
                {
                    options.config.check = true;
                    continue;
                }
                if (arg == "--arm")
                {
                    if (i + 1 >= argc)
                    {
                        return std::unexpected(std::string("--arm requires a value (rojorhi or native)"));
                    }
                    const std::string_view value(argv[++i]);
                    if (value == "rojorhi")
                    {
                        options.arm = Arm::RojoRHI;
                    }
                    else if (value == "native")
                    {
                        options.arm = Arm::Native;
                    }
                    else
                    {
                        return std::unexpected("unknown --arm value: " + std::string(value));
                    }
                    continue;
                }
                if (arg == "--k")
                {
                    if (i + 1 >= argc)
                    {
                        return std::unexpected(std::string("--k requires a positive integer"));
                    }
                    const std::optional<uint32_t> parsed = parseUint32(argv[++i]);
                    if (!parsed || *parsed == 0)
                    {
                        return std::unexpected(std::string("--k must be an integer >= 1"));
                    }
                    options.config.k = *parsed;
                    continue;
                }
                if (arg == "--warmup")
                {
                    if (i + 1 >= argc)
                    {
                        return std::unexpected(std::string("--warmup requires a non-negative integer"));
                    }
                    const std::optional<uint32_t> parsed = parseUint32(argv[++i]);
                    if (!parsed)
                    {
                        return std::unexpected(std::string("--warmup must be an integer >= 0"));
                    }
                    options.config.warmup = *parsed;
                    continue;
                }
                if (arg == "--frames")
                {
                    if (i + 1 >= argc)
                    {
                        return std::unexpected(std::string("--frames requires a positive integer"));
                    }
                    const std::optional<uint32_t> parsed = parseUint32(argv[++i]);
                    if (!parsed || *parsed == 0)
                    {
                        return std::unexpected(std::string("--frames must be an integer >= 1"));
                    }
                    options.config.frames = *parsed;
                    continue;
                }
                if (arg == "--out")
                {
                    if (i + 1 >= argc)
                    {
                        return std::unexpected(std::string("--out requires a path"));
                    }
                    options.outPath = argv[++i];
                    continue;
                }
                return std::unexpected("unknown argument: " + std::string(arg));
            }
            if (!options.arm)
            {
                return std::unexpected(std::string("--arm is required (rojorhi or native)"));
            }
            if (!options.config.check && options.config.warmup < kFrameSlots)
            {
                return std::unexpected("--warmup must be at least " + std::to_string(kFrameSlots) + " when timing");
            }
#if defined(ROJORHI_MEASURE_BACKEND_D3D12) && defined(NDEBUG)
            if (!options.config.check && d3d12Validation() != "off")
            {
                return std::unexpected(
                    "timing requires D3D12 validation off, but this build uses " + std::string(d3d12Validation()) +
                    ". Reconfigure with --rojorhi_d3d12_debug=off or use --check"
                );
            }
#endif
            return options;
        }

        int verifyTarget(const std::vector<std::byte>& actual, uint32_t k)
        {
            if (actual.size() != kTargetBytes)
            {
                std::fprintf(stderr, "readback size mismatch: expected %llu bytes, got %zu\n", static_cast<unsigned long long>(kTargetBytes), actual.size());
                return 1;
            }
            std::vector<std::byte> expected(kTargetBytes, std::byte{ 0 });
            for (uint32_t index = 0; index < k; ++index)
            {
                const std::array<uint8_t, 4> color = drawColor(index);
                std::memcpy(expected.data() + uint64_t{ index % kTargetPixels } * 4, color.data(), 4);
            }
            for (uint32_t pixel = 0; pixel < kTargetPixels; ++pixel)
            {
                const size_t offset = static_cast<size_t>(pixel) * 4;
                if (std::memcmp(actual.data() + offset, expected.data() + offset, 4) != 0)
                {
                    const uint32_t x = pixel % kTargetSize;
                    const uint32_t y = pixel / kTargetSize;
                    std::fprintf(
                        stderr,
                        "mismatch at pixel %u (%u, %u): expected (%u, %u, %u, %u), got (%u, %u, %u, %u)\n",
                        pixel,
                        x,
                        y,
                        static_cast<unsigned>(expected[offset]),
                        static_cast<unsigned>(expected[offset + 1]),
                        static_cast<unsigned>(expected[offset + 2]),
                        static_cast<unsigned>(expected[offset + 3]),
                        static_cast<unsigned>(actual[offset]),
                        static_cast<unsigned>(actual[offset + 1]),
                        static_cast<unsigned>(actual[offset + 2]),
                        static_cast<unsigned>(actual[offset + 3])
                    );
                    return 1;
                }
            }
            std::printf("check passed\n");
            return 0;
        }

        std::string formatJson(Arm arm, const RunConfig& config, const RunOutput& output)
        {
            const std::string_view armName = arm == Arm::RojoRHI ? "rojorhi" : "native";
            const double medianNs = medianOf(output.cpuNs);
            std::ostringstream out;
            out.precision(3);
            out << std::fixed;
            out << "{\n";
            out << "  \"arm\": " << escapeJson(armName) << ",\n";
            out << "  \"backend\": " << escapeJson(backendName()) << ",\n";
            out << "  \"build\": " << escapeJson(buildMode()) << ",\n";
#if defined(ROJORHI_MEASURE_BACKEND_D3D12)
            out << "  \"d3d12Validation\": " << escapeJson(d3d12Validation()) << ",\n";
#endif
            out << "  \"gpu\": " << escapeJson(output.gpuName) << ",\n";
            out << "  \"k\": " << config.k << ",\n";
            out << "  \"warmup\": " << config.warmup << ",\n";
            out << "  \"frames\": " << config.frames << ",\n";
            out << "  \"medianNs\": " << medianNs << ",\n";
            out << "  \"cpuNs\": [";
            for (size_t i = 0; i < output.cpuNs.size(); ++i)
            {
                if (i > 0)
                {
                    out << ", ";
                }
                out << output.cpuNs[i];
            }
            out << "]\n";
            out << "}\n";
            return out.str();
        }
    } // namespace
} // namespace rojoRHI::measure

int main(int argc, char** argv)
{
    using namespace rojoRHI::measure;

    const std::expected<Options, std::string> parsed = parseArgs(argc, argv);
    if (!parsed)
    {
        std::fprintf(stderr, "error: %s\n", parsed.error().c_str());
        printUsage(stderr);
        return 1;
    }
    if (parsed->help)
    {
        printUsage(stdout);
        return 0;
    }

    std::expected<RunOutput, std::string> result;
    if (*parsed->arm == Arm::RojoRHI)
    {
        result = runRojoRHI(parsed->config);
    }
    else
    {
#if defined(ROJORHI_MEASURE_BACKEND_METAL4)
        result = runNativeMetal4(parsed->config);
#elif defined(ROJORHI_MEASURE_BACKEND_D3D12)
        result = runNativeD3D12(parsed->config);
#else
        std::fprintf(stderr, "the native arm for this backend is not written yet\n");
        return 2;
#endif
    }

    if (!result)
    {
        std::fprintf(stderr, "error: %s\n", result.error().c_str());
        return 1;
    }

    if (parsed->config.check)
    {
        return verifyTarget(result->targetBytes, parsed->config.k);
    }

    const std::string json = formatJson(*parsed->arm, parsed->config, *result);
    if (parsed->outPath)
    {
        std::ofstream file(*parsed->outPath, std::ios::binary);
        if (!file)
        {
            std::fprintf(stderr, "error: cannot open %s for writing\n", parsed->outPath->c_str());
            return 1;
        }
        file << json;
        if (!file)
        {
            std::fprintf(stderr, "error: failed writing %s\n", parsed->outPath->c_str());
            return 1;
        }
    }
    else
    {
        std::cout << json;
    }
    return 0;
}
