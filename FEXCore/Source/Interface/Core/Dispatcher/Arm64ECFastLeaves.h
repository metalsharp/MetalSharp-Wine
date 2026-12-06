// SPDX-License-Identifier: MIT
#pragma once

#include <CodeEmitter/Emitter.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include "Interface/IR/IR.h"

#include <cstddef>
#include <cstdint>

namespace FEXCore::CPU {

enum class Arm64ECFastLeafDispatch : uint8_t {
  ExitFunctionEC,
  InlineQPC,
  FastLeafStub,
};

struct Arm64ECFastLeafSitePlan {
  Arm64ECFastLeafDispatch Dispatch {Arm64ECFastLeafDispatch::ExitFunctionEC};
  bool PushCallRet {false};
};

// Decide how an ARM64EC ExitFunction targeting a native EC address should be lowered.
// Fast-leaf paths (both inline QPC and Dispatcher stubs) pop CallRetStack on return when
// PushCallRet is false (tail-JMP FFS). Never enter them for a truncated CALL
// (Hint == Call && !HasCallReturnBlock), which did not push CallRetStack and would
// otherwise pop and desync an unrelated outer caller's CallRetStack entry.
inline constexpr Arm64ECFastLeafSitePlan PlanArm64ECFastLeafSite(FEXCore::HLE::Arm64ECFastLeafKind LeafKind,
                                                                 FEXCore::IR::BranchHint Hint, bool HasCallReturnBlock,
                                                                 bool RequiresFarARM64Jumps, bool HasPatchSite) {
  const bool PushCallRet = Hint == FEXCore::IR::BranchHint::Call && HasCallReturnBlock;
  const bool AllowFastLeaf = PushCallRet || Hint == FEXCore::IR::BranchHint::None;
  if (!AllowFastLeaf || LeafKind == FEXCore::HLE::Arm64ECFastLeafKind::None) {
    return {Arm64ECFastLeafDispatch::ExitFunctionEC, PushCallRet};
  }
  if (LeafKind == FEXCore::HLE::Arm64ECFastLeafKind::FastQPC && !RequiresFarARM64Jumps && !HasPatchSite) {
    return {Arm64ECFastLeafDispatch::InlineQPC, PushCallRet};
  }
  return {Arm64ECFastLeafDispatch::FastLeafStub, PushCallRet};
}

struct Arm64ECFastLeafOffsets {
  size_t SuspendDoorbell {};
  size_t CallRetSP {};
  size_t StateRIP {};
  size_t ExitFunctionEC {};
  size_t DispatcherLoopTop {};
  size_t WineQpcArm64Info {};
};

// Emit the ARM64EC direct-JIT fast-leaf stubs (DirectCallECLeaf0Arg/1Arg, FastLeaf_QPC,
// FastLeaf_EnterCS, FastLeaf_LeaveCS) using the exact ARM64EC register ABI:
//   x0  = guest RCX (arg0)
//   x8  = guest RAX (return value)
//   x9  = verified unmodified native ARM64EC #Rtl* target (EC_CALL_CHECKER_PC_REG)
//   x13, x14 = ARM64EC-disallowed scratch registers (preserved across native ARM64EC calls)
//   x17 = REG_CALLRET_SP
//   x18 = TEB ([x18, #0x48] = ClientId.UniqueThread)
//   x23 = guest RSP ([x23] = GuestReturnRIP)
//   x28 = STATE (CpuStateFrame*)
//   sp  = EmulatorStackBase (16-byte aligned), InSimulation == 1
inline Arm64ECFastLeafAddresses EmitArm64ECFastLeaves(ARMEmitter::Emitter& Emit, const Arm64ECFastLeafOffsets& Offsets,
                                                      bool SupportsAtomics) {
  using namespace ARMEmitter;

  Arm64ECFastLeafAddresses Addrs {};
  BiDirectionalLabel l_LeafFallbackEC;
  BiDirectionalLabel l_CallRetMiss;
  ForwardLabel l_LeafExec;
  BackwardLabel l_QpcHaveCnt;
  BackwardLabel l_QpcStore;
  ForwardLabel l_QpcShift32;
  ForwardLabel l_QpcNoEcv;
  ForwardLabel l_LcsRaceRestore;

  constexpr auto StateReg = XReg::x28;
  constexpr auto GuestRSP = XReg::x23;
  constexpr auto CallRetSP = XReg::x17;
  constexpr auto TEBReg = XReg::x18;

  const auto AlignCode16 = [&]() {
    while ((Emit.GetCursorAddress<uintptr_t>() & 0xFU) != 0) {
      Emit.nop();
    }
  };

  // Shared fallback to the standard ExitFunctionEC transition (x9 holds target, x17/x23/x0 intact).
  AlignCode16();
  (void)Emit.Bind(&l_LeafFallbackEC);
  Addrs.LeafFallbackEC = Emit.GetCursorAddress<uint64_t>();
  Emit.str(CallRetSP, StateReg, Offsets.CallRetSP);
  Emit.add(Size::i64Bit, Reg::rsp, GuestRSP.R(), 0);
  Emit.ldr(XReg::x11, StateReg, Offsets.ExitFunctionEC);
  Emit.br(XReg::x11);

  // Shared CallRetStack miss exit (GuestReturnRIP in x9, guest RSP already popped, x8 holds RAX).
  // Uses `br` (never `ret`) so CallRetStack misses never poison the CPU HW RAS.
  AlignCode16();
  (void)Emit.Bind(&l_CallRetMiss);
  Emit.str(XReg::x9, StateReg, Offsets.StateRIP);
  Emit.ldr(XReg::x11, StateReg, Offsets.DispatcherLoopTop);
  Emit.br(XReg::x11);

  // ---------------------------------------------------------------------------
  // DirectCallECLeaf1Arg / DirectCallECLeaf0Arg
  // Invokes a verified zero-SP, zero-FP, zero-call native ARM64EC leaf directly
  // via `blr x9` while staying in InSimulation == 1 (no FPCR msr, no $ientry_thunk).
  // ---------------------------------------------------------------------------
  AlignCode16();
  Addrs.DirectCallECLeaf1Arg = Emit.GetCursorAddress<uint64_t>();
  Emit.ldr(WReg::w10, StateReg, Offsets.SuspendDoorbell);
  (void)Emit.cbnz(Size::i32Bit, Reg::r10, &l_LeafFallbackEC);
  // Page-straddle guard: ensures all [x0..x0+0x1f] accesses stay in one 4 KB page
  // so either the first dereference faults cleanly (0 side effects -> replay) or none can.
  Emit.and_(Size::i64Bit, Reg::r10, Reg::r0, 0xfff);
  Emit.cmp(Size::i64Bit, Reg::r10, 0xfe0);
  (void)Emit.b(Condition::CC_HI, &l_LeafFallbackEC);
  (void)Emit.b(&l_LeafExec);

  AlignCode16();
  Addrs.DirectCallECLeaf0Arg = Emit.GetCursorAddress<uint64_t>();
  Emit.ldr(WReg::w10, StateReg, Offsets.SuspendDoorbell);
  (void)Emit.cbnz(Size::i32Bit, Reg::r10, &l_LeafFallbackEC);

  (void)Emit.Bind(&l_LeafExec);
  Emit.str(CallRetSP, StateReg, Offsets.CallRetSP);
  Emit.mov(XReg::x13, XReg::x0); // ARM64EC-disallowed: preserved across leaf for fault replay
  Emit.mov(XReg::x14, XReg::x9); // ARM64EC-disallowed: preserved across leaf for fault replay
  Emit.blr(XReg::x9);
  Addrs.DirectCallECLeafAfterCall = Emit.GetCursorAddress<uint64_t>();
  Emit.mov(XReg::lr, XReg::zr); // Clear stale LR so subsequent guest/SMC faults never see AfterCall in x30
  Emit.mov(XReg::x8, XReg::x0); // ARM64 x0 -> x64 RAX (x8)
  Emit.ldr<IndexType::POST>(XReg::x9, GuestRSP, 8);
  Emit.ldr(CallRetSP, StateReg, Offsets.CallRetSP);
  Emit.ldp<IndexType::POST>(XReg::x10, XReg::x11, CallRetSP, 0x10);
  Emit.sub(Size::i64Bit, Reg::r10, Reg::r9, Reg::r10);
  (void)Emit.cbnz(Size::i64Bit, Reg::r10, &l_CallRetMiss);
  Emit.ret(XReg::x11);

  // ---------------------------------------------------------------------------
  // FastLeaf_QPC
  // Direct-JIT inline RtlQueryPerformanceCounter via Wine's __wine_qpc_arm64_info.
  // Falls back cleanly to LeafFallbackEC if:
  //   - SuspendDoorbell != 0
  //   - __wine_qpc_arm64_info is NULL (stock ntdll.dll)
  //   - info->state != QPC_ARM64_READY (UNKNOWN init, INITING, or WINE_DISABLE_QPC_TSC=1)
  //   - cnt < base_cnt (wrap/backwards)
  //   - counter pointer straddles a 4 KB page boundary ((x0 & 0xfff) > 0xff8)
  //   - *counter write faults (NULL/unmapped -> exact fault replay at FastLeafQPCFaultPC)
  // ---------------------------------------------------------------------------
  AlignCode16();
  Addrs.FastLeafQPC = Emit.GetCursorAddress<uint64_t>();
  Emit.ldr(WReg::w10, StateReg, Offsets.SuspendDoorbell);
  (void)Emit.cbnz(Size::i32Bit, Reg::r10, &l_LeafFallbackEC);
  Emit.and_(Size::i64Bit, Reg::r10, Reg::r0, 0xfff);
  Emit.cmp(Size::i64Bit, Reg::r10, 0xff8);
  (void)Emit.b(Condition::CC_HI, &l_LeafFallbackEC);
  Emit.ldr(XReg::x10, StateReg, Offsets.WineQpcArm64Info);
  (void)Emit.cbz(Size::i64Bit, Reg::r10, &l_LeafFallbackEC);
  Emit.add(Size::i64Bit, Reg::r11, Reg::r10, offsetof(Core::WineQpcArm64Info, state));
  Emit.ldar(WReg::w11, Reg::r11);
  Emit.cmp(Size::i32Bit, Reg::r11, Core::WineQpcArm64Info::STATE_READY);
  (void)Emit.b(Condition::CC_NE, &l_LeafFallbackEC);
  Emit.ldr(WReg::w11, XReg::x10, offsetof(Core::WineQpcArm64Info, use_ecv));
  (void)Emit.cbz(Size::i32Bit, Reg::r11, &l_QpcNoEcv);
  Emit.mrs(Reg::r11, SystemRegister::CNTVCTSS_EL0);
  (void)Emit.Bind(&l_QpcHaveCnt);
  Emit.ldp<IndexType::OFFSET>(XReg::x12, XReg::x13, XReg::x10, offsetof(Core::WineQpcArm64Info, base_cnt));
  Emit.subs(Size::i64Bit, Reg::r11, Reg::r11, Reg::r12);
  (void)Emit.b(Condition::CC_LO, &l_LeafFallbackEC);
  Emit.ldr(WReg::w12, XReg::x10, offsetof(Core::WineQpcArm64Info, shift64));
  Emit.ldr(XReg::x10, XReg::x10, offsetof(Core::WineQpcArm64Info, base_qpc));
  (void)Emit.cbz(Size::i32Bit, Reg::r12, &l_QpcShift32);
  Emit.umulh(XReg::x11, XReg::x13, XReg::x11);
  (void)Emit.Bind(&l_QpcStore);
  Emit.add(Size::i64Bit, Reg::r11, Reg::r10, Reg::r11);
  Addrs.FastLeafQPCFaultPC = Emit.GetCursorAddress<uint64_t>();
  Emit.str(XReg::x11, XReg::x0, 0);
  Emit.movz(WReg::w8, 1); // x64 RAX = TRUE (zero-extended to x8)
  Emit.ldr<IndexType::POST>(XReg::x9, GuestRSP, 8);
  Emit.ldp<IndexType::POST>(XReg::x10, XReg::x11, CallRetSP, 0x10);
  Emit.sub(Size::i64Bit, Reg::r10, Reg::r9, Reg::r10);
  (void)Emit.cbnz(Size::i64Bit, Reg::r10, &l_CallRetMiss);
  Emit.ret(XReg::x11);

  (void)Emit.Bind(&l_QpcShift32);
  Emit.mul(Size::i64Bit, Reg::r12, Reg::r13, Reg::r11);
  Emit.umulh(XReg::x11, XReg::x13, XReg::x11);
  Emit.extr(Size::i64Bit, Reg::r11, Reg::r11, Reg::r12, 32);
  (void)Emit.b(&l_QpcStore);

  (void)Emit.Bind(&l_QpcNoEcv);
  Emit.isb();
  Emit.mrs(Reg::r11, SystemRegister::CNTVCT_EL0);
  (void)Emit.b(&l_QpcHaveCnt);

  // ---------------------------------------------------------------------------
  // FastLeaf_EnterCS / FastLeaf_LeaveCS (requires FEAT_LSE `casal`)
  // Uncontended RTL_CRITICAL_SECTION acquire/release:
  //   +0x08: LONG LockCount (-1 = unlocked, 0 = locked uncontended, >0 = contended)
  //   +0x0c: LONG RecursionCount
  //   +0x10: HANDLE OwningThread (TEB->ClientId.UniqueThread at [x18, #0x48])
  // ---------------------------------------------------------------------------
  if (!SupportsAtomics) {
    Addrs.FastLeafEnterCS = Addrs.LeafFallbackEC;
    Addrs.FastLeafLeaveCS = Addrs.LeafFallbackEC;
    return Addrs;
  }

  AlignCode16();
  Addrs.FastLeafEnterCS = Emit.GetCursorAddress<uint64_t>();
  Emit.ldr(WReg::w10, StateReg, Offsets.SuspendDoorbell);
  (void)Emit.cbnz(Size::i32Bit, Reg::r10, &l_LeafFallbackEC);
  Emit.and_(Size::i64Bit, Reg::r10, Reg::r0, 0xfff);
  Emit.cmp(Size::i64Bit, Reg::r10, 0xfe0);
  (void)Emit.b(Condition::CC_HI, &l_LeafFallbackEC);
  Emit.add(Size::i64Bit, Reg::r10, Reg::r0, 0x08); // &crit->LockCount
  Emit.movn(WReg::w11, 0);                         // expected = -1
  Emit.movz(WReg::w12, 0);                         // desired  = 0
  Addrs.FastLeafEnterCSFaultPC = Emit.GetCursorAddress<uint64_t>();
  Emit.casal(WReg::w11, WReg::w12, Reg::r10);
  Emit.cmn(Size::i32Bit, Reg::r11, 1);
  (void)Emit.b(Condition::CC_NE, &l_LeafFallbackEC);
  Emit.ldr(WReg::w11, TEBReg, 0x48); // TEB->ClientId.UniqueThread (zero-extended into x11)
  Emit.str(XReg::x11, XReg::x0, 0x10);
  Emit.movz(WReg::w12, 1);
  Emit.str(WReg::w12, XReg::x0, 0x0c);
  Emit.movz(WReg::w8, 0); // STATUS_SUCCESS
  Emit.ldr<IndexType::POST>(XReg::x9, GuestRSP, 8);
  Emit.ldp<IndexType::POST>(XReg::x10, XReg::x11, CallRetSP, 0x10);
  Emit.sub(Size::i64Bit, Reg::r10, Reg::r9, Reg::r10);
  (void)Emit.cbnz(Size::i64Bit, Reg::r10, &l_CallRetMiss);
  Emit.ret(XReg::x11);

  AlignCode16();
  Addrs.FastLeafLeaveCS = Emit.GetCursorAddress<uint64_t>();
  Emit.ldr(WReg::w10, StateReg, Offsets.SuspendDoorbell);
  (void)Emit.cbnz(Size::i32Bit, Reg::r10, &l_LeafFallbackEC);
  Emit.and_(Size::i64Bit, Reg::r10, Reg::r0, 0xfff);
  Emit.cmp(Size::i64Bit, Reg::r10, 0xfe0);
  (void)Emit.b(Condition::CC_HI, &l_LeafFallbackEC);
  Addrs.FastLeafLeaveCSFaultPC = Emit.GetCursorAddress<uint64_t>();
  Emit.ldr(WReg::w11, XReg::x0, 0x0c); // crit->RecursionCount
  Emit.cmp(Size::i32Bit, Reg::r11, 1);
  (void)Emit.b(Condition::CC_NE, &l_LeafFallbackEC);
  Emit.ldr(WReg::w12, XReg::x0, 0x08); // crit->LockCount
  (void)Emit.cbnz(Size::i32Bit, Reg::r12, &l_LeafFallbackEC);
  Emit.ldr(XReg::x13, XReg::x0, 0x10); // save OwningThread for race restore
  Addrs.FastLeafLeaveCSWriteFaultPC = Emit.GetCursorAddress<uint64_t>();
  Emit.str(WReg::zr, XReg::x0, 0x0c); // crit->RecursionCount = 0
  Emit.str(XReg::zr, XReg::x0, 0x10); // crit->OwningThread = 0
  Emit.add(Size::i64Bit, Reg::r10, Reg::r0, 0x08);
  Emit.movz(WReg::w11, 0); // expected = 0
  Emit.movn(WReg::w12, 0); // desired  = -1
  Emit.casal(WReg::w11, WReg::w12, Reg::r10);
  (void)Emit.cbnz(Size::i32Bit, Reg::r11, &l_LcsRaceRestore);
  Emit.movz(WReg::w8, 0); // STATUS_SUCCESS
  Emit.ldr<IndexType::POST>(XReg::x9, GuestRSP, 8);
  Emit.ldp<IndexType::POST>(XReg::x10, XReg::x11, CallRetSP, 0x10);
  Emit.sub(Size::i64Bit, Reg::r10, Reg::r9, Reg::r10);
  (void)Emit.cbnz(Size::i64Bit, Reg::r10, &l_CallRetMiss);
  Emit.ret(XReg::x11);

  (void)Emit.Bind(&l_LcsRaceRestore);
  // A waiter incremented LockCount before our casal, so we still own the lock:
  // restore OwningThread and RecursionCount=1 and delegate wake-up to real RtlLeaveCriticalSection.
  Emit.str(XReg::x13, XReg::x0, 0x10);
  Emit.movz(WReg::w12, 1);
  Emit.str(WReg::w12, XReg::x0, 0x0c);
  (void)Emit.b(&l_LeafFallbackEC);

  return Addrs;
}

// Emit the hot inline FastLeaf_QPC sequence directly at an ARM64EC JIT call or tail-jmp site.
// Expects exact ARM64EC ExitFunction state (sp == EmulatorStackBase, x28 == STATE, x0 == counter,
// x23 == guest RSP with GuestReturnRIP at [x23], x17 == REG_CALLRET_SP).
// Clobbers TMP1..TMP4 (x10..x13) and NZCV; on PushCallRet==false also writes x9 in the epilogue.
// Branches to ColdFallback on any cold/slow condition (SuspendDoorbell, page-straddle,
// null/revoked WineQpcArm64Info, state != READY, !use_ecv, cnt < base_cnt, !shift64).
// Returns the host PC of the single faulting `str x11, [x0]` instruction and invokes
// OnBeforeStore/OnAfterStore around it so the JIT can record exact GuestOpcodes markers.
template<typename BeforeStoreFn, typename AfterStoreFn>
inline uint64_t EmitArm64ECInlineQPCFastPath(ARMEmitter::Emitter& Emit, const Arm64ECFastLeafOffsets& Offsets,
                                             ARMEmitter::ForwardLabel* ColdFallback, bool PushCallRet,
                                             ARMEmitter::ForwardLabel* RetMissColdStub, BeforeStoreFn&& OnBeforeStore,
                                             AfterStoreFn&& OnAfterStore) {
  using namespace ARMEmitter;

  constexpr auto StateReg = XReg::x28;
  constexpr auto GuestRSP = XReg::x23;
  constexpr auto CallRetSP = XReg::x17;

  // 1. SuspendDoorbell check (keeps tight QPC spin loops suspendable).
  Emit.ldr(WReg::w10, StateReg, Offsets.SuspendDoorbell);
  (void)Emit.cbnz(Size::i32Bit, Reg::r10, ColdFallback);

  // 2. Page-straddle guard: (x0 & 0xfff) > 0xff8 -> cold fallback.
  Emit.and_(Size::i64Bit, Reg::r10, Reg::r0, 0xfff);
  Emit.cmp(Size::i64Bit, Reg::r10, 0xff8);
  (void)Emit.b(Condition::CC_HI, ColdFallback);

  // 3. Load WineQpcArm64Info (zeroed on stock ntdll OR when FastQPC is revoked).
  Emit.ldr(XReg::x10, StateReg, Offsets.WineQpcArm64Info);
  (void)Emit.cbz(Size::i64Bit, Reg::r10, ColdFallback);

  // 4. Acquire-load info->state and require QPC_ARM64_READY (2).
  Emit.add(Size::i64Bit, Reg::r11, Reg::r10, offsetof(Core::WineQpcArm64Info, state));
  Emit.ldar(WReg::w11, Reg::r11);
  Emit.cmp(Size::i32Bit, Reg::r11, Core::WineQpcArm64Info::STATE_READY);
  (void)Emit.b(Condition::CC_NE, ColdFallback);

  // 5. Hot path assumes FEAT_ECV (use_ecv != 0); non-ECV routes to cold stub.
  Emit.ldr(WReg::w11, XReg::x10, offsetof(Core::WineQpcArm64Info, use_ecv));
  (void)Emit.cbz(Size::i32Bit, Reg::r11, ColdFallback);
  Emit.mrs(Reg::r11, SystemRegister::CNTVCTSS_EL0);

  // 6. delta = cnt - base_cnt; backwards/wrap routes to cold stub.
  Emit.ldp<IndexType::OFFSET>(XReg::x12, XReg::x13, XReg::x10, offsetof(Core::WineQpcArm64Info, base_cnt));
  Emit.subs(Size::i64Bit, Reg::r11, Reg::r11, Reg::r12);
  (void)Emit.b(Condition::CC_LO, ColdFallback);

  // 7. Hot path assumes shift64 != 0; shift32 routes to cold stub.
  Emit.ldr(WReg::w12, XReg::x10, offsetof(Core::WineQpcArm64Info, shift64));
  Emit.ldr(XReg::x10, XReg::x10, offsetof(Core::WineQpcArm64Info, base_qpc));
  (void)Emit.cbz(Size::i32Bit, Reg::r12, ColdFallback);
  Emit.umulh(XReg::x11, XReg::x13, XReg::x11);
  Emit.add(Size::i64Bit, Reg::r11, Reg::r10, Reg::r11);

  // 8. Single faulting instruction: write *counter before mutating RAX or RSP.
  OnBeforeStore();
  const uint64_t StorePC = Emit.GetCursorAddress<uint64_t>();
  Emit.str(XReg::x11, XReg::x0, 0);
  OnAfterStore();

  // 9. Return TRUE in x64 RAX (w8 -> zero-extended x8) and complete call/ret.
  Emit.movz(WReg::w8, 1);
  if (PushCallRet) {
    // Direct CALL with known CallReturnBlock: pop guest return address and fall through.
    // Eliminates CallRetStack push/pop/verify, guest stack load, and blr/ret completely.
    Emit.add(Size::i64Bit, GuestRSP.R(), GuestRSP.R(), 8);
  } else {
    // Tail JMP (e.g. ntdll .hexpthk FFS): pop guest return RIP and verify CallRetStack.
    Emit.ldr<IndexType::POST>(XReg::x9, GuestRSP, 8);
    Emit.ldp<IndexType::POST>(XReg::x10, XReg::x11, CallRetSP, 0x10);
    Emit.sub(Size::i64Bit, Reg::r10, Reg::r9, Reg::r10);
    (void)Emit.cbnz(Size::i64Bit, Reg::r10, RetMissColdStub);
    Emit.ret(XReg::x11);
  }

  return StorePC;
}

} // namespace FEXCore::CPU
