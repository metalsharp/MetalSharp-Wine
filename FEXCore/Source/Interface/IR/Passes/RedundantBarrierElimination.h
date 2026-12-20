// SPDX-License-Identifier: MIT
/*
$info$
tags: ir|opts
desc: Provably redundant x86->ARMv8 memory barrier elimination and vector-TSO half-barrier analysis
      based on Chakraborty (2020), "On Architecture to Architecture Mapping for Concurrency" (arXiv:2009.03846v1).
$end_info$
*/
#pragma once

#include "Interface/IR/IR.h"
#include "Interface/IR/IREmitter.h"
#include "Interface/IR/IntrusiveIRList.h"

#include <FEXCore/IR/IR.h>
#include <FEXCore/fextl/vector.h>

#include <cstdint>

namespace FEXCore::IR {

// Conservative classification of an IR instruction with respect to guest memory ordering.
// Any unknown, atomic, non-temporal, cache-maintenance, trapping, or control-flow op is
// classified as Opaque so barriers are never eliminated or weakened across it.
enum class BarrierMemOpClass : uint8_t {
  None,       // Pure register, thread-private context/spill, or metadata op (cannot access guest memory or trap).
  GuestLoad,  // Pure guest memory load.
  GuestStore, // Pure guest memory store.
  FenceLoad,  // OP_FENCE(FenceType::Load)      -> ARM64 dmb ld
  FenceStore, // OP_FENCE(FenceType::Store)     -> ARM64 dmb st
  FenceFull,  // OP_FENCE(FenceType::LoadStore) -> ARM64 dmb sy
  Opaque,     // Atomics, NT loads/stores, cache ops, Fence(Inst), syscalls, branches, trapping or unknown ops.
};

enum class VectorBarrierMode : uint8_t {
  Default = 0,       // Emit the full default half-barrier (trailing dmb ishld / leading dmb ish).
  WeakenToStore = 1, // For vector TSO stores only: weaken leading dmb ish -> dmb ishst (Chakraborty Thm 10/11).
  Skip = 2,          // Provably redundant half-barrier: omit emission.
};

struct BarrierAnalysisResult {
  fextl::vector<VectorBarrierMode> NodeModes;

  void Clear() {
    NodeModes.clear();
  }

  void Reset(uint32_t SSACount) {
    NodeModes.assign(SSACount, VectorBarrierMode::Default);
  }

  [[nodiscard]]
  VectorBarrierMode GetMode(NodeID ID) const {
    if (ID.Value < NodeModes.size()) {
      return NodeModes[ID.Value];
    }
    return VectorBarrierMode::Default;
  }

  void SetMode(NodeID ID, VectorBarrierMode Mode) {
    if (ID.Value < NodeModes.size()) {
      NodeModes[ID.Value] = Mode;
    }
  }
};

struct BarrierOptStats {
  uint32_t EliminatedExplicitFences {};
  uint32_t SkippedVectorLoadBarriers {};
  uint32_t SkippedVectorStoreBarriers {};
  uint32_t WeakenedVectorStoreBarriers {};
};

[[nodiscard]]
inline BarrierMemOpClass ClassifyBarrierMemOp(const IROp_Header* IROp) {
  switch (IROp->Op) {
  // Explicit fences. FenceType::Inst (isb) is Opaque and never touched.
  case OP_FENCE: {
    const auto* Op = IROp->C<IROp_Fence>();
    switch (Op->Fence) {
    case FenceType::Load: return BarrierMemOpClass::FenceLoad;
    case FenceType::Store: return BarrierMemOpClass::FenceStore;
    case FenceType::LoadStore: return BarrierMemOpClass::FenceFull;
    case FenceType::Inst:
    default: return BarrierMemOpClass::Opaque;
    }
  }

  // Pure guest memory loads (excluding non-temporal loads, which stay Opaque).
  case OP_LOADMEM:
  case OP_LOADMEMSEXT:
  case OP_LOADMEMPAIR:
  case OP_LOADMEMTSO:
  case OP_VLOADVECTORMASKED:
  case OP_VLOADVECTORGATHERMASKED:
  case OP_VLOADVECTORGATHERMASKEDQPS:
  case OP_VLOADVECTORELEMENT:
  case OP_VBROADCASTFROMMEM:
  case OP_POP:
  case OP_POPTWO:
  case OP_LOADMEMX87SVEOPTPREDICATE:
    return BarrierMemOpClass::GuestLoad;

  // Pure guest memory stores (excluding non-temporal stores, which stay Opaque).
  case OP_STOREMEM:
  case OP_STOREMEMPAIR:
  case OP_STOREMEMTSO:
  case OP_VSTOREVECTORELEMENT:
  case OP_VSTOREVECTORMASKED:
  case OP_PUSH:
  case OP_PUSHTWO:
  case OP_STOREMEMX87SVEOPTPREDICATE:
    return BarrierMemOpClass::GuestStore;

  // Strictly allowlisted memory-order-transparent ops:
  // Block/metadata/RA hints, constants, thread-private guest CPU context/spills,
  // and non-trapping register-only ALU/Vector/Conv/Crypto ops.
  case OP_BEGINBLOCK:
  case OP_ENDBLOCK:
  case OP_GUESTOPCODE:
  case OP_INVALIDATEFLAGS:
  case OP_ALLOCATEGPR:
  case OP_ALLOCATEFPR:
  case OP_ALLOCATEGPRAFTER:
  case OP_COPY:
  case OP_LOADREGISTER:
  case OP_LOADPF:
  case OP_LOADAF:
  case OP_STOREREGISTER:
  case OP_STOREPF:
  case OP_STOREAF:
  case OP_LOADCONTEXT:
  case OP_LOADCONTEXTPAIR:
  case OP_STORECONTEXT:
  case OP_STORECONTEXTPAIR:
  case OP_LOADCONTEXTINDEXED:
  case OP_STORECONTEXTINDEXED:
  case OP_FORMCONTEXTADDRESS:
  case OP_SPILLREGISTER:
  case OP_FILLREGISTER:
  case OP_LOADNZCV:
  case OP_APFLGFROMCOMPARE:
  case OP_LOADNZCVONLY:
  case OP_STORENZCV:
  case OP_STOREAPFLG:
  case OP_LOADDF:
  case OP_CONTEXTCLEAR:
  case OP_ENTRYPOINTOFFSET:
  case OP_INLINEENTRYPOINTOFFSET:
  case OP_CONSTANT:
  case OP_INLINECONSTANT:
  case OP_NEG:
  case OP_NOT:
  case OP_POPCOUNT:
  case OP_FINDLSB:
  case OP_FINDMSB:
  case OP_FINDTRAILINGZEROES:
  case OP_COUNTLEADINGZEROES:
  case OP_REV:
  case OP_RBIT:
  case OP_ADD:
  case OP_ADC:
  case OP_SBB:
  case OP_ADDSHIFT:
  case OP_ADDWITHFLAGS:
  case OP_ADDNZCV:
  case OP_SETSMALLNZV:
  case OP_CARRYINVERT:
  case OP_AXFLAG:
  case OP_PARITY:
  case OP_RMIFNZCV:
  case OP_CONDADDNZCV:
  case OP_CONDSUBNZCV:
  case OP_ADCWITHFLAGS:
  case OP_ADCZERO:
  case OP_ADCZEROWITHFLAGS:
  case OP_SBBWITHFLAGS:
  case OP_ADCNZCV:
  case OP_SBBNZCV:
  case OP_SUB:
  case OP_SUBSHIFT:
  case OP_SUBWITHFLAGS:
  case OP_CMPPAIRZ:
  case OP_SUBNZCV:
  case OP_OR:
  case OP_ORLSHL:
  case OP_ORLSHR:
  case OP_ORNROR:
  case OP_XOR:
  case OP_XORSHIFT:
  case OP_XORNSHIFT:
  case OP_AND:
  case OP_ANDSHIFT:
  case OP_ANDWITHFLAGS:
  case OP_ANDN:
  case OP_TESTNZ:
  case OP_TESTZ:
  case OP_LSHL:
  case OP_LSHR:
  case OP_ASHR:
  case OP_SHIFTFLAGS:
  case OP_ROTATEFLAGS:
  case OP_ROR:
  case OP_MUL:
  case OP_UMUL:
  case OP_UMULL:
  case OP_SMULL:
  case OP_MULH:
  case OP_UMULH:
  case OP_BFI:
  case OP_BFXIL:
  case OP_BFE:
  case OP_SBFE:
  case OP_NZCVSELECT:
  case OP_NZCVSELECTV:
  case OP_NZCVSELECTINCREMENT:
  case OP_SELECT:
  case OP_MASKGENERATEFROMBITWIDTH:
  case OP_EXTR:
  case OP_PDEP:
  case OP_PEXT:
  case OP_VEXTRACTTOGPR:
  case OP_FLOAT_TOGPR_S:
  case OP_FLOAT_TOGPR_ZS:
  case OP_FCMP:
  // VectorScalar register-only ops
  case OP_VFADDSCALARINSERT:
  case OP_VFSUBSCALARINSERT:
  case OP_VFMULSCALARINSERT:
  case OP_VFDIVSCALARINSERT:
  case OP_VFMINSCALARINSERT:
  case OP_VFMAXSCALARINSERT:
  case OP_VFSQRTSCALARINSERT:
  case OP_VFRSQRTSCALARINSERT:
  case OP_VFRECPSCALARINSERT:
  case OP_VFTOFSCALARINSERT:
  case OP_VSTOFVECTORINSERT:
  case OP_VSTOFGPRINSERT:
  case OP_VFTOISCALARINSERT:
  case OP_VFCMPSCALARINSERT:
  case OP_VFMLASCALARINSERT:
  case OP_VFMLSSCALARINSERT:
  case OP_VFNMLASCALARINSERT:
  case OP_VFNMLSSCALARINSERT:
  case OP_VFCOPYSIGN:
  // Vector register-only ops
  case OP_VMOV:
  case OP_VECTORIMM:
  case OP_LOADNAMEDVECTORCONSTANT:
  case OP_LOADNAMEDVECTORINDEXEDCONSTANT:
  case OP_VNEG:
  case OP_VNOT:
  case OP_VABS:
  case OP_VPOPCOUNT:
  case OP_VADDV:
  case OP_VUMINV:
  case OP_VUMAXV:
  case OP_VFABS:
  case OP_VFNEG:
  case OP_VFRECP:
  case OP_VFRECPPRECISION:
  case OP_VFSQRT:
  case OP_VFRSQRT:
  case OP_VFRSQRTPRECISION:
  case OP_VCMPEQZ:
  case OP_VCMPGTZ:
  case OP_VCMPLTZ:
  case OP_VDUPELEMENT:
  case OP_VSHLI:
  case OP_VUSHRI:
  case OP_VSSHRI:
  case OP_VUSHRNI:
  case OP_VUSHRNI2:
  case OP_VRSHRN:
  case OP_VRSHRNPAIR:
  case OP_VSXTL:
  case OP_VSXTL2:
  case OP_VSSHLL:
  case OP_VSSHLL2:
  case OP_VUXTL:
  case OP_VUXTL2:
  case OP_VSQXTN:
  case OP_VSQXTN2:
  case OP_VSQXTNPAIR:
  case OP_VSQXTUN:
  case OP_VSQXTUN2:
  case OP_VSQXTUNPAIR:
  case OP_VSRSHR:
  case OP_VSQSHL:
  case OP_VREV32:
  case OP_VREV64:
  case OP_VADD:
  case OP_VSUB:
  case OP_VAND:
  case OP_VANDN:
  case OP_VORN:
  case OP_VOR:
  case OP_VXOR:
  case OP_VXAR:
  case OP_VUQADD:
  case OP_VUQSUB:
  case OP_VSQADD:
  case OP_VSQSUB:
  case OP_VADDP:
  case OP_VURAVG:
  case OP_VUMIN:
  case OP_VUMAX:
  case OP_VSMIN:
  case OP_VSMAX:
  case OP_VZIP:
  case OP_VZIP2:
  case OP_VUNZIP:
  case OP_VUNZIP2:
  case OP_VTRN:
  case OP_VTRN2:
  case OP_VFADD:
  case OP_VFADDP:
  case OP_VFADDV:
  case OP_VFSUB:
  case OP_VFMUL:
  case OP_VFDIV:
  case OP_VFMIN:
  case OP_VFMAX:
  case OP_VMUL:
  case OP_VUMULL:
  case OP_VSMULL:
  case OP_VUMULL2:
  case OP_VSMULL2:
  case OP_VUSDOT:
  case OP_VSDOT:
  case OP_VSADDLP:
  case OP_VSADALP:
  case OP_VUMULH:
  case OP_VSMULH:
  case OP_VUABDL:
  case OP_VUABDL2:
  case OP_VUSHL:
  case OP_VUSHR:
  case OP_VSSHR:
  case OP_VUSHLS:
  case OP_VUSHRS:
  case OP_VSSHRS:
  case OP_VUSHRSWIDE:
  case OP_VSSHRSWIDE:
  case OP_VUSHLSWIDE:
  case OP_VINSELEMENT:
  case OP_VINSGPR:
  case OP_VEXTR:
  case OP_VCMPEQ:
  case OP_VCMPGT:
  case OP_VUCMPGT:
  case OP_VFCMPEQ:
  case OP_VFCMPNEQ:
  case OP_VFCMPLT:
  case OP_VFCMPGT:
  case OP_VFCMPLE:
  case OP_VFCMPORD:
  case OP_VFCMPUNO:
  case OP_VTBL1:
  case OP_VTBL2:
  case OP_VTBX1:
  case OP_VBSL:
  case OP_VPCMPESTRX:
  case OP_VPCMPISTRX:
  case OP_VFCADD:
  case OP_VFMLA:
  case OP_VFMLS:
  case OP_VFNMLA:
  case OP_VFNMLS:
  case OP_VBLENDIMM:
  // Conv register-only ops
  case OP_VCASTFROMGPR:
  case OP_VDUPFROMGPR:
  case OP_VLOADTWOGPRS:
  case OP_FLOAT_FROMGPR_S:
  case OP_FLOAT_FTOF:
  case OP_VECTOR_STOF:
  case OP_VECTOR_FTOS:
  case OP_VECTOR_FTOZS:
  case OP_VECTOR_FTOF:
  case OP_VFCVTL2:
  case OP_VFCVTN2:
  case OP_VECTOR_FTOI:
  case OP_VECTOR_FTOISIZED:
  case OP_VECTOR_F64TOI32:
  // Crypto register-only ops
  case OP_VAESIMC:
  case OP_VAESENC:
  case OP_VAESENCLAST:
  case OP_VAESDEC:
  case OP_VAESDECLAST:
  case OP_VAESKEYGENASSIST:
  case OP_VSHA1H:
  case OP_VSHA1C:
  case OP_VSHA1M:
  case OP_VSHA1P:
  case OP_VSHA1SU1:
  case OP_VSHA256U0:
  case OP_VSHA256U1:
  case OP_VSHA256H:
  case OP_VSHA256H2:
  case OP_CRC32:
  case OP_PCLMUL:
    return BarrierMemOpClass::None;

  // Everything else (including all atomics, CAS, CycleCounter, Div/UDiv, non-temporal ops,
  // cache ops, MemSet/MemCpy, branches, exits, syscalls, breaks, F64/F80 fallbacks) is Opaque.
  default:
    return BarrierMemOpClass::Opaque;
  }
}

[[nodiscard]]
inline bool IsVectorTSOLoadOp(const IROp_Header* IROp) {
  switch (IROp->Op) {
  case OP_LOADMEMTSO:
    return IROp->C<IROp_LoadMemTSO>()->Class != RegClass::GPR;
  case OP_VLOADVECTORELEMENT:
  case OP_VBROADCASTFROMMEM:
    return true;
  default:
    return false;
  }
}

[[nodiscard]]
inline bool IsVectorTSOStoreOp(const IROp_Header* IROp) {
  switch (IROp->Op) {
  case OP_STOREMEMTSO:
    return IROp->C<IROp_StoreMemTSO>()->Class != RegClass::GPR;
  case OP_VSTOREVECTORELEMENT:
    return true;
  default:
    return false;
  }
}

namespace detail {

struct SingleByteStoreKey {
  bool Valid {};
  NodeID AddrID {};
  bool HasOffset {};
  bool OffsetIsInlineConst {};
  NodeID OffsetID {};
  uint64_t OffsetConst {};
  MemOffsetType OffsetType {MemOffsetType::SXTX};
  uint8_t OffsetScale {1};

  [[nodiscard]]
  bool Matches(const SingleByteStoreKey& Other) const {
    if (!Valid || !Other.Valid) {
      return false;
    }
    if (AddrID != Other.AddrID || HasOffset != Other.HasOffset || OffsetType != Other.OffsetType ||
        OffsetScale != Other.OffsetScale) {
      return false;
    }
    if (!HasOffset) {
      return true;
    }
    if (OffsetIsInlineConst && Other.OffsetIsInlineConst) {
      return OffsetConst == Other.OffsetConst;
    }
    return !OffsetIsInlineConst && !Other.OffsetIsInlineConst && OffsetID == Other.OffsetID;
  }
};

[[nodiscard]]
inline SingleByteStoreKey ExtractSingleByteStoreKey(const IRListView* IR, const IROp_Header* IROp) {
  SingleByteStoreKey Key {};
  if (IROp->Op == OP_STOREMEMTSO) {
    const auto* Op = IROp->C<IROp_StoreMemTSO>();
    if (Op->Class == RegClass::GPR || IROp->Size != OpSize::i8Bit) {
      return Key;
    }
    Key.Valid = true;
    Key.AddrID = Op->Addr.ID();
    Key.OffsetType = Op->OffsetType;
    Key.OffsetScale = Op->OffsetScale;
    if (!Op->Offset.IsInvalid()) {
      Key.HasOffset = true;
      const auto* OffHdr = IR->GetOp<IROp_Header>(Op->Offset);
      if (OffHdr->Op == OP_INLINECONSTANT) {
        Key.OffsetIsInlineConst = true;
        Key.OffsetConst = OffHdr->C<IROp_InlineConstant>()->Constant;
      } else {
        Key.OffsetIsInlineConst = false;
        Key.OffsetID = Op->Offset.ID();
      }
    }
    return Key;
  }
  if (IROp->Op == OP_VSTOREVECTORELEMENT) {
    const auto* Op = IROp->C<IROp_VStoreVectorElement>();
    if (IROp->ElementSize != OpSize::i8Bit) {
      return Key;
    }
    Key.Valid = true;
    Key.AddrID = Op->Addr.ID();
    Key.HasOffset = false;
    return Key;
  }
  return Key;
}

} // namespace detail

// Phase 1: Intra-block provably redundant explicit OP_FENCE elimination.
// Sound under both ARMv8 weak memory model and x86-TSO without assuming Hardware TSO
// and without weakening atomics or removing FenceType::Inst.
inline BarrierOptStats EliminateRedundantExplicitFences(IREmitter* IREmit) {
  BarrierOptStats Stats {};
  auto CurrentIR = IREmit->ViewIR();
  fextl::vector<Ref> ToRemove;

  for (auto [BlockNode, BlockHeader] : CurrentIR.GetBlocks()) {
    ToRemove.clear();

    // Conservative state at block entry: assume arbitrary loads and stores occurred
    // before entering this block.
    bool HasActiveFullFence = false;
    bool HasActiveLoadFence = false;
    bool HasActiveStoreFence = false;
    // Fault-exact backward subsumption candidates: only kept while NO guest memory
    // access or opaque/trapping instruction has intervened.
    Ref PendingWeakLoadFence = nullptr;
    Ref PendingWeakStoreFence = nullptr;

    auto ResetAll = [&]() {
      HasActiveFullFence = false;
      HasActiveLoadFence = false;
      HasActiveStoreFence = false;
      PendingWeakLoadFence = nullptr;
      PendingWeakStoreFence = nullptr;
    };

    for (auto [CodeNode, IROp] : CurrentIR.GetCode(BlockNode)) {
      switch (ClassifyBarrierMemOp(IROp)) {
      case BarrierMemOpClass::None:
        break;

      case BarrierMemOpClass::GuestLoad:
        // A guest load invalidates active load/full fences and can fault, so it also
        // stops backward subsumption of any earlier fence.
        // Per Chakraborty Theorem 11, a load does NOT invalidate an active store fence
        // (dmb st orders St -> St only).
        HasActiveFullFence = false;
        HasActiveLoadFence = false;
        PendingWeakLoadFence = nullptr;
        PendingWeakStoreFence = nullptr;
        break;

      case BarrierMemOpClass::GuestStore:
        // A guest store invalidates active store/full fences and can fault, so it also
        // stops backward subsumption of any earlier fence.
        // Per Chakraborty Theorem 12, a store does NOT invalidate an active load fence
        // (dmb ld orders Ld -> {Ld, St} only; no new load occurred).
        HasActiveFullFence = false;
        HasActiveStoreFence = false;
        PendingWeakLoadFence = nullptr;
        PendingWeakStoreFence = nullptr;
        break;

      case BarrierMemOpClass::FenceFull:
        if (HasActiveFullFence) {
          ToRemove.push_back(CodeNode);
        } else {
          if (PendingWeakLoadFence) {
            ToRemove.push_back(PendingWeakLoadFence);
          }
          if (PendingWeakStoreFence) {
            ToRemove.push_back(PendingWeakStoreFence);
          }
          HasActiveFullFence = true;
          HasActiveLoadFence = true;
          HasActiveStoreFence = true;
          PendingWeakLoadFence = nullptr;
          PendingWeakStoreFence = nullptr;
        }
        break;

      case BarrierMemOpClass::FenceLoad:
        if (HasActiveLoadFence) {
          ToRemove.push_back(CodeNode);
        } else {
          HasActiveLoadFence = true;
          PendingWeakLoadFence = CodeNode;
        }
        break;

      case BarrierMemOpClass::FenceStore:
        if (HasActiveStoreFence) {
          ToRemove.push_back(CodeNode);
        } else {
          HasActiveStoreFence = true;
          PendingWeakStoreFence = CodeNode;
        }
        break;

      case BarrierMemOpClass::Opaque:
        ResetAll();
        break;
      }
    }

    for (Ref Node : ToRemove) {
      IREmit->Remove(Node);
      ++Stats.EliminatedExplicitFences;
    }
  }

  return Stats;
}

// Phase 2: Intra-block implicit vector-TSO half-barrier analysis for ARM64 JIT.
// Invoked when Software Vector TSO is enabled (IsVectorAtomicTSOEnabled() == true).
// Two-pass design (forward for leading store barriers, then backward for trailing load
// barriers using finalized store barrier decisions) guarantees the two passes never
// mutually eliminate the sole barrier between a load and a store.
inline BarrierOptStats AnalyzeVectorTSOBarriers(const IRListView* IR, BarrierAnalysisResult& Out) {
  BarrierOptStats Stats {};
  Out.Reset(IR->GetSSACount());

  fextl::vector<std::pair<OrderedNode*, const IROp_Header*>> BlockOps;

  for (auto [BlockNode, BlockHeader] : IR->GetBlocks()) {
    BlockOps.clear();

    // Pass 2A (forward): determine leading barrier mode for vector TSO stores.
    bool FullBarrierNoMemOps = false;
    bool FullBarrierNoLoads = false;
    bool StoreFenceNoStores = false;
    detail::SingleByteStoreKey LastSingleByteStore {};

    auto ResetForward = [&]() {
      FullBarrierNoMemOps = false;
      FullBarrierNoLoads = false;
      StoreFenceNoStores = false;
      LastSingleByteStore = {};
    };

    for (auto [CodeNode, IROp] : IR->GetCode(BlockNode)) {
      BlockOps.emplace_back(CodeNode, IROp);
      const auto Class = ClassifyBarrierMemOp(IROp);

      switch (Class) {
      case BarrierMemOpClass::None:
        break;

      case BarrierMemOpClass::FenceFull:
        FullBarrierNoMemOps = true;
        FullBarrierNoLoads = true;
        StoreFenceNoStores = true;
        LastSingleByteStore = {};
        break;

      case BarrierMemOpClass::FenceStore:
        // dmb st orders prior stores before subsequent stores, without ordering loads.
        FullBarrierNoMemOps = false;
        StoreFenceNoStores = true;
        LastSingleByteStore = {};
        break;

      case BarrierMemOpClass::FenceLoad:
        // dmb ld does not order prior stores against subsequent stores.
        FullBarrierNoMemOps = false;
        break;

      case BarrierMemOpClass::GuestLoad:
        // Any load requires a subsequent vector TSO store to keep a full leading dmb ish
        // so that Ld -> St ordering is guaranteed even if the load's own trailing dmb ishld
        // is skipped in Pass 2B.
        ResetForward();
        break;

      case BarrierMemOpClass::GuestStore: {
        if (IsVectorTSOStoreOp(IROp)) {
          const auto NodeIDVal = IR->GetID(CodeNode);
          const auto CurByteKey = detail::ExtractSingleByteStoreKey(IR, IROp);

          if (FullBarrierNoMemOps) {
            // Subsumed by preceding dmb sy with no intervening guest memory or opaque ops.
            Out.SetMode(NodeIDVal, VectorBarrierMode::Skip);
            ++Stats.SkippedVectorStoreBarriers;
            FullBarrierNoMemOps = false;
            StoreFenceNoStores = false;
            LastSingleByteStore = CurByteKey;
          } else if (FullBarrierNoLoads && StoreFenceNoStores) {
            // Prior loads already ordered by earlier full barrier; prior stores already
            // ordered by intervening dmb st.
            Out.SetMode(NodeIDVal, VectorBarrierMode::Skip);
            ++Stats.SkippedVectorStoreBarriers;
            StoreFenceNoStores = false;
            LastSingleByteStore = CurByteKey;
          } else if (FullBarrierNoLoads && CurByteKey.Valid && LastSingleByteStore.Matches(CurByteKey)) {
            // Single-byte same-SSA-address store immediately after same-address single-byte
            // store with earlier full barrier active: ordered by ARMv8 po|loc (Chakraborty Thm 11).
            Out.SetMode(NodeIDVal, VectorBarrierMode::Skip);
            ++Stats.SkippedVectorStoreBarriers;
          } else if (FullBarrierNoLoads) {
            // No loads since earlier full barrier; only St -> St ordering is needed (Chakraborty Thm 10/11).
            Out.SetMode(NodeIDVal, VectorBarrierMode::WeakenToStore);
            ++Stats.WeakenedVectorStoreBarriers;
            StoreFenceNoStores = false;
            LastSingleByteStore = CurByteKey;
          } else {
            // Keep full leading dmb ish; this barrier now establishes FullBarrierNoLoads.
            Out.SetMode(NodeIDVal, VectorBarrierMode::Default);
            FullBarrierNoMemOps = false;
            FullBarrierNoLoads = true;
            StoreFenceNoStores = false;
            LastSingleByteStore = CurByteKey;
          }
        } else {
          // Non-vector guest store (e.g., GPR StoreMemTSO or StoreMem): not a full dmb ish,
          // invalidates FullBarrierNoMemOps and StoreFenceNoStores, but preserves FullBarrierNoLoads
          // because no load intervened.
          FullBarrierNoMemOps = false;
          StoreFenceNoStores = false;
          LastSingleByteStore = {};
        }
        break;
      }

      case BarrierMemOpClass::Opaque:
        ResetForward();
        break;
      }
    }

    // Pass 2B (backward): skip trailing dmb ishld on vector TSO loads when post-dominated
    // within the same block (with only None ops in between) by a full dmb ish, dmb sy, or dmb ld.
    bool HasPostDominatingLoadBarrier = false;

    for (auto It = BlockOps.rbegin(); It != BlockOps.rend(); ++It) {
      OrderedNode* CodeNode = It->first;
      const IROp_Header* IROp = It->second;
      const auto Class = ClassifyBarrierMemOp(IROp);

      switch (Class) {
      case BarrierMemOpClass::None:
        break;

      case BarrierMemOpClass::FenceFull:
      case BarrierMemOpClass::FenceLoad:
        HasPostDominatingLoadBarrier = true;
        break;

      case BarrierMemOpClass::GuestStore:
        if (IsVectorTSOStoreOp(IROp) && Out.GetMode(IR->GetID(CodeNode)) == VectorBarrierMode::Default) {
          // This store emits a leading dmb ish BEFORE accessing memory, so it post-dominates
          // any immediately preceding vector TSO load without intervening memory/trapping ops.
          HasPostDominatingLoadBarrier = true;
        } else {
          HasPostDominatingLoadBarrier = false;
        }
        break;

      case BarrierMemOpClass::GuestLoad:
        if (IsVectorTSOLoadOp(IROp) && HasPostDominatingLoadBarrier) {
          Out.SetMode(IR->GetID(CodeNode), VectorBarrierMode::Skip);
          ++Stats.SkippedVectorLoadBarriers;
        }
        // Any load itself accesses memory (and may fault), so it blocks post-domination
        // for earlier loads (preserving Ld -> Ld ordering!).
        HasPostDominatingLoadBarrier = false;
        break;

      case BarrierMemOpClass::FenceStore:
      case BarrierMemOpClass::Opaque:
        HasPostDominatingLoadBarrier = false;
        break;
      }
    }
  }

  return Stats;
}

} // namespace FEXCore::IR
