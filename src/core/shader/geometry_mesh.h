// A geometry shader as a Metal mesh function (Metal 3).
//
// The compute kernel of the emulation (geometry.h) writes each input
// primitive's vertices to a buffer and their order to an index list, and a
// pass-through vertex shader then draws them: two more passes over the
// draw's data, with memory barriers between them, and buffers for every
// vertex the shader may emit. A mesh function does both in one draw. It is
// put together from the two functions the emulation has already:
//
//   - the kernel, with its output records and index list in the thread's own
//     memory instead of in buffers (its flag 1), and
//   - the pass-through vertex function, called for each record the kernel
//     wrote, whose result (the stage's output structure, as the fragment
//     function reads it) is the mesh's vertex.
//
// One mesh thread runs one input primitive, `threads` of them to a
// threadgroup. Each counts what its primitive emitted, and they share the
// mesh's vertices and primitives without gaps, in the order of the input
// primitives; strips become triangles (or lines) with the provoking vertex
// first. The input records are read through the draw's vertex list (flag 2)
// when the vertex stage ran once per vertex, or are the thread's own (flag
// 8) when the vertex stage runs in the mesh function too (GeometryMeshVertex):
// then nothing a draw's vertices pass on the way is written to memory.
#pragma once

#include <cstdint>
#include <string>

#include "core/shader/compiler.h"

namespace wmgl::shader {

// Flags in the kernel's control block (wmgl_gs_flags).
constexpr uint32_t kGeometryLocalSlots = 1;   // output slots and indices start at 0 (the thread's own memory)
constexpr uint32_t kGeometryListedInputs = 2; // inputs are read through wmgl_gs_list
constexpr uint32_t kGeometryFirstVertex = 4;  // mesh function: GL_FIRST_VERTEX_CONVENTION

constexpr uint32_t kGeometryLocalInputs = 8;  // inputs are the thread's own (the vertex stage ran in the mesh function)

// The vertex stage inside the mesh function: each thread runs it for its
// primitive's vertices, their attributes fetched from the vertex buffers as
// the pipeline's vertex descriptor would have, so no vertex is written to
// memory on the way to the geometry shader. The draw's control block then
// holds, after the kernel's four words: the instance (gl_InstanceID's base),
// and the vertex of each primitive corner.
struct GeometryMeshVertex {
    const std::string* msl = nullptr;  // the vertex stage's capture function (StageOutput::mslNoRaster)
    std::string entryPoint;
    struct Input {  // by Metal attribute
        enum Type : uint8_t { None, U8, S8, U16, S16, Half, Float, S32, U32, S1010102, U1010102 };
        uint8_t type = None;
        uint8_t components = 0;
        bool normalized = false, bgra = false;
        uint8_t layout = 0;
        uint16_t offset = 0;
    } inputs[31];
    struct Layout {
        uint32_t stride = 0;
        uint8_t step = 0;  // 0 per vertex, 1 per instance, 2 constant
        bool aligned = false;  // the buffer's offset and the stride are multiples of four
    } layouts[13];
    uint32_t layoutCount = 0;
};

struct GeometryMesh {
    std::string msl;         // empty: the shader cannot be a mesh function
    std::string entryPoint;  // "wmgl_gs_mesh"
    uint32_t threads = 1;    // threads per mesh threadgroup (input primitives per meshlet)
    // With a vertex stage: the mesh function's slot for each of the vertex
    // function's buffers, textures and samplers, and for each vertex buffer
    // layout (-1: not used).
    int8_t vertexBuffer[31], vertexTexture[32], vertexSampler[16], layoutBuffer[13];
};

// `kernelMsl` and `passthroughMsl` are the emulation's two stages
// (GeometryEmulation::kernel and ::passthrough, the kernel with its border
// emulation variant applied).
// At most `maxThreads` threads to a threadgroup: a mesh's vertices and
// primitives may take 32768 bytes, which Metal reports when the pipeline is
// made.
GeometryMesh geometryMesh(const GeometryEmulation& g, const std::string& kernelMsl, const std::string& kernelEntry,
                          const std::string& passthroughMsl, const std::string& passthroughEntry, uint32_t maxThreads = 32,
                          const GeometryMeshVertex* vertex = nullptr);

// The tessellation control kernel (tessellation.h) with the vertex stage in
// it: each thread shades the patch vertices its invocation number selects
// into the threadgroup's memory, where the control shader then reads its
// inputs (the kernel's flag 1), so the vertex stage has no pass of its own
// and its outputs no buffer. The kernel's control block then holds, after
// its four words: the instance, and the vertex of each patch corner.
// `patchVertices` is GL_PATCH_VERTICES, `verticesOut` and `patchesPerGroup`
// the kernel's. Returns the kernel's source (GeometryMesh::msl, empty when
// it cannot be made) and where the vertex stage's resources go.
GeometryMesh tessControlWithVertex(const std::string& kernelMsl, const std::string& kernelEntry, const GeometryMeshVertex& vertex,
                                   uint32_t inputStride, uint32_t patchVertices, uint32_t verticesOut, uint32_t patchesPerGroup);

}  // namespace wmgl::shader
