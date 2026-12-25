//----------------------------------------------------------------------------------------------------------------------
/// @file main.cpp
/// @brief Draws a ground plane textured by a 16384 x 16384 sparse texture whose tiles stream in as the camera flies over it.
//----------------------------------------------------------------------------------------------------------------------
// The texture has no memory of its own. A fixed pool of heap tiles backs whichever tiles the camera needs: the fragment
// shader names the tiles it wanted in a feedback buffer, the CPU reads that feedback a few frames later, maps those tiles
// onto free or least recently requested pool tiles, generates their texels and uploads them, and the shader meanwhile
// draws every pixel from the finest level that is resident at that spot.
//
// Mapping a tile is not free of side effects. The first use of a newly mapped tile is a barrier from Layout::Undefined on
// the mip level that holds it, and that barrier discards the whole level, so a frame that maps one tile of a level uploads
// every resident tile of the level again. The overlay counts those re-uploads apart from the new tiles.
//
// Flags: --frames N exits after N frames; --pool-tiles N sets the pool size (default 192 tiles of 64 KiB on Metal 4 and D3D12).

#include "Common/Example.h"
#include "Common/Math.h"
#include "Common/Overlay.h"
#include "Roots.h"
#include "Shaders.h"
#include "Streaming.h"
#include "TileContent.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

using namespace rojoRHI;
using example::check;
using example::Mat4;
using example::Vec3;

namespace {
    constexpr uint32_t kTextureSize = 16384;
    constexpr uint32_t kMipCount = 15; // 16384 down to 1.
    constexpr float kPlaneSize = 1024.0f;
    constexpr uint32_t kDefaultPoolTiles = 192;
    // The most tiles one frame maps, and the most it uploads: new tiles plus the re-uploads of every level it discards.
    constexpr uint32_t kMaxNewPerFrame = 32;
    constexpr uint32_t kUploadTiles = 256;
    // A tile unrequested for this many frames, two seconds at 60 frames per second, is unmapped.
    constexpr uint32_t kMaxAgeFrames = 120;
    // One pixel in sixteen reports what it wanted.
    constexpr uint32_t kFeedbackMask = 3;

    constexpr uint64_t alignUp(uint64_t value, uint64_t alignment)
    {
        return (value + alignment - 1) / alignment * alignment;
    }

    // A level of the resident floor, uploaded once at the start from a buffer of its own.
    struct TailLevel
    {
        uint32_t level;
        uint32_t size;
        uint32_t rowPitch;
        uint64_t offset;
    };

    // The camera flies a circle over the ground at walking height, looking along its path and a little down.
    example::Camera cameraAt(double time)
    {
        constexpr float kRadius = 280.0f;
        constexpr float kSpeed = 30.0f;
        const float angle = float(time) * kSpeed / kRadius;
        const Vec3 eye{ kRadius * std::cos(angle), 3.0f, kRadius * std::sin(angle) };
        const Vec3 tangent{ -std::sin(angle), 0.0f, std::cos(angle) };
        return { .eye = eye, .target = eye + 20.0f * tangent + Vec3{ 0.0f, -3.5f, 0.0f }, .fovY = 1.0f };
    }

    // Reports that sparse resources are missing, then closes the device: the exit of a device without them.
    int unavailable(Device device, std::string_view reason)
    {
        std::printf("sparse resources are not available on this device: %.*s\n", int(reason.size()), reason.data());
        destroyDevice(device);
        return 0;
    }
} // namespace

int main(int argc, char** argv)
{
    uint64_t maxFrames = 0;
    uint32_t poolTiles = kDefaultPoolTiles;
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view flag = argv[i];
        if (flag == "--frames" && i + 1 < argc)
        {
            maxFrames = std::strtoull(argv[++i], nullptr, 10);
        }
        else if (flag == "--pool-tiles" && i + 1 < argc)
        {
            poolTiles = std::max(1u, uint32_t(std::strtoul(argv[++i], nullptr, 10)));
        }
    }

    // The window comes first, as in the other examples: on WARP a window created after the device aborts inside Windows
    // (CoreMessaging) in glfwCreateWindow. A device without sparse textures reports it with its window already open.
    example::Window window("RojoRHI - Sparse Streaming", 1280, 720);
    const DeviceDesc deviceDesc{ .validation = example::kValidation, .scopeTimings = true, .label = "sparse-streaming" };
    Device device = check(createDevice(deviceDesc), "createDevice");
    const Capabilities& caps = device.capabilities();
    if (!caps.placementSparse || !device.formatCapabilities(Format::RGBA8Unorm).sparse)
    {
        return unavailable(device, "no sparse textures");
    }
    if (caps.limits.maxTextureDimension2D < kTextureSize)
    {
        return unavailable(device, "no 16384 x 16384 textures");
    }

    const Result<Texture> created = device.createTexture(
        { .format = Format::RGBA8Unorm,
          .extent = { kTextureSize, kTextureSize, 1 },
          .mips = kMipCount,
          .usage = TextureUsage::Sampled | TextureUsage::Sparse,
          .label = "virtual-texture" }
    );
    if (!created && created.error().category == ErrorCategory::Unsupported)
    {
        return unavailable(device, created.error().message);
    }
    const Texture texture = check(created, "createTexture");

    // The tile shape and mip tail are fixed at creation. The streamed levels end at the resident floor: the first level of
    // the hardware mip tail, mapped once as a unit. A texture with no tail (the first tail level equals the mip count, no
    // tail bytes) gets the same from one tile per level instead: the floor is the first level that fits one tile.
    const TileShape shape = device.tileShape(texture);
    const bool hasTail = shape.mipTailFirst < kMipCount;
    uint32_t floorLevel = shape.mipTailFirst;
    if (!hasTail)
    {
        floorLevel = kMipCount - 1;
        for (uint32_t level = 0; level < kMipCount; ++level)
        {
            if (shape.width != 0 && shape.height != 0 && std::max(1u, kTextureSize >> level) <= std::min(shape.width, shape.height))
            {
                floorLevel = level;
                break;
            }
        }
    }
    if (shape.width == 0 || shape.height == 0 || shape.bytes == 0 || uint64_t(shape.width) * shape.height * 4 > shape.bytes || floorLevel == 0)
    {
        std::fprintf(
            stderr,
            "unexpected tile shape %ux%u, %u bytes, tail from mip %u, resident floor %u\n",
            shape.width,
            shape.height,
            shape.bytes,
            shape.mipTailFirst,
            floorLevel
        );
        device.destroy(texture);
        destroyDevice(device);
        return EXIT_FAILURE;
    }

    // One heap: the resident floor's range first (the tail, or one tile for each level from the floor down), then the pool
    // of tiles the cache hands out.
    const uint64_t floorBytes = hasTail ? shape.mipTailBytes : uint64_t(kMipCount - floorLevel) * shape.bytes;
    const uint64_t poolBase = alignUp(floorBytes, shape.bytes);
    const Result<Heap> createdHeap = device.createHeap({ .size = poolBase + uint64_t(poolTiles) * shape.bytes, .memory = Memory::Gpu, .label = "tile-pool" });
    if (!createdHeap)
    {
        std::fprintf(stderr, "createHeap failed: %s\n", createdHeap.error().message.c_str());
        device.destroy(texture);
        destroyDevice(device);
        return EXIT_FAILURE;
    }
    const Heap heap = *createdHeap;
    std::printf(
        "tile %ux%u, %u bytes; %s from level %u, %llu bytes; pool %u tiles, %llu KiB\n",
        shape.width,
        shape.height,
        shape.bytes,
        hasTail ? "mip tail" : "no mip tail, resident floor",
        floorLevel,
        static_cast<unsigned long long>(floorBytes),
        poolTiles,
        static_cast<unsigned long long>(uint64_t(poolTiles) * shape.bytes / 1024)
    );

    Queue graphics = device.queue(QueueType::Graphics);
    const Extent2D initial = window.extent();
    const Format swapchainFormat = device.capabilities().sdrSwapchainFormat;
    Swapchain swapchain =
        check(device.createSwapchain({ .nativeSurface = window.surface(), .format = swapchainFormat, .label = "sparse-streaming" }), "createSwapchain");
    example::Overlay overlay(window, device, swapchainFormat);

    ShaderLibrary library = check(device.loadShaderLibrary(embedded::kSparseStreamingLibrary, "sparse-streaming"), "loadShaderLibrary");
    const std::array colors{ ColorTarget{ .format = swapchainFormat } };
    Pipeline ground = check(
        device.createPipeline(
            GraphicsPipelineDesc{ .vertex = { library, "groundVertex" }, .fragment = { library, "groundFragment" }, .colors = colors, .label = "ground" }
        ),
        "createPipeline"
    );
    const ViewIndex view = check(device.createView(texture, {}), "createView");

    TileCache cache(shape, kTextureSize, floorLevel, poolTiles);
    const uint64_t tableBytes = uint64_t(cache.tableSize()) * sizeof(uint32_t);

    Buffer levels = check(device.createBuffer({ .size = cache.levels().size_bytes(), .label = "levels" }, std::as_bytes(cache.levels())), "createBuffer");
    // The shader reads residency and writes feedback through addresses.
    Buffer residency = check(device.createBuffer({ .size = tableBytes, .label = "residency" }), "createBuffer");
    Buffer feedback = check(device.createBuffer({ .size = tableBytes, .usage = BufferUsage::ShaderWrite, .label = "feedback" }), "createBuffer");

    // Each frame in flight has a readback slot for its feedback and an upload slot for the residency table and the tiles.
    const uint32_t framesInFlight = deviceDesc.framesInFlight;
    Buffer readback =
        check(device.createBuffer({ .size = framesInFlight * tableBytes, .memory = Memory::Readback, .label = "feedback-readback" }), "createBuffer");
    const uint64_t tableUploadBytes = alignUp(tableBytes, 512);
    // Every resident tile can be uploaded in one frame, so a level holding the whole pool can still swap a tile.
    const uint32_t uploadTiles = std::max(kUploadTiles, poolTiles);
    const uint64_t uploadSlotBytes = tableUploadBytes + uint64_t(uploadTiles) * cache.uploadBytes();
    Buffer upload = check(device.createBuffer({ .size = framesInFlight * uploadSlotBytes, .memory = Memory::Upload, .label = "tile-upload" }), "createBuffer");

    // The floor's texels: every level from the floor down to one texel, generated whole and kept in one buffer.
    std::vector<TailLevel> tail;
    uint64_t tailBytes = 0;
    for (uint32_t level = floorLevel; level < kMipCount; ++level)
    {
        const uint32_t size = std::max(1u, kTextureSize >> level);
        const uint32_t rowPitch = uint32_t(alignUp(uint64_t(size) * 4, 256));
        tail.push_back({ level, size, rowPitch, tailBytes });
        tailBytes = alignUp(tailBytes + uint64_t(rowPitch) * size, 512);
    }
    Buffer tailUpload = check(device.createBuffer({ .size = tailBytes, .memory = Memory::Upload, .label = "tail-upload" }), "createBuffer");
    for (const TailLevel& tailLevel : tail)
    {
        generateTile(
            tailLevel.level,
            0,
            0,
            tailLevel.size,
            tailLevel.size,
            0,
            0,
            tailLevel.rowPitch,
            std::span(device.cpuPointer(tailUpload) + tailLevel.offset, size_t(tailLevel.rowPitch) * tailLevel.size)
        );
    }

    const ClearColor sky{ 0.58f, 0.72f, 0.88f, 1.0f };
    std::vector<uint64_t> copiedFrames(framesInFlight, ~uint64_t{ 0 });
    uint64_t frame = 0;
    bool firstFrame = true;
    double lastReportTime = window.time();
    uint64_t totalMapped = 0;
    uint64_t totalEvicted = 0;
    uint64_t totalReuploaded = 0;
    uint64_t framesRecorded = 0;

    example::runFrames(
        window,
        device,
        swapchain,
        initial,
        // Nothing here depends on the window's size.
        {},
        [&](Texture image, Extent2D extent) {
            overlay.capture();

            const uint32_t slot = uint32_t(frame % framesInFlight);
            const uint64_t uploadBase = slot * uploadSlotBytes;

            // beginFrame retired this slot's last frame, so its feedback is complete. It is framesInFlight frames old: tiles
            // that frame wanted may be resident already, which `request` sees, or no longer needed.
            TileCache::Plan plan;
            if (frame > framesInFlight && copiedFrames[slot] == frame - framesInFlight)
            {
                const auto* wanted = reinterpret_cast<const uint32_t*>(device.cpuPointer(readback) + slot * tableBytes);
                cache.request(std::span(wanted, cache.tableSize()), frame);
                plan = cache.plan(kMaxNewPerFrame, uploadTiles, kMaxAgeFrames);
            }

            // Mapping takes effect on the graphics queue after every frame submitted before this one, which also draw with the
            // old mapping, and before this frame's list, which draws with the new one.
            std::vector<TileMapping> mappings;
            if (firstFrame)
            {
                if (hasTail)
                {
                    mappings.push_back({ .texture = texture, .region = { .mip = floorLevel }, .mipTail = true, .heap = heap, .heapOffset = 0 });
                }
                else
                {
                    // One tile for each level of the floor, each reaching its level's edge.
                    for (const TailLevel& floor : tail)
                    {
                        mappings.push_back(
                            { .texture = texture,
                              .region = { .mip = floor.level, .extent = { floor.size, floor.size, 1 } },
                              .heap = heap,
                              .heapOffset = uint64_t(floor.level - floorLevel) * shape.bytes }
                        );
                    }
                }
            }
            for (const TileCache::Tile& tile : plan.unmaps)
            {
                mappings.push_back({ .texture = texture, .region = cache.region(tile), .unmap = true });
            }
            for (const TileCache::Tile& tile : plan.maps)
            {
                mappings.push_back(
                    { .texture = texture, .region = cache.region(tile), .heap = heap, .heapOffset = poolBase + uint64_t(tile.slot) * shape.bytes }
                );
            }
            if (!mappings.empty())
            {
                graphics.mapTiles(mappings);
            }

            // Generate the texels of the new tiles, then stage every upload, the residency table first: the table says
            // exactly which tiles hold data once this frame's copies have run.
            for (const TileCache::Tile& tile : plan.maps)
            {
                cache.fill(tile);
            }
            std::byte* const staging = device.cpuPointer(upload) + uploadBase;
            cache.writeResidency(std::span(reinterpret_cast<uint32_t*>(staging), cache.tableSize()));
            for (size_t i = 0; i < plan.uploads.size(); ++i)
            {
                const TileCache::Tile& tile = plan.uploads[i];
                std::memcpy(staging + tableUploadBytes + i * cache.uploadBytes(), cache.texels(tile.slot).data(), size_t(cache.rowPitch()) * tile.height);
            }

            // One reading of the clock gives the frame one camera.
            const example::Camera camera = cameraAt(window.time());
            const Mat4 viewProj = camera.viewProjection(float(extent.width) / float(extent.height));

            CommandList list = device.acquireCommandList(QueueType::Graphics, "frame");
            overlay.prepare(list);

            // The levels this frame discards: the first frame all of them, so every level leaves Undefined; later the
            // levels that gained a tile.
            const uint32_t discarded = firstFrame ? (1u << kMipCount) - 1 : plan.discardedLevels;
            std::vector<TextureBarrier> discard;
            std::vector<TextureBarrier> restore;
            for (uint32_t level = 0; level < kMipCount; ++level)
            {
                if (((discarded >> level) & 1u) == 0)
                {
                    continue;
                }
                const SubresourceRange range{ .baseMip = level, .mipCount = 1 };
                // The discard waits for the last frame's draw to finish sampling the level. A newly mapped tile's first use is
                // a barrier from Undefined over its level, and it discards every tile the level held.
                discard.push_back(
                    { .texture = texture,
                      .range = range,
                      .srcStage = Stage::FragmentShader,
                      .dstStage = Stage::Copy,
                      .dstAccess = Access::CopyWrite,
                      .oldLayout = Layout::Undefined,
                      .newLayout = Layout::CopyDst }
                );
                restore.push_back(
                    { .texture = texture,
                      .range = range,
                      .srcStage = Stage::Copy,
                      .srcAccess = Access::CopyWrite,
                      .dstStage = Stage::FragmentShader,
                      .dstAccess = Access::ShaderRead,
                      .oldLayout = Layout::CopyDst,
                      .newLayout = Layout::ShaderRead }
                );
            }

            // The residency table and the feedback are overwritten after the last frame's draw read or wrote them and after
            // its readback copy read the feedback.
            const std::array reuse{ BufferBarrier{
                                        .buffer = residency, .srcStage = Stage::FragmentShader, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite },
                                    BufferBarrier{ .buffer = feedback, .srcStage = Stage::Copy, .dstStage = Stage::Copy, .dstAccess = Access::CopyWrite } };
            list.barrier({}, reuse, discard);

            list.beginScope("upload");
            list.copyBuffer(upload, uploadBase, residency, 0, tableBytes);
            if (firstFrame)
            {
                for (const TailLevel& tailLevel : tail)
                {
                    list.copyBufferToTexture(
                        tailUpload,
                        { .offset = tailLevel.offset, .rowPitch = tailLevel.rowPitch, .rowsPerImage = tailLevel.size },
                        texture,
                        { .mip = tailLevel.level, .extent = { tailLevel.size, tailLevel.size, 1 } }
                    );
                }
            }
            for (size_t i = 0; i < plan.uploads.size(); ++i)
            {
                const TileCache::Tile& tile = plan.uploads[i];
                if (i > 0 && plan.uploads[i - 1].level == tile.level)
                {
                    // The tiles are disjoint, but the tracker orders two writes to one mip level, not to one region of it.
                    const std::array betweenCopies{ TextureBarrier{ .texture = texture,
                                                                    .range = { .baseMip = tile.level, .mipCount = 1 },
                                                                    .srcStage = Stage::Copy,
                                                                    .srcAccess = Access::CopyWrite,
                                                                    .dstStage = Stage::Copy,
                                                                    .dstAccess = Access::CopyWrite,
                                                                    .oldLayout = Layout::CopyDst,
                                                                    .newLayout = Layout::CopyDst } };
                    list.barrier({}, {}, betweenCopies);
                }
                list.copyBufferToTexture(
                    upload,
                    { .offset = uploadBase + tableUploadBytes + i * cache.uploadBytes(), .rowPitch = cache.rowPitch(), .rowsPerImage = tile.height },
                    texture,
                    cache.region(tile)
                );
            }
            list.endScope();

            list.beginScope("feedback-clear");
            list.fillBuffer(feedback, 0, tableBytes, 0);
            list.endScope();

            // The draw reads the uploaded texels, the residency table and the cleared feedback, and writes the feedback.
            std::vector<TextureBarrier> toDraw = restore;
            toDraw.push_back(
                { .texture = image,
                  .dstStage = Stage::ColorAttachment,
                  .dstAccess = Access::ColorAttachmentWrite,
                  .oldLayout = Layout::Undefined,
                  .newLayout = Layout::ColorAttachment }
            );
            const std::array toFragment{
                BufferBarrier{ .buffer = residency,
                               .srcStage = Stage::Copy,
                               .srcAccess = Access::CopyWrite,
                               .dstStage = Stage::FragmentShader,
                               .dstAccess = Access::ShaderRead },
                BufferBarrier{ .buffer = feedback,
                               .srcStage = Stage::Copy,
                               .srcAccess = Access::CopyWrite,
                               .dstStage = Stage::FragmentShader,
                               .dstAccess = Access::ShaderWrite },
            };
            list.barrier({}, toFragment, toDraw);

            const std::array attachments{ ColorAttachment{ .texture = image, .load = LoadOp::Clear, .store = StoreOp::Store, .clear = sky } };
            list.beginRenderPass({ .colors = attachments, .area = { 0, 0, extent.width, extent.height }, .label = "ground" });
            list.setPipeline(ground);
            list.setViewport({ .width = float(extent.width), .height = float(extent.height) });
            list.setScissor({ 0, 0, extent.width, extent.height });
            const Vec3 eye = camera.eye;
            list.pushRoot(
                DrawRoot{ .viewProj = viewProj,
                          .cameraPos = { eye.x, eye.y, eye.z, 250.0f },
                          .fogColorEnd = { sky.r, sky.g, sky.b, 900.0f },
                          .levels = device.address(levels),
                          .residency = device.address(residency),
                          .feedback = device.address(feedback),
                          .texture = uint32_t(view),
                          .floorLevel = floorLevel,
                          .mipCount = kMipCount,
                          .textureSize = kTextureSize,
                          .tileWidth = shape.width,
                          .tileHeight = shape.height,
                          .feedbackMask = kFeedbackMask,
                          .planeSize = kPlaneSize }
            );
            // The shader reaches the buffers by address and the texture by heap index, which the tracker sees only through
            // declared accesses.
            const std::array bufferAccesses{ ResourceAccess{ .buffer = levels, .stage = Stage::FragmentShader, .access = Access::ShaderRead },
                                             ResourceAccess{ .buffer = residency, .stage = Stage::FragmentShader, .access = Access::ShaderRead },
                                             ResourceAccess{ .buffer = feedback, .stage = Stage::FragmentShader, .access = Access::ShaderWrite } };
            list.declareAccess(bufferAccesses);
            const std::array textureAccess{ ResourceAccess{ .texture = texture, .stage = Stage::FragmentShader, .access = Access::ShaderRead } };
            list.declareAccess(textureAccess);
            list.draw(6);
            list.endRenderPass();

            list.beginScope("feedback-readback");
            const std::array toReadback{ BufferBarrier{ .buffer = feedback,
                                                        .srcStage = Stage::FragmentShader,
                                                        .srcAccess = Access::ShaderWrite,
                                                        .dstStage = Stage::Copy,
                                                        .dstAccess = Access::CopyRead } };
            list.barrier({}, toReadback);
            list.copyBuffer(feedback, 0, readback, slot * tableBytes, tableBytes);
            list.endScope();

            overlay.draw(list, image, extent);

            const std::array toPresent{ TextureBarrier{ .texture = image,
                                                        .srcStage = Stage::ColorAttachment,
                                                        .srcAccess = Access::ColorAttachmentWrite,
                                                        .oldLayout = Layout::ColorAttachment,
                                                        .newLayout = Layout::Present } };
            list.barrier({}, {}, toPresent);
            list.end();

            graphics.submit(std::array{ list });
            graphics.present(swapchain);
            copiedFrames[slot] = frame;

            if (firstFrame)
            {
                // The tail's texels are in the recorded copies; the buffer goes once the frame that reads it retires.
                device.destroy(tailUpload);
                tailUpload = {};
                firstFrame = false;
            }

            const uint32_t reuploaded = uint32_t(plan.uploads.size() - plan.maps.size());
            totalMapped += plan.maps.size();
            totalEvicted += plan.unmaps.size();
            totalReuploaded += reuploaded;
            overlay.setRows(
                "Streaming (last frame recorded)",
                { { "resident tiles", cache.residentTiles() },
                  { "pool tiles", cache.poolTiles() },
                  { "tiles requested", plan.requested },
                  { "wanted, not resident", plan.wanted },
                  { "deferred to a later frame", plan.deferred },
                  { "tiles mapped", plan.maps.size() },
                  { "tiles evicted", plan.unmaps.size() },
                  { "levels discarded", uint64_t(std::popcount(plan.discardedLevels)) },
                  { "re-uploaded after a discard", reuploaded },
                  { "bytes uploaded", plan.uploads.size() * uint64_t(shape.bytes) } }
            );

            const double now = window.time();
            if (now - lastReportTime >= 1.0 || (frame <= 24 && plan.wanted > 0))
            {
                std::printf(
                    "frame %llu requested %u resident %u/%u mapped %llu evicted %llu re-uploaded %llu | this frame: wanted %u deferred %u mapped %zu evicted "
                    "%zu "
                    "re-uploaded %u levels 0x%x   ",
                    static_cast<unsigned long long>(frame),
                    plan.requested,
                    cache.residentTiles(),
                    cache.poolTiles(),
                    static_cast<unsigned long long>(totalMapped),
                    static_cast<unsigned long long>(totalEvicted),
                    static_cast<unsigned long long>(totalReuploaded),
                    plan.wanted,
                    plan.deferred,
                    plan.maps.size(),
                    plan.unmaps.size(),
                    reuploaded,
                    plan.discardedLevels
                );
                for (const ScopeTiming& timing : device.scopeTimings())
                {
                    std::printf("%.*s %.3f ms   ", int(timing.label.size()), timing.label.data(), timing.gpuMilliseconds);
                }
                std::printf("\n");
                lastReportTime = now;
            }

            if (++framesRecorded == maxFrames)
            {
                window.requestClose();
            }
        },
        // Match the device's frame rotation even when acquiring an image times out.
        [&](Extent2D extent) {
            ++frame;
            overlay.newFrame(extent);
        }
    );

    overlay.shutdown();
    if (tailUpload != Buffer{})
    {
        device.destroy(tailUpload);
    }
    device.destroy(upload);
    device.destroy(readback);
    device.destroy(feedback);
    device.destroy(residency);
    device.destroy(levels);
    device.destroy(view);
    device.destroy(ground);
    device.destroy(library);
    // Destroying the texture unmaps its tiles, so the heap they came from can go after it.
    device.destroy(texture);
    device.destroy(heap);
    device.destroy(swapchain);
    destroyDevice(device);
    return 0;
}
