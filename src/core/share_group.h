// Objects shared between contexts (wglShareLists / share context).
#pragma once

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "core/compat/arb_programs.h"
#include "core/compat/display_list.h"
#include "core/metal/queue.h"
#include "core/objects.h"
#include "core/util/name_table.h"

namespace wmgl {

class PipelineCache;
class BindlessRegistry;

class ShareGroup : public RefCounted {
public:
    ShareGroup();
    ~ShareGroup() override;

    // Held while touching any shared name table or shared object state.
    std::recursive_mutex mutex;

    NameTable<Buffer> buffers;
    NameTable<Texture> textures;
    NameTable<Renderbuffer> renderbuffers;
    NameTable<Sampler> samplers;
    // Framebuffers are container objects GL does not share, but desktop
    // drivers (Mesa, NVIDIA, AMD) do, and games rely on it: DOOM (2016) makes
    // its framebuffers on one context and draws with another.
    NameTable<Framebuffer> framebuffers;

    // Shaders and programs share one name space (GL 3.3 section 2.11.1).
    std::unordered_map<GLuint, RefPtr<Shader>> shaders;
    std::unordered_map<GLuint, RefPtr<Program>> programs;
    GLuint createShaderProgramName();
    Shader* shader(GLuint name) const;
    Program* program(GLuint name) const;

    std::unordered_set<Sync*> syncs;

    // GL_ARB_shading_language_include: the named strings (SHADER_INCLUDE_ARB)
    // by canonical path (shader/include.h).
    std::unordered_map<std::string, std::string> namedStrings;

    Queue queue;
    PipelineCache& pipelines() { return *pipelines_; }
    // GL_ARB_bindless_texture handles (core/bindless.h).
    BindlessRegistry& bindless() { return *bindless_; }
    // Retired MTLBuffers (from copy-on-write rename, orphaning, and map staging)
    // pooled by size bucket so streaming buffers updated many times per frame
    // reuse completed storage instead of allocating from Metal every call.
    struct RetiredBufferPool {
        static constexpr size_t kMinBucketShift = 8;   // 256 B
        static constexpr size_t kMaxBucketShift = 24;  // 16 MiB
        static constexpr size_t kBucketCount = kMaxBucketShift - kMinBucketShift + 1;
        static constexpr size_t kMaxBytes = size_t{64} << 20;
        static constexpr size_t kMaxBytesHost = size_t{16} << 20;
        struct Entry {
            id<MTLBuffer> mtl = nil;
            uint64_t serial = 0;
            uint64_t seq = 0;
        };
        std::mutex mutex;
        std::deque<Entry> buckets[kBucketCount];
        size_t totalBytes = 0;
        uint64_t nextSeq = 1;
    } retiredBuffers;
    // Contexts of the group current on some thread (wmgl_make_current):
    // with one, nothing else can see its commands before it commits.
    // (Every context of the Wine module shares a hidden root context's
    // group, which is never current.)
    std::atomic<int> currentContexts{0};

    // Compatibility profile: generated fixed-function programs by state key
    // (core/compat/fixed_function.h), and display lists (compat/display_list.h).
    std::unordered_map<std::string, RefPtr<Program>> fixedFunctionPrograms;
    std::map<GLuint, RefPtr<DisplayList>> displayLists;
    // ARB assembly program objects (their own name space) and the generated
    // programs that run them (compat/arb_programs.h).
    std::unordered_map<GLuint, std::shared_ptr<compat::ArbProgramObject>> arbPrograms;
    std::unordered_map<std::string, compat::ArbLinked> arbLinkedPrograms;

private:
    GLuint nextShaderProgram_ = 1;
    PipelineCache* pipelines_;
    std::unique_ptr<BindlessRegistry> bindless_;
};

}  // namespace wmgl
