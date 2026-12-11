// glDispatchCompute / glDispatchComputeIndirect (GL_ARB_compute_shader, GL 4.3 section 19).

#include "core/context.h"
#include "core/draw.h"
#include "core/limits.h"
#include "core/program.h"
#include "gl_api.gen.h"

namespace wmgl::api {
namespace {

// The current program's executable, if it has a compute shader.
LinkedProgram* computeProgram(Context& ctx) {
    LinkedProgram* lp = ctx.draw().executable();  // current program or pipeline
    return lp && lp->hasStage(shader::Stage::Compute) ? lp : nullptr;
}

// A program of a variable group size dispatches only with glDispatchComputeGroupSizeARB.
bool variableGroupSize(LinkedProgram* lp) { return lp && lp->link.computeVariableGroupSize; }

}  // namespace

void DispatchCompute(Context& ctx, GLuint x, GLuint y, GLuint z) {
    if (!ctx.computeShaders()) return ctx.unimplemented("glDispatchCompute");
    LinkedProgram* lp = computeProgram(ctx);
    if (!lp || variableGroupSize(lp)) return ctx.setError(GL_INVALID_OPERATION);
    const GLuint max = static_cast<GLuint>(limits::kMaxComputeWorkGroupCount);
    if (x > max || y > max || z > max) return ctx.setError(GL_INVALID_VALUE);
    if (!x || !y || !z) return;
    ctx.draw().dispatch(x, y, z, nullptr, 0);
}

void DispatchComputeIndirect(Context& ctx, GLintptr indirect) {
    if (!ctx.computeShaders()) return ctx.unimplemented("glDispatchComputeIndirect");
    if (indirect < 0 || indirect % 4) return ctx.setError(GL_INVALID_VALUE);
    LinkedProgram* lp = computeProgram(ctx);
    if (!lp || variableGroupSize(lp)) return ctx.setError(GL_INVALID_OPERATION);
    Buffer* buffer = ctx.state.dispatchIndirectBuffer.get();
    if (!buffer || !buffer->mtl || buffer->mappedNonPersistent() || indirect + 12 > buffer->size) return ctx.setError(GL_INVALID_OPERATION);
    // Group counts above the limit are undefined behaviour; Metal ignores them safely.
    ctx.draw().dispatch(0, 0, 0, buffer, indirect);
}

// GL_ARB_compute_variable_group_size: the group size Metal takes with each dispatch.
void DispatchComputeGroupSizeARB(Context& ctx, GLuint x, GLuint y, GLuint z, GLuint gx, GLuint gy, GLuint gz) {
    if (!ctx.hasExtension("GL_ARB_compute_variable_group_size")) return ctx.unimplemented("glDispatchComputeGroupSizeARB");
    LinkedProgram* lp = computeProgram(ctx);
    if (!lp || !variableGroupSize(lp)) return ctx.setError(GL_INVALID_OPERATION);
    const GLuint max = static_cast<GLuint>(limits::kMaxComputeWorkGroupCount);
    if (x > max || y > max || z > max) return ctx.setError(GL_INVALID_VALUE);
    const GLuint group[3] = {gx, gy, gz};
    for (int d = 0; d < 3; ++d)
        if (!group[d] || group[d] > static_cast<GLuint>(limits::kMaxComputeWorkGroupSize[d])) return ctx.setError(GL_INVALID_VALUE);
    if (uint64_t{gx} * gy * gz > static_cast<uint64_t>(limits::kMaxComputeVariableGroupInvocations))
        return ctx.setError(GL_INVALID_VALUE);
    if (!x || !y || !z) return;
    ctx.draw().dispatch(x, y, z, nullptr, 0, group);
}

}  // namespace wmgl::api
