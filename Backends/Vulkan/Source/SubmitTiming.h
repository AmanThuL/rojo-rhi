//----------------------------------------------------------------------------------------------------------------------
/// @file SubmitTiming.h
/// @brief Declares the Vulkan backend's private, test-only seam that reports each submission's GPU time.
//----------------------------------------------------------------------------------------------------------------------
#pragma once

#include <rojoRHI/RHI.h>

#include <cstdint>

// This seam is not part of RojoRHI's interface: no public header declares it, and its only user is the benchmark
// harness, which measures the GPU time of RojoRHI's submissions with the same two timestamps the native arm writes.
namespace rojoRHI::vulkan {
    struct SubmitTime
    {
        QueueType queue;
        uint64_t serial; // Per queue, counted from 1 from the first submission with lists after setSubmitTiming.
        double gpuStartSeconds;
        double gpuEndSeconds;
        bool failed;
    };

    using SubmitTimingCallback = void (*)(void* user, const SubmitTime& time);

    // Attaches `callback` to `queue`; a null callback detaches. While attached, each Queue::submit with lists makes one
    // report, from its first list's first timestamp to its last list's last, in seconds of QueryPerformanceCounter, so
    // every queue shares one time base; only lists acquired after this call are timed. Attachment logs and aborts if
    // the required clock domain or calibration is unavailable. A submission without lists makes no report and takes
    // no serial. Reports are made only inside drainSubmitTiming, on its thread. Submitting makes no native call for
    // the seam. Detaching never blocks and discards unreported submissions. Each attachment's memory stays until
    // destroyDevice. A report is `failed`, with zero times, when its first or last list was acquired
    // outside this attachment, the queue writes no timestamps, more submissions or lists were recorded between drains
    // than the seam holds, or completion or a valid timestamp cannot be obtained. No native call of the seam counts
    // in Device::counters. The caller serializes submit, setSubmitTiming and drainSubmitTiming on one queue; lists may
    // be acquired on any thread meanwhile.
    void setSubmitTiming(Queue queue, SubmitTimingCallback callback, void* user);

    // Polls query availability for up to 60 seconds per pending submission and reports on the calling thread in
    // serial order. Returns at once, making no native call, while the queue is detached or has nothing to report.
    void drainSubmitTiming(Queue queue);
} // namespace rojoRHI::vulkan
