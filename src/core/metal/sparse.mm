#include "core/metal/sparse.h"

#include <mach/mach.h>

#include <algorithm>

#include "core/metal/device.h"
#include "core/metal/queue.h"
#include "core/util/log.h"

// Placement sparse resources and the Metal 4 command queue came with the
// macOS 26 SDK; DeviceCaps::placementSparse is false without them.
#if !TARGET_OS_SIMULATOR && (defined(__MAC_26_0) || defined(__IPHONE_26_0))
#define WMGL_PLACEMENT_SPARSE 1
#else
#define WMGL_PLACEMENT_SPARSE 0
#endif

namespace wmgl {

namespace {

constexpr size_t kMinHeapTiles = (4u << 20) / kSparseTileBytes;
constexpr size_t kMaxHeapTiles = (64u << 20) / kSparseTileBytes;

NSUInteger sliceCount(id<MTLTexture> texture) {
    return texture.arrayLength *
           (texture.textureType == MTLTextureTypeCube || texture.textureType == MTLTextureTypeCubeArray ? 6 : 1);
}

}  // namespace

MTLSize sparsePageSize(MTLTextureType type, MTLPixelFormat format) {
    if (!Device::get().caps().placementSparse || format == MTLPixelFormatInvalid) return MTLSizeMake(0, 0, 0);
    const bool multisample = type == MTLTextureType2DMultisample || type == MTLTextureType2DMultisampleArray;
    return [Device::get().mtl() sparseTileSizeWithTextureType:type pixelFormat:format sampleCount:multisample ? 2 : 1
                                               sparsePageSize:MTLSparsePageSize64];
}

// ------------------------------------------------------------ the pool

SparsePool::SparsePool(Queue& queue) : queue_(&queue) {
#if WMGL_PLACEMENT_SPARSE
    if (@available(macOS 26.0, iOS 26.0, *)) {
        id<MTLDevice> device = Device::get().mtl();
        id<MTL4CommandQueue> mapping = [device newMTL4CommandQueue];
        MTLResidencySetDescriptor* desc = [MTLResidencySetDescriptor new];
        desc.label = @"WineMetalGL sparse heaps";
        id<MTLResidencySet> residency = [device newResidencySetWithDescriptor:desc error:nil];
        event_ = [device newSharedEvent];
        if (mapping && residency && event_) {
            [queue.mtl() addResidencySet:residency];
            [mapping addResidencySet:residency];
            mappingQueue_ = mapping;
            residency_ = residency;
        }
    }
#endif
}

bool SparsePool::addHeap(size_t tiles, Use use) {
#if WMGL_PLACEMENT_SPARSE
    if (@available(macOS 26.0, iOS 26.0, *)) {
        if (!residency_) return false;
        // Heaps grow with the memory in use, so that a small texture does not
        // take 64 MB and a large one does not take hundreds of heaps.
        size_t inUse = 0;
        for (const Heap& heap : heaps_)
            if (heap.mtl) inUse += heap.tiles;
        const size_t wanted = std::max(tiles, std::clamp(inUse / 4, kMinHeapTiles, kMaxHeapTiles));
        MTLHeapDescriptor* desc = [MTLHeapDescriptor new];
        desc.type = MTLHeapTypePlacement;
        desc.storageMode = use == Use::Buffer ? MTLStorageModeShared : MTLStorageModePrivate;
        desc.hazardTrackingMode = MTLHazardTrackingModeUntracked;  // the resources mapped to it are tracked
        desc.maxCompatiblePlacementSparsePageSize = MTLSparsePageSize64;
        desc.size = wanted * kSparseTileBytes;
        Heap heap;
        heap.mtl = [Device::get().mtl() newHeapWithDescriptor:desc];
        heap.tiles = static_cast<uint32_t>(wanted);
        if (!heap.mtl && wanted > tiles) {
            desc.size = tiles * kSparseTileBytes;
            heap.mtl = [Device::get().mtl() newHeapWithDescriptor:desc];
            heap.tiles = static_cast<uint32_t>(tiles);
        }
        if (!heap.mtl) return false;
        heap.mtl.label = @"WineMetalGL sparse pages";
        heap.use = use;
        heap.freeTiles = heap.tiles;
        heap.free[0] = heap.tiles;
        if (use == Use::Buffer) {
            heap.whole = [heap.mtl newBufferWithLength:heap.tiles * kSparseTileBytes
                                               options:MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked
                                                offset:0];
            if (!heap.whole.contents) return false;
        }
        id<MTLResidencySet> residency = residency_;
        [residency addAllocation:heap.mtl];
        [residency commit];
        for (Heap& slot : heaps_)
            if (!slot.mtl) return slot = std::move(heap), true;
        heaps_.push_back(std::move(heap));
        return true;
    }
#endif
    (void)tiles, (void)use;
    return false;
}

void SparsePool::giveBack(const SparseTile& tile) {
    Heap& heap = heaps_[tile.heap];
    uint32_t first = tile.index, count = 1;
    auto after = heap.free.lower_bound(first);
    if (after != heap.free.begin()) {
        auto before = std::prev(after);
        if (before->first + before->second == first) {
            first = before->first;
            count += before->second;
            heap.free.erase(before);
        }
    }
    if (after != heap.free.end() && after->first == tile.index + 1) {
        count += after->second;
        heap.free.erase(after);
    }
    heap.free[first] = count;
    ++heap.freeTiles;
}

void SparsePool::collect() {
    bool gave = false;
    while (!retired_.empty() && (!queue_ || queue_->isCompleteThrough(retired_.front().serial))) {
        for (const SparseTile& tile : retired_.front().tiles) giveBack(tile);
        retired_.pop_front();
        gave = true;
    }
    if (!gave) return;
#if WMGL_PLACEMENT_SPARSE
    if (@available(macOS 26.0, iOS 26.0, *)) {
        // Unused heaps go, but for one of each use: pages come and go.
        bool spare[2] = {}, removed = false;
        id<MTLResidencySet> residency = residency_;
        for (Heap& heap : heaps_) {
            if (!heap.mtl || heap.freeTiles != heap.tiles) continue;
            bool& kept = spare[static_cast<int>(heap.use)];
            if (!kept) {
                kept = true;
                continue;
            }
            [residency removeAllocation:heap.mtl];
            heap = Heap();
            removed = true;
        }
        if (removed) [residency commit];
    }
#endif
}

bool SparsePool::allocate(size_t count, Use use, std::vector<SparseTile>& out) {
    out.clear();
    if (!count) return true;
    std::lock_guard<std::mutex> lock(mutex_);
    collect();
    size_t free = 0;
    for (const Heap& heap : heaps_)
        if (heap.mtl && heap.use == use) free += heap.freeTiles;
    if (free < count && !addHeap(count - free, use)) return false;
    out.reserve(count);
    for (uint32_t h = 0; h < heaps_.size() && out.size() < count; ++h) {
        Heap& heap = heaps_[h];
        if (!heap.mtl || heap.use != use) continue;
        while (!heap.free.empty() && out.size() < count) {
            // A run with room for all that is left, else the first one.
            const uint32_t left = static_cast<uint32_t>(count - out.size());
            auto run = std::find_if(heap.free.begin(), heap.free.end(), [&](const auto& r) { return r.second >= left; });
            if (run == heap.free.end()) run = heap.free.begin();
            const uint32_t first = run->first, length = run->second, taken = std::min(left, length);
            heap.free.erase(run);
            if (taken < length) heap.free[first + taken] = length - taken;
            heap.freeTiles -= taken;
            for (uint32_t i = 0; i < taken; ++i) out.push_back({h, first + i});
        }
    }
    return true;
}

void SparsePool::release(const std::vector<SparseTile>& tiles) {
    if (tiles.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    // Command buffers still being recorded may use them too: their serials
    // are reserved already.
    retired_.push_back({queue_ ? queue_->lastSerial() : 0, tiles});
}

uint8_t* SparsePool::contents(const SparseTile& tile) {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<uint8_t*>(heaps_[tile.heap].whole.contents) + tile.index * kSparseTileBytes;
}

const SparseTile* SparsePool::filled(const std::array<uint8_t, 16>& pattern) {
#if WMGL_PLACEMENT_SPARSE
    if (@available(macOS 26.0, iOS 26.0, *)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (auto it = filled_.find(pattern); it != filled_.end()) return &it->second;
        }
        std::vector<SparseTile> tile;
        if (!allocate(1, Use::Texture, tile)) return nullptr;
        id<MTLDevice> device = Device::get().mtl();
        id<MTLBuffer> from = [device newBufferWithLength:kSparseTileBytes options:MTLResourceStorageModeShared];
        id<MTLBuffer> to = [device newBufferWithLength:kSparseTileBytes options:MTLResourceStorageModePrivate
                               placementSparsePageSize:MTLSparsePageSize64];
        if (!from || !to) return release(tile), nullptr;
        for (size_t i = 0; i < kSparseTileBytes; i += pattern.size())
            std::memcpy(static_cast<uint8_t*>(from.contents) + i, pattern.data(), pattern.size());
        map(to, 0, 1, tile[0]);
        submit();
        std::lock_guard<std::mutex> lock(mutex_);
        if (!queue_) return nullptr;
        // Nothing orders the textures' lookups after this copy into the
        // buffer: it is waited for, once for each pattern.
        id<MTLCommandBuffer> fill = [queue_->mtl() commandBuffer];
        fill.label = @"WineMetalGL residency tile";
        id<MTLBlitCommandEncoder> blit = [fill blitCommandEncoder];
        [blit copyFromBuffer:from sourceOffset:0 toBuffer:to destinationOffset:0 size:kSparseTileBytes];
        [blit endEncoding];
        [fill commit];
        [fill waitUntilCompleted];
        return &(filled_[pattern] = tile[0]);
    }
#endif
    (void)pattern;
    return nullptr;
}

void SparsePool::map(id<MTLBuffer> buffer, NSUInteger page, NSUInteger count, const SparseTile& first) {
    std::lock_guard<std::mutex> lock(mutex_);
    Mapping m;
    m.buffer = buffer;
    m.heap = first.mapped() ? heaps_[first.heap].mtl : nil;
    m.region = MTLRegionMake1D(page, count);
    m.heapOffset = first.index;
    unmaps_ = unmaps_ || !m.heap;
    pending_.push_back(m);
    if (queue_) queue_->sparsePending(true);
}

void SparsePool::map(id<MTLTexture> texture, NSUInteger level, NSUInteger slice, MTLRegion tiles, const SparseTile& first) {
    std::lock_guard<std::mutex> lock(mutex_);
    Mapping m;
    m.texture = texture;
    m.heap = first.mapped() ? heaps_[first.heap].mtl : nil;
    m.region = tiles;
    m.level = level;
    m.slice = slice;
    m.heapOffset = first.index;
    unmaps_ = unmaps_ || !m.heap;
    pending_.push_back(m);
    if (queue_) queue_->sparsePending(true);
}

void SparsePool::submit() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_.empty() || !queue_) return;
#if WMGL_PLACEMENT_SPARSE
    if (@available(macOS 26.0, iOS 26.0, *)) {
        id<MTL4CommandQueue> mapping = mappingQueue_;
        if (unmaps_) {
            // The command buffers so far may use the pages that go.
            id<MTLCommandBuffer> before = [queue_->mtl() commandBuffer];
            before.label = @"WineMetalGL before sparse mappings";
            [before encodeSignalEvent:event_ value:++eventValue_];
            [before commit];
            [mapping waitForEvent:event_ value:eventValue_];
        }
        // Consecutive mappings of one resource to one heap go as one call,
        // with a signal after each: without those, the mapping queue stops
        // for good (macOS 27.4, M6) when calls alternate between textures
        // with and without MTLTextureUsageShaderWrite, as color and depth
        // textures are.
        std::vector<MTL4UpdateSparseBufferMappingOperation> buffers;
        std::vector<MTL4UpdateSparseTextureMappingOperation> textures;
        for (size_t i = 0; i < pending_.size();) {
            const Mapping& first = pending_[i];
            buffers.clear();
            textures.clear();
            for (; i < pending_.size(); ++i) {
                const Mapping& m = pending_[i];
                if (m.buffer != first.buffer || m.texture != first.texture || m.heap != first.heap) break;
                const MTLSparseTextureMappingMode mode =
                    m.heap ? MTLSparseTextureMappingModeMap : MTLSparseTextureMappingModeUnmap;
                if (m.buffer) buffers.push_back({mode, NSMakeRange(m.region.origin.x, m.region.size.width), m.heapOffset});
                else textures.push_back({mode, m.region, m.level, m.slice, m.heapOffset});
            }
            if (first.buffer)
                [mapping updateBufferMappings:first.buffer heap:first.heap operations:buffers.data() count:buffers.size()];
            else
                [mapping updateTextureMappings:first.texture heap:first.heap operations:textures.data() count:textures.size()];
            [mapping signalEvent:event_ value:++eventValue_];
        }
        id<MTLCommandBuffer> after = [queue_->mtl() commandBuffer];
        after.label = @"WineMetalGL after sparse mappings";
        [after encodeWaitForEvent:event_ value:eventValue_];
        [after commit];
    }
#endif
    pending_.clear();
    unmaps_ = false;
    queue_->sparsePending(false);
}

void SparsePool::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_ = nullptr;
    pending_.clear();
}

// ------------------------------------------------------------ buffers

std::shared_ptr<SparseBuffer> SparseBuffer::make(const std::shared_ptr<SparsePool>& pool, size_t size) {
#if WMGL_PLACEMENT_SPARSE
    if (@available(macOS 26.0, iOS 26.0, *)) {
        auto buffer = std::make_shared<SparseBuffer>();
        const size_t pages = (size + kSparseTileBytes - 1) / kSparseTileBytes;
        buffer->pool_ = pool;
        buffer->mtl_ = [Device::get().mtl() newBufferWithLength:pages * kSparseTileBytes options:MTLResourceStorageModePrivate
                                        placementSparsePageSize:MTLSparsePageSize64];
        if (!buffer->mtl_) return nullptr;
        vm_address_t address = 0;
        if (vm_allocate(mach_task_self(), &address, pages * kSparseTileBytes, VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
            return nullptr;
        buffer->view_ = reinterpret_cast<uint8_t*>(address);
        buffer->viewBytes_ = pages * kSparseTileBytes;
        buffer->tiles_.resize(pages);
        return buffer;
    }
#endif
    (void)pool, (void)size;
    return nullptr;
}

SparseBuffer::~SparseBuffer() {
    std::vector<SparseTile> mapped;
    for (const SparseTile& tile : tiles_)
        if (tile.mapped()) mapped.push_back(tile);
    pool_->release(mapped);
    if (view_) vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(view_), viewBytes_);
}

bool SparseBuffer::commit(size_t firstPage, size_t count) {
    std::vector<size_t> pages;
    for (size_t i = firstPage; i < firstPage + count; ++i)
        if (!tiles_[i].mapped()) pages.push_back(i);
    std::vector<SparseTile> tiles;
    if (!pool_->allocate(pages.size(), SparsePool::Use::Buffer, tiles)) return false;
    for (size_t i = 0; i < pages.size();) {
        size_t run = 1;
        while (i + run < pages.size() && pages[i + run] == pages[i] + run && tiles[i + run].heap == tiles[i].heap &&
               tiles[i + run].index == tiles[i].index + run)
            ++run;
        vm_address_t at = reinterpret_cast<vm_address_t>(view_ + pages[i] * kSparseTileBytes);
        vm_prot_t current, maximum;
        if (vm_remap(mach_task_self(), &at, run * kSparseTileBytes, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                     mach_task_self(), reinterpret_cast<vm_address_t>(pool_->contents(tiles[i])), FALSE, &current, &maximum,
                     VM_INHERIT_NONE) != KERN_SUCCESS) {
            // The pages from here on stay uncommitted.
            pool_->release(std::vector<SparseTile>(tiles.begin() + static_cast<std::ptrdiff_t>(i), tiles.end()));
            return false;
        }
        pool_->map(mtl_, pages[i], run, tiles[i]);
        for (size_t j = 0; j < run; ++j) tiles_[pages[i + j]] = tiles[i + j];
        i += run;
    }
    return true;
}

void SparseBuffer::decommit(size_t firstPage, size_t count) {
    std::vector<SparseTile> mapped;
    for (size_t i = firstPage; i < firstPage + count; ++i)
        if (tiles_[i].mapped()) mapped.push_back(tiles_[i]);
    if (mapped.empty()) return;
    pool_->map(mtl_, firstPage, count, SparseTile());
    std::fill_n(tiles_.begin() + static_cast<std::ptrdiff_t>(firstPage), count, SparseTile());
    vm_address_t at = reinterpret_cast<vm_address_t>(view_ + firstPage * kSparseTileBytes);
    vm_allocate(mach_task_self(), &at, count * kSparseTileBytes, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
    pool_->release(mapped);
}

// ------------------------------------------------------------ textures

SparseTexture::SparseTexture(std::shared_ptr<SparsePool> pool, id<MTLTexture> texture, MTLSize tile)
    : pool_(std::move(pool)), mtl_(texture), tile_(tile) {
    volume_ = texture.textureType == MTLTextureType3D;
    slices_ = sliceCount(texture);
    tailLevel_ = std::min(texture.firstMipmapInTail, texture.mipmapLevelCount);
    tailTiles_ = tailLevel_ < texture.mipmapLevelCount ? (texture.tailSizeInBytes + kSparseTileBytes - 1) / kSparseTileBytes : 0;
}

SparseTexture::~SparseTexture() {
    std::vector<SparseTile> mapped = std::move(tail_);
    for (const auto& [key, grid] : grids_)
        for (const SparseTile& t : grid.tiles)
            if (t.mapped()) mapped.push_back(t);
    pool_->release(mapped);
}

bool SparseTexture::commitTail(bool commit, std::vector<Fresh>* fresh) {
    if (commit == !tail_.empty() || !tailTiles_) return true;
    const MTLRegion region = MTLRegionMake1D(0, tailTiles_);
    if (!commit) {
        for (NSUInteger slice = 0; slice < slices_; ++slice) pool_->map(mtl_, tailLevel_, slice, region, SparseTile());
        for (NSUInteger slice = 0; slice < slices_; ++slice) mapResidency(tailLevel_, slice, region, false);
        pool_->release(tail_);
        tail_.clear();
        return true;
    }
    if (!pool_->allocate(tailTiles_ * slices_, SparsePool::Use::Texture, tail_)) return false;
    for (NSUInteger slice = 0; slice < slices_; ++slice)
        for (NSUInteger i = 0; i < tailTiles_;) {
            const SparseTile& first = tail_[slice * tailTiles_ + i];
            NSUInteger run = 1;
            while (i + run < tailTiles_ && tail_[slice * tailTiles_ + i + run].heap == first.heap &&
                   tail_[slice * tailTiles_ + i + run].index == first.index + run)
                ++run;
            pool_->map(mtl_, tailLevel_, slice, MTLRegionMake1D(i, run), first);
            i += run;
        }
    for (NSUInteger slice = 0; slice < slices_; ++slice) mapResidency(tailLevel_, slice, region, true);
    if (fresh)
        for (NSUInteger level = tailLevel_; level < mtl_.mipmapLevelCount; ++level) {
            const NSUInteger planes = volume_ ? std::max<NSUInteger>(1, mtl_.depth >> level) : slices_;
            for (NSUInteger z = 0; z < planes; ++z)
                fresh->push_back({level, MTLRegionMake3D(0, 0, z, std::max<NSUInteger>(1, mtl_.width >> level),
                                                         std::max<NSUInteger>(1, mtl_.height >> level), 1)});
        }
    return true;
}

bool SparseTexture::commitGrid(NSUInteger level, NSUInteger z, MTLRegion tiles, bool commit, std::vector<Fresh>* fresh) {
    const NSUInteger across = (std::max<NSUInteger>(1, mtl_.width >> level) + tile_.width - 1) / tile_.width;
    const NSUInteger down = (std::max<NSUInteger>(1, mtl_.height >> level) + tile_.height - 1) / tile_.height;
    const uint64_t key = static_cast<uint64_t>(level) << 32 | z;
    auto found = grids_.find(key);
    if (found == grids_.end()) {
        if (!commit) return true;
        found = grids_.emplace(key, Grid{std::vector<SparseTile>(across * down)}).first;
    }
    Grid& grid = found->second;
    tiles.origin.z = volume_ ? z : 0;
    tiles.size.depth = 1;
    const NSUInteger slice = volume_ ? 0 : z;
    std::vector<SparseTile*> changed;
    for (NSUInteger y = tiles.origin.y; y < tiles.origin.y + tiles.size.height; ++y)
        for (NSUInteger x = tiles.origin.x; x < tiles.origin.x + tiles.size.width; ++x) {
            SparseTile& t = grid.tiles[y * across + x];
            if (t.mapped() != commit) changed.push_back(&t);
        }
    if (changed.empty()) return true;
    std::vector<SparseTile> memory;
    if (!commit) {
        for (SparseTile* t : changed) {
            memory.push_back(*t);
            *t = SparseTile();
        }
        pool_->map(mtl_, level, slice, tiles, SparseTile());
        mapResidency(level, slice, tiles, false);
        pool_->release(memory);
        return true;
    }
    if (!pool_->allocate(changed.size(), SparsePool::Use::Texture, memory)) return false;
    mapResidency(level, slice, tiles, true);
    for (size_t i = 0; i < changed.size(); ++i) {
        *changed[i] = memory[i];
        if (!fresh) continue;
        const size_t at = static_cast<size_t>(changed[i] - grid.tiles.data());
        const NSUInteger x = at % across * tile_.width, y = at / across * tile_.height;
        fresh->push_back({level, MTLRegionMake3D(x, y, z, std::min(tile_.width, std::max<NSUInteger>(1, mtl_.width >> level) - x),
                                                 std::min(tile_.height, std::max<NSUInteger>(1, mtl_.height >> level) - y), 1)});
    }
    // Metal fills a region row by row from consecutive tiles of a heap.
    const bool oneRun = memory.front().heap == memory.back().heap &&
                        memory.back().index - memory.front().index == memory.size() - 1 &&
                        std::is_sorted(memory.begin(), memory.end(), [](const auto& a, const auto& b) { return a.index < b.index; });
    if (oneRun && changed.size() == tiles.size.width * tiles.size.height) {
        pool_->map(mtl_, level, slice, tiles, memory.front());
        return true;
    }
    for (size_t i = 0; i < changed.size();) {
        const size_t at = static_cast<size_t>(changed[i] - grid.tiles.data());
        size_t run = 1;
        while (i + run < changed.size() && changed[i + run] == changed[i] + run && (at + run) % across &&
               memory[i + run].heap == memory[i].heap && memory[i + run].index == memory[i].index + run)
            ++run;
        pool_->map(mtl_, level, slice, MTLRegionMake3D(at % across, at / across, tiles.origin.z, run, 1, 1), memory[i]);
        i += run;
    }
    return true;
}

void SparseTexture::mapResidency(NSUInteger level, NSUInteger slice, MTLRegion tiles, bool commit) {
    if (!residency_) return;
    if (!commit) return pool_->map(residency_, level, slice, tiles, SparseTile());
    for (NSUInteger y = 0; y < tiles.size.height; ++y)
        for (NSUInteger x = 0; x < tiles.size.width; ++x)
            pool_->map(residency_, level, slice,
                       MTLRegionMake3D(tiles.origin.x + x, tiles.origin.y + y, tiles.origin.z, 1, 1, 1), ones_);
}

bool SparseTexture::makeResidency() {
#if WMGL_PLACEMENT_SPARSE
    if (@available(macOS 26.0, iOS 26.0, *)) {
        // Texels of a size have pages of a size, whatever the format. Its
        // first component is one when every byte is 0xff, as a float, or (in
        // a block of BC4) as both ends of the block's range.
        MTLPixelFormat format = MTLPixelFormatInvalid;
        std::array<uint8_t, 16> ones;
        ones.fill(0xff);
        const size_t texels = tile_.width * tile_.height * mtl_.sampleCount;
        switch (texels ? kSparseTileBytes * 2 / texels : 0) {
        case 1:
            format = MTLPixelFormatBC4_RUnorm;
            ones = {0xff, 0xff, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
            break;
        case 2: format = MTLPixelFormatR8Unorm; break;
        case 4: format = MTLPixelFormatRG8Unorm; break;
        case 8: format = MTLPixelFormatRGBA8Unorm; break;
        case 16: format = MTLPixelFormatRGBA16Unorm; break;
        case 32:
            format = MTLPixelFormatRGBA32Float;
            for (size_t i = 0; i < ones.size(); ++i) ones[i] = std::array<uint8_t, 4>{0, 0, 0x80, 0x3f}[i % 4];
            break;
        default: return false;
        }
        MTLTextureDescriptor* desc = [MTLTextureDescriptor new];
        desc.textureType = mtl_.textureType;
        desc.pixelFormat = format;
        desc.width = mtl_.width;
        desc.height = mtl_.height;
        desc.depth = mtl_.depth;
        desc.arrayLength = mtl_.arrayLength;
        desc.mipmapLevelCount = mtl_.mipmapLevelCount;
        desc.sampleCount = mtl_.sampleCount;
        desc.storageMode = MTLStorageModePrivate;
        // Nothing writes it, but the first level of the tail depends on the flag.
        desc.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView | (mtl_.usage & MTLTextureUsageShaderWrite);
        desc.placementSparsePageSize = MTLSparsePageSize64;
        const MTLSize tile = [Device::get().mtl() sparseTileSizeWithTextureType:desc.textureType pixelFormat:format
                                                                    sampleCount:desc.sampleCount
                                                                 sparsePageSize:MTLSparsePageSize64];
        if (tile.width != tile_.width || tile.height != tile_.height) return false;
        id<MTLTexture> texture = [Device::get().mtl() newTextureWithDescriptor:desc];
        if (!texture || std::min(texture.firstMipmapInTail, texture.mipmapLevelCount) != tailLevel_) return false;
        const SparseTile* filled = pool_->filled(ones);
        if (!filled) return false;
        texture.label = @"WineMetalGL residency";
        ones_ = *filled;
        residency_ = texture;
        for (const auto& [key, grid] : grids_) {
            const NSUInteger level = key >> 32, z = key & 0xffffffff;
            const NSUInteger across = (std::max<NSUInteger>(1, mtl_.width >> level) + tile_.width - 1) / tile_.width;
            for (size_t i = 0; i < grid.tiles.size(); ++i)
                if (grid.tiles[i].mapped())
                    mapResidency(level, volume_ ? 0 : z, MTLRegionMake3D(i % across, i / across, volume_ ? z : 0, 1, 1, 1), true);
        }
        if (!tail_.empty())
            for (NSUInteger slice = 0; slice < slices_; ++slice) mapResidency(tailLevel_, slice, MTLRegionMake1D(0, tailTiles_), true);
        return true;
    }
#endif
    return false;
}

id<MTLTexture> SparseTexture::residency(id<MTLTexture> view) {
    if (!view || residencyFailed_) return nil;
    if (!residency_ && !makeResidency()) {
        residencyFailed_ = true;
        WMGL_WARN(Texture, "no residency texture (pages of %lux%lu, %lu samples): sparse lookups say all of its texels have memory",
                  static_cast<unsigned long>(tile_.width), static_cast<unsigned long>(tile_.height),
                  static_cast<unsigned long>(mtl_.sampleCount));
        return nil;
    }
    const auto faces = [](id<MTLTexture> t) -> NSUInteger {
        return t.textureType == MTLTextureTypeCube || t.textureType == MTLTextureTypeCubeArray ? 6 : 1;
    };
    NSUInteger level = 0, slice = 0;
    id<MTLTexture> root = view;
    for (; root.parentTexture; root = root.parentTexture) {
        level += root.parentRelativeLevel;
        slice += root.parentRelativeSlice;
    }
    if (root != mtl_) return nil;
    if (view == mtl_) return residency_;
    const std::array<NSUInteger, 5> key = {view.textureType, level, view.mipmapLevelCount, slice, view.arrayLength * faces(view)};
    __strong id<MTLTexture>& made = residencyViews_[key];
    if (!made)
        made = [residency_ newTextureViewWithPixelFormat:residency_.pixelFormat
                                             textureType:view.textureType
                                                  levels:NSMakeRange(level, view.mipmapLevelCount)
                                                  slices:NSMakeRange(slice, key[4])];
    return made;
}

bool SparseTexture::commit(NSUInteger level, MTLRegion texels, bool commit, std::vector<Fresh>* fresh) {
    if (level >= tailLevel_) return commitTail(commit, fresh);
    const NSUInteger x0 = texels.origin.x / tile_.width, y0 = texels.origin.y / tile_.height;
    const NSUInteger x1 = (texels.origin.x + texels.size.width + tile_.width - 1) / tile_.width;
    const NSUInteger y1 = (texels.origin.y + texels.size.height + tile_.height - 1) / tile_.height;
    for (NSUInteger z = texels.origin.z; z < texels.origin.z + texels.size.depth; ++z)
        if (!commitGrid(level, z, MTLRegionMake2D(x0, y0, x1 - x0, y1 - y0), commit, fresh)) return false;
    return true;
}

}  // namespace wmgl
