// Memory for sparse buffers and textures (GL_ARB_sparse_buffer,
// GL_ARB_sparse_texture): Metal's placement sparse resources take address
// space only, and 64 KB tiles of placement heaps are mapped into them as
// glBufferPageCommitmentARB and glTexPageCommitmentARB commit pages.
//
// Mappings are made by a Metal 4 command queue, in order with the share
// group's queue through an event. They are collected, and submitted before the
// next command buffer commits.
#pragma once

#import <Metal/Metal.h>

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace wmgl {

class Queue;

constexpr size_t kSparseTileBytes = 65536;

// A tile of a heap of the pool; `heap` is kNoHeap for a page without memory.
struct SparseTile {
    static constexpr uint32_t kNoHeap = ~0u;
    uint32_t heap = kNoHeap;
    uint32_t index = 0;
    bool mapped() const { return heap != kNoHeap; }
};

class SparsePool : public std::enable_shared_from_this<SparsePool> {
public:
    // Tiles of buffers are in shared memory, which the CPU reaches through
    // the heap (a placement sparse buffer itself has no contents pointer).
    enum class Use { Texture, Buffer };

    explicit SparsePool(Queue& queue);

    // `count` tiles, as contiguous as the heaps have them. False without memory.
    bool allocate(size_t count, Use use, std::vector<SparseTile>& out);
    // Gives tiles back once every command buffer made so far has completed.
    void release(const std::vector<SparseTile>& tiles);
    // The CPU's address of a buffer tile.
    uint8_t* contents(const SparseTile& tile);
    // A tile of texture memory filled with `pattern`, for any number of
    // pages at once. Null without memory.
    const SparseTile* filled(const std::array<uint8_t, 16>& pattern);

    // Mappings, in tiles. A SparseTile without a heap unmaps; unmapping waits
    // on the GPU for the command buffers committed so far.
    void map(id<MTLBuffer> buffer, NSUInteger page, NSUInteger count, const SparseTile& first);
    void map(id<MTLTexture> texture, NSUInteger level, NSUInteger slice, MTLRegion tiles, const SparseTile& first);
    void submit();

    // The queue is going away: what is left only drops its tiles.
    void close();

private:
    struct Heap {
        id<MTLHeap> mtl = nil;       // nil: the slot is free
        id<MTLBuffer> whole = nil;   // Use::Buffer: over the whole heap, for its contents
        Use use = Use::Texture;
        uint32_t tiles = 0, freeTiles = 0;
        std::map<uint32_t, uint32_t> free;  // first tile -> tiles
    };
    struct Mapping {
        id<MTLBuffer> buffer = nil;
        id<MTLTexture> texture = nil;
        id<MTLHeap> heap = nil;
        MTLRegion region{};  // of a buffer: origin.x and size.width
        NSUInteger level = 0, slice = 0, heapOffset = 0;
    };
    struct Retired {
        uint64_t serial;
        std::vector<SparseTile> tiles;
    };
    bool addHeap(size_t tiles, Use use);
    void collect();
    void giveBack(const SparseTile& tile);

    std::mutex mutex_;
    Queue* queue_;
    std::vector<Heap> heaps_;
    std::deque<Retired> retired_;
    std::map<std::array<uint8_t, 16>, SparseTile> filled_;
    std::vector<Mapping> pending_;
    bool unmaps_ = false;  // pending_ has one
    id mappingQueue_ = nil;  // id<MTL4CommandQueue>
    id residency_ = nil;     // id<MTLResidencySet> of the heaps, on both queues
    id<MTLSharedEvent> event_ = nil;
    uint64_t eventValue_ = 0;
};

// A sparse buffer's pages.
class SparseBuffer {
public:
    // Null when Metal or the address space has no room for it.
    static std::shared_ptr<SparseBuffer> make(const std::shared_ptr<SparsePool>& pool, size_t size);
    ~SparseBuffer();
    id<MTLBuffer> mtl() const { return mtl_; }
    // The buffer's contents for the CPU: committed pages are the GPU's, the
    // others separate memory that reads zero until written.
    uint8_t* contents() const { return view_; }
    // False without memory (nothing is committed then).
    bool commit(size_t firstPage, size_t count);
    void decommit(size_t firstPage, size_t count);
    bool committed(size_t page) const { return page < tiles_.size() && tiles_[page].mapped(); }

private:
    std::shared_ptr<SparsePool> pool_;
    id<MTLBuffer> mtl_ = nil;
    uint8_t* view_ = nullptr;
    size_t viewBytes_ = 0;
    std::vector<SparseTile> tiles_;
};

// A sparse texture's pages. The levels from tailLevel() on share tiles, which
// are committed together for every layer.
class SparseTexture {
public:
    SparseTexture(std::shared_ptr<SparsePool> pool, id<MTLTexture> texture, MTLSize tile);
    ~SparseTexture();
    NSUInteger tailLevel() const { return tailLevel_; }
    // Texels that have just got memory, in one slice (or plane: the origin's z).
    struct Fresh {
        NSUInteger level;
        MTLRegion texels;
    };
    // A region in texels of `level`, its planes or slices [z, z + depth).
    // False without memory.
    bool commit(NSUInteger level, MTLRegion texels, bool commit, std::vector<Fresh>* fresh = nullptr);
    // What `view`, the texture or a view of it, is to a sparse lookup's
    // residency code (addResidencyImages): the same view of a texture of the
    // same size and pages, whose committed pages are all one tile of ones.
    // Made by the first lookup. Nil when Metal cannot make it.
    id<MTLTexture> residency(id<MTLTexture> view);

private:
    // The tiles of one slice of a level (one plane of a 3D texture's).
    struct Grid {
        std::vector<SparseTile> tiles;
    };
    bool commitGrid(NSUInteger level, NSUInteger z, MTLRegion tiles, bool commit, std::vector<Fresh>* fresh);
    bool commitTail(bool commit, std::vector<Fresh>* fresh);
    bool makeResidency();
    void mapResidency(NSUInteger level, NSUInteger slice, MTLRegion tiles, bool commit);

    std::shared_ptr<SparsePool> pool_;
    id<MTLTexture> mtl_;
    MTLSize tile_;
    NSUInteger tailLevel_ = 0, tailTiles_ = 0, slices_ = 1;
    bool volume_ = false;
    std::map<uint64_t, Grid> grids_;  // by level << 32 | slice or plane
    std::vector<SparseTile> tail_;    // tailTiles_ for each slice, or empty
    id<MTLTexture> residency_ = nil;
    bool residencyFailed_ = false;
    SparseTile ones_;
    std::map<std::array<NSUInteger, 5>, id<MTLTexture>> residencyViews_;
};

// A texture's page in texels, or zeros when Metal has no sparse textures of
// this type and format. Multisample textures share the page of two samples,
// a multiple of the others'.
MTLSize sparsePageSize(MTLTextureType type, MTLPixelFormat format);

}  // namespace wmgl
