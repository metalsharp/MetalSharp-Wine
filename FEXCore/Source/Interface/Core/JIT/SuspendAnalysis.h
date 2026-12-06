// SPDX-License-Identifier: MIT
#pragma once

#include "Interface/IR/IR.h"
#include "Interface/IR/IntrusiveIRList.h"

#include <FEXCore/fextl/vector.h>

#include <cstdint>
#include <utility>

namespace FEXCore::CPU {

struct MultiblockSuspendAnalysis {
  // True iff the multiblock has no intra-block back-edges, has at least one indirect
  // BranchHint::Return exit, and every exit is strictly an indirect BranchHint::Return,
  // a native ARM64EC non-Call exit, or a JIT-exiting op (Syscall / Break / CallbackReturn).
  bool IsPureLeafRetDAG {};

  // Indexed by IROp_CodeBlock::ID:
  fextl::vector<uint8_t> IsBackEdgeTarget;
  fextl::vector<uint8_t> IsCallReturnBlock;
  // Back-edge targets that lie on an intra-multiblock cycle containing a CALL, so loops
  // calling pure leaf-RET DAGs still check SuspendDoorbell once per iteration.
  fextl::vector<uint8_t> IsCallLoopBackEdgeTarget;
};

template<typename NativeExitPred>
inline void AnalyzeMultiblockSuspend(const IR::IRListView* IR, uint64_t Entry, bool SingleInst, bool CheckTF, bool BlockDebugging,
                                     NativeExitPred&& IsNativeECExit, fextl::vector<uint32_t>& BlockOrder,
                                     MultiblockSuspendAnalysis& Out) {
  const uint32_t BlockCount = IR->GetHeader()->BlockCount;
  BlockOrder.assign(BlockCount, ~0U);
  Out.IsBackEdgeTarget.assign(BlockCount, 0);
  Out.IsCallReturnBlock.assign(BlockCount, 0);
  Out.IsCallLoopBackEdgeTarget.assign(BlockCount, 0);
  Out.IsPureLeafRetDAG = false;

  if (BlockCount == 0) {
    return;
  }

  fextl::vector<uint8_t> HasGuestOffsetOrEntry(BlockCount, 0);
  uint32_t Order = 0;
  for (auto [BlockNode, BlockHeader] : IR->GetBlocks()) {
    const auto* BlockIROp = BlockHeader->C<IR::IROp_CodeBlock>();
    BlockOrder[BlockIROp->ID] = Order++;
    if (BlockIROp->EntryPoint || BlockIROp->GuestEntryOffset != 0) {
      HasGuestOffsetOrEntry[BlockIROp->ID] = 1;
    }
  }

  auto IsInlineRIP = [&](const IR::OrderedNodeWrapper& WNode, uint64_t* Value) -> bool {
    if (WNode.IsImmediate()) {
      return false;
    }
    const auto* OpHeader = IR->GetOp<IR::IROp_Header>(WNode);
    if (OpHeader->Op == IR::IROps::OP_INLINECONSTANT) {
      if (Value) {
        *Value = OpHeader->C<IR::IROp_InlineConstant>()->Constant;
      }
      return true;
    }
    if (OpHeader->Op == IR::IROps::OP_INLINEENTRYPOINTOFFSET) {
      if (Value) {
        const auto* OffOp = OpHeader->C<IR::IROp_InlineEntrypointOffset>();
        const uint64_t Mask = (OpHeader->Size == IR::OpSize::i32Bit) ? 0xFFFF'FFFFULL : ~0ULL;
        *Value = (Entry + OffOp->Offset) & Mask;
      }
      return true;
    }
    return false;
  };

  bool HasAnyBackEdge = false;
  bool HasAnyCall = false;
  bool HasIndirectReturn = false;
  bool AllBlocksLeafEligible = !SingleInst && !CheckTF && !BlockDebugging;

  struct EdgePair {
    uint32_t Count {};
    uint32_t Dst[2] {};
  };
  fextl::vector<EdgePair> Succs(BlockCount);
  fextl::vector<uint8_t> IsCallBlock(BlockCount, 0);
  fextl::vector<std::pair<uint32_t, uint32_t>> BackEdges;

  auto AddEdge = [&](uint32_t SrcID, uint32_t DstID, bool CheckBackEdge) {
    if (Succs[SrcID].Count < 2) {
      Succs[SrcID].Dst[Succs[SrcID].Count++] = DstID;
    }
    if (CheckBackEdge && BlockOrder[DstID] <= BlockOrder[SrcID]) {
      Out.IsBackEdgeTarget[DstID] = 1;
      HasAnyBackEdge = true;
      BackEdges.emplace_back(SrcID, DstID);
    }
  };

  for (auto [BlockNode, BlockHeader] : IR->GetBlocks()) {
    const auto* BlockIROp = BlockHeader->C<IR::IROp_CodeBlock>();
    const uint32_t SrcID = BlockIROp->ID;
    if (BlockIROp->Last == BlockIROp->Begin) {
      AllBlocksLeafEligible = false;
      continue;
    }
    auto CodeLast = IR->at(BlockIROp->Last);
    auto [LastNode, LastOp] = CodeLast();
    if (LastOp->Op == IR::OP_ENDBLOCK) {
      --CodeLast;
    }
    auto [ExitNode, ExitOp] = CodeLast();
    if (ExitOp->Op == IR::OP_JUMP) {
      const auto* DstBlock = IR->GetOp<IR::IROp_CodeBlock>(ExitOp->C<IR::IROp_Jump>()->TargetBlock);
      AddEdge(SrcID, DstBlock->ID, /*CheckBackEdge=*/true);
    } else if (ExitOp->Op == IR::OP_CONDJUMP) {
      const auto* CondJumpOp = ExitOp->C<IR::IROp_CondJump>();
      const auto* TrueBlock = IR->GetOp<IR::IROp_CodeBlock>(CondJumpOp->TrueBlock);
      const auto* FalseBlock = IR->GetOp<IR::IROp_CodeBlock>(CondJumpOp->FalseBlock);
      AddEdge(SrcID, TrueBlock->ID, /*CheckBackEdge=*/true);
      AddEdge(SrcID, FalseBlock->ID, /*CheckBackEdge=*/true);
    } else if (ExitOp->Op == IR::OP_EXITFUNCTION) {
      const auto* ExitFnOp = ExitOp->C<IR::IROp_ExitFunction>();
      if (ExitFnOp->Hint == IR::BranchHint::Call) {
        AllBlocksLeafEligible = false;
        HasAnyCall = true;
        IsCallBlock[SrcID] = 1;
        if (!CheckTF && !BlockDebugging && !ExitFnOp->CallReturnBlock.IsInvalid()) {
          const auto* ReturnBlock = IR->GetOp<IR::IROp_CodeBlock>(ExitFnOp->CallReturnBlock);
          if (ReturnBlock->EntryPoint && ReturnBlock->GuestEntryOffset != 0) {
            Out.IsCallReturnBlock[ReturnBlock->ID] = 1;
          }
          AddEdge(SrcID, ReturnBlock->ID, /*CheckBackEdge=*/false);
        }
      } else if (ExitFnOp->Hint == IR::BranchHint::Return) {
        uint64_t InlineRIP {};
        if (!IsInlineRIP(ExitFnOp->NewRIP, &InlineRIP)) {
          HasIndirectReturn = true;
        } else if (!IsNativeECExit(InlineRIP)) {
          // A constant-folded direct RET bypasses CallRetStack/RetMissStub; do not treat as leaf-RET DAG.
          AllBlocksLeafEligible = false;
        }
      } else if (ExitFnOp->Hint == IR::BranchHint::None) {
        uint64_t InlineRIP {};
        if (!IsInlineRIP(ExitFnOp->NewRIP, &InlineRIP) || !IsNativeECExit(InlineRIP)) {
          AllBlocksLeafEligible = false;
        }
      } else {
        // BranchHint::CheckTF or unknown hint.
        AllBlocksLeafEligible = false;
      }
    } else if (ExitOp->Op == IR::OP_SYSCALL || ExitOp->Op == IR::OP_BREAK || ExitOp->Op == IR::OP_CALLBACKRETURN) {
      // Exits JIT cleanly (syscall/exception/callback return).
    } else {
      AllBlocksLeafEligible = false;
    }
  }

  Out.IsPureLeafRetDAG = AllBlocksLeafEligible && !HasAnyBackEdge && HasIndirectReturn;

  if (!CheckTF && !BlockDebugging && HasAnyBackEdge && HasAnyCall) {
    fextl::vector<fextl::vector<uint32_t>> Preds(BlockCount);
    for (uint32_t u = 0; u < BlockCount; ++u) {
      for (uint32_t i = 0; i < Succs[u].Count; ++i) {
        Preds[Succs[u].Dst[i]].push_back(u);
      }
    }

    fextl::vector<uint8_t> FwdVis(BlockCount, 0);
    fextl::vector<uint8_t> BwdVis(BlockCount, 0);
    fextl::vector<uint32_t> Queue;
    Queue.reserve(BlockCount);

    for (const auto& [SrcID, DstID] : BackEdges) {
      if (Out.IsCallLoopBackEdgeTarget[DstID]) {
        continue;
      }

      FwdVis.assign(BlockCount, 0);
      Queue.clear();
      FwdVis[DstID] = 1;
      Queue.push_back(DstID);
      for (size_t q = 0; q < Queue.size(); ++q) {
        const uint32_t Cur = Queue[q];
        for (uint32_t i = 0; i < Succs[Cur].Count; ++i) {
          const uint32_t Nxt = Succs[Cur].Dst[i];
          if (!FwdVis[Nxt]) {
            FwdVis[Nxt] = 1;
            Queue.push_back(Nxt);
          }
        }
      }

      BwdVis.assign(BlockCount, 0);
      Queue.clear();
      bool CycleHasCall = false;
      if (FwdVis[SrcID]) {
        BwdVis[SrcID] = 1;
        Queue.push_back(SrcID);
        for (size_t q = 0; q < Queue.size(); ++q) {
          const uint32_t Cur = Queue[q];
          if (IsCallBlock[Cur]) {
            CycleHasCall = true;
            break;
          }
          for (uint32_t Prev : Preds[Cur]) {
            if (FwdVis[Prev] && !BwdVis[Prev]) {
              BwdVis[Prev] = 1;
              Queue.push_back(Prev);
            }
          }
        }
      }

      if (CycleHasCall) {
        if (HasGuestOffsetOrEntry[DstID]) {
          Out.IsCallLoopBackEdgeTarget[DstID] = 1;
        } else {
          // Defensive fallback: if a cycle back-edge target has no guest instruction offset,
          // keep inline suspend checks on post-CALL returns in this multiblock.
          Out.IsCallReturnBlock.assign(BlockCount, 0);
          break;
        }
      }
    }
  }
}

} // namespace FEXCore::CPU
