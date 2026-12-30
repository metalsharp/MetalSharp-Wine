// The draw path: turns GL state into Metal render passes, pipelines and draws.
#pragma once

#import <Metal/Metal.h>

#include <array>
#include <memory>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/format/formats.h"
#include "core/gl/types.h"
#include "core/metal/command_stream.h"
#include "core/metal/pipeline_cache.h"
#include "core/metal/transient.h"
#include "core/shader/compiler.h"
#include "core/stats.h"
#include "core/texture_storage.h"
#include "core/tess/tessellator.h"

namespace wmgl {

class Context;
class Buffer;
class Framebuffer;
class Program;
class VertexArray;
struct VertexAttrib;
struct LinkedProgram;

struct TargetFormats {
    MTLPixelFormat color[8] = {};
    MTLPixelFormat depth = MTLPixelFormatInvalid, stencil = MTLPixelFormatInvalid;
    bool alphaIsOne[8] = {};   // RGB formats stored with an alpha channel
    bool integer[8] = {};
    bool srgb[8] = {};
    // Depth/stencil buffers GL sees. A combined Metal format is bound to both
    // Metal attachments even when GL attaches it to one point only.
    bool depthAttached = false, stencilAttached = false;
};

class DrawState {
public:
    explicit DrawState(Context& ctx);

    // Describes the current draw framebuffer. Returns false (and sets
    // GL_INVALID_FRAMEBUFFER_OPERATION) if it is incomplete.
    bool drawTarget(RenderTargetDesc& target, TargetFormats& formats, bool reportErrors = true);
    // Read framebuffer colour/depth/stencil texture for glReadPixels and blits.
    id<MTLTexture> readColorTexture(uint32_t& level, uint32_t& slice, GLenum& internalFormat, int& width, int& height);
    // Read framebuffer source for GL_COLOR, GL_DEPTH or GL_STENCIL. For the
    // default framebuffer, colour is the resolved back buffer while `samples`
    // reports the surface's sample count. False if the buffer does not exist.
    bool readTarget(GLenum buffer, RenderTargetDesc::Target& out, const FormatInfo*& info, uint32_t& width,
                    uint32_t& height, uint32_t& samples);

    void drawArrays(GLenum mode, GLint first, GLsizei count, GLsizei instances);
    void drawElements(GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instances, GLint baseVertex);
    // Batched multi-draw fast paths (glMultiDrawArrays, glMultiDrawElements,
    // glMultiDrawElementsBaseVertex): validate and bind pipeline/vertex/shader
    // state once, then encode one Metal draw per non-empty sub-draw. Returns
    // false without drawing when the state or arguments require the per-draw
    // fallback path (emulated stages, converted attributes, restart indices,
    // counting queries, gl_DrawID / gl_BaseVertex uniforms, errors, etc.).
    bool multiDrawArrays(GLenum mode, const GLint* first, const GLsizei* count, GLsizei drawcount);
    bool multiDrawElements(GLenum mode, const GLsizei* count, GLenum type, const void* const* indices, GLsizei drawcount,
                           const GLint* baseVertex);
    void clear(GLbitfield mask);
    // glClearBuffer*: buffer is GL_COLOR (drawbuffer = draw buffer index),
    // GL_DEPTH, GL_STENCIL or GL_DEPTH_STENCIL. Colour values are converted
    // to the attachment's type.
    void clearBuffer(GLenum buffer, GLint drawbuffer, const double color[4], double depth, GLint stencil);

    // The executable that draws use: the current program's, else the bound
    // program pipeline's (GL_ARB_separate_shader_objects), else (in the
    // compatibility profile) the generated fixed-function program for the
    // draw begun with beginDraw. Null if none.
    LinkedProgram* executable();
    std::string profileName() const;
    // Starts a draw of `mode`: the fixed-function program is chosen for it.
    void beginDraw(GLenum mode);

    // glDraw*Indirect commands read by the GPU from `commands` at `offset`:
    // one, or the `count` commands `stride` bytes apart of a multi-draw
    // (validated by the caller: inside the buffer, aligned). Each is a
    // DrawArraysIndirectCommand, or with `type` (GL_UNSIGNED_SHORT or
    // GL_UNSIGNED_INT) a DrawElementsIndirectCommand of the element buffer.
    // The commands of a multi-draw share the draw state, which is validated
    // and bound once for all of them (one Metal indirect draw each), except
    // when the vertex stage reads gl_DrawID: then one command is drawn and
    // the caller sets gl_DrawID for the next. Returns the commands drawn; 0,
    // having drawn nothing, when the draw needs the commands on the CPU
    // (indirectCpuReason): the caller then reads them and draws.
    GLsizei drawIndirect(GLenum mode, GLenum type, Buffer& commands, uintptr_t offset, GLsizei count = 1,
                         uintptr_t stride = 0);

    // Multi-draw indirect commands of patches read on the CPU: whether the
    // current state lets several be drawn as one batch (drawPatchCommands),
    // which nothing tells apart from separate draws: a tessellation program
    // without a geometry shader, no transform feedback or counting query,
    // and a vertex stage that reads none of gl_DrawID, gl_BaseVertex and
    // gl_BaseInstance. Valid until the state changes.
    bool canBatchPatchCommands();
    // Draws the DrawElementsIndirectCommands `commands` (count, instances,
    // first index, base vertex, base instance) of `type` indices as one
    // batch of patches, in order, after an earlier command of the same
    // multi-draw reported the state's errors. Each draws one instance of the
    // same number of whole patches, so gl_PrimitiveID starts again at 0 for
    // each (canBatchPatchCommands); base instances may differ.
    void drawPatchCommands(GLenum type, const uint32_t (*commands)[5], size_t count);
    // A multi-draw indirect of patches (validated by the caller) whose
    // commands the GPU wrote in an earlier command buffer (Foundation's culled
    // terrain, issue #12), drawn without reading them on the CPU: prelude
    // kernels list the patch vertices in command order, as drawPatchCommands
    // does on the CPU, and the vertex capture, the control and factor kernels
    // and the tessellation draw take their counts from the GPU. Patches are
    // numbered over the whole multi-draw, so programs reading gl_PrimitiveID
    // (or gl_InstanceID, gl_DrawID, gl_BaseVertex, gl_BaseInstance) take the
    // CPU path. True when it drew (or reported the state's error, as the CPU
    // path's first command would); false, having drawn nothing, for the CPU
    // path (always with WINEMETALGL_TESS_MDI_GPU=0).
    bool drawPatchesIndirectGpu(GLenum type, Buffer& commands, uintptr_t offset, GLsizei drawcount, uintptr_t stride);

    // glDispatchCompute / glDispatchComputeIndirect (validated by the caller);
    // `indirect` is the DISPATCH_INDIRECT_BUFFER, or null.
    // `groupSize`: glDispatchComputeGroupSizeARB's, for a variable-size program.
    void dispatch(GLuint x, GLuint y, GLuint z, Buffer* indirect, GLintptr offset, const GLuint* groupSize = nullptr);
    // GL_EXT_mesh_shader: glDrawMeshTasksEXT's work groups (x, y, z), or with
    // `indirect`, `draws` DrawMeshTasksIndirectCommandEXTs `stride` bytes
    // apart from `offset` in it (the caller checked they fit), each with its
    // gl_DrawID. The task stage, if any, runs as Metal's object function and
    // the mesh stage as its mesh function.
    void drawMeshTasks(GLuint x, GLuint y, GLuint z, Buffer* indirect = nullptr, uintptr_t offset = 0, GLsizei draws = 1,
                       uintptr_t stride = 12);
    // The errors of a mesh draw with the current state (GL_EXT_mesh_shader):
    // false with the GL error set, or false without one when nothing can draw.
    bool validateMeshDraw();

    TransientAllocator& transient() { return transient_; }

    // Commits the work recorded so far once it holds WINEMETALGL_COMMIT_DRAWS
    // draws, so the GPU runs it while the CPU records the rest. Otherwise the
    // GPU starts on a frame's work only at the next wait or SwapBuffers, and
    // a wait for GPU results (indirect commands read on the CPU) waits for
    // all of it. A commit ends the open render pass, which on a tile-based
    // GPU stores its attachments and loads them again, so a draw that
    // continues the pass (`target`, null for dispatches) commits only past
    // 8 times as many draws; one that starts a pass, or a dispatch, ends it
    // anyway. In frames where the CPU waited for GPU-written indirect
    // commands, 32 draws are enough while the GPU is idle, whatever the pass
    // (ending it costs less than the GPU waiting). Called where no transient memory is held for work still to be
    // recorded: when draws are validated and dispatches start.
    void commitLargeWork(const RenderTargetDesc* target);

    // GL_ARB_base_instance: the base instance of the draw being issued.
    struct BaseInstanceScope {
        BaseInstanceScope(DrawState& d, GLuint base) : draw(d) { draw.baseInstance_ = base; }
        ~BaseInstanceScope() { draw.baseInstance_ = 0; }
        DrawState& draw;
    };
    // A multi-draw command: its draws under a geometry shader may be drawn
    // together, by the end of the scope (drawGeometry).
    struct GeometryBatchScope {
        explicit GeometryBatchScope(DrawState& d) : draw(d) { draw.geometryBatching_ = true; }
        ~GeometryBatchScope() {
            draw.flushGeometryBatch();
            draw.geometryBatching_ = false;
        }
        DrawState& draw;
    };
    void flushGeometryBatch();
    // gl_DrawID of the draws in scope: their index in a multi-draw command.
    struct DrawIdScope {
        DrawIdScope(DrawState& d, GLsizei id) : draw(d) { draw.drawId_ = id; }
        ~DrawIdScope() { draw.drawId_ = 0; }
        DrawState& draw;
    };

private:
    bool validateDraw(GLenum mode);
    // validateDraw's checks of the draw buffers and framebuffer, after the program's.
    bool validateDrawTarget();
    // A draw that samples a texture its framebuffer renders to (a feedback
    // loop, which GL defines for disjoint texels and after glTextureBarrier)
    // reads stale texels from losslessly compressed storage: such a texture
    // gets uncompressed storage (Texture::uncompressed), contents copied,
    // before the draw's pass starts. Once per texture.
    // A depth or stencil texture sampled by a draw that has those tests off
    // (ambient occlusion, fog) is left out of the draw's pass instead: loading
    // and storing it races the draw's reads, and blocks of it are lost.
    void prepareFeedbackTextures(LinkedProgram& program);
    bool depthStencilUnused() const;
    void detachFeedbackDepth(RenderTargetDesc& target, TargetFormats& formats) const;
    bool depthFeedback_ = false;  // the validated draw samples its depth or stencil attachment
    id<MTLRenderCommandEncoder> prepare(GLenum mode, MTLPrimitiveType& primitive);
    // Indirect draw commands in a buffer, read by the GPU: `count` of them,
    // `stride` bytes apart.
    struct IndirectSource {
        id<MTLBuffer> buffer;
        NSUInteger offset;
        NSUInteger count = 1, stride = 0;
    };
    // CPU-supplied arrays for batched glMultiDraw* commands sharing one
    // validated pipeline/state bind inside issue().
    struct MultiDrawSource {
        const GLint* first = nullptr;            // multiDrawArrays
        const GLsizei* count = nullptr;
        const void* const* indices = nullptr;    // multiDrawElements
        const GLint* baseVertex = nullptr;
        GLsizei drawcount = 0;
        size_t indexSize = 0;
        size_t bufferSize = 0;
        bool rotated = false;
        id<MTLBuffer> rotatedBuffers[3] = {};    // per index phase (off / indexSize) % 3
    };
    // Encodes one draw. indexData (CPU, uint32) or indexBuffer select indexed drawing.
    // minVertex/vertexSpan is the vertex range attribute conversion must cover.
    // With `indirect`, the GPU reads the command (count, instances, first and
    // base vertex) from it instead (draws indirectCpuReason allows).
    // With `multi`, encodes all non-empty sub-draws after binding state once.
    bool issue(GLenum mode, GLint first, GLsizei count, GLsizei instances, const uint32_t* indexData,
               id<MTLBuffer> indexBuffer, NSUInteger indexOffset, MTLIndexType indexType, GLint baseVertex,
               GLint minVertex, GLsizei vertexSpan, bool listed = false, const IndirectSource* indirect = nullptr,
               const MultiDrawSource* multi = nullptr);
    // Returns a GPU-rotated copy of `elements` for GL_TRIANGLES with
    // GL_LAST_VERTEX_CONVENTION covering byte range [minByte, maxByte) at
    // index phase `phase` (`(offset / indexSize) % 3`), dispatching the
    // rotation compute kernel only when the source changed. Returns nil when a
    // Metal restart index (0xffff / 0xffffffff) is present in the covered
    // range or the buffer cannot be rotated (e.g. budget exceeded or pending
    // unshadowed GPU write).
    id<MTLBuffer> rotatedTriangleIndices(Buffer& elements, GLenum type, size_t minByte, size_t maxByte, uint32_t phase = 0);
    void markRotatedTrianglesUsed(Buffer& elements, GLenum type, size_t minByte, size_t maxByte, uint64_t serial,
                                  uint32_t phase = 0);
    // Returns a cached UInt16 copy of a static GL_UNSIGNED_BYTE element buffer
    // for GPU indirect draws (Metal has no 8-bit index type), or nil if the
    // buffer cannot be cached (writable-mapped, pinned, GPU-writing, or over budget).
    id<MTLBuffer> expandedByteIndices(Buffer& elements);
    // Why a draw of `mode` (`type`: of indices, or GL_NONE) with the current
    // state cannot take its command from the GPU: something needs the
    // command's values on the CPU (vertex ranges to convert, indices to
    // rewrite, emulated stages, counting queries, gl_BaseVertex).
    // stats::kIndirectCpuReasons when it can.
    stats::IndirectCpu indirectCpuReason(GLenum mode, GLenum type, LinkedProgram& program);
    // WINEMETALGL_STATS: counts and describes `reason` for the draw.
    void noteIndirectCpu(stats::IndirectCpu reason, GLenum mode, GLenum type, LinkedProgram& program);
    // No 16-bit (`type` GL_UNSIGNED_SHORT) or 32-bit index in the buffer is
    // the type's largest value: Metal always restarts strips there (lists
    // never), GL only with restart enabled (lists too). Scanned once per
    // contents; false for buffers the CPU cannot read now or that the
    // application writes behind GL's back.
    bool noMetalRestartIndex(Buffer& buffer, GLenum type);
    void clearWithDraw(const RenderTargetDesc& target, const TargetFormats& formats, const PendingClear& clear);
    // `gather`, when given, lists the vertex fetched for each vertex of a
    // non-indexed draw (transform feedback capture): per-vertex attributes
    // are gathered on the CPU in that order.
    bool bindVertexInputs(id<MTLRenderCommandEncoder> encoder, PipelineKey& key, LinkedProgram& program,
                          GLint firstVertex, GLsizei vertexCount, GLsizei instances,
                          const std::vector<uint32_t>* gather = nullptr);
    // Writes the transform feedback output of a draw: `vertices` are the
    // vertex numbers (gl_VertexID) in draw order. Returns kNotCaptured (the
    // draw still has to run its vertex stage), kCaptured (a capture pass ran
    // it for every vertex) or kCapturedAndDrawn (the draw is done: a vertex
    // stage that writes memory captures while rasterizing, so it runs once).
    enum Capture { kNotCaptured, kCaptured, kCapturedAndDrawn };
    Capture captureTransformFeedback(GLenum mode, const std::vector<uint32_t>& vertices, GLsizei instances);
    // Runs the program's capture vertex function (rasterization off) over
    // `list`, writing vertex k of instance i to capture slot
    // k + i * list.size() (below `limit`) of each buffer at its base word.
    // With `drawMode` (GL_POINTS, GL_LINES or GL_TRIANGLES) the list is drawn
    // as those primitives with the current state instead, rasterized, and
    // *rasterized says whether it was (not when the state draws nothing).
    // A capture of each listed vertex once, at its place in the range from
    // `first` (`span` vertices): `count` indices (vertex - first) at `offset`
    // in `indices`. The attributes are fetched as a draw fetches them, not
    // converted in list order on the CPU (drawGeometry).
    struct DirectCapture {
        uint32_t first, span;
        id<MTLBuffer> indices;
        NSUInteger offset;
        uint32_t count;
    };
    bool runVertexCapture(LinkedProgram& program, const std::vector<uint32_t>& list, GLsizei instances, uint32_t limit,
                          int bufferCount, const __strong id<MTLBuffer>* buffers, const uint32_t* baseWords,
                          const uint32_t* strides, GLenum drawMode = GL_NONE, bool* rasterized = nullptr,
                          const DirectCapture* direct = nullptr);
    // The vertex stage writes memory (storage blocks, atomic counters or images).
    static bool vertexWritesMemory(LinkedProgram& program);
    // Draws `vertices` (vertex numbers in draw order, one restart-free
    // segment) through the geometry shader emulation (shader/geometry.h).
    // primitiveBase is the gl_PrimitiveIDIn of the first primitive.
    // `assembled`: `vertices` already lists each input primitive's vertices.
    void drawGeometry(GLenum mode, const std::vector<uint32_t>& vertices, GLsizei instances, uint32_t& primitiveBase,
                      bool assembled = false);
    // The same for a list of whole input primitives.
    void drawGeometryList(const std::vector<uint32_t>& list, GLsizei instances, uint32_t& primitiveBase);
    // The draws of a multi-draw command (GeometryBatchScope) under a geometry
    // shader, kept to be drawn as one where nothing tells them apart.
    bool geometryBatchTakes(LinkedProgram& lp, GLsizei instances, uint32_t primitiveBase);
    std::vector<uint32_t> geometryBatch_;
    uint32_t geometryBatchLow_ = UINT32_MAX, geometryBatchHigh_ = 0;
    GLuint geometryBatchBaseInstance_ = 0;
    bool geometryBatching_ = false;
    // Fixed-function wide lines (compat/fixed_function.h): `vertices` (one
    // restart-free line stream) drawn as two triangles per segment.
    void drawWideLines(GLenum mode, const std::vector<uint32_t>& vertices, GLsizei instances);
    // Indexed triangles drawn without indices: `list` gives the vertex of
    // each triangle corner (DrawState::drawElements, OpenGL ES client memory).
    void drawGathered(const std::vector<uint32_t>& list, GLsizei instances);
    // Whether every per-vertex attribute the program reads is client memory.
    bool clientVertexArrays(LinkedProgram& program) const;
    // Draws `vertices` (vertex numbers in draw order, one restart-free
    // segment) as GL_PATCHES through the tessellation emulation
    // (shader/tessellation.h).
    // `primitiveCycle`: patches after which gl_PrimitiveID starts again at 0
    // (0: the patches of one instance), for draws that batch several commands.
    // `bases` (batched indirect commands): where in `vertices` each command's
    // patches start, with its base instance; their vertices are captured per
    // command, the rest of the pipeline runs once for all of them.
    struct PatchBase { size_t first; uint32_t baseInstance; };
    // The vertex and control stages of `patches` patches as one kernel
    // (LinkedProgram::tessControlWithVertex), then Metal's tessellator. False,
    // having done nothing, when the draw has to capture its vertices.
    bool drawPatchesVertexControl(LinkedProgram& lp, LinkedProgram& evaluation, const std::vector<uint32_t>& list, uint64_t patches,
                                  uint32_t cycle, uint32_t patchVertices, bool prelude);
    // drawPatches, or (in a GeometryBatchScope) kept to be drawn with the
    // command's other draws.
    void drawPatchesOrBatch(const std::vector<uint32_t>& vertices, GLsizei instances);
    std::vector<uint32_t> patchBatch_;
    std::vector<uint32_t> batchIndices_;  // one draw's vertices on their way into a batch
    GLuint patchBatchBaseInstance_ = 0;
    void drawPatches(const std::vector<uint32_t>& vertices, GLsizei instances, uint32_t primitiveCycle = 0,
                     const std::vector<PatchBase>* bases = nullptr);
    // Whether a draw of `program`'s patches can use Metal's tessellator
    // instead of reading the levels back for the CPU's: triangles or quads
    // (not point mode), rasterized, and nothing that needs the tessellated
    // primitives on the CPU (a geometry shader, transform feedback, queries).
    bool metalTessellation(LinkedProgram& program, LinkedProgram& evaluation);
    // Draws `patches` patches (patch records at `records`) with Metal's
    // tessellator, the levels' factors at `factors` (wmgl_tess_factors).
    // False, having drawn nothing, when its pipeline cannot be built: the
    // caller tessellates on the CPU, as later draws of the program do.
    // `indirect`: the patch count is the GPU's (MTLDrawPatchIndirectArguments there), not `patches`.
    bool drawMetalPatches(LinkedProgram& program, LinkedProgram& evaluation, id<MTLBuffer> records, NSUInteger recordsOffset,
                          id<MTLBuffer> factors, NSUInteger factorsOffset, uint64_t patches, uint32_t patchesPerInstance,
                          uint32_t patchVertices, id<MTLBuffer> indirect = nil, NSUInteger indirectOffset = 0);
    // Uniforms, uniform blocks and samplers of a compute function (the
    // `stage` slots: Stage::Compute for a compute program or the geometry
    // kernel, Stage::TessControl for the tessellation control kernel).
    // `kernel`: the kernel's stage output (its storage block arguments).
    // The geometry shader's draw as one mesh draw (shader/geometry_mesh.h):
    // `inputs` holds the captured vertex records, `list` (null: in gl_in
    // order already) the record of each primitive vertex. False, having
    // drawn nothing, when the draw has to go the kernel's way.
    bool drawGeometryMesh(LinkedProgram& lp, uint32_t primitives, uint32_t primitiveBase, id<MTLBuffer> inputs,
                          NSUInteger inputsOffset, const uint32_t* list, size_t listCount);
    // The same with the vertex stage in the mesh function: nothing captured.
    bool drawGeometryMeshVertices(LinkedProgram& lp, const std::vector<uint32_t>& list, uint32_t primitives, uint32_t primitiveBase,
                                  uint32_t low, uint32_t span);
    NSUInteger meshStorageSlot_ = shader::kSlotStorageBlocks;  // where the mesh stage's storage arguments go
    // bindVertexInputs for a function that fetches the attributes itself:
    // any buffer's attribute is read in place, whatever its alignment.
    bool manualFetch_ = false;
    // Whether such a function reads every array attribute of `lp` in place
    // (none converted on the CPU).
    bool fetchedInPlace(LinkedProgram& lp);
    bool bindingMeshStage_ = false;  // bindKernelResources binds the mesh stage's tables
    bool bindingObjectStage_ = false;  // bindStorageBlocks binds the object (task) stage's tables
    void bindKernelResources(id<MTLComputeCommandEncoder> encoder, LinkedProgram& program, bool usesDefaultUniforms,
                             int stage = static_cast<int>(shader::Stage::Compute), const shader::StageOutput* kernel = nullptr);
    // The same resources for the vertex stage of a render encoder: a kernel
    // run as a vertex function with rasterization off (drawGeometry).
    void bindKernelResources(id<MTLRenderCommandEncoder> encoder, LinkedProgram& program, bool usesDefaultUniforms,
                             int stage, const shader::StageOutput* kernel);
    template <class Binder>
    void bindKernelResourcesTo(Binder& binder, LinkedProgram& program, bool usesDefaultUniforms, int stage,
                               const shader::StageOutput* kernel);
    void bindCaptureDefaults(id<MTLRenderCommandEncoder> encoder, LinkedProgram& program);
    // Whether a draw must list its primitives with the provoking vertex first
    // (LAST_VERTEX_CONVENTION and flat fragment inputs).
    bool rotateProvoking(GLenum mode, LinkedProgram& program) const;
    // GL_POINT polygon mode for both faces: triangles are drawn as their vertices.
    bool pointPolygons(GLenum mode) const;
    // Depth/stencil, dynamic state, scissor, uniforms and textures for a draw.
    void bindDrawState(id<MTLRenderCommandEncoder> encoder, LinkedProgram& program);
    void uniformBlockBuffer(LinkedProgram& program, size_t block, __strong id<MTLBuffer>& buffer, NSUInteger& offset);
    // The buffer bound to atomic counter buffer `index`'s binding point (a
    // scratch buffer when none is), marked as written by the draw.
    void atomicCounterBuffer(LinkedProgram& program, size_t index, __strong id<MTLBuffer>& buffer, NSUInteger& offset,
                             MTLRenderStages stages = MTLRenderStageVertex | MTLRenderStageFragment);
    // Shader storage blocks (GL 4.3): fills stage `s`'s argument buffer
    // (shader::kSlotStorageBlocks) and makes its buffers resident. Returns
    // false if the stage has none.
    struct StorageArguments {
        id<MTLBuffer> buffer = nil;
        NSUInteger offset = 0;
        std::vector<std::pair<id<MTLBuffer>, bool>> resources;  // buffer, written
        std::vector<id<MTLTexture>> textures;  // of the samplers in the argument buffer
        std::vector<id<MTLTexture>> written;   // bindless image handles' views the shader may write
    };
    // `stage`'s storage block arguments index `owner`'s storage blocks. The
    // samplers of `program`'s stage `s` that are argument buffer entries
    // (shader::kArgumentSamplerBase) are written too.
    bool storageArguments(const shader::StageOutput& stage, const Program* owner, StorageArguments& out,
                          LinkedProgram* program = nullptr, int s = -1,
                          MTLRenderStages stages = MTLRenderStageVertex | MTLRenderStageFragment);
    static id<MTLBuffer> atomic64Locks();
    void bindStorageBlocks(id<MTLRenderCommandEncoder> encoder, LinkedProgram& program, int s);
    void bindStorageBlocks(id<MTLComputeCommandEncoder> encoder, const shader::StageOutput& stage, const Program* owner,
                           LinkedProgram* program = nullptr, int s = -1);
    void bindStorageBlocks(id<MTLRenderCommandEncoder> encoder, const shader::StageOutput& stage, const Program* owner,
                           LinkedProgram* program = nullptr, int s = -1);
    // The program object whose state feeds `stage` (pipelines: the stage's
    // program), and the owner and own index of a uniform block or sampler.
    Program* stageProgram(LinkedProgram& program, int stage);
    // Whether a tessellated draw's vertex capture and control kernel can run
    // in the stream's prelude (CommandStream::preludeRender).
    bool tessPrelude(LinkedProgram& program);
    std::pair<Program*, size_t> blockSource(LinkedProgram& program, size_t block);
    std::pair<Program*, size_t> samplerSource(LinkedProgram& program, size_t index);
    // The clamp-to-border emulation variant the textures and samplers bound
    // for stage `stage`'s samplers need (shader::borderVariantId; 0: none).
    uint16_t borderVariant(LinkedProgram& program, int stage);
    std::pair<Program*, size_t> imageSource(LinkedProgram& program, size_t index);
    // The view image slot `index` reads (GL 4.2), or a dummy image.
    id<MTLTexture> imageBinding(LinkedProgram& program, size_t index,
                                MTLRenderStages stages = MTLRenderStageVertex | MTLRenderStageFragment,
                                bool recordWrites = true);
    // The residency texture of the view bound to an image uniform (SparseTexture::residency).
    id<MTLTexture> imageResidency(LinkedProgram& program, size_t index, id<MTLTexture> view);
    // `used`: the texture sampled (null: a dummy), whose lastUseSerial the binding sets.
    void samplerBinding(LinkedProgram& program, size_t index, __strong id<MTLTexture>& view,
                        __strong id<MTLSamplerState>& sampler, Texture** used = nullptr);
    void markSampled(Texture& texture);
    // How a draw's vertex inputs are fed (planVertexInputs): read directly
    // from buffer objects through shared layouts, converted on the CPU into
    // one interleaved buffer per divisor, or taken from current values. The
    // plan keeps the layouts within Metal's vertex buffer slots.
    struct VertexInputPlan {
        enum How : uint8_t { None, Constant, Direct, Converted, LineSide };
        struct DirectGroup {
            Buffer* buffer = nullptr;
            NSUInteger base = 0;  // lowest attribute offset in the group
            uint32_t stride = 0, divisor = 0;
        };
        std::array<How, 31> how{};      // VertexArray::kAttribSlots
        std::array<int8_t, 31> group{};  // Direct: index into groups
        std::vector<DirectGroup> groups;
    };
    void planVertexInputs(LinkedProgram& program, bool gather, VertexInputPlan& plan) const;
    // The plan waitForCpuVertexReads made, for the same draw's bindVertexInputs
    // (plannedFor_: drawCount_ of that draw, 0: none).
    VertexInputPlan plannedInputs_;
    // bindVertexInputs' working lists, kept to save allocations per draw.
    struct VertexLayoutUse {
        __unsafe_unretained id<MTLBuffer> buffer;  // held by its owner for the draw
        NSUInteger offset;
        uint32_t stride;
        uint32_t divisor;
        bool constant;
    };
    std::vector<VertexLayoutUse> layoutScratch_;
    uint64_t plannedFor_ = 0;
    const LinkedProgram* plannedProgram_ = nullptr;
    bool plannedGather_ = false;
    // Gathered draws (a vertex list): the instance each vertex reads its
    // per-instance attributes from (batched indirect commands with their own
    // base instances, drawPatches), or null for the draw's instances.
    const std::vector<uint32_t>* instanceGather_ = nullptr;
    // drawPatchesIndirectGpu's vertex capture: the direct attribute groups
    // are fetched per vertex from streams the GPU gathered in list order
    // (group g's at offsets[g], strides[g] bytes apart) instead of their buffers.
    struct GpuGather {
        id<MTLBuffer> buffer = nil;
        NSUInteger offsets[13] = {};
        uint32_t strides[13] = {};
    };
    const GpuGather* gpuGather_ = nullptr;
    // drawPatchesIndirectGpu's call sites (program, command buffer, offset,
    // count): list positions its buffers hold, learned from the totals the
    // scan kernel reports (report[i] for the use with serials[i]).
    struct MdiSite {
        uint32_t capacity = 0;
        id<MTLBuffer> report = nil;
        uint64_t serials[8] = {};
        uint32_t next = 0;
    };
    std::unordered_map<uint64_t, MdiSite> mdiSites_;
    // Depth textures (MTLTexture) a pass drew to with colour attachments (prepare).
    std::unordered_set<const void*> depthWithColor_;
    // Image bindings with a shadow texture (core::ImageShadow) for the draw
    // in progress: copied in by prepareSamplerStorage, back when the draw ends.
    struct PendingShadow {
        ImageShadow shadow;
        bool write = false;
    };
    std::vector<PendingShadow> imageShadows_;
    void prepareImageShadows(LinkedProgram& program);
    // A shadow the draw reads (and writes, `write`): copied in now, back
    // after the draw (finishImageShadows) if any binding writes it.
    void pendImageShadow(const ImageShadow& shadow, bool write);
    void finishImageShadows();
    struct ImageShadowScope {
        DrawState& draw;
        explicit ImageShadowScope(DrawState& d) : draw(d) {}
        ~ImageShadowScope() { draw.finishImageShadows(); }
    };
    GLint imageUnit(LinkedProgram& program, size_t index);
    void applyBuiltinUniforms(Program& program);
    static size_t vertexBufferSlots(LinkedProgram& program);
    void waitForCpuVertexReads(LinkedProgram& program, bool gather);
    const VertexAttrib& attribFor(const VertexArray& vao, int location) const;
    void bindUniforms(id<MTLRenderCommandEncoder> encoder, LinkedProgram& program, bool known);
    // `known`: encoderState_ holds what the encoder has bound (encoderStateValid_).
    void bindTextures(id<MTLRenderCommandEncoder> encoder, LinkedProgram& program, bool known);
    // Builds pending storage of every sampled texture before a draw opens its encoder.
    void prepareSamplerStorage(LinkedProgram& program);
    // What prepareSamplerStorage found for each sampler of `preparedProgram_`,
    // bound by the same draw's bindTextures (nothing changes in between).
    struct PreparedSampler {
        id<MTLTexture> view;
        id<MTLSamplerState> sampler;
        Texture* texture;
    };
    std::vector<PreparedSampler> preparedSamplers_;
    const LinkedProgram* preparedProgram_ = nullptr;
    // GL_ARB_bindless_texture: the handle heap prepareSamplerStorage found
    // for the draw (nil: the program uses no handles), and the views of the
    // handles it may use (core/bindless.h).
    void prepareBindless(LinkedProgram& program);
    void resolveHandleUniforms(Program& program, std::vector<std::pair<uint32_t, GLenum>>& units);
    id<MTLBuffer> bindlessHeap_ = nil;
    std::vector<id<MTLTexture>> bindlessRead_, bindlessWritten_;
    void applyDynamicState(id<MTLRenderCommandEncoder> encoder, const RenderTargetDesc& target);

    Context& ctx_;
    TransientAllocator transient_;
    uint64_t lastPassGeneration_ = 0;
    GLuint baseInstance_ = 0;
    GLint glBaseVertex_ = 0;  // the command's base vertex (gl_BaseVertex), 0 for array draws
    GLsizei drawId_ = 0;
    // First vertex of the draw being bound when issue() renumbers vertices from it.
    GLint vertexRebase_ = 0;
    // The next prepare()'s primitives list their provoking vertex, GL's
    // last, first (PipelineKey::vertexOrder).
    bool provokingRotated_ = false;
    bool listRotated_ = false;  // so does the list the next listed issue() draws
    // GL sample mask the current draw's fragment function writes (~0: none; prepare()).
    uint32_t sampleMask_ = ~0u;
    std::shared_ptr<LinkedProgram> current_;  // keeps a pipeline executable alive during a draw
    // The executable draws use while a tessellated draw runs its evaluation
    // stage (null otherwise), and the buffers its vertex function reads
    // (shader::kSlotTessVertices, kSlotTessPatches, kSlotTessControl).
    LinkedProgram* override_ = nullptr;
    struct {
        bool active = false;
        id<MTLBuffer> buffers[3] = {};
        NSUInteger offsets[3] = {};
    } tessInputs_;
    std::unique_ptr<tess::Tessellator> tessellator_;
    // Fixed-function program of the current draw (owned by the share group's cache).
    Program* ownerProgram();
    GLenum drawMode_ = GL_TRIANGLES;
    bool ffChosen_ = false, ffPointSize_ = false, ffWideLines_ = false;
    // Wide line draws: the other endpoint and side of each expanded vertex.
    const std::vector<uint32_t>* linePartners_ = nullptr;
    // The order a capture pass draws its list in (provokingOrder), or none.
    const std::vector<uint32_t>* captureOrder_ = nullptr;
    // runVertexCapture records into the stream's prelude (tessellation, see
    // tessPrelude) instead of the render pass in progress.
    bool preludeCapture_ = false;
    const std::vector<float>* lineSides_ = nullptr;
    Program* ffProgram_ = nullptr;
    // The draw's vertex stage is an ARB vertex program: its attributes alias
    // generic and conventional arrays (attribFor).
    bool arbAliases_ = false;
    struct {
        id<MTLBuffer> buffer = nil;
        NSUInteger offset = 0;
        uint64_t generation = 0, serial = 0;
    } ffBlock_;
    PipelineKey lastKey_{};
    // The pipeline of the last draw through issue() and its key (programs carry
    // their link's uid in the key, so a relinked program misses).
    // Array draws whose numbering is rewritten (fans, quads, loops,
    // provoking-vertex rotation): the rewritten indices of 0..count-1 per
    // (mode, rotation, count), drawn with the draw's first vertex as base.
    struct IndexPattern {
        id<MTLBuffer> buffer = nil;
        NSUInteger count = 0;
    };
    std::unordered_map<uint64_t, IndexPattern> indexPatterns_;
    const IndexPattern* indexPattern(GLenum mode, bool rotate, GLsizei count);
    // The draw target validateDraw built, for the same draw's first prepare()
    // (validatedFor_: drawCount_ of that draw, 0: none).
    uint64_t drawCount_ = 0, validatedFor_ = 0;
    RenderTargetDesc validatedTarget_;
    TargetFormats validatedFormats_{};
    DepthStencilKey lastDepthStencilKey_{};
    id<MTLDepthStencilState> lastDepthStencil_ = nil;
    PipelineKey lastPipelineKey_{};
    id<MTLRenderPipelineState> lastPipeline_ = nil;
    // The dynamic state applyDynamicState last set (and the scissors), on the
    // encoder of pass `pass` when the stream's render() count was `calls`:
    // unchanged values are not set again while nothing else used the encoder.
    static constexpr int kTrackedTextures = 32;
    struct EncoderState {
        uint64_t pass = 0, calls = 0;
        MTLViewport viewports[16];  // ContextState::kMaxViewports
        MTLScissorRect scissors[16];
        MTLCullMode cull;
        MTLWinding winding;
        MTLTriangleFillMode fill;
        float bias[3];
        float depthBounds[2];
        MTLDepthClipMode clip;
        uint32_t stencil[2];
        float blend[4];
        id<MTLDepthStencilState> depthStencil = nil;
        // The pipeline issue() set (nil: another draw path set one since).
        id<MTLRenderPipelineState> pipeline = nil;
        // The vertex buffers bindVertexInputs set in layout slots 0 to
        // vertexBuffersSet - 1 (0: unknown, as for the pipeline).
        id<MTLBuffer> vertexBuffers[13];
        NSUInteger vertexBufferOffsets[13];
        uint8_t vertexBuffersSet = 0;
        // Driver uniforms and each stage's (vertex, fragment) default uniforms
        // set by bindUniforms: the owner program, its link, uniformVersion and size.
        uint8_t driver[16];
        uint32_t fragmentDriver[2];
        bool driverSet = false, fragmentDriverSet = false;
        struct Uniforms {
            const Program* owner = nullptr;
            uint64_t uid = 0, version = 0;
            uint32_t size = 0;
        } uniforms[2];
        // Uniform block buffers set per stage (vertex, fragment) by bindUniforms
        // in slots kSlotFirstUniformBlock onwards (nil: unknown).
        id<MTLBuffer> blockBuffers[2][14];
        NSUInteger blockOffsets[2][14];
        // Textures and samplers set per stage (vertex, fragment) by bindTextures.
        id<MTLTexture> textures[2][kTrackedTextures];
        id<MTLSamplerState> samplers[2][kTrackedTextures];
    } encoderState_;
    bool encoderStateValid_ = false;
    TargetFormats lastFormats_{};
    MTLScissorRect lastScissors_[16] = {};  // ContextState::kMaxViewports
};

}  // namespace wmgl
