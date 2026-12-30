// GLSL -> SPIR-V -> MSL for GL programs, plus the GL program interface.
//
// glslang parses each shader with relaxed Vulkan rules (loose uniforms go
// into one default uniform block), links the program, and reflects the GL
// interface with liveness analysis (inactive uniforms are not reported, as GL
// requires). SPIRV-Cross then emits MSL with WineMetalGL's per-stage Metal
// slot layout (see kSlot* below) and the GL-assigned attribute and
// fragment-output locations.
//
// Pure C++: no Metal types, so it can be unit-tested on the host.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/gl/types.h"

namespace wmgl::shader {

// Task and Mesh: GL_EXT_mesh_shader (Metal's object and mesh functions).
enum class Stage : uint8_t { Vertex = 0, TessControl, TessEval, Geometry, Fragment, Compute, Task, Mesh, Count };
constexpr int kStageCount = static_cast<int>(Stage::Count);

// Metal argument-table layout used by every generated stage function.
constexpr uint32_t kSlotDefaultUniforms = 0;   // buffer: default uniform block
constexpr uint32_t kSlotDriverUniforms = 1;    // buffer: WineMetalGL driver constants
constexpr uint32_t kSlotFirstUniformBlock = 2; // buffers 2..15: uniform blocks used by the stage
constexpr uint32_t kMaxStageUniformBlocks = 14;
constexpr uint32_t kSlotFirstXfbBuffer = 16;   // buffers 16..19: transform feedback outputs
                                               // (geometry kernel: input, output, indices, control)
constexpr uint32_t kSlotFirstVertexBuffer = 20;  // buffers 20..29: vertex buffers
constexpr uint32_t kMaxVertexBufferSlots = 10;
constexpr uint32_t kSlotXfbControl = 30;       // buffer 30: transform feedback capture control
// Buffer 30 of a function with 64-bit atomics (GL_NV_shader_atomic_int64):
// 65536 zeroed uints, the spin locks that emulate the atomics Metal lacks.
// A vertex function's is buffer 29, as buffer 30 is its transform feedback
// control block when its outputs are captured: its atomics are on storage
// blocks, whose argument buffer (kSlotStorageBlocks) leaves it 8 vertex
// buffers, 20..27.
constexpr uint32_t kSlotAtomic64Locks = 30;
constexpr uint32_t kSlotVertexAtomic64Locks = 29;
constexpr uint32_t atomic64LockSlot(Stage stage) {
    return stage == Stage::Vertex ? kSlotVertexAtomic64Locks : kSlotAtomic64Locks;
}
constexpr size_t kAtomic64LockBytes = 65536 * 4;
// Fragment functions bind no transform feedback buffers: buffer 16 of a
// fragment function counting its invocations (fragmentCountingInvocations).
constexpr uint32_t kSlotFragmentInvocations = kSlotFirstXfbBuffer;
constexpr uint32_t kMaxStageSamplers = 16;     // textures/samplers 0..15
// Metal gives a function 16 sampler states. A fragment or compute function's
// samplers past the 16th (shader packs sample 20 and more textures in one
// pass) are entries of its argument buffer (kSlotStorageBlocks) instead,
// after the storage blocks: the textures, then as many sampler states, then
// the pointer to the blocks' sizes. SamplerSlotInfo::stageTexture then holds
// kArgumentSamplerBase + the texture's id. An array is not split between the
// two, so there is room for one of all 32 units a stage is said to have
// (limits::maxFragmentTextureUnits).
constexpr uint32_t kMaxStageArgumentSamplers = 32;
constexpr int kArgumentSamplerBase = 1 << 16;
// Tessellation emulation (tessellation.h): the control kernel reads the
// captured vertices and writes patch records through buffers 16..18; the
// evaluation vertex function, which has no vertex attributes, reads its
// domain points, patch records and control block from buffers 20..22.
constexpr uint32_t kSlotTessVertices = 20, kSlotTessPatches = 21, kSlotTessControl = 22;
// Atomic counter buffers (GL 4.2): buffers 20..27 of fragment and compute
// functions (the geometry kernel included), which bind no vertex buffers.
// A vertex function's counter buffers are entries of its storage block
// argument buffer (kSlotStorageBlocks), after or between its storage blocks.
constexpr uint32_t kSlotFirstAtomicCounterBuffer = 20;
constexpr uint32_t kMaxVertexAtomicCounterBuffers = 8;
// Image uniforms (GL 4.2 image load/store): textures 16..31 of every stage,
// at most 8 of them read_write (Metal's limit per function); images a stage
// only reads or only writes are access::read or access::write textures.
constexpr uint32_t kSlotFirstImage = 16;
constexpr uint32_t kMaxStageImages = 16;
constexpr uint32_t kMaxStageReadWriteImages = 8;
constexpr uint32_t kMaxStageAtomicCounterBuffers = 8;
// The residency textures of the samplers and images sparse lookups read
// (SparseTexture::residency): textures 32..63, in the order of 0..31.
constexpr uint32_t kSlotFirstResidency = 32;
// Samplers only read with texelFetch / textureSize (no filtering or sampler
// state): discrete textures 64..95 so they do not consume Metal's 16 sampler
// slots or spill filtered samplers into an argument buffer.
constexpr uint32_t kSlotFirstFetchTexture = 64;
constexpr uint32_t kMaxStageFetchTextures = 32;
// Shader storage blocks (GL 4.3): one argument buffer per stage function at
// buffer 28 (geometry and tessellation emulation kernels and the evaluation
// vertex function included), holding a device pointer per block element (ids
// 0..n-1) and, at id n, a pointer to the elements' sizes in bytes (for
// .length()). A vertex function using it keeps 8 vertex buffers.
constexpr uint32_t kSlotStorageBlocks = 28;
// A compute function's shared variables when they do not fit Metal's 32768
// bytes of threadgroup memory (RenderPearl's light list: 40964): buffer 29,
// which holds the dispatch's group counts (three 32-bit words and one of
// padding) and then StageOutput::sharedMemoryBlocks * 256 bytes for each work
// group, in gl_WorkGroupID order (x fastest).
constexpr uint32_t kSlotSharedMemory = 29;
constexpr size_t kSharedMemoryHeader = 16;
constexpr uint32_t kMaxStageStorageBlocks = 16;

struct CompileResult {
    bool ok = false;
    std::string log;
};

// Parses a single shader for glCompileShader (status and info log only).
CompileResult compile(Stage stage, const std::string& source);

// Runs glslang's preprocessor on a desktop shader (empty on failure).
std::string preprocess(Stage stage, const std::string& source);

// glCompileShader in OpenGL ES contexts: the status and log under GLSL ES's
// rules (no #version: GLSL ES 1.00), and `desktop`, the shader as the GLSL
// the rest of the compiler takes (glsl_upgrade.h esToDesktopGlsl), which
// programs link.
struct EsCompileResult : CompileResult {
    std::string desktop;
    // Default-block uniforms' precision qualifiers (glslang's), for checkEsLink.
    std::map<std::string, int> uniformPrecisions;
    // Uniform and storage blocks' members (names, types, layouts), by block name.
    std::map<std::string, std::string> blockSignatures;
    // Each stage input's and output's interpolation and precision, by name
    // ("Block.member" for block members), for checkEsLink and the program
    // pipeline checks.
    struct Varying {
        bool flat = false;
        int precision = 0;  // glslang's TPrecisionQualifier
    };
    std::map<std::string, Varying> inputs, outputs;
    // The stage interface as program pipelines match it (OpenGL ES 3.2
    // section 7.4.1): one entry per variable (keyed "@N" with an explicit
    // location, else by name) or block ("block Name"), its value the type,
    // precision, interpolation and layout, arrayed stages' vertex index aside.
    std::map<std::string, std::string> inputInterface, outputInterface;
};
EsCompileResult compileEs(Stage stage, const std::string& source);

struct ShaderSource {
    Stage stage;
    std::string source;
};

// OpenGL ES link rules the desktop GLSL the shaders became no longer shows:
// a uniform declared in several stages has the same precision in each.
// Returns the link errors ("" when there are none).
std::string checkEsLink(const std::vector<ShaderSource>& esShaders);

struct LinkInput {
    std::vector<ShaderSource> shaders;
    std::map<std::string, GLuint> attribBindings;
    std::map<std::string, std::pair<GLuint, GLuint>> fragDataBindings;  // name -> (location, index)
    std::vector<std::string> transformFeedbackVaryings;
    GLenum transformFeedbackMode = GL_INTERLEAVED_ATTRIBS;
    bool separable = false;
    // An OpenGL ES program: its resource limits are enforced (desktop
    // programs may use more image uniforms than MAX_*_IMAGE_UNIFORMS).
    bool es = false;
    bool internal = false;  // a generated stage (geometry emulation): no separable-varying renumbering
    // transformFeedbackVaryings list the outputs an emulation captures: no
    // MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS limit.
    bool captureLayout = false;
    // GL_ARB_gl_spirv: the shaders are SPIR-V modules translated to GLSL
    // (spirv_input.h); `spirvUnnamed`: one of them has no debug names.
    bool spirv = false, spirvUnnamed = false;
    // Every 64-bit buffer atomic takes the lock table (atomic64_locks_only):
    // set where more than one stage of the program has 64-bit atomics, whose
    // other forms are not atomic with the locked ones.
    bool atomic64Locked = false;
    // The r32f images float atomics use in the program (by name): r32ui in
    // every stage that declares one, as their slots bind R32Uint views
    // (retypeFloatAtomicImages). Set for the emulations' kernels.
    std::set<std::string> floatAtomicImages;
    // OpenGL ES: the first stage's input interface and the last stage's
    // output interface (EsCompileResult), which program pipelines compare.
    std::map<std::string, std::string> esInputInterface, esOutputInterface;
};

struct UniformInfo {
    std::string name;          // GL name, "a[0]" for arrays
    GLenum type = 0;           // GL_FLOAT_VEC4, GL_SAMPLER_2D, ...
    GLint size = 1;            // array size (1 for non-arrays)
    GLint location = -1;       // first location; element i is location + i (-1 for block members)
    int blockIndex = -1;       // -1 = default block
    GLint offset = -1;         // byte offset in its block
    GLint arrayStride = 0, matrixStride = 0;
    bool rowMajor = false;
    int samplerSlot = -1;      // first program sampler slot (elements are consecutive)
    int atomicBufferIndex = -1;  // atomic counters: index into LinkResult::atomicBuffers
    int imageSlot = -1;          // images: first program image slot (elements are consecutive)
    GLint explicitBinding = -1;  // samplers and images: layout(binding = N) (GL 4.2), else -1
    uint32_t stageMask = 0;    // stages referencing it
    int handleSlot = -1;       // bindless handle uniforms: first LinkResult::handles slot (elements are consecutive)
};

// An active atomic counter buffer (GL 4.2): the counters a program declares
// with one binding. glslang turns them into members of a storage block named
// "gl_AtomicCounterBlock_<binding>" at their offsets.
struct AtomicCounterBufferInfo {
    GLuint binding = 0;
    GLint dataSize = 0;               // bytes the counters need
    std::vector<int> activeUniforms;  // indices into uniforms
    uint32_t stageMask = 0;
    int stageSlot[kStageCount] = {-1, -1, -1, -1, -1, -1, -1, -1};  // Metal buffer index per stage
};
// The GL binding of an atomic counter storage block name, or -1.
int atomicCounterBlockBinding(const std::string& blockName);

// A shader storage block element (GL 4.3): "Block" or "Block[2]".
struct StorageBlockInfo {
    std::string name;
    GLint dataSize = 0;                  // bytes, an unsized last array counted with one element
    std::vector<int> activeVariables;    // indices into LinkResult::bufferVariables
    uint32_t stageMask = 0;
    GLint explicitBinding = -1;          // layout(binding = N); -1 if none
};

// A buffer variable (GL 4.3 GL_BUFFER_VARIABLE): a member of a storage
// block, named and laid out as GL reports it.
struct BufferVariableInfo {
    std::string name;
    GLenum type = 0;
    GLint size = 1;                      // array size; 0 for an unsized array
    GLint offset = 0, arrayStride = 0, matrixStride = 0;
    bool rowMajor = false;
    int blockIndex = -1;                 // the first element of its block
    GLint topLevelArraySize = 1, topLevelArrayStride = 0;
    uint32_t stageMask = 0;
};

struct UniformBlockInfo {
    std::string name;          // "Block" or "Block[2]"
    GLint dataSize = 0;
    std::vector<int> activeUniforms;  // indices into uniforms
    uint32_t stageMask = 0;
    int stageSlot[kStageCount] = {-1, -1, -1, -1, -1, -1, -1, -1};  // Metal buffer index per stage
    GLint explicitBinding = -1;  // layout(binding = N) (GL 4.2); -1 if none
};

struct AttribInfo {
    std::string name;
    GLenum type = 0;
    GLint size = 1;
    GLint location = -1;
    int locationCount = 1;     // matrices use one location per column
    int component = 0;         // layout(component) (GL 4.4): its first component in the location
    bool array = false;        // declared as an array ("name[i]" names its elements)
    // A lowered legacy attribute (wmgl_Vertex for gl_Vertex, ...) at its
    // conventional-array location; the API reports it as gl_* at location -1.
    bool conventional = false;
};

// Conventional vertex arrays (compatibility profile) follow the 16 generic
// attributes: vertex, normal, colour, secondary colour, fog coordinate and
// 8 texture coordinates (core/compat/fixed_state.h).
// Two internal inputs of the fixed-function program follow (wide lines).
constexpr int kConventionalAttribFirst = 16, kConventionalAttribCount = 15;
// The location of a lowered legacy attribute ("wmgl_Vertex", ...), or -1.
int conventionalAttribLocation(const std::string& name);

struct FragOutputInfo {
    std::string name;
    GLenum type = 0;
    GLint location = 0;
    GLint index = 0;
    GLint size = 1;
};

// An active input of a program's first stage or output of its last
// (GL 4.3 GL_PROGRAM_INPUT / GL_PROGRAM_OUTPUT), built-ins included.
struct InterfaceVariableInfo {
    std::string name;            // "a[0]" for arrays, "Block.member" for block members
    GLenum type = 0;
    GLint size = 1;
    GLint location = -1;         // -1: a built-in
    GLint locationIndex = -1;    // fragment outputs: layout(index)
    GLint component = 0;         // layout(component) (GL 4.4)
    bool perPatch = false;
    uint32_t stageMask = 0;
};

// One image uniform element (GL 4.2): the unit it reads comes from the
// program's image unit values.
struct ImageSlotInfo {
    GLenum type = 0;           // GL image type (GL_IMAGE_2D, ...)
    GLenum format = 0;         // the uniform's format layout qualifier (GL_R32I, ...), 0 if none
    int stageTexture[kStageCount] = {-1, -1, -1, -1, -1, -1, -1, -1};  // Metal texture index per stage
    bool residency = false;    // as SamplerSlotInfo's
};

// GL_ARB_bindless_texture: one element of a sampler or image uniform of the
// default block in a shader that enables the extension. Its value is a
// 64-bit handle in the default uniforms (the low 32 bits index the handle
// heap, core/bindless.h): set by glUniformHandleui64ARB, or (bound mode, the
// value of glUniform1i) the implicit handle of a texture or image unit's
// contents, written at each draw.
struct HandleSlotInfo {
    GLenum type = 0;           // GL sampler or image type
    int textureTarget = -1;    // samplers: the TextureTarget a unit value reads (core/state.h)
    bool image = false;
    bool shadow = false;
    // layout(bindless_sampler) or layout(bindless_image): glUniformHandleui64ARB may set it.
    bool bindless = false;
    uint32_t offset = 0;       // byte offset in the default uniforms
};

struct SamplerSlotInfo {
    GLenum type = 0;           // GL sampler type
    int textureTarget = -1;    // TextureTarget index the sampler reads (core/state.h)
    bool shadow = false;
    // Metal texture/sampler index per stage, or kArgumentSamplerBase + its
    // id in the stage's argument buffer.
    int stageTexture[kStageCount] = {-1, -1, -1, -1, -1, -1, -1, -1};
    // Read through filtering lookups (texture(), textureGather()...); a
    // sampler only texelFetch reads ignores GL_SKIP_DECODE_EXT.
    bool sampled = false;
    // A sparse lookup reads it (GL_ARB_sparse_texture2): its residency texture
    // goes to kSlotFirstResidency + the index of its own, in every stage.
    bool residency = false;
};

struct StageOutput {
    bool present = false;
    bool atomic64Locks = false;  // 64-bit atomics: the function takes the lock table (atomic64LockSlot())
    std::string msl;
    std::string mslNoRaster;  // vertex stage: variant returning void (rasterization disabled)
    std::string entryPoint;
    std::vector<uint32_t> spirv;
    bool usesDefaultUniforms = false;
    bool usesDriverUniforms = false;
    bool writesPointSize = false;
    bool discards = false;
    bool usesPointCoord = false;  // fragment: reads gl_PointCoord (flip flag in kSlotDriverUniforms)
    bool flatInputs = false;      // fragment: has flat inputs, or vertexOrder (provoking vertex matters)
    bool vertexOrder = false;     // fragment: reads pervertexNV inputs or gl_BaryCoordNV (fragmentWithVertexOrder)
    // Compute: 256-byte blocks of kSlotSharedMemory each work group takes (0:
    // the shared variables are in threadgroup memory).
    uint16_t sharedMemoryBlocks = 0;
    // Vertex stage: Metal [[attribute(n)]] -> GL location and input component type.
    // 'd' (64-bit, GL_ARB_vertex_attrib_64bit): the Metal attribute reads 16
    // raw bytes, `part` 0 or 1 of the element of GL attribute `attrib` (a
    // dvec3/dvec4 spans two locations; see shader/fp64.h).
    struct VertexInput {
        GLint location;
        int components;
        char kind;  // 'f', 'i', 'u', 'd'
        GLint attrib = -1;  // GL attribute supplying the data (-1: `location`)
        int part = 0;
        int byteOffset = 0;  // 'd': where the data starts in its part (layout(component) packing)
        GLint source() const { return attrib >= 0 ? attrib : location; }
    };
    std::vector<VertexInput> vertexInputs;
    // Fragment stage: outputs written (location, index, component kind).
    struct FragOutput { GLint location; GLint index; char kind; };
    std::vector<FragOutput> fragOutputs;
    // Storage blocks in the kSlotStorageBlocks argument buffer: entry i (id i)
    // is element `block` of the LinkResult that compiled this stage, or, when
    // counterBinding >= 0, the atomic counter buffer bound there (vertex stage).
    // bindlessHeap: the GL_ARB_bindless_texture handle heap (spirv_passes.h
    // lowerBindlessHandles), which the share group's BindlessHandles fill.
    struct StorageArg { int block; bool writes; bool bindlessHeap = false; int counterBinding = -1; };
    std::vector<StorageArg> storageArgs;
};

struct TransformFeedbackVarying {
    std::string name;          // as given to glTransformFeedbackVaryings
    GLenum type = 0;           // element type
    GLint size = 1;            // elements captured (array size, or 1)
    int components = 0;        // total 32-bit components
    // Capture layout (32-bit words).
    int buffer = 0;
    uint32_t offset = 0;       // within one captured vertex in `buffer`
    std::string expression;    // GLSL expression of the first element ("gl_Position", "v", "v[2]")
    bool array = false;        // expression names a whole array (elements expression[i])
    // The captured output by its qualified name ("Block.member" for a member
    // of an anonymous block captured as "member"; see StageOutputVar).
    std::string source;
    int stream = 0;            // the vertex stream it comes from (geometry shaders)
    // Geometry emulation: word offset of the first element in the emitted
    // vertex record (kNotEmitted: the shader never writes it).
    uint32_t sourceOffset = 0;
    static constexpr uint32_t kNotEmitted = 0xffffffffu;
};

// Geometry shader emulation (see geometry.h). The program's vertex stage is
// replaced by its capture variant (xfbVertexCapture rules, one buffer of
// `inputStride` words per vertex); the kernel uses the program's uniform
// block and sampler slots recorded for Stage::Compute.
struct GeometryEmulation {
    bool active = false;
    GLenum inputType = 0, outputType = 0;
    int verticesIn = 0, maxVertices = 0;
    int invocations = 1;        // kernel threads per input primitive (gl_InvocationID)
    uint32_t inputStride = 0;   // 32-bit words per captured vertex
    uint32_t outputStride = 0;  // 32-bit words per emitted vertex
    struct Field {
        std::string name;       // GL varying name ("gl_Position", "col", "Block.member")
        GLenum type = 0;
        GLint size = 1;         // array elements
        uint32_t offset = 0;    // in words
        int stream = 0;         // vertex stream (GL 4.0)
    };
    std::vector<Field> outputs;  // emitted vertex layout
    // Vertex streams: emitted vertices record their stream at word
    // `streamOffset` (only stream 0 is rasterized; each transform feedback
    // buffer captures one stream, LinkResult::xfbStream).
    bool streams = false;
    uint32_t streamOffset = 0;
    StageOutput kernel;          // compute: one thread per input primitive
    StageOutput passthrough;     // vertex: draws the emitted vertices
};

struct LinkResult;

// Tessellation emulation (see tessellation.h). The program's vertex stage is
// replaced by its capture variant (one record of `inputStride` words per
// patch vertex); the control kernel uses the program's uniform block and
// sampler slots recorded for Stage::TessControl.
struct TessellationEmulation {
    bool active = false;
    bool hasControl = false;
    GLint verticesOut = 0;          // control: layout(vertices = N)
    GLenum mode = GL_TRIANGLES;     // GL_TRIANGLES, GL_QUADS or GL_ISOLINES
    GLenum spacing = GL_EQUAL;      // GL_EQUAL, GL_FRACTIONAL_EVEN or GL_FRACTIONAL_ODD
    GLenum order = GL_CCW;
    bool pointMode = false;
    uint32_t inputStride = 0;       // 32-bit words per captured vertex
    uint32_t vertexWords = 0;       // control: words per output vertex record
    uint32_t patchWords = 0;        // control: words of the patch section (levels first)
    uint32_t patchesPerGroup = 1;   // control: patches per kernel threadgroup (local size verticesOut x this)
    // A control, evaluation or fragment shader reads gl_PrimitiveID (the
    // GPU-driven multi-draw of patches numbers patches over the whole draw).
    bool readsPrimitiveId = false;
    // The vertex shader reads gl_InstanceID (the GPU-driven multi-draw
    // captures each command's instances as one draw's vertices).
    bool readsInstanceId = false;
    StageOutput control;            // compute: one threadgroup per patch
    // The evaluation stage as a vertex shader, linked with the geometry
    // shader (if any) and the transform feedback varyings.
    std::shared_ptr<LinkResult> evaluation;
    uint32_t recordWords() const { return static_cast<uint32_t>(verticesOut) * vertexWords + patchWords; }
};

// Shader subroutines of one stage (GL 4.0; shader/subroutines.h).
struct SubroutineStageInfo {
    struct Function {
        std::string name;
        std::vector<std::string> types;  // subroutine types it implements
        GLint index = -1;                // GL subroutine index (layout(index) or assigned)
    };
    struct Uniform {
        std::string name;
        std::string type;
        std::vector<int> dimensions;     // array sizes, outermost first (empty: not an array)
        GLint location = -1;             // first location (layout(location) or assigned)
        // The hidden int (array) holding the selected function index, in the
        // default uniform block (-1: not active).
        GLint selectionOffset = -1, selectionStride = 0;
        std::vector<GLint> compatible;   // indices of the functions of its type
        int elements() const {
            int n = 1;
            for (int d : dimensions) n *= d;
            return n;
        }
    };
    std::vector<std::string> types;
    std::vector<Function> functions;
    std::vector<Uniform> uniforms;
    GLint locationCount = 0;             // ACTIVE_SUBROUTINE_UNIFORM_LOCATIONS
    bool any() const { return !functions.empty() || !uniforms.empty() || !types.empty(); }
};

struct LinkResult {
    bool ok = false;
    std::string log;
    // KHR_blend_equation_advanced: the fragment shader's layout(blend_support_*)
    // equations (bit i: equation i of fragmentWithAdvancedBlend; bit 15: all).
    uint32_t blendSupport = 0;
    std::vector<UniformInfo> uniforms;
    // location -> (uniform index, array element)
    std::vector<std::pair<int, int>> locations;
    std::vector<UniformBlockInfo> blocks;
    std::vector<AttribInfo> attribs;
    std::vector<FragOutputInfo> fragOutputs;
    std::vector<SamplerSlotInfo> samplers;
    std::vector<ImageSlotInfo> images;
    std::vector<HandleSlotInfo> handles;  // GL_ARB_bindless_texture handle uniforms' elements
    std::vector<AtomicCounterBufferInfo> atomicBuffers;
    std::vector<StorageBlockInfo> storageBlocks;
    std::vector<InterfaceVariableInfo> programInputs, programOutputs;
    std::vector<BufferVariableInfo> bufferVariables;
    SubroutineStageInfo subroutines[kStageCount];
    // Default-block offsets of the hidden built-in uniforms (-1: unused):
    // gl_DepthRange's near, far and diff, gl_NumSamples (glsl_upgrade.h).
    struct BuiltinUniforms {
        int depthRange[3] = {-1, -1, -1};
        int numSamples = -1;
        int baseVertex = -1, baseInstance = -1, drawId = -1;
    } builtinUniforms;
    std::vector<TransformFeedbackVarying> transformFeedback;
    uint32_t xfbStride[4] = {};      // 32-bit words per captured vertex, per buffer
    int xfbStream[4] = {};           // the vertex stream each buffer captures (geometry streams)
    int xfbBufferCount = 0;
    // Whether a varying is captured into buffer `b` (enhanced layouts may
    // leave buffers below xfbBufferCount unused; they need no binding).
    bool xfbBufferUsed(int b) const {
        for (const TransformFeedbackVarying& v : transformFeedback)
            if (v.buffer == b && v.type != GL_NONE) return true;
        return false;
    }
    bool xfbVertexCapture = false;   // the vertex stage MSL writes captured vertices
    bool spirv = false, spirvUnnamed = false;  // LinkInput's: names as spirvDisplayName reports them
    uint32_t defaultBlockSize = 0;
    // The default block's initial contents: values of uniform initializers
    // ("uniform vec4 v = vec4(1.0);"), zero elsewhere.
    std::vector<uint8_t> defaultBlockInit;
    StageOutput stages[kStageCount];
    // The fragment stage's flat inputs, when the vertex stage computes them
    // from nothing that differs between vertices but the attributes in
    // `flatAttribs` (bit = GL location): flatPerVertex false
    // (flatVaryingSources). Programs with other stages keep true.
    bool flatPerVertex = true;
    uint32_t flatAttribs = 0;
    // Geometry shader layout (for emulation).
    GLenum geometryInputType = 0, geometryOutputType = 0;
    GLint geometryVerticesOut = 0, geometryInvocations = 1;
    GeometryEmulation geometry;
    TessellationEmulation tess;
    uint32_t computeLocalSize[3] = {1, 1, 1};  // compute programs: COMPUTE_WORK_GROUP_SIZE
    // GL_ARB_compute_variable_group_size: layout(local_size_variable), the
    // size given by each glDispatchComputeGroupSizeARB.
    bool computeVariableGroupSize = false;
    // GL_EXT_mesh_shader: the mesh stage's output layout (MESH_VERTICES_OUT_EXT,
    // MESH_PRIMITIVES_OUT_EXT, MESH_OUTPUT_TYPE_EXT), both stages' work group
    // sizes, and the bytes of the task stage's payload (taskPayloadSharedEXT).
    struct MeshLayout {
        GLint maxVertices = 0, maxPrimitives = 0;
        GLenum outputType = GL_POINTS;
        uint32_t meshLocalSize[3] = {0, 0, 0}, taskLocalSize[3] = {0, 0, 0};
        uint32_t payloadSize = 0;
    } mesh;
    // The wmgl_FixedFunction block (lowered legacy built-in uniforms), or -1.
    // It and its members come last and are hidden from the GL interface.
    int fixedFunctionBlock = -1;
    size_t visibleBlockCount() const { return fixedFunctionBlock >= 0 ? blocks.size() - 1 : blocks.size(); }
    size_t visibleUniformCount() const {
        return fixedFunctionBlock >= 0 ? uniforms.size() - blocks[static_cast<size_t>(fixedFunctionBlock)].activeUniforms.size()
                                       : uniforms.size();
    }
};

// Points `stage`'s storage block arguments, which index `from`'s storage
// blocks (an emulation stage's own link), at the same-named blocks of `to`
// (the program's link), or -1.
void remapStorageArgs(StageOutput& stage, const LinkResult& from, const LinkResult& to);

// GL_COLOR_LOGIC_OP: how the logical operation treats one colour attachment.
struct LogicOpTarget {
    char kind = 0;         // 0: not applied (float formats, no attachment); 'n': unsigned normalized; 'i', 'u': integer
    uint8_t bits[4] = {};  // bits per channel
};
// The fragment function applying logical operation `op` (0..15: GL_CLEAR + op)
// between every colour output and the attachment's current value, read with
// framebuffer fetch (empty if the stage has no output struct).
std::string fragmentWithLogicOp(const std::string& msl, unsigned op, const LogicOpTarget targets[8]);

// KHR_blend_equation_advanced (OpenGL ES 3.2): the fragment function
// blending its color output 0 with the attachment's value (framebuffer
// fetch) by advanced equation `equation` (0..14: MULTIPLY_KHR ...
// HSL_LUMINOSITY_KHR, glslang's TBlendEquationShift order). Empty if the
// stage has no output struct.
std::string fragmentWithAdvancedBlend(const std::string& msl, unsigned equation);

// A fragment function whose floating-point color outputs are clamped to
// [0, 1] (CLAMP_FRAGMENT_COLOR, GL_ARB_color_buffer_float): variant
// kClampColorOutputs of LinkedProgram::fragmentVariant's `logicOp`.
constexpr unsigned kClampColorOutputs = 33;
std::string fragmentWithClampedColors(const std::string& msl);

// GL_SAMPLE_MASK / GL_SAMPLE_COVERAGE: the fragment function with a
// [[sample_mask]] output, word 1 of buffer kSlotDriverUniforms, ANDed into
// the mask the shader writes (gl_SampleMask) if it does (empty if the stage
// has no output struct).
std::string fragmentWithSampleMask(const std::string& msl);

// A fragment function run per sample (it takes [[sample_id]]) sees only its
// own sample in gl_SampleMaskIn (GLSL ES 3.20 section 7.1.5); Metal gives
// the pixel's coverage. Unchanged without both inputs.
std::string fragmentSampleMaskInPerSample(const std::string& msl);

// GL_SAMPLE_SHADING: the fragment function run once per sample (it takes
// [[sample_id]]) with its interpolated inputs evaluated at the sample.
std::string fragmentAtSampleRate(const std::string& msl);

// gl_SampleMask has no effect without multisample rasterization (GL 4.6
// section 14.9.3); Metal applies [[sample_mask]] to single-sample targets
// too, so this variant writes all ones (empty if the stage writes no mask).
std::string fragmentIgnoringSampleMask(const std::string& msl);

// GL_NV_fragment_shader_barycentric: how Metal's vertices 0, 1 and 2 of a
// primitive relate to the extension's. With GL's last-vertex convention,
// draws list the provoking vertex first (Metal flat-shades from it), so
// GL's vertex k is Metal's k + 1 (triangles), or the other one (lines).
constexpr unsigned kVertexOrderSame = 0, kVertexOrderRotated = 1, kVertexOrderSwapped = 2;
std::string fragmentWithVertexOrder(const std::string& msl, unsigned order);

// GL 4.5 cull distances (Metal has none): the fragment function discards
// the fragments of primitives with one of the vertex stage's `count`
// distances negative at every vertex (the [[user(wmgl_cullN)]] varyings,
// addCullDistances). Empty if the stage has no entry point.
std::string fragmentWithCullDistances(const std::string& msl, int count);

// GL 4.6 FRAGMENT_SHADER_INVOCATIONS: the fragment function counts its
// invocations into the uint at buffer kSlotFragmentInvocations. Empty if the
// stage has no entry point.
std::string fragmentCountingInvocations(const std::string& msl);

// GL_EXT_mesh_shader's statistics, counted by the task (Metal object) and
// mesh functions: with kMeshCountInvocations each invocation adds one to the
// uint at buffer kSlotMeshInvocations (TASK_SHADER_INVOCATIONS_EXT or
// MESH_SHADER_INVOCATIONS_EXT); with kMeshCountPrimitives each mesh work
// group adds the primitives it emits to the uint at buffer
// kSlotMeshPrimitives (MESH_PRIMITIVES_GENERATED_EXT). Empty if the stage
// has no entry point. (Task and mesh functions bind no transform feedback buffers.)
constexpr uint32_t kSlotMeshInvocations = kSlotFirstXfbBuffer, kSlotMeshPrimitives = kSlotFirstXfbBuffer + 1;
constexpr unsigned kMeshCountInvocations = 1, kMeshCountPrimitives = 2;
// (LinkedProgram::meshStageFunction: the mesh function meshLaunched gives.)
constexpr unsigned kMeshLaunched = 4;
std::string meshStageCounting(const std::string& msl, unsigned counters);

// Mesh draws without a task stage whose work groups Metal's mesh grid cannot
// hold (DeviceCaps::meshGridThreadgroups is below EXT_mesh_shader's 65535 a
// dimension and 2^22 in all) run through an object function of the driver's
// own, kMeshLauncherEntry in meshLauncherMsl(): each object work group
// launches up to wmgl_batch.x mesh work groups along x from its own position
// (one per object work group for indirect draws, whose object grid is the
// command's), and passes the first and the draw's work group counts in its
// payload. The object function's constant uint4 at buffer 0: x the batch, yzw
// the draw's work group counts (0: its own grid's). meshLaunched gives the
// mesh function that takes its gl_WorkGroupID, gl_NumWorkGroups and
// gl_GlobalInvocationID from that payload (`localSize`: its work group size);
// empty if it has a payload of its own.
// A task or mesh function's threadgroup memory past Metal's (SPIRV-Cross
// keeps a mesh's outputs there, with the shared variables), and a mesh's
// per-vertex and per-primitive components, gl_Position with them, past the
// kMeshOutputScalars Metal takes: a link error log, else empty (also when the
// MSL is not of a shape it can size).
constexpr int kMeshOutputScalars = 124;
std::string meshStageLimitErrors(const std::string& msl);
// The bytes of a task (object) function's payload as its MSL declares it; 0
// if not found.
uint32_t taskPayloadMslBytes(const std::string& msl);

inline constexpr const char* kMeshLauncherEntry = "wmgl_mesh_launch";
constexpr uint32_t kMeshLaunchPayloadBytes = 32;
const std::string& meshLauncherMsl();
std::string meshLaunched(const std::string& msl, const uint32_t localSize[3]);
bool meshLaunchable(const std::string& msl);

LinkResult link(const LinkInput& input);

// Copies stage `from`'s uniform block, atomic counter buffer, image and
// sampler slots of `source` (matched by name) into stage `to` of `result`.
void copyStageSlots(const LinkResult& source, int from, LinkResult& result, int to);

// GL_ARB_separate_shader_objects: a program pipeline whose vertex, control,
// evaluation and geometry stages come from different programs. Every
// emulated stage (vertex capture, control kernel, evaluation vertex shader,
// geometry kernel) is built from its own program's linked stage, so it keeps
// that program's default uniform block and resource names. `stages[s]` is
// the link input and result of the program bound to stage s (null if none).
struct PipelineStageInput {
    const LinkInput* input = nullptr;
    const LinkResult* link = nullptr;
};
struct PipelinePiece {
    int owner = 0;            // the pipeline stage whose program owns the piece's resources
    int from = 0, to = 0;     // stage slots in `slots` -> stage slots of the executable
    bool evaluation = false;  // a stage of the tessellation evaluation executable
    std::shared_ptr<LinkResult> slots;
};
struct PipelineLinkResult {
    bool ok = false;
    std::string log;
    // The vertex stage (capture variant), the geometry emulation or the
    // tessellation emulation (whose evaluation holds the geometry emulation
    // after tessellation), and transform feedback, as link() builds them.
    LinkResult link;
    std::vector<PipelinePiece> pieces;
};
PipelineLinkResult linkPipeline(const PipelineStageInput stages[kStageCount]);

// GL type helpers.
int glTypeComponents(GLenum type);       // e.g. GL_FLOAT_MAT3 -> 9
int glTypeLocations(GLenum type);        // attribute locations used (matrix columns)
bool glTypeIsDouble(GLenum type);        // GL_DOUBLE, GL_DOUBLE_VEC*, GL_DOUBLE_MAT*
bool glTypeIsInt64(GLenum type);
// GL_ARB_compute_variable_group_size: the hidden uniform standing in for
// gl_LocalGroupSizeARB (raiseComputeVersion), and its declaration.
constexpr const char* kLocalGroupSizeName = "wmgl_LocalGroupSizeARB";
constexpr const char* kLocalGroupSizeDeclaration = "uniform uvec3 wmgl_LocalGroupSizeARB;";
// "#extension NAME : enable\n" for an #extension directive naming a shader
// feature any stage may use (64-bit integers, subgroup operations, atomics,
// clocks), else "": the sources generated for emulated stages keep these.
std::string featureExtension(const std::string& directive);         // GL_INT64_ARB, GL_UNSIGNED_INT64_ARB and their vectors
int glTypeColumns(GLenum type);          // matrix columns (1 for scalars and vectors)
int glTypeAttribSlots(GLenum type);      // MAX_VERTEX_ATTRIBS slots of one element (dvec3/dvec4 columns count twice)
int glTypeWords(GLenum type);            // 32-bit words of one element (two per double component)
bool glTypeIsSampler(GLenum type);
bool glTypeIsImage(GLenum type);
const char* glTypeName(GLenum type);

}  // namespace wmgl::shader
