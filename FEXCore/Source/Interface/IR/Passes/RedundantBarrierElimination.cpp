// SPDX-License-Identifier: MIT
/*
$info$
tags: ir|opts
desc: IR pass eliminating provably redundant x86->ARMv8 explicit memory fences
$end_info$
*/

#include "Interface/IR/Passes/RedundantBarrierElimination.h"
#include "Interface/IR/PassManager.h"
#include "Interface/IR/Passes.h"

#include <FEXCore/Utils/Profiler.h>

namespace FEXCore::IR {

class RedundantBarrierEliminationPass final : public Pass {
public:
  void Run(IREmitter* IREmit) override {
    FEXCORE_PROFILE_SCOPED("PassManager::BarrierElim");
    (void)EliminateRedundantExplicitFences(IREmit);
  }
};

fextl::unique_ptr<Pass> CreateRedundantBarrierEliminationPass() {
  return fextl::make_unique<RedundantBarrierEliminationPass>();
}

} // namespace FEXCore::IR
