#include "core/metal/transient.h"

#include <algorithm>
#include <cstdlib>

#include "core/metal/device.h"
#include "core/stats.h"
#include "core/util/log.h"

namespace wmgl {

namespace {
constexpr size_t kChunkSize = 4u << 20;
}

size_t TransientAllocator::budget() {
    // WINEMETALGL_TRANSIENT_MB, or an eighth of the memory Metal recommends
    // for the device (2 GB on a 16 GB Mac), at least 256 MB.
    static const size_t bytes = [] {
        if (const char* v = std::getenv("WINEMETALGL_TRANSIENT_MB"); v && *v) {
            const unsigned long long mb = std::strtoull(v, nullptr, 10);
            if (mb) return static_cast<size_t>(mb) << 20;
        }
        return std::max<size_t>(size_t{256} << 20, static_cast<size_t>(Device::get().caps().workingSetBytes / 8));
    }();
    return bytes;
}

TransientAllocation TransientAllocator::allocate(size_t size, uint64_t serial, size_t alignment) {
    size = std::max<size_t>(size, 4);
    stats::count(&stats::Frame::transientBytes, size);
    // Each context owns its allocator and only appends, so earlier regions of
    // a chunk stay valid while their command buffers run. A chunk is rewound
    // only once the last command buffer that used it has completed.
    if (current_ != SIZE_MAX) {
        Chunk& chunk = chunks_[current_];
        const size_t start = (chunk.used + alignment - 1) / alignment * alignment;
        if (start + size <= chunk.buffer.length) {
            chunk.used = start + size;
            chunk.lastSerial = std::max(chunk.lastSerial, serial);
            return {chunk.buffer, start, static_cast<uint8_t*>(chunk.buffer.contents) + start};
        }
    }
    for (size_t i = 0; i < chunks_.size(); ++i) {
        Chunk& chunk = chunks_[i];
        if (i == current_ || chunk.buffer.length < size) continue;
        if (chunk.lastSerial == serial || !queue_.isComplete(chunk.lastSerial)) continue;
        chunk.used = size;
        chunk.lastSerial = serial;
        current_ = i;
        return {chunk.buffer, 0, chunk.buffer.contents};
    }
    // Past the budget, the oldest work still running is waited for and its
    // chunk taken, instead of a new one: when the GPU is behind (geometry
    // shader emulation captures hundreds of megabytes a frame, and a shader
    // pack that voxelizes the world that way had 14 GB of chunks waiting for
    // frames the GPU had yet to draw), the CPU slows to its pace rather than
    // filling memory. Only committed work can be waited for (not `serial`'s
    // own, which this allocation is for).
    if (bytes_ + std::max(kChunkSize, size) > budget()) {
        size_t oldest = SIZE_MAX;
        uint64_t newest = 0;
        for (size_t i = 0; i < chunks_.size(); ++i) {
            const Chunk& chunk = chunks_[i];
            if (i == current_ || chunk.lastSerial >= serial || !queue_.isCommitted(chunk.lastSerial)) continue;
            newest = std::max(newest, chunk.lastSerial);
            if (chunk.buffer.length < size) continue;
            if (oldest == SIZE_MAX || chunk.lastSerial < chunks_[oldest].lastSerial) oldest = i;
        }
        stats::Timer timer(&stats::Frame::waitNanos);
        if (oldest != SIZE_MAX) {
            Chunk& chunk = chunks_[oldest];
            queue_.wait(chunk.lastSerial);
            if (queue_.isComplete(chunk.lastSerial)) {
                chunk.used = size;
                chunk.lastSerial = serial;
                current_ = oldest;
                return {chunk.buffer, 0, chunk.buffer.contents};
            }
        } else if (newest) {
            // No chunk is large enough: the large ones go once all of the
            // earlier work is done, and a new one is made.
            queue_.wait(newest);
            for (size_t i = chunks_.size(); i-- > 0;) {
                if (i == current_ || chunks_[i].buffer.length <= kChunkSize || !queue_.isComplete(chunks_[i].lastSerial)) continue;
                bytes_ -= chunks_[i].buffer.length;
                chunks_.erase(chunks_.begin() + static_cast<long>(i));
                if (current_ != SIZE_MAX && current_ > i) --current_;
            }
        }
    }
    if (size > kChunkSize) {
        // Chunks made for one large allocation go once their work is done,
        // so a few huge draws do not keep their memory.
        for (size_t i = chunks_.size(); i-- > 0;) {
            if (i == current_ || chunks_[i].buffer.length <= kChunkSize || !queue_.isComplete(chunks_[i].lastSerial)) continue;
            bytes_ -= chunks_[i].buffer.length;
            chunks_.erase(chunks_.begin() + static_cast<long>(i));
            if (current_ != SIZE_MAX && current_ > i) --current_;
        }
    }
    Chunk chunk;
    chunk.buffer = [Device::get().mtl() newBufferWithLength:std::max(kChunkSize, size)
                                                    options:MTLResourceStorageModeShared |
                                                            MTLResourceCPUCacheModeWriteCombined];
    if (!chunk.buffer) {
        logOnce(LogLevel::Warn, LogCategory::Gpu, "transient-memory", "no GPU memory for %zu bytes of per-draw data",
                size);
        return {};
    }
    chunk.buffer.label = @"WineMetalGL transient";
    chunk.used = size;
    chunk.lastSerial = serial;
    bytes_ += chunk.buffer.length;
    chunks_.push_back(chunk);
    current_ = chunks_.size() - 1;
    return {chunk.buffer, 0, chunk.buffer.contents};
}

}  // namespace wmgl
