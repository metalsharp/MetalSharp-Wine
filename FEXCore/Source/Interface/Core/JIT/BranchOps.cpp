// SPDX-License-Identifier: MIT
/*
$info$
tags: backend|arm64
$end_info$
*/

#include "Interface/Context/Context.h"
#include "FEXCore/IR/IR.h"
#include "Interface/Core/LookupCache.h"

#include "Interface/Core/JIT/DebugData.h"
#include "Interface/Core/JIT/JITClass.h"
#ifdef ARCHITECTURE_arm64ec
#include "Interface/Core/Dispatcher/Arm64ECFastLeaves.h"
#endif

#include <FEXCore/Core/Thunks.h>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/MathUtils.h>

namespace FEXCore::CPU {

DEF_OP(CallbackReturn) {
  // spill back to CTX
  SpillStaticRegs(TMP1);

  // First we must reset the stack
  ResetStack();

  // We can now lower the ref counter again

  ldr(ARMEmitter::WReg::w2, STATE, offsetof(FEXCore::Core::CpuStateFrame, SignalHandlerRefCounter));
  sub(ARMEmitter::Size::i32Bit, ARMEmitter::Reg::r2, ARMEmitter::Reg::r2, 1);
  str(ARMEmitter::WReg::w2, STATE, offsetof(FEXCore::Core::CpuStateFrame, SignalHandlerRefCounter));

  // We need to adjust an additional 8 bytes to get back to the original "misaligned" RSP state
  ldr(ARMEmitter::XReg::x2, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.gregs[X86State::REG_RSP]));
  add(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::r2, ARMEmitter::Reg::r2, 8);
  str(ARMEmitter::XReg::x2, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.gregs[X86State::REG_RSP]));

  // Restore the enclosing thunk's InSyscallInfo saved by CallbackPtr before returning to the host thunk.
  ldp<ARMEmitter::IndexType::POST>(ARMEmitter::XReg::x2, ARMEmitter::XReg::x3, ARMEmitter::Reg::rsp, 16);
  str(ARMEmitter::XReg::x2, STATE, offsetof(FEXCore::Core::CpuStateFrame, InSyscallInfo));
  if (CTX->Config.NeedsPendingInterruptFaultCheck) {
    // Flush any async signal deferred during the callback or CallbackReturn before returning into
    // a potentially blocking host thunk. Only check when InSyscallInfo is non-zero so HandleDispatcherGuestSignal
    // keeps the frame copy instead of spilling over the already-adjusted guest RSP.
    ARMEmitter::ForwardLabel SkipPendingCheck;
    cbz_OrRestart(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::r2, &SkipPendingCheck);
    EmitPendingInterruptFaultCheck();
    BindOrRestart(&SkipPendingCheck);
  }

  PopCalleeSavedRegisters();

  // Return to the thunk
  ret();
}

DEF_OP(ExitFunction) {
  auto Op = IROp->C<IR::IROp_ExitFunction>();

  ResetStack();

  if (CTX->HostFeatures.IsInstCountCI) [[unlikely]] {
    // Emit function end marker
    udf(0x420F);
  }

  uint64_t NewRIP;

  if constexpr (Context::BLOCK_DEBUGGING) {
    // Skip block linking when BLOCK_DEBUGGING as it adds overhead and is unncessary.
    // This is a debug only feature and doesn't need caching help.
    bool IsInlineRIP = IsInlineConstant(Op->NewRIP, &NewRIP) || IsInlineEntrypointOffset(Op->NewRIP, &NewRIP);
    ARMEmitter::ForwardLabel l_ExitLink;
    if (IsInlineRIP) {
      ldr(TMP1, &l_ExitLink);
      str(TMP1, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.rip));
    } else {
      auto RipReg = GetReg(Op->NewRIP);
      str(RipReg.X(), STATE, offsetof(FEXCore::Core::CpuStateFrame, State.rip));
    }
    ldr(TMP2, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.DispatcherLoopTop));
    br(TMP2);

    if (IsInlineRIP) {
      BindOrRestart(&l_ExitLink);
      dc64(NewRIP);
    }

    return;
  }

  if (IsInlineConstant(Op->NewRIP, &NewRIP) || IsInlineEntrypointOffset(Op->NewRIP, &NewRIP)) {
#ifdef ARCHITECTURE_arm64ec
    if (NewRIP < EC_CODE_BITMAP_MAX_ADDRESS && RtlIsEcCode(NewRIP)) {
      const auto LeafKind = (CTX->SyscallHandler && !CTX->CodeCache.IsGeneratingCache) ?
                              CTX->SyscallHandler->ClassifyArm64ECFastLeaf(NewRIP) :
                              FEXCore::HLE::Arm64ECFastLeafKind::None;
      ARMEmitter::ForwardLabel l_CallReturn;
      const auto Plan = PlanArm64ECFastLeafSite(LeafKind, Op->Hint, !Op->CallReturnBlock.IsInvalid(), RequiresFarARM64Jumps,
                                                Op->PatchSiteAddress != 0);
      const bool PushCallRet = Plan.PushCallRet;
      if (Plan.Dispatch == Arm64ECFastLeafDispatch::InlineQPC) {
        BlockHasArm64ECFastLeaf = true;
        if (PushCallRet) {
          PendingCallReturnTargetLabel = &CallReturnTargets.try_emplace(Op->CallReturnBlock.ID()).first->second;
        }
        PendingQPCFallbackStubs.emplace_back(PendingQPCFallbackStub {
          .NewRIP = NewRIP,
          .PushCallRet = PushCallRet,
        });
        auto& QpcStub = PendingQPCFallbackStubs.back();
        const Arm64ECFastLeafOffsets Offsets {
          .SuspendDoorbell = offsetof(FEXCore::Core::InternalThreadState, InterruptFaultPage.InternalData.SuspendDoorbell) - offsetof(FEXCore::Core::InternalThreadState, BaseFrameState),
          .CallRetSP = offsetof(FEXCore::Core::CpuStateFrame, State.callret_sp),
          .StateRIP = offsetof(FEXCore::Core::CpuStateFrame, State.rip),
          .ExitFunctionEC = offsetof(FEXCore::Core::CpuStateFrame, Pointers.ExitFunctionEC),
          .DispatcherLoopTop = offsetof(FEXCore::Core::CpuStateFrame, Pointers.DispatcherLoopTop),
          .WineQpcArm64Info = offsetof(FEXCore::Core::CpuStateFrame, Pointers.WineQpcArm64Info),
        };
        const uint64_t PrevGuestEntryOffset = DebugData->GuestOpcodes.empty() ? 0 : DebugData->GuestOpcodes.back().GuestEntryOffset;
        (void)EmitArm64ECInlineQPCFastPath(
          *this, Offsets, &QpcStub.ColdLabel, PushCallRet, PushCallRet ? nullptr : &QpcStub.RetMissLabel,
          [&]() { DebugData->GuestOpcodes.push_back({NewRIP - Entry, GetCursorAddress<uint8_t*>() - CodeData.BlockBegin}); },
          [&]() { DebugData->GuestOpcodes.push_back({PrevGuestEntryOffset, GetCursorAddress<uint8_t*>() - CodeData.BlockBegin}); });
        if (PushCallRet) {
          BindOrRestart(&QpcStub.CallReturnLabel);
        }
        return;
      }
      if (PushCallRet) {
        // Push before saving REG_CALLRET_SP, switching sp to guest RSP, and writing EC_CALL_CHECKER_PC_REG
        // (x9 can hold CallReturnAddressReg when SupportsAPFLG reclaims REG_PF). Only push when the return
        // block is known because DispatcherLoopTopEnterEC does not pop on a miss.
        auto CallReturnAddressReg = GetReg(Op->CallReturnAddress).X();
        PendingCallReturnTargetLabel = &CallReturnTargets.try_emplace(Op->CallReturnBlock.ID()).first->second;
        (void)adr(TMP1, &l_CallReturn);
        stp<ARMEmitter::IndexType::PRE>(CallReturnAddressReg, TMP1, REG_CALLRET_SP, -0x10);
      }
      if (Plan.Dispatch == Arm64ECFastLeafDispatch::FastLeafStub) {
        BlockHasArm64ECFastLeaf = true;
        // Fast-leaf path stays in InSimulation == 1 (sp = EmulatorStackBase, REG_CALLRET_SP live,
        // no FPCR msr, no $ientry_thunk, no RetToEntryThunk).
        if (Op->PatchSiteAddress) {
          InsertGuestPatchableMove(RelocationTypes::RELOC_GUEST_PATCHABLE_RIP_MOVE, EC_CALL_CHECKER_PC_REG, NewRIP, Op->PatchSiteAddress,
                                   Op->PatchSiteSize);
        } else {
          InsertGuestRIPMove(EC_CALL_CHECKER_PC_REG, NewRIP);
        }
        size_t PtrOffset {};
        switch (LeafKind) {
        case FEXCore::HLE::Arm64ECFastLeafKind::Direct0Arg:
          PtrOffset = offsetof(FEXCore::Core::CpuStateFrame, Pointers.DirectCallECLeaf0Arg);
          break;
        case FEXCore::HLE::Arm64ECFastLeafKind::Direct1Arg:
          PtrOffset = offsetof(FEXCore::Core::CpuStateFrame, Pointers.DirectCallECLeaf1Arg);
          break;
        case FEXCore::HLE::Arm64ECFastLeafKind::FastQPC:
          PtrOffset = offsetof(FEXCore::Core::CpuStateFrame, Pointers.FastLeafQPC);
          break;
        case FEXCore::HLE::Arm64ECFastLeafKind::FastEnterCS:
          PtrOffset = offsetof(FEXCore::Core::CpuStateFrame, Pointers.FastLeafEnterCS);
          break;
        case FEXCore::HLE::Arm64ECFastLeafKind::FastLeaveCS:
          PtrOffset = offsetof(FEXCore::Core::CpuStateFrame, Pointers.FastLeafLeaveCS);
          break;
        default:
          PtrOffset = offsetof(FEXCore::Core::CpuStateFrame, Pointers.ExitFunctionEC);
          break;
        }
        ldr(TMP2, STATE.R(), PtrOffset);
        if (PushCallRet) {
          // Direct CALL to EC fast leaf: blr keeps CPU HW RAS matched to stub's `ret x11`.
          blr(TMP2);
          (void)Bind(&l_CallReturn);
        } else {
          // Tail JMP (e.g. ntdll .hexpthk FFS `jmp #Rtl*`): caller already pushed HW RAS & CallRetStack.
          br(TMP2);
        }
      } else {
        str(REG_CALLRET_SP, STATE_PTR(CpuStateFrame, State.callret_sp));
        add(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::rsp, StaticRegisters[X86State::REG_RSP], 0);
        if (Op->PatchSiteAddress) {
          InsertGuestPatchableMove(RelocationTypes::RELOC_GUEST_PATCHABLE_RIP_MOVE, EC_CALL_CHECKER_PC_REG, NewRIP, Op->PatchSiteAddress,
                                   Op->PatchSiteSize);
        } else {
          InsertGuestRIPMove(EC_CALL_CHECKER_PC_REG, NewRIP);
        }
        ldr(TMP2, STATE_PTR(CpuStateFrame, Pointers.ExitFunctionEC));
        br(TMP2);
        if (PushCallRet) {
          (void)Bind(&l_CallReturn);
        }
      }
    } else {
#endif
      // In order to support direct branches without constantly hitting the L1 cache, we emit a call to a block linker,
      // this will compile the branch target block when it is hit and replace the branch to the linker at the callsite
      // with a direct branch to the destination block. Upon invalidation of the target block the backpatch is undone.
      //
      // In addition, to avoid needing to lookup in the cache for returns and any indirect branch prediction penalty,
      // a shadow stack of <GuestReturnRIP, HostReturnPC> pairs is maintained, acting as a first level cache for any
      // return operations. As the guest may not balance calls and returns exactly, an exception handler is expected to
      // be installed by the frontend, to reset the shadow stack to the middle of its valid bounds on overflow/underflow.
      // This shadow stack is also cleared on block invalidation operations or codebuffer switches, to ensure all pointed-to
      // host code is always valid.

      // This code will be backpatched by Arm64JITCore_ExitFunctionLink, below is an enumeration of all the possible cases.
      // Jump thunks are emitted in JIT.cpp after compilation of the entire multiblock.
      //
      // Call with known return block - unlinked
      //    00: adr TMP1, 0xC
      //    04: stp RetReg, TMP1, [SpReg, -0x10]!
      //    08: bl JmpThunk00
      //    JmpThunk00:
      //    00: b 0x8
      //    04: br TMP1
      //    08: ldr TMP1, <Shared exit linker>
      //    0c: blr TMP1
      //    10: HostCode
      //    18: GuestRIP
      //    20: CallerOffset
      //
      // Call with known return block after backpatching - linked in branch immediate range
      //    00: adr TMP1, 0xC
      //    04: stp RetReg, TMP1, [SpReg, -0x10]!
      //    08: bl HostCode                                        - MODIFIED
      //
      // Call with known return block after backpatching - linked out of range
      //    00: adr TMP1, 0xC
      //    04: stp RetReg, TMP1, [SpReg, -0x10]!
      //    08: bl JmpThunk00
      //    JmpThunk00:
      //    00: ldr TMP1, 0x10                                     - MODIFIED 2nd
      //    04: br TMP1
      //    08: ldr TMP1, <Shared exit linker>
      //    0c: blr TMP1
      //    10: HostCode                                           - MODIFIED 1st
      //    18: GuestRIP
      //    20: CallerOffset
      //
      // Jump - unlinked
      //    00: b JmpThunk00
      //    JmpThunk00:
      //    00: b 0x8
      //    04: br TMP1
      //    08: ldr TMP1, <Shared exit linker>
      //    0c: blr TMP1
      //    10: HostCode
      //    18: GuestRIP
      //    20: CallerOffset
      //
      // Jump after backpatching - linked in branch immediate range
      //    00: b HostCode                                         - MODIFIED
      //
      // Jump after backpatching - linked out of range
      //    00: b JmpThunk00
      //    JmpThunk00:
      //    00: ldr TMP1, 0x10                                     - MODIFIED 2nd
      //    04: br TMP1
      //    08: ldr TMP1, <Shared exit linker>
      //    0c: blr TMP1
      //    10: HostCode                                           - MODIFIED 1st
      //    18: GuestRIP
      //    20: CallerOffset

      ARMEmitter::ForwardLabel l_BranchHost;
      ARMEmitter::ForwardLabel l_CallReturn;
      const bool KnownCallReturn = Op->Hint == IR::BranchHint::Call && !Op->CallReturnBlock.IsInvalid();
      if (Op->Hint == IR::BranchHint::Call) {
        if (KnownCallReturn) {
          auto CallReturnAddressReg = GetReg(Op->CallReturnAddress).X();
          PendingCallReturnTargetLabel = &CallReturnTargets.try_emplace(Op->CallReturnBlock.ID()).first->second;
          (void)adr(TMP1, &l_CallReturn);
          stp<ARMEmitter::IndexType::PRE>(CallReturnAddressReg, TMP1, REG_CALLRET_SP, -0x10);
        } else {
          stp<ARMEmitter::IndexType::PRE>(ARMEmitter::XReg::zr, ARMEmitter::XReg::zr, REG_CALLRET_SP, -0x10);
        }
      } else if (Op->Hint == IR::BranchHint::CheckTF) {
        ARMEmitter::ForwardLabel TFUnset;
        ldrb(TMP1, STATE_PTR(CpuStateFrame, State.flags[X86State::RFLAG_TF_RAW_LOC]));
        (void)cbz(ARMEmitter::Size::i32Bit, TMP1, &TFUnset);
        // todo do we need to account for cache patching here?
        InsertGuestRIPMove(TMP1, NewRIP);
        str(TMP1, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.rip));
        ldr(TMP2, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.DispatcherLoopTop));
        blr(TMP2);
        (void)Bind(&TFUnset);
      }

      // Only emit `bl` when a valid `l_CallReturn` follows; truncated/Mono calls without a
      // return block use `b` (matching ExitFunctionLink) so we never push a bogus address
      // onto the CPU hardware return address stack.
      EmitLinkedBranch(NewRIP, KnownCallReturn, Op->PatchSiteAddress, Op->PatchSiteSize);
      if (KnownCallReturn) {
        (void)Bind(&l_CallReturn);
      }
#ifdef ARCHITECTURE_arm64ec
    }
#endif
  } else {
    auto RipReg = GetReg(Op->NewRIP);

    // An entry whose host code is 0 is empty ({0, 0} in a zeroed L1 cache, or a call-ret entry pushed without a
    // return block) and matches RIP 0: branching to it jumps to address 0 natively, so the guest's null-call fault
    // arrives with FEX's stack and registers instead of the guest's. Such a match goes through the dispatcher.
    if (Op->Hint == IR::BranchHint::Return) {
      // Fast CallRetStack return path: 4 adjacent instructions with a NOT-TAKEN cbnz on hit,
      // falling straight through into `ret TMP2` in the same fetch group. On miss, jump to an
      // out-of-line L1 lookup + Dispatcher fallback stub that balances the CPU hardware RAS.
      PendingRetMissStubs.emplace_back(PendingRetMissStub {.RipReg = RipReg});
      auto& Stub = PendingRetMissStubs.back();
      ldp<ARMEmitter::IndexType::POST>(TMP1, TMP2, REG_CALLRET_SP, 0x10);
      sub(TMP1, TMP1, RipReg.X());
      cbnz_OrRestart(ARMEmitter::Size::i64Bit, TMP1, &Stub.ColdLabel);
      (void)cbz(ARMEmitter::Size::i64Bit, TMP2, &Stub.ColdLabel);
      ret(TMP2);
      return;
    }

    // 2-way set-associative L1 Cache: probe inline and fall straight through on hit.
    // DispatcherLoopTop miss fallback lives out-of-line in PendingL1ColdStubs.
    ARMEmitter::ForwardLabel Way0Hit;
    ARMEmitter::ForwardLabel L1Done;
    ldp<ARMEmitter::IndexType::OFFSET>(TMP1, TMP2, STATE, offsetof(FEXCore::Core::CpuStateFrame, State.L1Pointer));

    // Calculate (tmp1 + ((ripreg & L1_SETS_MASK) << 5)) for the 32-byte set.
    // L1Mask is pre-shifted.
    and_(ARMEmitter::Size::i64Bit, TMP2, TMP2, RipReg, ARMEmitter::ShiftType::LSL, FEXCore::ilog2(sizeof(LookupCache::L1Set)));
    add(TMP1, TMP1, TMP2);

    // Probe Way 0 (MRU). Note: sub+cbz used over cmp+br to preserve flags.
    ldp<ARMEmitter::IndexType::OFFSET>(TMP2, TMP3, TMP1, 0);
    sub(TMP3, TMP3, RipReg.X());
    (void)cbz(ARMEmitter::Size::i64Bit, TMP3, &Way0Hit);

    // Probe Way 1 in the same 64-byte cache line on Way 0 miss.
    ldp<ARMEmitter::IndexType::OFFSET>(TMP2, TMP3, TMP1, sizeof(LookupCache::LookupCacheEntry));
    sub(TMP3, TMP3, RipReg.X());
    b_OrRestart(&L1Done);

    (void)Bind(&Way0Hit);
    (void)Bind(&L1Done);
    mov(ARMEmitter::Size::i64Bit, TMP1, TMP3);

    const bool IsCall = Op->Hint == IR::BranchHint::Call;
    PendingL1ColdStubs.emplace_back(PendingL1ColdStub {.RipReg = RipReg, .IsCall = IsCall});
    auto& Stub = PendingL1ColdStubs.back();
    cbnz_OrRestart(ARMEmitter::Size::i64Bit, TMP1, &Stub.ColdLabel);
    (void)cbz(ARMEmitter::Size::i64Bit, TMP2, &Stub.ColdLabel);

    if (IsCall) {
      BindOrRestart(&Stub.ResumeLabel);
      if (!Op->CallReturnBlock.IsInvalid()) {
        ARMEmitter::ForwardLabel l_CallReturn;
        auto CallReturnAddressReg = GetReg(Op->CallReturnAddress).X();
        PendingCallReturnTargetLabel = &CallReturnTargets.try_emplace(Op->CallReturnBlock.ID()).first->second;
        (void)adr(TMP1, &l_CallReturn);
        stp<ARMEmitter::IndexType::PRE>(CallReturnAddressReg, TMP1, REG_CALLRET_SP, -0x10);
        blr(TMP2);
        (void)Bind(&l_CallReturn);
      } else {
        stp<ARMEmitter::IndexType::PRE>(ARMEmitter::XReg::zr, ARMEmitter::XReg::zr, REG_CALLRET_SP, -0x10);
        // No valid l_CallReturn follows; use br (not blr) so we never push a bogus address onto HW RAS.
        br(TMP2);
      }
    } else {
      br(TMP2);
    }
  }
}

DEF_OP(Jump) {
  const auto Op = IROp->C<IR::IROp_Jump>();

  PendingTargetLabel = JumpTarget(Op->TargetBlock);
}

DEF_OP(CondJump) {
  auto Op = IROp->C<IR::IROp_CondJump>();

  auto TrueTargetLabel = JumpTarget(Op->TrueBlock);

  // A loop whose back edge is this conditional branch has to poll the suspend doorbell, as the unconditional
  // branches below do: without it a loop that never leaves the JIT (a spin on a flag, a wait with no syscall)
  // never notices a suspend request, so SuspendThread and GetThreadContext on it hang. The check leaves NZCV and
  // the compare register alone, so it is safe to emit before the branch, and the false path's own check is
  // emitted with its pending branch.
  if (TrueTargetLabel->Backward.Location) {
    EmitSuspendInterruptCheck();
  }

  if (Op->FromNZCV) {
    b_OrRestart(MapCC(Op->Cond), TrueTargetLabel);
  } else {
    uint64_t Const;
    const bool isConst = IsInlineConstant(Op->Cmp2, &Const);

    auto Reg = GetReg(Op->Cmp1);
    const auto Size = Op->CompareSize == IR::OpSize::i32Bit ? ARMEmitter::Size::i32Bit : ARMEmitter::Size::i64Bit;

    LOGMAN_THROW_A_FMT(IsGPR(Op->Cmp1), "CondJump: Expected GPR");
    LOGMAN_THROW_A_FMT(isConst, "CondJump: Expected constant source");

    if (Op->Cond == IR::CondClass::EQ) {
      LOGMAN_THROW_A_FMT(Const == 0, "CondJump: Expected 0 source");
      cbz_OrRestart(Size, Reg, TrueTargetLabel);
    } else if (Op->Cond == IR::CondClass::NEQ) {
      LOGMAN_THROW_A_FMT(Const == 0, "CondJump: Expected 0 source");
      cbnz_OrRestart(Size, Reg, TrueTargetLabel);
    } else if (Op->Cond == IR::CondClass::TSTZ) {
      LOGMAN_THROW_A_FMT(Const < 64, "CondJump: Expected valid bit source");
      tbz_OrRestart(Reg, Const, TrueTargetLabel);
    } else if (Op->Cond == IR::CondClass::TSTNZ) {
      LOGMAN_THROW_A_FMT(Const < 64, "CondJump: Expected valid bit source");
      tbnz_OrRestart(Reg, Const, TrueTargetLabel);
    } else {
      LOGMAN_THROW_A_FMT(false, "CondJump expected simple condition");
    }
  }

  PendingTargetLabel = JumpTarget(Op->FalseBlock);
}

DEF_OP(Syscall) {
  SpillStaticRegs(TMP1);

  // Jump to the syscall dispatch handler. We won't return after this.
  ldr(TMP1, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.ThreadDispatchSyscallHandler));
  br(TMP1);
}

DEF_OP(Thunk) {
  auto Op = IROp->C<IR::IROp_Thunk>();
  // Arguments are passed as follows:
  // X0: CTX
  // X1: Args (from guest stack)

  // spill to ctx before ra64 spill
  SpillStaticRegs(TMP1, {
                          .NZCV = false,
                        });

  PushDynamicRegs(TMP1);

  mov(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::r0, GetReg(Op->ArgPtr));

  InsertNamedThunkRelocation(ARMEmitter::Reg::r2, Op->ThunkNameHash);
  if (!CTX->Config.DisableVixlIndirectCalls) [[unlikely]] {
    GenerateIndirectRuntimeCall<void, void*, void*>(ARMEmitter::Reg::r2);
  } else {
    blr(ARMEmitter::Reg::r2);
  }

  PopDynamicRegs();

  if (CTX->Config.NeedsPendingInterruptFaultCheck) {
    // Defer async signals across FillStaticRegs and clearing IN_THUNK_CALL so a signal cannot arrive
    // after static registers are partially or fully filled while IN_THUNK_CALL is still set (which
    // suppresses FillSRA on sigreturn).
    ldr(TMP1, STATE, offsetof(FEXCore::Core::CPUState, DeferredSignalRefCount));
    add(ARMEmitter::Size::i64Bit, TMP1, TMP1, 1);
    str(TMP1, STATE, offsetof(FEXCore::Core::CPUState, DeferredSignalRefCount));
  }

  // load from ctx after ra64 refill
  FillStaticRegs({
    .NZCV = false,
  });
  InvalidateBlockAFPEnsured();
  if (CTX->Config.NeedsPendingInterruptFaultCheck) {
    ldr(TMP1, STATE, offsetof(FEXCore::Core::CPUState, DeferredSignalRefCount));
    sub(ARMEmitter::Size::i64Bit, TMP1, TMP1, 1);
    str(TMP1, STATE, offsetof(FEXCore::Core::CPUState, DeferredSignalRefCount));
    EmitPendingInterruptFaultCheck();
  }
}

DEF_OP(ValidateCode) {
  auto Op = IROp->C<IR::IROp_ValidateCode>();
  auto Base = GetReg(Op->Address).X();
  int len = Op->CodeLength;

  const auto Dst = GetReg(Node);
  const auto CRC32Reg = GetReg(Op->crc);

  // Changes to TMP1
  auto WorkingReg = ARMEmitter::XReg::zr;
  auto BaseReg = TMP2;
  auto TmpDataReg = TMP3;
  mov(ARMEmitter::Size::i64Bit, BaseReg, Base);

  while (len >= 8) {
    ldr<ARMEmitter::IndexType::POST>(TmpDataReg, BaseReg, 8);
    crc32x(TMP1, WorkingReg, TmpDataReg);
    len -= 8;
    WorkingReg = TMP1;
  }

  while (len >= 4) {
    ldr<ARMEmitter::IndexType::POST>(TmpDataReg.W(), BaseReg, 4);
    crc32w(TMP1.W(), WorkingReg.W(), TmpDataReg.W());
    len -= 4;
    WorkingReg = TMP1;
  }

  while (len >= 2) {
    ldrh<ARMEmitter::IndexType::POST>(TmpDataReg.W(), BaseReg, 2);
    crc32h(TMP1.W(), WorkingReg.W(), TmpDataReg.W());
    len -= 2;
    WorkingReg = TMP1;
  }

  while (len >= 1) {
    ldrb<ARMEmitter::IndexType::POST>(TmpDataReg.W(), BaseReg, 1);
    crc32b(TMP1.W(), WorkingReg.W(), TmpDataReg.W());
    len -= 1;
    WorkingReg = TMP1;
  }

  sub(ARMEmitter::Size::i32Bit, Dst, TMP1, CRC32Reg);

  ARMEmitter::ForwardLabel End;
  cbz_OrRestart(ARMEmitter::Size::i32Bit, Dst, &End);

  LoadConstant(ARMEmitter::Size::i32Bit, Dst, 1);
  BindOrRestart(&End);
}

DEF_OP(ThreadRemoveCodeEntry) {
  auto Op = IROp->C<IR::IROp_ThreadRemoveCodeEntry>();

  SpillStaticRegs(TMP1);

  // Store the new RIP to go to.
  str(GetReg(Op->NewRIP).X(), STATE, offsetof(FEXCore::Core::CpuStateFrame, State.rip));

  // Move the entry to ABI before saving state.
  mov(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::r1, GetReg(Op->EntryToInvalidate));

  // Arguments are passed as follows:
  // X0: Thread
  // X1: RIPToInvalidate
  mov(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::r0, STATE.R());

  // Jump to the invalidate dispatch handler. We won't return after this.
  ldr(ARMEmitter::XReg::x2, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.ThreadDispatchRemoveCodeEntry));
  br(ARMEmitter::XReg::x2);
}

DEF_OP(CPUID) {
  auto Op = IROp->C<IR::IROp_CPUID>();

  isb();
  mov(ARMEmitter::Size::i64Bit, TMP2, GetReg(Op->Function));
  mov(ARMEmitter::Size::i64Bit, TMP3, GetReg(Op->Leaf));

  PushDynamicRegs(TMP4);
  SpillStaticRegs(TMP4);

  // x0 = CPUID Handler
  // x1 = CPUID Function
  // x2 = CPUID Leaf
  ldr(ARMEmitter::XReg::x0, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.CPUIDObj));
  ldr(ARMEmitter::XReg::x3, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.CPUIDFunction));

  if (!TMP_ABIARGS) {
    mov(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::r1, TMP2);
    mov(ARMEmitter::Size::i64Bit, ARMEmitter::Reg::r2, TMP3);
  }

  if (!CTX->Config.DisableVixlIndirectCalls) [[unlikely]] {
    GenerateIndirectRuntimeCall<__uint128_t, void*, uint64_t, uint64_t>(ARMEmitter::Reg::r3);
  } else {
    blr(ARMEmitter::Reg::r3);
  }

  if (!TMP_ABIARGS) {
    mov(ARMEmitter::Size::i64Bit, TMP1, ARMEmitter::Reg::r0);
    mov(ARMEmitter::Size::i64Bit, TMP2, ARMEmitter::Reg::r1);
  }

  FillStaticRegs();

  PopDynamicRegs();

  // Results are in x0, x1
  // Results want to be 4xi32 scalars
  mov(ARMEmitter::Size::i32Bit, GetReg(Op->OutEAX), TMP1);
  mov(ARMEmitter::Size::i32Bit, GetReg(Op->OutECX), TMP2);
  ubfx(ARMEmitter::Size::i64Bit, GetReg(Op->OutEBX), TMP1, 32, 32);
  ubfx(ARMEmitter::Size::i64Bit, GetReg(Op->OutEDX), TMP2, 32, 32);
}

DEF_OP(XGetBV) {
  auto Op = IROp->C<IR::IROp_XGetBV>();

  PushDynamicRegs(TMP4);
  SpillStaticRegs(TMP4);

  mov(ARMEmitter::Size::i32Bit, ARMEmitter::Reg::r1, GetReg(Op->Function));

  // x0 = CPUID Handler
  // x1 = XCR Function
  ldr(ARMEmitter::XReg::x0, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.CPUIDObj));
  ldr(ARMEmitter::XReg::x2, STATE, offsetof(FEXCore::Core::CpuStateFrame, Pointers.XCRFunction));
  if (!CTX->Config.DisableVixlIndirectCalls) [[unlikely]] {
    GenerateIndirectRuntimeCall<uint64_t, void*, uint32_t>(ARMEmitter::Reg::r2);
  } else {
    blr(ARMEmitter::Reg::r2);
  }

  if (!TMP_ABIARGS) {
    mov(ARMEmitter::Size::i64Bit, TMP1, ARMEmitter::Reg::r0);
  }

  FillStaticRegs();
  InvalidateBlockAFPEnsured();

  PopDynamicRegs();

  // Results are in x0, need to split into i32 parts
  mov(ARMEmitter::Size::i32Bit, GetReg(Op->OutEAX), TMP1);
  ubfx(ARMEmitter::Size::i64Bit, GetReg(Op->OutEDX), TMP1, 32, 32);
}

} // namespace FEXCore::CPU
