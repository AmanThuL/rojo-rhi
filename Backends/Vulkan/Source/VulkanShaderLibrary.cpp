//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanShaderLibrary.cpp
/// @brief Implements the Vulkan form of the RojoRHI shader library container and the retirement of its shader modules.
//----------------------------------------------------------------------------------------------------------------------

#include "VulkanShaderLibrary.h"

#include "Core/Pipelines.h"
#include "VulkanDevice.h"

#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace rojoRHI::vulkan {
    namespace {
        constexpr uint32_t kSpirvMagic = 0x07230203;
        constexpr size_t kHeaderWords = 5; // The magic, the version, the generator, the bound and the schema.
        constexpr uint32_t kOpEntryPoint = 15;

        // The execution model of each stage word (SPIR-V 1.6, `ExecutionModel`).
        uint32_t executionModel(core::ShaderStage stage)
        {
            switch (stage)
            {
            case core::ShaderStage::Vertex: return 0;
            case core::ShaderStage::Fragment: return 4;
            case core::ShaderStage::Compute: return 5;
            case core::ShaderStage::Task: return 5364;
            case core::ShaderStage::Mesh: return 5365;
            }
            return UINT32_MAX;
        }

        std::string modelName(uint32_t model)
        {
            switch (model)
            {
            case 0: return "Vertex";
            case 4: return "Fragment";
            case 5: return "GLCompute";
            case 5364: return "TaskEXT";
            case 5365: return "MeshEXT";
            default: return std::format("execution model {}", model);
            }
        }

        uint32_t wordAt(std::span<const std::byte> code, size_t word)
        {
            uint32_t value = 0;
            std::memcpy(&value, code.data() + word * 4, sizeof(value));
            return value;
        }

        // A literal string is the bytes of its words up to the first NUL, which ends it within them.
        std::optional<std::string_view> literalAt(std::span<const std::byte> code, size_t first, size_t end)
        {
            const auto* text = reinterpret_cast<const char*>(code.data() + first * 4);
            const size_t bytes = (end - first) * 4;
            const size_t length = std::string_view(text, bytes).find('\0');
            if (length == std::string_view::npos)
            {
                return std::nullopt;
            }
            return std::string_view(text, length);
        }

        // Each instruction's first word holds its word count above its opcode; the walk reads no word past the module.
        std::optional<std::string> checkSpirv(const core::LibraryEntry& entry)
        {
            const std::span<const std::byte> code = entry.code;
            if (code.size() % 4 != 0)
            {
                return std::format("gives \"{}\" {} bytes, which is not a whole number of SPIR-V words", entry.name, code.size());
            }
            const size_t words = code.size() / 4;
            if (words < kHeaderWords || wordAt(code, 0) != kSpirvMagic)
            {
                return std::format("gives \"{}\" bytes that do not start with SPIR-V's magic number, 03 02 23 07", entry.name);
            }
            uint32_t entryPoints = 0;
            uint32_t model = 0;
            std::string name;
            for (size_t at = kHeaderWords; at < words;)
            {
                const uint32_t first = wordAt(code, at);
                const size_t count = first >> 16;
                if (count == 0 || count > words - at)
                {
                    return std::format("gives \"{}\" a SPIR-V module whose instruction at word {} runs past its end", entry.name, at);
                }
                if ((first & 0xFFFF) == kOpEntryPoint)
                {
                    // The execution model, the entry point's id, then its name.
                    const std::optional<std::string_view> literal = count > 3 ? literalAt(code, at + 3, at + count) : std::nullopt;
                    if (!literal)
                    {
                        return std::format("gives \"{}\" a SPIR-V module whose OpEntryPoint at word {} has no name", entry.name, at);
                    }
                    ++entryPoints;
                    model = wordAt(code, at + 1);
                    name = *literal;
                }
                at += count;
            }
            if (entryPoints != 1)
            {
                return std::format("gives \"{}\" a SPIR-V module of {} entry points, not one", entry.name, entryPoints);
            }
            if (name != entry.name || model != executionModel(entry.stage))
            {
                return std::format(
                    "gives \"{}\" a SPIR-V module whose entry point is \"{}\" of {}, not \"{}\" of {}",
                    entry.name,
                    name,
                    modelName(model),
                    entry.name,
                    modelName(executionModel(entry.stage))
                );
            }
            return std::nullopt;
        }

        constexpr core::LibraryFormat kLibraryFormat{
            .magic = kLibraryMagic, .backend = "Vulkan", .payload = "spirv", .requiresDrawId = true, .checkEntry = checkSpirv
        };
    } // namespace

    Result<core::LibraryHeader> parseShaderLibrary(std::span<const std::byte> blob)
    {
        return core::parseShaderLibrary(blob, kLibraryFormat);
    }

    void retireShaderLibrary(void* context, core::ShaderLibraryRecord& record)
    {
        auto* payload = static_cast<LibraryPayload*>(record.native);
        if (payload == nullptr)
        {
            return;
        }
        DeviceImpl& impl = *static_cast<DeviceImpl*>(context);
        for (const VkShaderModule module : payload->modules)
        {
            impl.vkd.vkDestroyShaderModule(impl.device, module, nullptr);
        }
        // The core counts the library's release once; each module past the first is one more native call.
        if (payload->modules.size() > 1)
        {
            core::DeviceCounts::add(impl.core.counts().nativeCreateCalls, payload->modules.size() - 1);
        }
        delete payload;
        record.native = nullptr;
    }
} // namespace rojoRHI::vulkan
