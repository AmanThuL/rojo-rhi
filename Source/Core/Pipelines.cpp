//----------------------------------------------------------------------------------------------------------------------
/// @file Pipelines.cpp
/// @brief Implements the checks of the shader library and pipeline rules.
//----------------------------------------------------------------------------------------------------------------------

#include "Core/Pipelines.h"

#include "Base/Assert.h"
#include "Core/DeviceCore.h"
#include "Core/Formats.h"
#include "Core/Recording.h"

#include <algorithm>
#include <array>
#include <bit>
#include <expected>
#include <format>
#include <utility>
#include <vector>

namespace rojoRHI::core {
    namespace {
        [[maybe_unused]] std::string_view waveClassesName(uint32_t classes)
        {
            switch (classes)
            {
            case kWaveBallot: return "ballot";
            case kWaveArithmetic: return "arithmetic";
            case kAllWaveClasses: return "ballot and arithmetic";
            default: return "unknown";
            }
        }

        uint32_t checkEntry(DeviceCore& core, const ShaderEntry& entry, ShaderStage stage)
        {
            if (entry.library.bits == 0)
            {
                return 0;
            }
            [[maybe_unused]] const ShaderLibraryRecord* library = core.pool<ShaderLibrary>().checked(entry.library, false);
            ROJORHI_VU(!entry.name.empty(), "VU-rojo-pipeline-0001", "the {} stage names an empty entry point", stageName(stage));
            ROJORHI_VU(
                std::ranges::any_of(library->entries, [&](const ShaderEntryRecord& e) { return e.stage == stage && e.name == entry.name; }),
                "VU-rojo-pipeline-0002",
                "the library \"{}\" holds no {} entry point named \"{}\"",
                library->label,
                stageName(stage),
                entry.name
            );
            // Whether the check of `float16` refuses the entry, a lookup only the Debug tier makes.
            [[maybe_unused]] const auto refusesHalf = [&] {
                return !core.capabilities().float16 && std::ranges::any_of(library->entries, [&](const ShaderEntryRecord& e) {
                    return e.stage == stage && e.name == entry.name && e.usesFloat16;
                });
            };
            ROJORHI_VU(
                stage == ShaderStage::Compute || !refusesHalf(),
                "VU-rojo-pipeline-0032",
                "the {} entry \"{}\" needs float16, which the device does not report",
                stageName(stage),
                entry.name
            );
            ROJORHI_VU(
                stage != ShaderStage::Compute || !refusesHalf(),
                "VU-rojo-pipeline-0033",
                "the compute entry \"{}\" needs float16, which the device does not report",
                entry.name
            );
            // The classes of wave operation the compute entry needs and the device lacks, a lookup only the Debug tier makes.
            [[maybe_unused]] const auto missingWaves = [&]() -> uint32_t {
                if (stage != ShaderStage::Compute)
                {
                    return 0;
                }
                const auto found =
                    std::ranges::find_if(library->entries, [&](const ShaderEntryRecord& e) { return e.stage == ShaderStage::Compute && e.name == entry.name; });
                return found != library->entries.end() ? (found->waveClasses & ~core.waveClasses()) : 0u;
            };
            ROJORHI_VU(
                missingWaves() == 0,
                "VU-rojo-pipeline-0034",
                "the compute entry \"{}\" needs {} wave operations, which the device lacks in compute",
                entry.name,
                waveClassesName(missingWaves())
            );
            return stageBit(stage);
        }

        // Looked up at creation in every build, so a pipeline of an entry no library holds, which only Debug checks,
        // is taken to read.
        bool entryReadsDrawId(DeviceCore& core, const ShaderEntry& entry, ShaderStage stage)
        {
            if (entry.library.bits == 0)
            {
                return false;
            }
            const ShaderLibraryRecord* library = core.pool<ShaderLibrary>().checked(entry.library, false);
            if (library == nullptr)
            {
                return true;
            }
            const auto found = std::ranges::find_if(library->entries, [&](const ShaderEntryRecord& e) { return e.stage == stage && e.name == entry.name; });
            return found == library->entries.end() || found->readsDrawId;
        }

        // Whether the library records `fact` for the vertex entry `entry` names. Only checks read it, so only the Debug tier does.
        [[maybe_unused]] bool vertexEntryHas(DeviceCore& core, const ShaderEntry& entry, bool ShaderEntryRecord::* fact)
        {
            if (entry.library.bits == 0)
            {
                return false;
            }
            const ShaderLibraryRecord* library = core.pool<ShaderLibrary>().checked(entry.library, false);
            return std::ranges::any_of(library->entries, [&](const ShaderEntryRecord& e) {
                return e.stage == ShaderStage::Vertex && e.name == entry.name && e.*fact;
            });
        }

        // Only the Debug-tier checks and the tracker read the mask of color attachments the fragment entry reads.
        [[maybe_unused]] uint32_t fragmentColorReads(DeviceCore& core, const ShaderEntry& entry)
        {
            if (entry.library.bits == 0)
            {
                return 0;
            }
            const ShaderLibraryRecord* library = core.pool<ShaderLibrary>().checked(entry.library, false);
            const auto found =
                std::ranges::find_if(library->entries, [&](const ShaderEntryRecord& e) { return e.stage == ShaderStage::Fragment && e.name == entry.name; });
            return found != library->entries.end() ? found->colorReads : 0;
        }

        // Only the check of a compute pipeline's threadgroup reads it, so only the Debug tier does. The entry is one the
        // library holds, as `checkEntry` requires.
        [[maybe_unused]] std::array<uint32_t, 3> computeGroupSize(DeviceCore& core, const ShaderEntry& entry)
        {
            const ShaderLibraryRecord* library = core.pool<ShaderLibrary>().checked(entry.library, false);
            const auto found =
                std::ranges::find_if(library->entries, [&](const ShaderEntryRecord& e) { return e.stage == ShaderStage::Compute && e.name == entry.name; });
            return found->groupSize;
        }

        void checkGroupSize([[maybe_unused]] DeviceCore& core, [[maybe_unused]] const ShaderEntry& entry)
        {
#ifndef NDEBUG
            const Limits& limits = core.capabilities().limits;
            const auto [x, y, z] = computeGroupSize(core, entry);
            ROJORHI_VU(
                x <= limits.maxGroupSize[0] && y <= limits.maxGroupSize[1] && z <= limits.maxGroupSize[2] &&
                    groupTotalWithin(x, y, z, limits.maxThreadsPerGroup),
                "VU-rojo-pipeline-0030",
                "the compute entry \"{}\" has a threadgroup of {} by {} by {}, above the limits {} by {} by {} and {} threads in total",
                entry.name,
                x,
                y,
                z,
                limits.maxGroupSize[0],
                limits.maxGroupSize[1],
                limits.maxGroupSize[2],
                limits.maxThreadsPerGroup
            );
#endif
        }

        std::expected<std::pair<std::string_view, uint32_t>, std::string> plainName(std::string_view item)
        {
            if (item.empty())
            {
                return std::unexpected("has an empty name");
            }
            return std::pair{ item, 1u };
        }

        std::expected<std::pair<std::string_view, uint32_t>, std::string> waveItem(std::string_view item)
        {
            if (item.empty())
            {
                return std::unexpected("has an empty name");
            }
            const size_t colon = item.rfind(':');
            if (colon == std::string_view::npos)
            {
                return std::unexpected(std::format("names \"{}\" without its classes", item));
            }
            const std::string_view name = item.substr(0, colon);
            if (name.empty())
            {
                return std::unexpected("has an empty name");
            }
            const std::string_view classes = item.substr(colon + 1);
            if (classes == "ballot")
            {
                return std::pair{ name, kWaveBallot };
            }
            if (classes == "arithmetic")
            {
                return std::pair{ name, kWaveArithmetic };
            }
            if (classes == "ballot,arithmetic")
            {
                return std::pair{ name, kAllWaveClasses };
            }
            return std::unexpected(std::format("gives \"{}\" the classes \"{}\", which are not `ballot`, `arithmetic` or `ballot,arithmetic`", name, classes));
        }

        // Canonical decimal integer from 1 to 15: digits only, no leading zero.
        std::optional<uint32_t> colorReadMask(std::string_view text)
        {
            if (text.empty() || text.front() == '0')
            {
                return std::nullopt;
            }
            uint32_t value = 0;
            for (const char c : text)
            {
                if (c < '0' || c > '9')
                {
                    return std::nullopt;
                }
                value = value * 10 + static_cast<uint32_t>(c - '0');
                if (value > 15)
                {
                    return std::nullopt;
                }
            }
            return value;
        }

        // Which of `entries` a header line names, `names` being what follows its first word `word`, or why the line is
        // malformed; `parse` splits each item into its entry name and nonzero value, and `refuse` says why a named entry
        // cannot stand on it.
        std::expected<std::vector<uint32_t>, std::string> namedEntries(
            std::string_view word,
            std::string_view names,
            std::span<const ShaderEntryRecord> entries,
            std::optional<std::string> (*refuse)(const ShaderEntryRecord&),
            std::expected<std::pair<std::string_view, uint32_t>, std::string> (*parse)(std::string_view) = plainName
        )
        {
            std::vector<uint32_t> values(entries.size(), 0);
            if (!names.empty() && !names.starts_with(' '))
            {
                return std::unexpected(std::format("is not `{}` followed by names, each after one space", word));
            }
            // Each item follows one space, so a space at the end, or two in a row, gives an empty item.
            for (bool more = !names.empty(); more;)
            {
                names.remove_prefix(1);
                const size_t space = names.find(' ');
                const std::string_view item = names.substr(0, space);
                more = space != std::string_view::npos;
                names = more ? names.substr(space) : std::string_view{};
                const std::expected<std::pair<std::string_view, uint32_t>, std::string> parsed = parse(item);
                if (!parsed)
                {
                    return std::unexpected(parsed.error());
                }
                const auto [name, value] = *parsed;
                const auto found = std::ranges::find_if(entries, [&](const ShaderEntryRecord& e) { return e.name == name; });
                if (found == entries.end())
                {
                    return std::unexpected(std::format("names \"{}\", which is no entry of the library", name));
                }
                if (std::optional<std::string> why = refuse(*found))
                {
                    return std::unexpected(std::move(*why));
                }
                const size_t index = static_cast<size_t>(found - entries.begin());
                if (values[index] != 0)
                {
                    return std::unexpected(std::format("names \"{}\" twice", name));
                }
                values[index] = value;
            }
            return values;
        }

        // A header line that names vertex entries: sets `fact` for each it holds and clears it for every other entry.
        std::optional<std::string> applyVertexLine(
            std::string_view word, std::string_view names, std::span<ShaderEntryRecord> entries, bool ShaderEntryRecord::* fact
        )
        {
            const std::expected<std::vector<uint32_t>, std::string> named =
                namedEntries(word, names, entries, [](const ShaderEntryRecord& entry) -> std::optional<std::string> {
                    if (entry.stage == ShaderStage::Vertex)
                    {
                        return std::nullopt;
                    }
                    return std::format("names the {} entry \"{}\", which is no vertex entry", stageName(entry.stage), entry.name);
                });
            if (!named)
            {
                return named.error();
            }
            for (size_t i = 0; i < entries.size(); ++i)
            {
                entries[i].*fact = (*named)[i] != 0;
            }
            return std::nullopt;
        }

        void checkColors([[maybe_unused]] const DeviceCore& core, [[maybe_unused]] std::span<const ColorTarget> colors, [[maybe_unused]] uint32_t samples)
        {
            ROJORHI_VU(
                colors.size() <= core.capabilities().limits.maxColorAttachments,
                "VU-rojo-pipeline-0010",
                "{} color targets exceed the limit of {}",
                colors.size(),
                core.capabilities().limits.maxColorAttachments
            );
            [[maybe_unused]] constexpr ColorWriteMask kRgb = ColorWriteMask::R | ColorWriteMask::G | ColorWriteMask::B;
            for ([[maybe_unused]] size_t i = 0; i < colors.size(); ++i)
            {
                [[maybe_unused]] const ColorTarget& target = colors[i];
                ROJORHI_VU(target.format != Format::Undefined, "VU-rojo-format-0002", "a color target has Format::Undefined");
                [[maybe_unused]] const FormatCapabilities capabilities = core.formatCapabilities(target.format);
                ROJORHI_VU(capabilities.colorAttachment, "VU-rojo-format-0003", "the device cannot use the color target format as an attachment");
                ROJORHI_VU(
                    !target.blend.enable || capabilities.blend, "VU-rojo-format-0003", "blending is enabled for a color target format that cannot blend"
                );
                ROJORHI_VU(samplesSupported(samples, capabilities), "VU-rojo-format-0003", "a color target format does not support {} samples", samples);
                ROJORHI_VU(
                    target.format != Format::RGB9E5Float || (target.writeMask & kRgb) == kRgb,
                    "VU-rojo-format-0006",
                    "color target {} has Format::RGB9E5Float with writeMask {:#x}, which must include all of R, G and B",
                    i,
                    static_cast<uint32_t>(target.writeMask)
                );
            }
        }

        void checkDepth([[maybe_unused]] const DeviceCore& core, [[maybe_unused]] const GraphicsPipelineDesc& desc)
        {
            ROJORHI_VU(!desc.depthStencil.depthWrite || desc.depthStencil.depthTest, "VU-rojo-pipeline-0007", "depthWrite is set without depthTest");
            ROJORHI_VU(
                desc.depthFormat == Format::Undefined || isDepthFormat(desc.depthFormat),
                "VU-rojo-pipeline-0011",
                "the depth format is not Undefined or a depth format"
            );
            ROJORHI_VU(
                !desc.depthStencil.depthTest || isDepthFormat(desc.depthFormat), "VU-rojo-pipeline-0011", "depthTest is set but depthFormat has no depth plane"
            );
            ROJORHI_VU(
                !desc.depthStencil.stencilTest || hasStencilPlane(desc.depthFormat),
                "VU-rojo-pipeline-0011",
                "stencilTest is set but depthFormat has no stencil plane"
            );
            if (desc.depthFormat == Format::Undefined)
            {
                return;
            }
            [[maybe_unused]] const FormatCapabilities capabilities = core.formatCapabilities(desc.depthFormat);
            ROJORHI_VU(capabilities.depthAttachment, "VU-rojo-format-0003", "the device cannot use the depth format as a depth attachment");
            ROJORHI_VU(samplesSupported(desc.samples, capabilities), "VU-rojo-format-0003", "the depth format does not support {} samples", desc.samples);
        }
    } // namespace

    std::string_view stageName(ShaderStage stage)
    {
        switch (stage)
        {
        case ShaderStage::Vertex: return "vertex";
        case ShaderStage::Fragment: return "fragment";
        case ShaderStage::Task: return "task";
        case ShaderStage::Mesh: return "mesh";
        case ShaderStage::Compute: return "compute";
        }
        return "unknown";
    }

    ShaderLibraryRecord prepareShaderLibrary([[maybe_unused]] std::span<const std::byte> blob, std::string_view label)
    {
        ROJORHI_VU(!blob.empty(), "VU-rojo-pipeline-0003", "loadShaderLibrary was given an empty blob");
        ShaderLibraryRecord record;
        record.label = resolveLabel(label, "rojorhi.shaderlibrary.unnamed");
        return record;
    }

    std::optional<std::string> applyDrawIdLine(std::string_view names, std::span<ShaderEntryRecord> entries)
    {
        const std::expected<std::vector<uint32_t>, std::string> named =
            namedEntries("drawid", names, entries, [](const ShaderEntryRecord& entry) -> std::optional<std::string> {
                if (entry.stage != ShaderStage::Fragment && entry.stage != ShaderStage::Compute)
                {
                    return std::nullopt;
                }
                return std::format("names the {} entry \"{}\", which cannot read the draw identifier", stageName(entry.stage), entry.name);
            });
        if (!named)
        {
            return named.error();
        }
        for (size_t i = 0; i < entries.size(); ++i)
        {
            entries[i].readsDrawId = (*named)[i] != 0;
        }
        return std::nullopt;
    }

    std::optional<std::string> applyVertexWritesLine(std::string_view names, std::span<ShaderEntryRecord> entries)
    {
        return applyVertexLine("vertexwrites", names, entries, &ShaderEntryRecord::vertexWrites);
    }

    std::optional<std::string> applyPointSizeLine(std::string_view names, std::span<ShaderEntryRecord> entries)
    {
        return applyVertexLine("pointsize", names, entries, &ShaderEntryRecord::writesPointSize);
    }

    std::optional<std::string> applyFloat16Line(std::string_view names, std::span<ShaderEntryRecord> entries)
    {
        const std::expected<std::vector<uint32_t>, std::string> named =
            namedEntries("float16", names, entries, [](const ShaderEntryRecord&) -> std::optional<std::string> { return std::nullopt; });
        if (!named)
        {
            return named.error();
        }
        for (size_t i = 0; i < entries.size(); ++i)
        {
            entries[i].usesFloat16 = (*named)[i] != 0;
        }
        return std::nullopt;
    }

    std::optional<std::string> applyWavesLine(std::string_view items, std::span<ShaderEntryRecord> entries)
    {
        const std::expected<std::vector<uint32_t>, std::string> named = namedEntries(
            "waves",
            items,
            entries,
            [](const ShaderEntryRecord& entry) -> std::optional<std::string> {
                if (entry.stage == ShaderStage::Compute)
                {
                    return std::nullopt;
                }
                return std::format("names the {} entry \"{}\", which is no compute entry", stageName(entry.stage), entry.name);
            },
            waveItem
        );
        if (!named)
        {
            return named.error();
        }
        for (size_t i = 0; i < entries.size(); ++i)
        {
            entries[i].waveClasses = (*named)[i];
        }
        return std::nullopt;
    }

    std::optional<std::string> applyColorReadsLine(std::string_view rest, std::span<ShaderEntryRecord> entries)
    {
        if (!rest.starts_with(' '))
        {
            return std::string("is not `colorreads <name> <mask>`");
        }
        rest.remove_prefix(1);
        const size_t space = rest.find(' ');
        if (space == std::string_view::npos)
        {
            return std::string("is not `colorreads <name> <mask>`");
        }
        const std::string_view name = rest.substr(0, space);
        if (name.empty())
        {
            return std::string("has an empty name");
        }
        const std::string_view maskText = rest.substr(space + 1);
        const std::optional<uint32_t> mask = colorReadMask(maskText);
        if (!mask)
        {
            return std::format("gives \"{}\" the mask \"{}\", which is not a canonical number from 1 to 15", name, maskText);
        }
        const auto found = std::ranges::find_if(entries, [&](const ShaderEntryRecord& e) { return e.name == name; });
        if (found == entries.end())
        {
            return std::format("names \"{}\", which is no entry of the library", name);
        }
        if (found->stage != ShaderStage::Fragment)
        {
            return std::format("names the {} entry \"{}\", which is no fragment entry", stageName(found->stage), name);
        }
        if (found->colorReads != 0)
        {
            return std::format("names \"{}\" twice", name);
        }
        found->colorReads = *mask;
        return std::nullopt;
    }

    PipelineRecord prepareGraphicsPipeline(DeviceCore& core, const GraphicsPipelineDesc& desc)
    {
        const ScopedNanoseconds timer(core.counts().pipelineCompileNanoseconds);
        PipelineRecord record;
        record.label = resolveLabel(desc.label, "rojorhi.pipeline.unnamed");
        record.kind = PipelineKind::Graphics;
        ROJORHI_VU(
            (desc.vertex.library.bits != 0) != (desc.mesh.library.bits != 0),
            "VU-rojo-pipeline-0008",
            "a graphics pipeline needs exactly one of vertex and mesh"
        );
        ROJORHI_VU(desc.task.library.bits == 0 || desc.mesh.library.bits != 0, "VU-rojo-pipeline-0009", "a task entry is present without a mesh entry");
        ROJORHI_VU(
            desc.mesh.library.bits == 0 || core.capabilities().meshTasks, "VU-rojo-pipeline-0027", "a mesh entry is given but the device reports no meshTasks"
        );
        ROJORHI_VU(
            desc.raster.fill != FillMode::Wireframe || core.capabilities().wireframe,
            "VU-rojo-pipeline-0028",
            "wireframe fill is requested but the device reports none"
        );
        record.stages |= checkEntry(core, desc.vertex, ShaderStage::Vertex);
        record.stages |= checkEntry(core, desc.task, ShaderStage::Task);
        record.stages |= checkEntry(core, desc.mesh, ShaderStage::Mesh);
        record.stages |= checkEntry(core, desc.fragment, ShaderStage::Fragment);
#ifndef NDEBUG
        record.colorReads = fragmentColorReads(core, desc.fragment);
        ROJORHI_VU(
            record.colorReads == 0 || core.capabilities().colorAttachmentRead,
            "VU-rojo-pipeline-0035",
            "the fragment entry \"{}\" reads a color attachment, but the device reports no colorAttachmentRead",
            desc.fragment.name
        );
#endif
        ROJORHI_VU(
            core.capabilities().vertexStageWrites || !vertexEntryHas(core, desc.vertex, &ShaderEntryRecord::vertexWrites),
            "VU-rojo-pipeline-0029",
            "the vertex entry \"{}\" writes memory or uses a Storage view, but the device reports no vertexStageWrites",
            desc.vertex.name
        );
        // A mesh pipeline, which has no vertex entry, ignores the class.
        ROJORHI_VU(
            !core.requiresPointSizeWrite() || desc.primitive != PrimitiveClass::Point || desc.vertex.library.bits == 0 ||
                vertexEntryHas(core, desc.vertex, &ShaderEntryRecord::writesPointSize),
            "VU-rojo-pipeline-0031",
            "the vertex entry \"{}\" of a Point pipeline writes no point size, which Vulkan on the Android floor requires",
            desc.vertex.name
        );
        // A task and mesh pipeline reads when either entry is named.
        record.meshReadsDrawId = entryReadsDrawId(core, desc.mesh, ShaderStage::Mesh);
        record.readsDrawId =
            entryReadsDrawId(core, desc.vertex, ShaderStage::Vertex) || entryReadsDrawId(core, desc.task, ShaderStage::Task) || record.meshReadsDrawId;
        ROJORHI_VU(
            !desc.raster.conservative || core.capabilities().conservativeRaster,
            "VU-rojo-pipeline-0006",
            "conservative rasterization is requested but the device reports none"
        );
        ROJORHI_VU(
            !desc.raster.conservative || desc.mesh.library.bits != 0 || desc.primitive == PrimitiveClass::Triangle,
            "VU-rojo-pipeline-0026",
            "conservative rasterization is requested for a vertex pipeline whose primitive class is not Triangle"
        );
        checkColors(core, desc.colors, desc.samples);
#ifndef NDEBUG
        for (uint32_t mask = record.colorReads; mask != 0; mask &= mask - 1)
        {
            const uint32_t index = static_cast<uint32_t>(std::countr_zero(mask));
            ROJORHI_VU(
                index < desc.colors.size() && !isUnsignedInteger(desc.colors[index].format),
                "VU-rojo-pipeline-0036",
                "the fragment entry \"{}\" reads color attachment {}, which is absent or not of a float-class format",
                desc.fragment.name,
                index
            );
            ROJORHI_VU(
                desc.colors[index].writeMask == ColorWriteMask::None,
                "VU-rojo-pipeline-0037",
                "the fragment entry \"{}\" reads color attachment {}, whose writeMask is {:#x} instead of None",
                desc.fragment.name,
                index,
                static_cast<uint32_t>(desc.colors[index].writeMask)
            );
        }
#endif
        checkDepth(core, desc);
        record.primitive = desc.primitive;
        record.colors.reserve(desc.colors.size());
        for (const ColorTarget& target : desc.colors)
        {
            const uint32_t bit = uint32_t{ 1 } << record.colors.size();
            record.blendMask |= target.blend.enable ? bit : 0;
#ifndef NDEBUG
            record.colorWrites |= target.writeMask != ColorWriteMask::None ? bit : 0;
#endif
            record.colors.push_back(target.format);
        }
        const DepthStencilState& stencil = desc.depthStencil;
        record.depthWrite = stencil.depthWrite;
        // Stencil operations do nothing with the stencil test off (chapter 07), and change no bit with a zero write mask, so
        // only a tested stencil with a write mask can write.
        record.stencilWrite = stencil.stencilTest && stencil.stencilWriteMask != 0 &&
                              (stencil.front.fail != StencilOp::Keep || stencil.front.depthFail != StencilOp::Keep || stencil.front.pass != StencilOp::Keep ||
                               stencil.back.fail != StencilOp::Keep || stencil.back.depthFail != StencilOp::Keep || stencil.back.pass != StencilOp::Keep);
        record.depthFormat = desc.depthFormat;
        record.samples = desc.samples;
        record.depthBias = desc.raster.depthBias;
        return record;
    }

    PipelineRecord prepareComputePipeline(DeviceCore& core, const ComputePipelineDesc& desc)
    {
        const ScopedNanoseconds timer(core.counts().pipelineCompileNanoseconds);
        PipelineRecord record;
        record.label = resolveLabel(desc.label, "rojorhi.pipeline.unnamed");
        record.kind = PipelineKind::Compute;
        ROJORHI_VU(desc.compute.library.bits != 0, "VU-rojo-pipeline-0013", "a compute pipeline has no compute entry");
        record.stages = checkEntry(core, desc.compute, ShaderStage::Compute);
        checkGroupSize(core, desc.compute);
        return record;
    }
} // namespace rojoRHI::core
