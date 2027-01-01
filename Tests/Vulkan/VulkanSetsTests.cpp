//----------------------------------------------------------------------------------------------------------------------
/// @file VulkanSetsTests.cpp
/// @brief Tests a `sets` build on the device: its global descriptor set, push constants, refusals, placement and points.
//----------------------------------------------------------------------------------------------------------------------
#include <rojoRHI/RHI.h>

#include "AbiExamples.h"
#include "Support/Backend.h"
#include "Support/Conformance.h"
#include "Support/Death.h"
#include "Support/GpuKit.h"
#include "Support/MessageScope.h"
#include "Support/PassKit.h"
#include "Support/RequireCreated.h"
#include "Support/Vulkan/NativeGraphicsQueue.h"
#include "VulkanDevice.h"
#include "VulkanPipelines.h"
#include "VulkanRecording.h"
#include "VulkanResources.h"
#include "VulkanSets.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#if defined(_WIN32)
#include <psapi.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <future>
#include <latch>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace rojoRHI;
using Catch::Matchers::ContainsSubstring;

namespace {
    using Float4 = std::array<float, 4>;

    // Collects the errors of the whole process while it lives. Declare it before the device, so it also hears the
    // device's destruction. A validation error is printed and then ends the process, so it never reaches the check.
    class Errors
    {
      public:
        Errors() : m_scope(&collect, this)
        {
        }

        Errors(const Errors&) = delete;
        Errors& operator=(const Errors&) = delete;

        std::vector<std::string> messages()
        {
            const std::lock_guard lock(m_mutex);
            return m_messages;
        }

      private:
        static void collect(MessageSeverity severity, std::string_view message, void* user)
        {
            if (severity != MessageSeverity::Error)
            {
                return;
            }
            Errors& errors = *static_cast<Errors*>(user);
            const std::lock_guard lock(errors.m_mutex);
            errors.m_messages.emplace_back(message);
        }

        std::mutex m_mutex;
        std::vector<std::string> m_messages;
        // Declared last so the scope detaches and waits for in-flight calls before the state above is destroyed.
        test::MessageScope m_scope;
    };

    void checkNone(Errors& errors)
    {
        for (const std::string& message : errors.messages())
        {
            FAIL_CHECK(message);
        }
    }

    ShaderLibrary loadLibrary(Device device, std::string_view name)
    {
        const std::vector<std::byte> blob = test::shaderLibraryFile(name);
        return test::requireCreated(device.loadShaderLibrary(blob, name), "shader library");
    }

    Pipeline computeOf(Device device, std::string_view library, std::string_view entry)
    {
        const ComputePipelineDesc desc{ .compute = { loadLibrary(device, library), entry }, .label = "test.compute" };
        return test::requireCreated(device.createPipeline(desc), "pipeline");
    }

    template<typename T> std::span<const std::byte> bytesOf(const T& value)
    {
        return std::as_bytes(std::span(&value, 1));
    }

    template<typename T> T valueAt(const std::vector<std::byte>& bytes, size_t offset)
    {
        T value;
        REQUIRE(offset + sizeof(value) <= bytes.size());
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    }

    // Pushes `substitute` where a list pushes its root address, while it lives.
    class SubstituteRoot
    {
      public:
        SubstituteRoot(Device device, VkDeviceAddress substitute) : m_entry(DeviceImpl::of(device).vkd.vkCmdPushConstants)
        {
            s_native = m_entry;
            s_substitute = substitute;
            s_substitutions = 0;
            m_entry = push;
        }

        ~SubstituteRoot()
        {
            m_entry = s_native;
        }

        SubstituteRoot(const SubstituteRoot&) = delete;
        SubstituteRoot& operator=(const SubstituteRoot&) = delete;

        static uint32_t substitutions()
        {
            return s_substitutions;
        }

      private:
        static VKAPI_ATTR void VKAPI_CALL
        push(VkCommandBuffer commands, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void* values) noexcept
        {
            std::array<std::byte, vulkan::kPushBytes> bytes{};
            std::memcpy(bytes.data(), values, size);
            if (offset == vulkan::kPushRootOffset && size >= sizeof(s_substitute))
            {
                std::memcpy(bytes.data(), &s_substitute, sizeof(s_substitute));
                ++s_substitutions;
            }
            s_native(commands, layout, stages, offset, size, bytes.data());
        }

        static inline PFN_vkCmdPushConstants s_native = nullptr;
        static inline VkDeviceAddress s_substitute = 0;
        static inline uint32_t s_substitutions = 0;
        PFN_vkCmdPushConstants& m_entry;
    };

    enum class GlobalSetCall : uint8_t
    {
        SetLayout,
        Pool,
        Set,
        PipelineLayout,
        ColorReadSetLayout,
        ColorReadPipelineLayout,
    };

    template<typename Handle> Handle poisonHandle(uintptr_t value)
    {
        if constexpr (std::is_pointer_v<Handle>)
        {
            return reinterpret_cast<Handle>(value);
        }
        else
        {
            return static_cast<Handle>(value);
        }
    }

    // Fails one chosen call of `createGlobalSet` while writing a non-null sentinel into its output handle, and checks
    // that `destroyGlobalSet` never receives a sentinel.
    class GlobalSetFailureProbe
    {
      public:
        GlobalSetFailureProbe(DeviceImpl& impl, GlobalSetCall target) : m_impl(impl)
        {
            s_target = target;
            s_setLayoutCalls = 0;
            s_pipelineLayoutCalls = 0;
            s_poisonHit = false;
            s_sawPoisonDestroy = false;
            s_createSetLayout = impl.vkd.vkCreateDescriptorSetLayout;
            s_createPool = impl.vkd.vkCreateDescriptorPool;
            s_allocateSets = impl.vkd.vkAllocateDescriptorSets;
            s_createPipelineLayout = impl.vkd.vkCreatePipelineLayout;
            s_destroySetLayout = impl.vkd.vkDestroyDescriptorSetLayout;
            s_destroyPool = impl.vkd.vkDestroyDescriptorPool;
            s_destroyPipelineLayout = impl.vkd.vkDestroyPipelineLayout;
            impl.vkd.vkCreateDescriptorSetLayout = &createSetLayout;
            impl.vkd.vkCreateDescriptorPool = &createPool;
            impl.vkd.vkAllocateDescriptorSets = &allocateSets;
            impl.vkd.vkCreatePipelineLayout = &createPipelineLayout;
            impl.vkd.vkDestroyDescriptorSetLayout = &destroySetLayout;
            impl.vkd.vkDestroyDescriptorPool = &destroyPool;
            impl.vkd.vkDestroyPipelineLayout = &destroyPipelineLayout;
        }

        ~GlobalSetFailureProbe()
        {
            m_impl.vkd.vkCreateDescriptorSetLayout = s_createSetLayout;
            m_impl.vkd.vkCreateDescriptorPool = s_createPool;
            m_impl.vkd.vkAllocateDescriptorSets = s_allocateSets;
            m_impl.vkd.vkCreatePipelineLayout = s_createPipelineLayout;
            m_impl.vkd.vkDestroyDescriptorSetLayout = s_destroySetLayout;
            m_impl.vkd.vkDestroyDescriptorPool = s_destroyPool;
            m_impl.vkd.vkDestroyPipelineLayout = s_destroyPipelineLayout;
        }

        GlobalSetFailureProbe(const GlobalSetFailureProbe&) = delete;
        GlobalSetFailureProbe& operator=(const GlobalSetFailureProbe&) = delete;

        bool poisonHit() const
        {
            return s_poisonHit;
        }

        bool sawPoisonDestroy() const
        {
            return s_sawPoisonDestroy;
        }

      private:
        static constexpr uintptr_t kPoisonSetLayout = 0xDEAD1;
        static constexpr uintptr_t kPoisonPool = 0xDEAD2;
        static constexpr uintptr_t kPoisonSet = 0xDEAD3;
        static constexpr uintptr_t kPoisonPipelineLayout = 0xDEAD4;
        static constexpr uintptr_t kPoisonColorReadSetLayout = 0xDEAD5;
        static constexpr uintptr_t kPoisonColorReadPipelineLayout = 0xDEAD6;

        static VKAPI_ATTR VkResult VKAPI_CALL createSetLayout(
            VkDevice device, const VkDescriptorSetLayoutCreateInfo* info, const VkAllocationCallbacks* allocator, VkDescriptorSetLayout* out
        ) noexcept
        {
            const uint32_t call = ++s_setLayoutCalls;
            if ((call == 1 && s_target == GlobalSetCall::SetLayout) || (call == 2 && s_target == GlobalSetCall::ColorReadSetLayout))
            {
                *out = poisonHandle<VkDescriptorSetLayout>(call == 1 ? kPoisonSetLayout : kPoisonColorReadSetLayout);
                s_poisonHit = true;
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            return s_createSetLayout(device, info, allocator, out);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        createPool(VkDevice device, const VkDescriptorPoolCreateInfo* info, const VkAllocationCallbacks* allocator, VkDescriptorPool* out) noexcept
        {
            if (s_target == GlobalSetCall::Pool)
            {
                *out = poisonHandle<VkDescriptorPool>(kPoisonPool);
                s_poisonHit = true;
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            return s_createPool(device, info, allocator, out);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL allocateSets(VkDevice device, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* out) noexcept
        {
            if (s_target == GlobalSetCall::Set)
            {
                out[0] = poisonHandle<VkDescriptorSet>(kPoisonSet);
                s_poisonHit = true;
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            return s_allocateSets(device, info, out);
        }

        static VKAPI_ATTR VkResult VKAPI_CALL
        createPipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo* info, const VkAllocationCallbacks* allocator, VkPipelineLayout* out) noexcept
        {
            const uint32_t call = ++s_pipelineLayoutCalls;
            if ((call == 1 && s_target == GlobalSetCall::PipelineLayout) || (call == 2 && s_target == GlobalSetCall::ColorReadPipelineLayout))
            {
                *out = poisonHandle<VkPipelineLayout>(call == 1 ? kPoisonPipelineLayout : kPoisonColorReadPipelineLayout);
                s_poisonHit = true;
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            return s_createPipelineLayout(device, info, allocator, out);
        }

        static VKAPI_ATTR void VKAPI_CALL destroySetLayout(VkDevice device, VkDescriptorSetLayout handle, const VkAllocationCallbacks* allocator) noexcept
        {
            if (handle == poisonHandle<VkDescriptorSetLayout>(kPoisonSetLayout) || handle == poisonHandle<VkDescriptorSetLayout>(kPoisonColorReadSetLayout))
            {
                s_sawPoisonDestroy = true;
                return;
            }
            s_destroySetLayout(device, handle, allocator);
        }

        static VKAPI_ATTR void VKAPI_CALL destroyPool(VkDevice device, VkDescriptorPool handle, const VkAllocationCallbacks* allocator) noexcept
        {
            if (handle == poisonHandle<VkDescriptorPool>(kPoisonPool))
            {
                s_sawPoisonDestroy = true;
                return;
            }
            s_destroyPool(device, handle, allocator);
        }

        static VKAPI_ATTR void VKAPI_CALL destroyPipelineLayout(VkDevice device, VkPipelineLayout handle, const VkAllocationCallbacks* allocator) noexcept
        {
            if (handle == poisonHandle<VkPipelineLayout>(kPoisonPipelineLayout) || handle == poisonHandle<VkPipelineLayout>(kPoisonColorReadPipelineLayout))
            {
                s_sawPoisonDestroy = true;
                return;
            }
            s_destroyPipelineLayout(device, handle, allocator);
        }

        DeviceImpl& m_impl;
        static inline GlobalSetCall s_target = GlobalSetCall::SetLayout;
        static inline uint32_t s_setLayoutCalls = 0;
        static inline uint32_t s_pipelineLayoutCalls = 0;
        static inline bool s_poisonHit = false;
        static inline bool s_sawPoisonDestroy = false;
        static inline PFN_vkCreateDescriptorSetLayout s_createSetLayout = nullptr;
        static inline PFN_vkCreateDescriptorPool s_createPool = nullptr;
        static inline PFN_vkAllocateDescriptorSets s_allocateSets = nullptr;
        static inline PFN_vkCreatePipelineLayout s_createPipelineLayout = nullptr;
        static inline PFN_vkDestroyDescriptorSetLayout s_destroySetLayout = nullptr;
        static inline PFN_vkDestroyDescriptorPool s_destroyPool = nullptr;
        static inline PFN_vkDestroyPipelineLayout s_destroyPipelineLayout = nullptr;
    };

    // The four texels of a 2x2 RGBA16Float texture in row order, each value in all four channels, and as `float`.
    constexpr std::array<uint16_t, 4> kHalves{ 0x4000, 0x4200, 0x4400, 0x4700 };
    constexpr Float4 kLastTexel{ 7, 7, 7, 7 };

    Texture quadTexture(Device device, const std::array<uint16_t, 4>& texels, TextureUsage usage)
    {
        std::array<std::array<uint16_t, 4>, 4> rgba{};
        for (size_t texel = 0; texel < texels.size(); ++texel)
        {
            rgba[texel].fill(texels[texel]);
        }
        return test::requireCreated(
            device.createTexture(
                TextureDesc{ .format = Format::RGBA16Float, .extent = { 2, 2, 1 }, .usage = usage, .label = "test.quad" },
                std::array{ TextureData{ std::as_bytes(std::span{ rgba }), 2 * sizeof(rgba[0]), 0 } }
            ),
            "quad texture"
        );
    }

    // A 2D view of all of `texture` with the image's own usages, which the interface's views never have.
    VkImageView nativeView(DeviceImpl& impl, Texture texture)
    {
        VkImageViewCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        info.image = vulkan::texturePayload(impl.core, texture)->image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageView view = VK_NULL_HANDLE;
        REQUIRE(impl.vkd.vkCreateImageView(impl.device, &info, nullptr, &view) == VK_SUCCESS);
        return view;
    }

    // Matches SetsOracle.slang.
    struct SetsRoot
    {
        uint32_t view = 0;
        uint32_t storage = 0;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
        Addr output{};
    };

    // Matches AbiNonUniform.slang.
    struct NonUniformRoot
    {
        Addr evenBase{};
        Addr oddBase{};
        Addr output{};
        uint32_t evenView = 0;
        uint32_t oddView = 0;
        uint32_t evenSampler = 0;
        uint32_t oddSampler = 0;
        uint32_t pad0 = 0;
        uint32_t pad1 = 0;
    };

    // Holds back everything submitted to the graphics queue after it, until `open`. It opens at destruction, so a case
    // that fails part way does not leave its device waiting. Not every device holds: a case asks
    // `requireQueueGate` first.
    class QueueGate
    {
      public:
        explicit QueueGate(Device device) : m_impl(DeviceImpl::of(device))
        {
            VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            const VkSemaphoreCreateInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type, 0 };
            REQUIRE(m_impl.vkd.vkCreateSemaphore(m_impl.device, &info, nullptr, &m_semaphore) == VK_SUCCESS);
            m_signal = reinterpret_cast<PFN_vkSignalSemaphore>(m_impl.vki.vkGetDeviceProcAddr(m_impl.device, "vkSignalSemaphore"));
            REQUIRE(m_signal != nullptr);

            VkSemaphoreSubmitInfo wait{ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
            wait.semaphore = m_semaphore;
            wait.value = 1;
            wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSubmitInfo2 submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
            REQUIRE(m_impl.vkd.vkQueueSubmit2(test::nativeGraphicsQueue(device).queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
        }

        ~QueueGate()
        {
            open();
            m_impl.vkd.vkDeviceWaitIdle(m_impl.device);
            m_impl.vkd.vkDestroySemaphore(m_impl.device, m_semaphore, nullptr);
        }

        QueueGate(const QueueGate&) = delete;
        QueueGate& operator=(const QueueGate&) = delete;

        // The batch waits for 1, so any `value` from 1 up opens.
        void open(uint64_t value = 1)
        {
            if (!m_open)
            {
                const VkSemaphoreSignalInfo info{ VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, m_semaphore, value };
                m_open = m_signal(m_impl.device, &info) == VK_SUCCESS;
                CHECK(m_open);
            }
        }

      private:
        const DeviceImpl& m_impl;
        VkSemaphore m_semaphore = VK_NULL_HANDLE;
        PFN_vkSignalSemaphore m_signal = nullptr;
        bool m_open = false;
    };

    // Reads and clears `output`, of 64 `Float4`s, one for each thread of AbiNonUniform's `textureMain`.
    void checkThreads(test::GpuKit& kit, Buffer output, const Float4& even, const Float4& odd)
    {
        const std::vector<std::byte> bytes = kit.readBuffer(output);
        for (uint32_t thread = 0; thread < 64; ++thread)
        {
            CAPTURE(thread);
            CHECK(valueAt<Float4>(bytes, thread * sizeof(Float4)) == ((thread & 1) != 0 ? odd : even));
        }
    }

    // Takes the instance's debug messages in place of the backend's messenger, which ends the process at the first
    // validation error, and gives the backend's messenger back when it goes.
    class ValidationCapture
    {
      public:
        explicit ValidationCapture(Device device) : m_impl(DeviceImpl::of(device))
        {
            m_impl.messenger.destroy(m_impl.vki, m_impl.instance);
            VkDebugUtilsMessengerCreateInfoEXT info = vulkan::messengerInfo();
            info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            info.pfnUserCallback = &collect;
            info.pUserData = this;
            REQUIRE(m_impl.vki.vkCreateDebugUtilsMessengerEXT(m_impl.instance, &info, nullptr, &m_messenger) == VK_SUCCESS);
        }

        ~ValidationCapture()
        {
            m_impl.vki.vkDestroyDebugUtilsMessengerEXT(m_impl.instance, m_messenger, nullptr);
            CHECK(m_impl.messenger.create(m_impl.vki, m_impl.instance).has_value());
        }

        ValidationCapture(const ValidationCapture&) = delete;
        ValidationCapture& operator=(const ValidationCapture&) = delete;

        // The errors since the last call.
        std::vector<std::string> take()
        {
            const std::lock_guard lock(m_mutex);
            return std::exchange(m_messages, {});
        }

      private:
        static VKAPI_ATTR VkBool32 VKAPI_CALL
        collect(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) noexcept
        {
            ValidationCapture& capture = *static_cast<ValidationCapture*>(user);
            const std::lock_guard lock(capture.m_mutex);
            const char* id = data->pMessageIdName != nullptr ? data->pMessageIdName : "-";
            capture.m_messages.push_back(std::string(id) + ": " + (data->pMessage != nullptr ? data->pMessage : ""));
            return VK_FALSE;
        }

        DeviceImpl& m_impl;
        VkDebugUtilsMessengerEXT m_messenger = VK_NULL_HANDLE;
        std::mutex m_mutex;
        std::vector<std::string> m_messages;
    };

    // How long the probe gives the submit call behind a closed gate to return, how long it then gives the batch to
    // complete, and how long it waits after opening the gate. The first is far above what a submit takes on a loaded
    // machine. The second is far above what the batch takes where nothing holds it: that is about a millisecond on the
    // Android emulator, but about one run in a hundred there stalls for about 100 ms, and a shorter wait took one for held.
    constexpr std::chrono::seconds kGateSubmitBound{ 10 };
    constexpr uint64_t kGateProbeNs = 1'000'000'000;
    constexpr uint64_t kGateDrainNs = 10'000'000'000;

    // Why a `QueueGate` cannot hold a case's work back, or nothing where it can. The probe submits a dispatch behind a
    // closed gate, as the cases do, from a second thread: some drivers do not return from `vkQueueSubmit2` for a batch
    // with command buffers until the wait ahead of it is signalled, and a case, which opens its gate only after the
    // submit returns, would hang there. Some devices instead run the work at once. A device taken here to hold that then
    // lets a case's work through still fails that case's own checks.
    std::optional<std::string_view> probeQueueGate(Device device)
    {
        DeviceImpl& impl = DeviceImpl::of(device);
        // A layer that has seen the later batch complete takes the gate's wait, and so its value 1, as reached. No error
        // the layer then reports may end the process.
        std::optional<ValidationCapture> capture;
        if (impl.validationLayer)
        {
            capture.emplace(device);
        }
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "test.gateProbe"), "shader library");
        const ComputePipelineDesc desc{ .compute = { library, "csMain" }, .label = "test.gateProbe" };
        const Pipeline pipeline = test::requireCreated(device.createPipeline(desc), "pipeline");
        const Fence later = test::requireCreated(device.createFence(0, "test.gateProbe"), "fence");
        bool returned = false;
        bool held = false;
        bool completed = false;
        {
            // As the cases do, this takes no queue lock: no other thread uses the queue.
            QueueGate gate(device);
            CommandList list = device.acquireCommandList(QueueType::Graphics, "test.gateProbe");
            list.setPipeline(pipeline);
            list.dispatch(1, 1, 1);
            list.end();
            std::promise<void> submitted;
            const std::future<void> call = submitted.get_future();
            // Until it is joined, the queue is this thread's alone. The gate opens by a host signal, which takes no queue.
            std::jthread submitter([&] {
                const std::array signals{ FenceValue{ later, 1 } };
                device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signals);
                submitted.set_value();
            });
            returned = call.wait_for(kGateSubmitBound) == std::future_status::ready;
            held = returned && !device.wait({ later, 1 }, kGateProbeNs);
            // 2 is above the gate's real value, 0, and above the 1 a layer may take it to have.
            gate.open(2);
            submitter.join();
            completed = device.wait({ later, 1 }, kGateDrainNs);
        }
        // The gate's destructor has waited for the device to idle.
        device.destroy(later);
        device.destroy(pipeline);
        device.destroy(library);
        if (capture)
        {
            CHECK(capture->take() == std::vector<std::string>{});
        }
        REQUIRE(completed);
        if (!returned)
        {
            return "the driver does not return from a submit behind a pending semaphore wait until the wait is signalled, so no gate can hold "
                   "a case's work";
        }
        if (!held)
        {
            return "the device runs work submitted behind a pending semaphore wait at once, so no gate holds it back";
        }
        return std::nullopt;
    }

    // Skips the case where a `QueueGate` cannot hold its work back, asked of the first device that needs one. Call it
    // before the case makes anything.
    void requireQueueGate(Device device)
    {
        static const std::optional<std::string_view> refused = probeQueueGate(device);
        if (refused)
        {
            SKIP(*refused);
        }
    }

    // Four slots of each of the three arrays in a set of its own, with AbiNonUniform's `textureMain` over a layout of
    // its own, all native. `updateAfterBind` gives the layout and pool the backend's flags and is all that differs.
    class SmallSet
    {
      public:
        static constexpr uint32_t kSlots = 4;

        SmallSet(Device device, VkShaderModule module, bool updateAfterBind) : m_impl(DeviceImpl::of(device))
        {
            constexpr VkDescriptorBindingFlags kBackendFlags =
                VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
            const auto binding = [](uint32_t number, VkDescriptorType type) {
                return VkDescriptorSetLayoutBinding{ number, type, kSlots, vulkan::kShaderStages, nullptr };
            };
            const std::array bindings{ binding(vulkan::kSampledImageBinding, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE),
                                       binding(vulkan::kStorageImageBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE),
                                       binding(vulkan::kSamplerBinding, VK_DESCRIPTOR_TYPE_SAMPLER) };
            const std::array<VkDescriptorBindingFlags, 3> flags{ kBackendFlags, kBackendFlags, kBackendFlags };
            VkDescriptorSetLayoutBindingFlagsCreateInfo bindingFlags{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
            bindingFlags.bindingCount = static_cast<uint32_t>(flags.size());
            bindingFlags.pBindingFlags = flags.data();
            VkDescriptorSetLayoutCreateInfo layout{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            layout.pNext = updateAfterBind ? &bindingFlags : nullptr;
            layout.flags = updateAfterBind ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0;
            layout.bindingCount = static_cast<uint32_t>(bindings.size());
            layout.pBindings = bindings.data();
            REQUIRE(m_impl.vkd.vkCreateDescriptorSetLayout(m_impl.device, &layout, nullptr, &m_setLayout) == VK_SUCCESS);

            const std::array sizes{ VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSlots },
                                    VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSlots },
                                    VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLER, kSlots } };
            VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            pool.flags = updateAfterBind ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0;
            pool.maxSets = 1;
            pool.poolSizeCount = static_cast<uint32_t>(sizes.size());
            pool.pPoolSizes = sizes.data();
            REQUIRE(m_impl.vkd.vkCreateDescriptorPool(m_impl.device, &pool, nullptr, &m_pool) == VK_SUCCESS);

            VkDescriptorSetAllocateInfo allocation{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            allocation.descriptorPool = m_pool;
            allocation.descriptorSetCount = 1;
            allocation.pSetLayouts = &m_setLayout;
            REQUIRE(m_impl.vkd.vkAllocateDescriptorSets(m_impl.device, &allocation, &m_set) == VK_SUCCESS);

            const VkPushConstantRange push{ vulkan::kShaderStages, 0, vulkan::kPushBytes };
            VkPipelineLayoutCreateInfo pipelineLayout{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            pipelineLayout.setLayoutCount = 1;
            pipelineLayout.pSetLayouts = &m_setLayout;
            pipelineLayout.pushConstantRangeCount = 1;
            pipelineLayout.pPushConstantRanges = &push;
            REQUIRE(m_impl.vkd.vkCreatePipelineLayout(m_impl.device, &pipelineLayout, nullptr, &m_pipelineLayout) == VK_SUCCESS);

            VkComputePipelineCreateInfo pipeline{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
            pipeline.stage = VkPipelineShaderStageCreateInfo{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
            pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            pipeline.stage.module = module;
            pipeline.stage.pName = "textureMain";
            pipeline.layout = m_pipelineLayout;
            REQUIRE(m_impl.vkd.vkCreateComputePipelines(m_impl.device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &m_pipeline) == VK_SUCCESS);
        }

        // Only once no submission that used them is pending.
        ~SmallSet()
        {
            m_impl.vkd.vkDestroyPipeline(m_impl.device, m_pipeline, nullptr);
            m_impl.vkd.vkDestroyPipelineLayout(m_impl.device, m_pipelineLayout, nullptr);
            m_impl.vkd.vkDestroyDescriptorPool(m_impl.device, m_pool, nullptr);
            m_impl.vkd.vkDestroyDescriptorSetLayout(m_impl.device, m_setLayout, nullptr);
        }

        SmallSet(const SmallSet&) = delete;
        SmallSet& operator=(const SmallSet&) = delete;

        // Writes `slot` of all three arrays in one call.
        void write(uint32_t slot, VkImageView view, VkSampler sampler)
        {
            const VkDescriptorImageInfo image{ VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL };
            const VkDescriptorImageInfo sampling{ sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
            const auto write = [&](uint32_t number, VkDescriptorType type, const VkDescriptorImageInfo& info) {
                VkWriteDescriptorSet out{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                out.dstSet = m_set;
                out.dstBinding = number;
                out.dstArrayElement = slot;
                out.descriptorCount = 1;
                out.descriptorType = type;
                out.pImageInfo = &info;
                return out;
            };
            const std::array writes{ write(vulkan::kSampledImageBinding, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, image),
                                     write(vulkan::kStorageImageBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, image),
                                     write(vulkan::kSamplerBinding, VK_DESCRIPTOR_TYPE_SAMPLER, sampling) };
            m_impl.vkd.vkUpdateDescriptorSets(m_impl.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
        }

        // Records into `list`'s command buffer a dispatch of the kernel over this set, its root at `root`.
        void dispatch(CommandList list, VkDeviceAddress root) const
        {
            const VkCommandBuffer commands = CommandListImpl::of(list).native.commands;
            std::array<std::byte, vulkan::kPushBytes> push{};
            std::memcpy(push.data() + vulkan::kPushRootOffset, &root, sizeof(root));
            m_impl.vkd.vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
            m_impl.vkd.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, vulkan::kSetNumber, 1, &m_set, 0, nullptr);
            m_impl.vkd.vkCmdPushConstants(commands, m_pipelineLayout, vulkan::kShaderStages, 0, vulkan::kPushBytes, push.data());
            m_impl.vkd.vkCmdDispatch(commands, 1, 1, 1);
        }

      private:
        const DeviceImpl& m_impl;
        VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
        VkDescriptorPool m_pool = VK_NULL_HANDLE;
        VkDescriptorSet m_set = VK_NULL_HANDLE;
        VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
        VkPipeline m_pipeline = VK_NULL_HANDLE;
    };

    size_t privateBytes()
    {
#if defined(_WIN32)
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof(counters);
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)) != 0)
        {
            return counters.PrivateUsage;
        }
#endif
        return 0;
    }

    struct HeapUsage
    {
        VkDeviceSize bytes = 0;
        bool deviceLocal = false;
    };

    // What this process uses of each memory heap, from VK_EXT_memory_budget; empty on a device without it.
    std::vector<HeapUsage> heapUsage(DeviceImpl& impl)
    {
        if (!impl.floor.extensions.memoryBudget)
        {
            return {};
        }
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
        VkPhysicalDeviceMemoryProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
        properties.pNext = &budget;
        impl.vki.vkGetPhysicalDeviceMemoryProperties2(impl.physical, &properties);
        std::vector<HeapUsage> heaps(properties.memoryProperties.memoryHeapCount);
        for (size_t i = 0; i < heaps.size(); ++i)
        {
            heaps[i] = { budget.heapUsage[i], (properties.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 };
        }
        return heaps;
    }

    int64_t difference(uint64_t after, uint64_t before)
    {
        return static_cast<int64_t>(after) - static_cast<int64_t>(before);
    }

    // The `i`th of a run of sampler descriptors, no two alike for `i` below 131072: the level clamp steps by 1/256, and
    // each wrap of it takes other address modes. At the centre of a 2x2 texture's one level neither changes what is
    // read, so `filter` alone decides it.
    SamplerDesc numberedSampler(uint32_t i, SamplerFilter filter)
    {
        constexpr uint32_t kSteps = 2048;
        const uint32_t wraps = i / kSteps;
        return SamplerDesc{ .filter = filter,
                            .mipFilter = SamplerFilter::Nearest,
                            .address = static_cast<SamplerAddress>(wraps % 4),
                            .label = "test.numbered",
                            .addressV = static_cast<SamplerAddress>(wraps / 4 % 4),
                            .addressW = static_cast<SamplerAddress>(wraps / 16 % 4),
                            .maxLod = static_cast<float>(i % kSteps) / 256.0f };
    }

    // The `i`th of `count` rewrites of one slot: only the last samples linearly.
    SamplerDesc rewriteSampler(uint32_t first, uint32_t i, uint32_t count)
    {
        return numberedSampler(first + i, i + 1 < count ? SamplerFilter::Nearest : SamplerFilter::Linear);
    }

    // A view of texels 0, 0, 0 and 4: a linear sampler reads their mean, 1, at the centre, and a nearest one a texel.
    ViewIndex meanView(Device device)
    {
        const Texture texture = quadTexture(device, { 0, 0, 0, kHalves[2] }, TextureUsage::Sampled);
        return test::requireCreated(device.createView(texture, {}), "view");
    }

    constexpr Float4 kMean{ 1, 1, 1, 1 };

    // AbiNonUniform's `samplerMain` over `view`, every thread through the sampler in `slot`.
    NonUniformRoot samplingRoot(Device device, Buffer output, ViewIndex view, uint32_t slot)
    {
        return NonUniformRoot{ .output = device.address(output), .evenView = static_cast<uint32_t>(view), .evenSampler = slot, .oddSampler = slot };
    }

    // Dispatches `pipeline`, a `samplerMain`, through `slot` and checks that each thread read the mean.
    void checkSamplesMean(test::GpuKit& kit, Pipeline pipeline, ViewIndex view, uint32_t slot)
    {
        const std::array<Float4, 64> untouched{};
        const Buffer output = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(untouched));
        CommandList list = kit.list(QueueType::Graphics, "test.rewritten");
        list.setPipeline(pipeline);
        list.pushRoot(samplingRoot(kit.device, output, view, slot));
        list.dispatch(1, 1, 1);
        kit.run(std::array{ list });
        checkThreads(kit, output, kMean, kMean);
    }

    // Reserves a slot and then `count` more, each holding a sampler, and calls `rewrite` with the range while a submission
    // that samples through the first slot is held back by a `QueueGate`. `rewrite` leaves a linear sampler in the others,
    // which work submitted after it must read. Nothing between the gate's closing and opening waits for the queue.
    template<typename Rewrite> void checkRewrittenBesidePendingWork(test::GpuKit& kit, uint32_t count, Rewrite&& rewrite)
    {
        // Past every descriptor `rewrite` writes.
        constexpr uint32_t kBeyond = 100'000;
        const ViewIndex view = meanView(kit.device);
        const IndexRange range = test::requireCreated(kit.device.reserveSamplers(1 + count), "sampler range");
        kit.device.writeSampler(range, 0, numberedSampler(kBeyond, SamplerFilter::Linear));
        for (uint32_t slot = 1; slot <= count; ++slot)
        {
            kit.device.writeSampler(range, slot, numberedSampler(kBeyond + slot, SamplerFilter::Nearest));
        }

        const Pipeline pipeline = computeOf(kit.device, "AbiNonUniform", "samplerMain");
        const std::array<Float4, 64> untouched{};
        const Buffer held = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(untouched));
        const Fence done = test::requireCreated(kit.device.createFence(0, "test.done"), "fence");
        {
            QueueGate gate(kit.device);
            CommandList list = kit.device.acquireCommandList(QueueType::Graphics, "test.pending");
            list.setPipeline(pipeline);
            list.pushRoot(samplingRoot(kit.device, held, view, range.base));
            list.dispatch(1, 1, 1);
            list.end();
            const std::array signals{ FenceValue{ done, 1 } };
            kit.device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signals);

            rewrite(range);
            CHECK(kit.device.completedValue(done) == 0);
            gate.open();
            REQUIRE(kit.device.wait({ done, 1 }, UINT64_MAX));
        }
        checkThreads(kit, held, kMean, kMean);

        for (uint32_t slot = 1; slot <= count; ++slot)
        {
            CAPTURE(slot);
            checkSamplesMean(kit, pipeline, view, range.base + slot);
        }
        kit.device.release(range);
    }
} // namespace

// Q7: the device is created and works with neither maintenance 5 nor 6, and none of the heap build's extensions.
TEST_CASE("a sets device is created without maintenance 5 and 6 or an extension of the heap binding", "[vulkan]")
{
    Errors errors;
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    const DeviceImpl& impl = DeviceImpl::of(*created);
    // A command of an extension the device did not enable, or of a version above the instance's, has no address.
    for (const char* name : { "vkCmdBindIndexBuffer2KHR",
                              "vkCmdBindDescriptorSets2KHR",
                              "vkCmdPushConstants2KHR",
                              "vkCmdPushDataEXT",
                              "vkCmdDrawIndirect2KHR",
                              "vkCmdCopyMemoryKHR" })
    {
        CAPTURE(name);
        CHECK(impl.vki.vkGetDeviceProcAddr(impl.device, name) == nullptr);
    }
    const vulkan::HeapSlots slots = vulkan::setSlots(impl.floor.properties, vulkan::hasLocalRead(impl.floor));
    CHECK(created->capabilities().maxViews == slots.views);
    CHECK(created->capabilities().maxSamplers == slots.samplers);
    CHECK_FALSE(created->capabilities().meshTasksIndirect);
    destroyDevice(*created);
    checkNone(errors);
}

TEST_CASE("a sets build loads a library with mesh entries and reports no meshTasks", "[vulkan]")
{
    Errors errors;
    Result<Device> created = createDevice();
    REQUIRE(created.has_value());
    Device device = *created;
    CHECK_FALSE(device.capabilities().meshTasks);
    const ShaderLibrary mesh = loadLibrary(device, "MeshOracle");
    device.destroy(mesh);
    destroyDevice(device);
    checkNone(errors);
}

TEST_CASE("a failed createGlobalSet call publishes no handle from the failed call", "[vulkan]")
{
    Errors errors;
    Result<Device> created = createDevice({ .framesInFlight = 2, .pipelineCacheData = false });
    REQUIRE(created.has_value());
    DeviceImpl& impl = DeviceImpl::of(*created);
    std::vector<GlobalSetCall> calls{ GlobalSetCall::SetLayout, GlobalSetCall::Pool, GlobalSetCall::Set, GlobalSetCall::PipelineLayout };
    if (created->capabilities().colorAttachmentRead)
    {
        calls.push_back(GlobalSetCall::ColorReadSetLayout);
        calls.push_back(GlobalSetCall::ColorReadPipelineLayout);
    }
    for (const GlobalSetCall target : calls)
    {
        CAPTURE(static_cast<int>(target));
        vulkan::GlobalSet second;
        {
            const GlobalSetFailureProbe probe(impl, target);
            const Result<void> made = vulkan::createGlobalSet(impl, second);
            CHECK_FALSE(made.has_value());
            CHECK(probe.poisonHit());
            CHECK((second.setLayout != VK_NULL_HANDLE) == (target > GlobalSetCall::SetLayout));
            CHECK((second.pool != VK_NULL_HANDLE) == (target > GlobalSetCall::Pool));
            CHECK((second.set != VK_NULL_HANDLE) == (target > GlobalSetCall::Set));
            CHECK((second.pipelineLayout != VK_NULL_HANDLE) == (target > GlobalSetCall::PipelineLayout));
            CHECK((second.colorReadSetLayout != VK_NULL_HANDLE) == (target > GlobalSetCall::ColorReadSetLayout));
            CHECK((second.colorReadPipelineLayout != VK_NULL_HANDLE) == (target > GlobalSetCall::ColorReadPipelineLayout));
            vulkan::destroyGlobalSet(impl, second);
            CHECK_FALSE(probe.sawPoisonDestroy());
        }
    }
    destroyDevice(*created);
    checkNone(errors);
}

// Q2: the kernel reaches its root through the push constants and through nothing else.
TEST_CASE("a sets build's kernel reads the root whose address is pushed, and another address fails the check", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        const Pipeline pipeline = computeOf(kit.device, "AbiCompute", "computeMain");
        constexpr uint32_t kAlbedo = 6;
        // AbiCompute's last store: ROJORHI_SHADER_ABI_VERSION + albedo at byte 4 of `instances`.
        constexpr uint32_t kExpected = 4 + kAlbedo;

        const auto run = [&](bool substitute) {
            const std::array<Float4, 3> data{};
            const Buffer vertices = kit.buffer(sizeof(data), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(data));
            const Buffer instances = kit.buffer(sizeof(data), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(data));
            const test::DrawRoot root{
                .vertices = kit.device.address(vertices), .instances = kit.device.address(instances), .albedo = kAlbedo, .linearClamp = 0, .drawId = 2, .pad = 0
            };
            test::DrawRoot wrong = root;
            wrong.albedo = kAlbedo + 1;
            CommandList list = kit.list(QueueType::Graphics, "test.root");
            list.setPipeline(pipeline);
            const Addr decoy = list.uploadFrameData(bytesOf(wrong), 256);
            list.pushRoot(root);
            // `pushRoot` only records the root; the dispatch pushes it.
            if (substitute)
            {
                const SubstituteRoot probe(kit.device, vulkan::decodeAddress(decoy));
                list.dispatch(1, 1, 1);
                CHECK(SubstituteRoot::substitutions() == 1);
            }
            else
            {
                list.dispatch(1, 1, 1);
            }
            kit.run(std::array{ list });
            return valueAt<uint32_t>(kit.readBuffer(instances), 4);
        };

        CHECK(run(false) == kExpected);
        const uint32_t substituted = run(true);
        CHECK(substituted != kExpected);
        CHECK(substituted == kExpected + 1);
    }
    checkNone(errors);
}

// Q3: one slot written to both image arrays is read through both in one shader.
TEST_CASE("one view slot written to both image arrays is read as a sampled and as a storage image", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        DeviceImpl& impl = DeviceImpl::of(kit.device);
        const Texture texture = quadTexture(kit.device, kHalves, TextureUsage::Sampled | TextureUsage::Storage);
        const ViewIndex slot = test::requireCreated(kit.device.createView(texture, {}), "view");

        // The interface gives a view one usage, so the case writes a native view of both over the slot.
        const VkImageView both = nativeView(impl, texture);
        vulkan::writeImageSlot(impl, static_cast<uint32_t>(slot), both, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT);

        const Pipeline pipeline = computeOf(kit.device, "SetsOracle", "bothMain");
        const Buffer output = kit.buffer(2 * sizeof(Float4), Memory::Gpu, BufferUsage::ShaderWrite);
        CommandList list = kit.list(QueueType::Graphics, "test.both");
        test::transition(list, texture, Layout::ShaderRead, Layout::ShaderWrite);
        list.setPipeline(pipeline);
        list.pushRoot(SetsRoot{ .view = static_cast<uint32_t>(slot), .output = kit.device.address(output) });
        list.dispatch(1, 1, 1);
        kit.run(std::array{ list });

        const std::vector<std::byte> values = kit.readBuffer(output);
        CHECK(valueAt<Float4>(values, 0) == kLastTexel);
        CHECK(valueAt<Float4>(values, sizeof(Float4)) == kLastTexel);
        CommandList move = kit.list(QueueType::Graphics, "test.toCopy");
        test::transition(move, texture, Layout::ShaderWrite, Layout::CopySrc);
        kit.run(std::array{ move });
        const std::vector<std::byte> texels = kit.readTexture(texture, TextureRegion{ .extent = { 2, 2, 1 } }, Format::RGBA16Float);
        CHECK(valueAt<std::array<uint16_t, 4>>(texels, 0) == std::array<uint16_t, 4>{ kHalves[3], kHalves[3], kHalves[3], kHalves[3] });
        impl.vkd.vkDestroyImageView(impl.device, both, nullptr);
    }
    checkNone(errors);
}

// Q3: a slot holding a sampled image alone leaves its storage twin unwritten, in a pipeline that uses both arrays.
TEST_CASE("a slot holding only a sampled image is read while the storage array is used at another slot", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        const Texture source = quadTexture(kit.device, kHalves, TextureUsage::Sampled);
        // Initial data needs `Sampled` usage, so the texture has both: the slot, not the texture, is what holds one form.
        const Texture target = quadTexture(kit.device, { 0, 0, 0, 0 }, TextureUsage::Sampled | TextureUsage::Storage);
        const ViewIndex sampled = test::requireCreated(kit.device.createView(source, {}), "sampled view");
        const ViewIndex storage = test::requireCreated(kit.device.createView(target, { .usage = TextureUsage::Storage }), "storage view");
        const Pipeline pipeline = computeOf(kit.device, "SetsOracle", "crossMain");
        const Buffer output = kit.buffer(sizeof(Float4), Memory::Gpu, BufferUsage::ShaderWrite);

        CommandList list = kit.list(QueueType::Graphics, "test.cross");
        test::transition(list, target, Layout::ShaderRead, Layout::ShaderWrite);
        list.setPipeline(pipeline);
        list.pushRoot(SetsRoot{ .view = static_cast<uint32_t>(sampled), .storage = static_cast<uint32_t>(storage), .output = kit.device.address(output) });
        list.dispatch(1, 1, 1);
        test::transition(list, target, Layout::ShaderWrite, Layout::CopySrc);
        kit.run(std::array{ list });

        CHECK(valueAt<Float4>(kit.readBuffer(output), 0) == kLastTexel);
        const std::vector<std::byte> texels = kit.readTexture(target, TextureRegion{ .extent = { 2, 2, 1 } }, Format::RGBA16Float);
        CHECK(valueAt<std::array<uint16_t, 4>>(texels, 0) == std::array<uint16_t, 4>{ kHalves[3], kHalves[3], kHalves[3], kHalves[3] });
    }
    checkNone(errors);
}

// Q3, the unsigned half: AbiUintTextures has no case of its own on a device, so each dimension is read here.
TEST_CASE("a sets build reads an unsigned texture of each dimension as a sampled and as a storage image", "[vulkan]")
{
    test::requireGpu();
    struct Shape
    {
        std::string_view name;
        TextureType type;
        uint32_t layers;
        std::array<bool, 4> sampled; // The channels the kernel stores; the others are zero.
        std::array<bool, 4> storage;
    };
    constexpr std::array<bool, 4> kOne{ true, false, false, false };
    constexpr std::array<bool, 4> kTwo{ true, true, false, false };
    constexpr std::array<bool, 4> kFour{ true, true, true, true };
    const std::array shapes{ Shape{ "1D", TextureType::Tex1D, 1, kOne, kOne },
                             Shape{ "1DArray", TextureType::Tex1DArray, 2, kTwo, kFour },
                             Shape{ "2D", TextureType::Tex2D, 1, kFour, kFour },
                             Shape{ "2DArray", TextureType::Tex2DArray, 2, kFour, kOne },
                             Shape{ "3D", TextureType::Tex3D, 1, kTwo, kFour } };
    Errors errors;
    {
        test::GpuKit kit;
        // Matches AbiUintTextures.slang.
        struct FetchRoot
        {
            uint32_t view = 0;
            uint32_t pad0 = 0;
            uint32_t pad1 = 0;
            uint32_t pad2 = 0;
            Addr output{};
        };
        for (const Shape& shape : shapes)
        {
            for (const TextureUsage usage : { TextureUsage::Sampled, TextureUsage::Storage })
            {
                const bool storage = usage == TextureUsage::Storage;
                CAPTURE(shape.name, storage);
                const Extent3D extent{ 2,
                                       shape.type == TextureType::Tex1D || shape.type == TextureType::Tex1DArray ? 1u : 2u,
                                       shape.type == TextureType::Tex3D ? 2u : 1u };
                // Every kernel reads texel 1 along each axis, of layer 1 of an array: the last texel of the last layer.
                const uint32_t texels = extent.width * extent.height * extent.depth;
                std::vector<std::vector<uint32_t>> layers(shape.layers);
                std::vector<TextureData> data;
                for (uint32_t layer = 0; layer < shape.layers; ++layer)
                {
                    for (uint32_t i = 0; i < texels * 4; ++i)
                    {
                        layers[layer].push_back(1000 * layer + i + 1);
                    }
                    constexpr uint64_t kTexelBytes = 4 * sizeof(uint32_t);
                    data.push_back(
                        TextureData{ std::as_bytes(std::span(layers[layer])),
                                     extent.width * kTexelBytes,
                                     shape.type == TextureType::Tex3D ? extent.width * extent.height * kTexelBytes : 0 }
                    );
                }
                // Initial data needs `Sampled` usage; the view's usage alone chooses the array its slot is in.
                const TextureDesc desc{ .type = shape.type,
                                        .format = Format::RGBA32Uint,
                                        .extent = extent,
                                        .layers = shape.layers,
                                        .usage = TextureUsage::Sampled | TextureUsage::Storage,
                                        .label = "test.uint" };
                const Texture texture = test::requireCreated(kit.device.createTexture(desc, data), "texture");
                const ViewIndex view =
                    test::requireCreated(kit.device.createView(texture, { .type = shape.type, .range = { 0, 1, 0, shape.layers }, .usage = usage }), "view");
                const std::string entry = std::string(storage ? "uintRwTexture" : "uintTexture") + std::string(shape.name) + "Main";
                const Pipeline pipeline = computeOf(kit.device, "AbiUintTextures", entry);
                const Buffer output = kit.buffer(4 * sizeof(uint32_t), Memory::Gpu, BufferUsage::ShaderWrite);
                CommandList list = kit.list(QueueType::Graphics, "test.uint");
                if (storage)
                {
                    test::transition(list, texture, Layout::ShaderRead, Layout::ShaderWrite, { 0, 1, 0, shape.layers });
                }
                list.setPipeline(pipeline);
                list.pushRoot(FetchRoot{ .view = static_cast<uint32_t>(view), .output = kit.device.address(output) });
                list.dispatch(1, 1, 1);
                kit.run(std::array{ list });

                const std::vector<std::byte> read = kit.readBuffer(output);
                const std::array<bool, 4>& stored = storage ? shape.storage : shape.sampled;
                for (uint32_t channel = 0; channel < 4; ++channel)
                {
                    CAPTURE(channel);
                    const uint32_t expected = stored[channel] ? layers.back()[(texels - 1) * 4 + channel] : 0;
                    CHECK(valueAt<uint32_t>(read, channel * sizeof(uint32_t)) == expected);
                }
            }
        }
    }
    checkNone(errors);
}

// Q5: a frame-data address is a buffer and an offset like any other block's.
TEST_CASE("a sets build reads a dispatch's group counts from frame data", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        const Pipeline pipeline = computeOf(kit.device, "AbiNonUniform", "storeMain");
        const std::array<std::array<uint32_t, 4>, 192> untouched{};
        const Buffer output = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(untouched));
        CommandList list = kit.list(QueueType::Graphics, "test.frameArgs");
        list.setPipeline(pipeline);
        list.pushRoot(NonUniformRoot{ .evenBase = kit.device.address(output), .oddBase = kit.device.address(output) });
        // An earlier upload, so the arguments are not the first bytes of their arena page.
        (void)list.uploadFrameData(bytesOf(std::array{ 9u, 9u, 9u, 9u }));
        list.dispatchIndirect(list.uploadFrameData(bytesOf(DispatchIndirectArgs{ .x = 2, .y = 1, .z = 1 }), 16));
        kit.run(std::array{ list });

        const std::vector<std::byte> bytes = kit.readBuffer(output);
        for (uint32_t i = 0; i < untouched.size(); ++i)
        {
            CAPTURE(i);
            const std::array<uint32_t, 4> stored{ i, 0, 0, 1 };
            CHECK(valueAt<std::array<uint32_t, 4>>(bytes, i * sizeof(stored)) == (i < 128 ? stored : std::array<uint32_t, 4>{}));
        }
    }
    checkNone(errors);
}

// Q4: at the floor's slot count, slots are rewritten while a submission that reads other slots is pending.
TEST_CASE("a set of maxViews slots has other slots rewritten while a submission reading it is pending", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        requireQueueGate(kit.device);
        const uint32_t count = kit.device.capabilities().maxViews;
        REQUIRE(count >= 65'536);
        const Texture three = quadTexture(kit.device, { kHalves[1], kHalves[1], kHalves[1], kHalves[1] }, TextureUsage::Sampled);
        const Texture four = quadTexture(kit.device, { kHalves[2], kHalves[2], kHalves[2], kHalves[2] }, TextureUsage::Sampled);
        const IndexRange range = test::requireCreated(kit.device.reserveViews(count), "view range");
        const uint32_t first = 0;
        const uint32_t middle = count / 2;
        const uint32_t last = count - 1;
        kit.device.writeView(range, first, three, {});
        kit.device.writeView(range, last, three, {});
        // Rewritten while pending: the middle, the neighbours of both read slots and 1,024 spread between. Each holds
        // `three` first, so a stale descriptor reads 3 where 4 is expected.
        std::vector<uint32_t> rewritten{ middle, first + 1, last - 1 };
        for (uint32_t i = 1; i <= 1024; ++i)
        {
            rewritten.push_back(i * (count / 1100));
        }
        REQUIRE(std::ranges::find(rewritten, first) == rewritten.end());
        REQUIRE(std::ranges::find(rewritten, last) == rewritten.end());
        for (const uint32_t slot : rewritten)
        {
            kit.device.writeView(range, slot, three, {});
        }

        const Pipeline pipeline = computeOf(kit.device, "AbiNonUniform", "textureMain");
        const std::array<Float4, 64> untouched{};
        const Buffer held = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(untouched));
        const Fence done = test::requireCreated(kit.device.createFence(0, "test.done"), "fence");
        {
            QueueGate gate(kit.device);
            CommandList list = kit.device.acquireCommandList(QueueType::Graphics, "test.pending");
            list.setPipeline(pipeline);
            list.pushRoot(NonUniformRoot{ .output = kit.device.address(held), .evenView = range.base + first, .oddView = range.base + last });
            list.dispatch(1, 1, 1);
            list.end();
            const std::array signals{ FenceValue{ done, 1 } };
            kit.device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signals);

            for (const uint32_t slot : rewritten)
            {
                kit.device.writeView(range, slot, four, {});
            }
            CHECK(kit.device.completedValue(done) == 0);
            gate.open();
            REQUIRE(kit.device.wait({ done, 1 }, UINT64_MAX));
        }
        checkThreads(kit, held, Float4{ 3, 3, 3, 3 }, Float4{ 3, 3, 3, 3 });

        // The middle and a neighbour, the other neighbour and the last spread slot, then two more spread slots.
        const std::array<std::array<uint32_t, 2>, 3> read{ { { middle, last - 1 }, { first + 1, rewritten.back() }, { rewritten[3], rewritten[515] } } };
        for (const std::array<uint32_t, 2>& slots : read)
        {
            CAPTURE(slots[0], slots[1]);
            const Buffer after = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(untouched));
            CommandList list = kit.list(QueueType::Graphics, "test.rewritten");
            list.setPipeline(pipeline);
            list.pushRoot(NonUniformRoot{ .output = kit.device.address(after), .evenView = range.base + slots[0], .oddView = range.base + slots[1] });
            list.dispatch(1, 1, 1);
            kit.run(std::array{ list });
            checkThreads(kit, after, Float4{ 4, 4, 4, 4 }, Float4{ 4, 4, 4, 4 });
        }
        kit.device.release(range);
    }
    checkNone(errors);
}

// Q4's control: the layer reports the write of a slot of a set in use unless the set has the backend's flags.
TEST_CASE("a slot of a set in use is written with the update-after-bind flags and refused by the validation layer without them", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        DeviceImpl& impl = DeviceImpl::of(kit.device);
        if (!impl.validationLayer)
        {
            SKIP("the build has no validation layer");
        }
        requireQueueGate(kit.device);
        const TextureUsage usage = TextureUsage::Sampled | TextureUsage::Storage;
        const Texture three = quadTexture(kit.device, { kHalves[1], kHalves[1], kHalves[1], kHalves[1] }, usage);
        const Texture four = quadTexture(kit.device, { kHalves[2], kHalves[2], kHalves[2], kHalves[2] }, usage);
        const VkImageView threes = nativeView(impl, three);
        const VkImageView fours = nativeView(impl, four);
        const VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        VkSampler sampler = VK_NULL_HANDLE;
        REQUIRE(impl.vkd.vkCreateSampler(impl.device, &samplerInfo, nullptr, &sampler) == VK_SUCCESS);

        const ShaderLibrary library = loadLibrary(kit.device, "AbiNonUniform");
        const auto* payload = static_cast<const vulkan::LibraryPayload*>(impl.core.pool<ShaderLibrary>().native(library));
        const auto& entries = impl.core.pool<ShaderLibrary>().lookup(library).record->entries;
        const auto entry = std::ranges::find_if(entries, [](const auto& record) { return record.name == "textureMain"; });
        REQUIRE(entry != entries.end());
        const VkShaderModule module = payload->modules[static_cast<size_t>(entry - entries.begin())];

        {
            ValidationCapture capture(kit.device);
            // The flags first, so the layer's limit on repeats of a message cannot hide an error of this half.
            for (const bool updateAfterBind : { true, false })
            {
                CAPTURE(updateAfterBind);
                SmallSet set(kit.device, module, updateAfterBind);
                // Without PARTIALLY_BOUND every slot of a used array is valid.
                for (uint32_t slot = 0; slot < SmallSet::kSlots; ++slot)
                {
                    set.write(slot, slot == 1 ? fours : threes, sampler);
                }
                const std::array<Float4, 64> untouched{};
                const Buffer output = kit.buffer(sizeof(untouched), Memory::Gpu, BufferUsage::ShaderWrite, bytesOf(untouched));
                const Fence done = test::requireCreated(kit.device.createFence(0, "test.done"), "fence");
                {
                    QueueGate gate(kit.device);
                    CommandList list = kit.device.acquireCommandList(QueueType::Graphics, "test.inUse");
                    const Addr root = list.uploadFrameData(bytesOf(NonUniformRoot{ .output = kit.device.address(output), .evenView = 0, .oddView = 1 }), 16);
                    set.dispatch(list, vulkan::decodeAddress(root));
                    list.end();
                    const std::array signals{ FenceValue{ done, 1 } };
                    kit.device.queue(QueueType::Graphics).submit(std::array{ list }, {}, signals);
                    CHECK(capture.take() == std::vector<std::string>{});

                    // The dispatch reads slots 0 and 1; this is another.
                    set.write(3, fours, sampler);
                    const std::vector<std::string> written = capture.take();
                    if (updateAfterBind)
                    {
                        CHECK(written == std::vector<std::string>{});
                    }
                    else
                    {
                        CHECK_FALSE(written.empty());
                        for (const std::string& message : written)
                        {
                            CHECK_THAT(message, ContainsSubstring("VUID-vkUpdateDescriptorSets-None-03047"));
                        }
                    }
                    CHECK(kit.device.completedValue(done) == 0);
                    gate.open();
                    REQUIRE(kit.device.wait({ done, 1 }, UINT64_MAX));
                }
                // The dispatch ran over this set.
                checkThreads(kit, output, Float4{ 3, 3, 3, 3 }, Float4{ 4, 4, 4, 4 });
                CHECK(capture.take() == std::vector<std::string>{});
            }
            CHECK(capture.take() == std::vector<std::string>{});
        }
        impl.vkd.vkDestroySampler(impl.device, sampler, nullptr);
        impl.vkd.vkDestroyImageView(impl.device, fours, nullptr);
        impl.vkd.vkDestroyImageView(impl.device, threes, nullptr);
    }
    checkNone(errors);
}

// Q4: the cost of the set, printed and not judged, one section for each view count. `-c "16384 views"` runs that count in
// a process of its own; without `-c` the counts share one, where a later one may reuse memory an earlier one freed.
// Around createDevice: the private bytes are the whole process's, so their change covers the instance, the device and
// its own set of all slots, whatever the section's count. Heap usage, read only after, is the process's total.
// Then one more set of the section's count, beside the device's, is made twice. The milliseconds are createGlobalSet's
// alone, and each change is against just before that create; the one marked "again" may reuse what the first freed.
TEST_CASE("the time and memory to make the set at several view counts are printed", "[vulkan]")
{
    Errors errors;
    for (const uint32_t asked : { 1'048'576u, 524'288u, 262'144u, 65'536u, 16'384u })
    {
        DYNAMIC_SECTION(asked << " views")
        {
            const size_t bytesUncreated = privateBytes();
            Result<Device> created = createDevice();
            const size_t bytesCreated = privateBytes();
            REQUIRE(created.has_value());
            DeviceImpl& impl = DeviceImpl::of(*created);
            const std::vector<HeapUsage> heapsCreated = heapUsage(impl);
            const vulkan::HeapSlots whole = vulkan::setSlots(impl.floor.properties, vulkan::hasLocalRead(impl.floor));
            WARN(
                "the device's set: " << whole.views << " views and " << whole.samplers << " samplers; validation layer "
                                     << (impl.validationLayer ? "on" : "off") << "; VK_EXT_memory_budget "
                                     << (impl.floor.extensions.memoryBudget ? "present" : "absent")
            );
            std::string usage;
            for (size_t i = 0; i < heapsCreated.size(); ++i)
            {
                usage += std::format("; heap {}{} {}", i, heapsCreated[i].deviceLocal ? " (device local)" : "", heapsCreated[i].bytes);
            }
            WARN("createDevice: private bytes " << bytesUncreated << " before and " << bytesCreated << " after; heap usage after" << usage);

            // The one limit the floor's test of the view slots moves, which bounds the views when it is the least.
            uint32_t& limit = impl.floor.properties.v12.maxDescriptorSetUpdateAfterBindSampledImages;
            const uint32_t reported = limit;
            for (const std::string_view again : { "", ", again" })
            {
                limit = std::min(asked, reported);
                const vulkan::HeapSlots slots = vulkan::setSlots(impl.floor.properties, vulkan::hasLocalRead(impl.floor));
                vulkan::GlobalSet second;
                const std::vector<HeapUsage> heapsBefore = heapUsage(impl);
                const size_t bytesBefore = privateBytes();
                const auto before = std::chrono::steady_clock::now();
                const Result<void> made = vulkan::createGlobalSet(impl, second);
                const auto after = std::chrono::steady_clock::now();
                const size_t bytesMade = privateBytes();
                const std::vector<HeapUsage> heapsMade = heapUsage(impl);
                vulkan::destroyGlobalSet(impl, second);
                const size_t bytesDestroyed = privateBytes();
                const std::vector<HeapUsage> heapsDestroyed = heapUsage(impl);
                limit = reported;
                REQUIRE(made.has_value());
                REQUIRE(slots.views == std::min(asked, whole.views));

                std::string heaps;
                for (size_t i = 0; i < heapsBefore.size(); ++i)
                {
                    heaps += std::format(
                        "; heap {}{} {:+} then {:+}",
                        i,
                        heapsBefore[i].deviceLocal ? " (device local)" : "",
                        difference(heapsMade[i].bytes, heapsBefore[i].bytes),
                        difference(heapsDestroyed[i].bytes, heapsBefore[i].bytes)
                    );
                }
                const double milliseconds = 1e-6 * static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(after - before).count());
                WARN(
                    slots.views << " views, " << slots.samplers << " samplers" << again << ": " << milliseconds
                                << " ms; bytes after create then after destroy, "
                                << "against before: private " << std::format("{:+}", difference(bytesMade, bytesBefore)) << " then "
                                << std::format("{:+}", difference(bytesDestroyed, bytesBefore)) << heaps
                );
            }
            destroyDevice(*created);
        }
    }
    checkNone(errors);
}

// A rewrite destroys the sampler it replaces at the call, so more rewrites in a frame than the device can hold samplers
// leave one live for the slot.
TEST_CASE("a sampler slot rewritten 5000 times in a frame beside pending work is read as the last sampler", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        requireQueueGate(kit.device);
        constexpr uint32_t kRewrites = 5000;
        checkRewrittenBesidePendingWork(kit, 1, [&](IndexRange range) {
            for (uint32_t i = 0; i < kRewrites; ++i)
            {
                kit.device.writeSampler(range, 1, rewriteSampler(0, i, kRewrites));
            }
        });
    }
    checkNone(errors);
}

TEST_CASE("two threads rewriting two sampler slots beside pending work each leave their last sampler", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        requireQueueGate(kit.device);
        constexpr uint32_t kRewrites = 2500;
        checkRewrittenBesidePendingWork(kit, 2, [&](IndexRange range) {
            std::latch start{ 2 };
            const auto rewrite = [&](uint32_t slot, uint32_t first) {
                start.arrive_and_wait();
                for (uint32_t i = 0; i < kRewrites; ++i)
                {
                    kit.device.writeSampler(range, slot, rewriteSampler(first, i, kRewrites));
                }
            };
            // This thread is the second, so a thread that fails to start leaves none waiting.
            const std::jthread other(rewrite, 1u, 0u);
            rewrite(2u, kRewrites);
        });
    }
    checkNone(errors);
}

TEST_CASE("every sampler slot holds a different sampler at once and one of them is still rewritten", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        const uint32_t count = kit.device.capabilities().maxSamplers;
        const ViewIndex view = meanView(kit.device);
        const IndexRange range = test::requireCreated(kit.device.reserveSamplers(count), "sampler range");
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            kit.device.writeSampler(range, slot, numberedSampler(slot, SamplerFilter::Nearest));
        }
        // More rewrites than the allocations the slots leave spare.
        constexpr uint32_t kRewrites = 100;
        for (uint32_t i = 0; i < kRewrites; ++i)
        {
            kit.device.writeSampler(range, count - 1, rewriteSampler(count, i, kRewrites));
        }
        checkSamplesMean(kit, computeOf(kit.device, "AbiNonUniform", "samplerMain"), view, range.base + count - 1);
        kit.device.release(range);
    }
    checkNone(errors);
}

TEST_CASE("a buffer and a texture placed side by side in one heap of a sets device each keep their contents", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        // Rows of 256 bytes, the row pitch a copy needs (VU-rojo-cmd-0035).
        constexpr uint32_t kEdge = 64;
        constexpr uint32_t kRowBytes = kEdge * 4;
        constexpr uint64_t kTextureBytes = uint64_t{ kRowBytes } * kEdge;
        constexpr uint64_t kBufferBytes = 65536;
        const TextureDesc desc{ .format = Format::RGBA8Unorm, .extent = { kEdge, kEdge, 1 }, .usage = TextureUsage::Sampled, .label = "test.placed" };
        const PlacementRequirements first = kit.device.placementRequirements(BufferDesc{ .size = kBufferBytes });
        const PlacementRequirements second = kit.device.placementRequirements(desc);
        // The first multiple of the texture's alignment at or past the buffer's end.
        const uint64_t textureOffset = (first.size + second.alignment - 1) / second.alignment * second.alignment;
        const Heap heap =
            test::requireCreated(kit.device.createHeap({ .size = textureOffset + second.size, .memory = Memory::Gpu, .label = "test.heap" }), "heap");
        const Buffer words = kit.buffer(kBufferBytes, Memory::Gpu, BufferUsage::None, {}, Placement{ heap, 0 });
        const Texture texture = test::requireCreated(kit.device.createTexture(desc, {}, Placement{ heap, textureOffset }), "texture");

        const std::vector<std::byte> wordBytes = test::pattern(kBufferBytes, 1);
        const std::vector<std::byte> texelBytes = test::pattern(kTextureBytes, 2);
        const Buffer wordUpload = kit.buffer(kBufferBytes, Memory::Upload, BufferUsage::None, wordBytes);
        const Buffer texelUpload = kit.buffer(kTextureBytes, Memory::Upload, BufferUsage::None, texelBytes);
        const Buffer wordReadback = kit.buffer(kBufferBytes, Memory::Readback);
        const Buffer texelReadback = kit.buffer(kTextureBytes, Memory::Readback);
        const BufferTextureLayout layout{ .rowPitch = kRowBytes };
        const TextureRegion region{ .extent = { kEdge, kEdge, 1 } };
        const TextureBarrier toWrite{
            .texture = texture, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite, .oldLayout = Layout::Undefined, .newLayout = Layout::CopyDst
        };
        const TextureBarrier toRead{ .texture = texture,
                                     .srcStage = Stage::Copy,
                                     .srcAccess = Access::CopyWrite,
                                     .dstStage = Stage::Copy,
                                     .dstAccess = Access::CopyRead,
                                     .oldLayout = Layout::CopyDst,
                                     .newLayout = Layout::CopySrc };

        CommandList write = kit.list(QueueType::Graphics, "test.write");
        write.barrier({}, {}, std::array{ toWrite });
        write.copyBuffer(wordUpload, 0, words, 0, kBufferBytes);
        write.copyBufferToTexture(texelUpload, layout, texture, region);
        write.barrier({}, {}, std::array{ toRead });
        kit.run(std::array{ write });

        CommandList read = kit.list(QueueType::Graphics, "test.read");
        read.copyBuffer(words, 0, wordReadback, 0, kBufferBytes);
        read.copyTextureToBuffer(texture, region, texelReadback, layout);
        kit.run(std::array{ read });
        CHECK(kit.read(wordReadback) == wordBytes);
        CHECK(kit.read(texelReadback) == texelBytes);
    }
    checkNone(errors);
}

TEST_CASE("a sets device creates a Point pipeline whose vertex entry writes its point size", "[vulkan]")
{
    test::requireGpu();
    Errors errors;
    {
        test::GpuKit kit;
        const ShaderLibrary library = test::requireCreated(kit.device.loadShaderLibrary(test::standardLibrary(), "test.standard"), "shader library");
        const std::array<ColorTarget, 1> colors{ ColorTarget{ .format = Format::RGBA8Unorm } };
        const Result<Pipeline> pipeline = kit.device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "vsPointsMain" },
                                  .fragment = { library, "fsMain" },
                                  .primitive = PrimitiveClass::Point,
                                  .colors = colors,
                                  .label = "test.points" }
        );
        CHECK(pipeline.has_value());
    }
    checkNone(errors);
}

TEST_CASE("VU-rojo-pipeline-0031 a sets device refuses a Point pipeline whose vertex entry writes no point size", "[vulkan][death]")
{
    test::requireGpu();
    ROJORHI_EXPECT_DEATH("VU-rojo-pipeline-0031", [] {
        Device device = test::requireCreated(createDevice({ .pipelineCacheData = false }), "device");
        const ShaderLibrary library = test::requireCreated(device.loadShaderLibrary(test::standardLibrary(), "death.library"), "shader library");
        (void)device.createPipeline(GraphicsPipelineDesc{ .vertex = { library, "vsMain" }, .primitive = PrimitiveClass::Point });
    });
}
