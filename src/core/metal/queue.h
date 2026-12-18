// One Metal command queue per share group, with command-buffer serials.
//
// Every command buffer gets a serial when it is created. Serials can complete
// out of order across contexts, so "complete" is tracked per serial: a serial
// is complete once its command buffer finished, and isComplete(s) also holds
// for serials that were never used.
#pragma once

#import <Metal/Metal.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>

namespace wmgl {

class SparsePool;

class Queue {
public:
    Queue();
    ~Queue();
    id<MTLCommandQueue> mtl() const { return queue_; }

    // Creates a command buffer and reserves its serial.
    id<MTLCommandBuffer> create(uint64_t* serial);
    // Commits a command buffer created by create().
    void commit(id<MTLCommandBuffer> buffer, uint64_t serial);
    // Drops a reserved serial whose command buffer was never committed.
    void abandon(uint64_t serial);

    bool isComplete(uint64_t serial);
    bool isCommitted(uint64_t serial);
    // True when no committed command buffer is still running on the GPU.
    bool idle();
    // Blocks until the serial completes. Returns immediately for serials that
    // are not committed (their work is not visible to other contexts yet).
    void wait(uint64_t serial);
    // As wait(), giving up after timeoutNs (UINT64_MAX waits forever). True if complete.
    bool wait(uint64_t serial, uint64_t timeoutNs);
    // Fence waits: also waits while the serial is reserved but not yet
    // committed (a fence signals once its command buffer is flushed and done).
    bool waitSignaled(uint64_t serial, uint64_t timeoutNs);
    // Work that another queue does on this one's resources (MetalCL's, cl_sharing.mm).
    // beginExternal returns a serial that is in flight until endExternal, so the
    // CPU waits for it as for a command buffer, and commits a command buffer that
    // keeps what is committed after it from starting before then.
    uint64_t beginExternal();
    void endExternal(uint64_t serial);
    // Waits for the command buffers committed so far, but not for external work.
    void waitCommitted();
    // Waits until everything committed so far has completed.
    void waitIdle();
    uint64_t lastSerial();
    // Whether no serial up to this one is reserved or in flight.
    bool isCompleteThrough(uint64_t serial);

    // Memory of the group's sparse resources (sparse.h), made when first used.
    const std::shared_ptr<SparsePool>& sparse();
    void sparsePending(bool pending) { sparsePending_ = pending; }
    // Submits its collected mappings, ahead of the next command buffer.
    void submitSparse();

private:
    id<MTLCommandQueue> queue_;
    std::mutex mutex_;
    std::condition_variable completed_;
    uint64_t next_ = 1;
    std::set<uint64_t> reserved_;   // created, not committed
    std::set<uint64_t> inflight_;   // committed, not complete
    std::atomic<bool> sparsePending_{false};
    std::shared_ptr<SparsePool> sparse_;
    std::map<uint64_t, id<MTLSharedEvent>> external_;  // beginExternal's, signaled when done
};

}  // namespace wmgl
