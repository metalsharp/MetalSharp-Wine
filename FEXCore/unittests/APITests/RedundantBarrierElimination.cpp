// SPDX-License-Identifier: MIT
#include "Interface/IR/IR.h"
#include "Interface/IR/IREmitter.h"
#include "Interface/IR/PassManager.h"
#include "Interface/IR/Passes.h"
#include "Interface/IR/Passes/RedundantBarrierElimination.h"

#include <FEXCore/IR/IR.h>
#include <FEXCore/Utils/ThreadPoolAllocator.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

class TestPoolAllocator final : public FEXCore::Utils::IntrusivePooledAllocator {
public:
  void* Alloc(size_t Size) override {
    return std::malloc(Size);
  }
  void Free(void* Ptr, size_t) override {
    std::free(Ptr);
  }
};

class TestIRBuilder final {
public:
  TestIRBuilder()
    : Emit(Pool, /*SupportsTSOImm9=*/true) {
    Emit.ReownOrClaimBuffer();
    BeginHeader();
  }

  ~TestIRBuilder() {
    Emit.DelayedDisownBuffer();
  }

  FEXCore::IR::IREmitter& IR() {
    return Emit;
  }

  FEXCore::IR::Ref NewBlock() {
    FEXCore::IR::Ref BlockNode {};
    if (HasFirstBlock) {
      auto Block = Emit.CreateNewCodeBlockAtEnd();
      BlockNode = Block.Node;
    } else {
      auto Block = Emit.CreateCodeNode(/*EntryPoint=*/true);
      Header->Blocks = Emit.WrapNode(Block.Node);
      BlockNode = Block.Node;
      HasFirstBlock = true;
    }
    Emit.SetCurrentCodeBlock(BlockNode);
    return BlockNode;
  }

  void EndCurrentBlock(FEXCore::IR::Ref) {}

  std::vector<FEXCore::IR::FenceType> CollectFences() {
    std::vector<FEXCore::IR::FenceType> Fences;
    auto View = Emit.ViewIR();
    for (auto [BlockNode, BlockHeader] : View.GetBlocks()) {
      for (auto [CodeNode, IROp] : View.GetCode(BlockNode)) {
        if (IROp->Op == FEXCore::IR::OP_FENCE) {
          Fences.push_back(IROp->C<FEXCore::IR::IROp_Fence>()->Fence);
        }
      }
    }
    return Fences;
  }

private:
  void BeginHeader() {
    auto HeaderPair = Emit._IRHeader(Emit.Invalid(), 0, 0, 0, 0);
    Header = HeaderPair.first;
  }

  TestPoolAllocator Pool;
  FEXCore::IR::IREmitter Emit;
  FEXCore::IR::IROp_IRHeader* Header {};
  bool HasFirstBlock {};
};

} // namespace

TEST_CASE("RedundantBarrierElimination - Phase 1 explicit fence elimination") {
  SECTION("Consecutive duplicate fences and weaker fences after LoadStore are eliminated") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
    B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
    B.IR()._Fence(FEXCore::IR::FenceType::Load);
    B.IR()._Fence(FEXCore::IR::FenceType::Store);
    B.EndCurrentBlock(Blk);

    const auto Stats = FEXCore::IR::EliminateRedundantExplicitFences(&B.IR());
    CHECK(Stats.EliminatedExplicitFences == 3);
    const auto Fences = B.CollectFences();
    REQUIRE(Fences.size() == 1);
    CHECK(Fences[0] == FEXCore::IR::FenceType::LoadStore);
  }

  SECTION("Pass interface (CreateRedundantBarrierEliminationPass) eliminates redundant fences and preserves valid IR") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    B.IR()._Fence(FEXCore::IR::FenceType::Load);
    B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
    B.IR()._Fence(FEXCore::IR::FenceType::Store);
    B.IR()._ExitFunction(FEXCore::IR::OpSize::i64Bit, B.IR()._InlineConstant(0x1000), FEXCore::IR::BranchHint::None, B.IR().Invalid(),
                         B.IR().Invalid());
    B.EndCurrentBlock(Blk);

    auto Pass = FEXCore::IR::CreateRedundantBarrierEliminationPass();
    Pass->Run(&B.IR());

    const auto Fences = B.CollectFences();
    REQUIRE(Fences.size() == 1);
    CHECK(Fences[0] == FEXCore::IR::FenceType::LoadStore);

    auto Val = FEXCore::IR::Validation::CreateIRValidation();
    Val->Run(&B.IR());
  }

  SECTION("Backward subsumption of weaker fence by LoadStore across pure register ALU") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto C1 = B.IR()._Constant(1);
    auto C2 = B.IR()._Constant(2);
    B.IR()._Fence(FEXCore::IR::FenceType::Load);
    auto Sum = B.IR()._Add(FEXCore::IR::OpSize::i64Bit, C1, C2);
    B.IR()._Fence(FEXCore::IR::FenceType::Store);
    auto Xor = B.IR()._Xor(FEXCore::IR::OpSize::i64Bit, Sum, C1);
    (void)Xor;
    B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
    B.EndCurrentBlock(Blk);

    const auto Stats = FEXCore::IR::EliminateRedundantExplicitFences(&B.IR());
    CHECK(Stats.EliminatedExplicitFences == 2);
    const auto Fences = B.CollectFences();
    REQUIRE(Fences.size() == 1);
    CHECK(Fences[0] == FEXCore::IR::FenceType::LoadStore);
  }

  SECTION("Chakraborty Thm 11: Store fence followed by pure load and Store fence eliminates second") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto Addr = B.IR()._Constant(0x1000);
    B.IR()._Fence(FEXCore::IR::FenceType::Store);
    (void)B.IR()._LoadMem(FEXCore::IR::RegClass::GPR, FEXCore::IR::OpSize::i64Bit, Addr, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                          FEXCore::IR::MemOffsetType::SXTX, 1);
    B.IR()._Fence(FEXCore::IR::FenceType::Store);
    B.EndCurrentBlock(Blk);

    const auto Stats = FEXCore::IR::EliminateRedundantExplicitFences(&B.IR());
    CHECK(Stats.EliminatedExplicitFences == 1);
    const auto Fences = B.CollectFences();
    REQUIRE(Fences.size() == 1);
    CHECK(Fences[0] == FEXCore::IR::FenceType::Store);
  }

  SECTION("Chakraborty Thm 12: Load fence followed by pure store and Load fence eliminates second") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto Addr = B.IR()._Constant(0x1000);
    auto Val = B.IR()._Constant(42);
    B.IR()._Fence(FEXCore::IR::FenceType::Load);
    B.IR()._StoreMem(FEXCore::IR::RegClass::GPR, FEXCore::IR::OpSize::i64Bit, Val, Addr, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                     FEXCore::IR::MemOffsetType::SXTX, 1);
    B.IR()._Fence(FEXCore::IR::FenceType::Load);
    B.EndCurrentBlock(Blk);

    const auto Stats = FEXCore::IR::EliminateRedundantExplicitFences(&B.IR());
    CHECK(Stats.EliminatedExplicitFences == 1);
    const auto Fences = B.CollectFences();
    REQUIRE(Fences.size() == 1);
    CHECK(Fences[0] == FEXCore::IR::FenceType::Load);
  }

  SECTION("Ordering preservation: SB, MP, LB, independent Load+Store fences, fault-exactness") {
    // Store Buffering: Store; Fence(LoadStore); Load -> preserved
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A1 = B.IR()._Constant(0x1000);
      auto A2 = B.IR()._Constant(0x2000);
      auto V = B.IR()._Constant(1);
      B.IR()._StoreMem(FEXCore::IR::RegClass::GPR, FEXCore::IR::OpSize::i64Bit, V, A1, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                       FEXCore::IR::MemOffsetType::SXTX, 1);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      (void)B.IR()._LoadMem(FEXCore::IR::RegClass::GPR, FEXCore::IR::OpSize::i64Bit, A2, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                            FEXCore::IR::MemOffsetType::SXTX, 1);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 1);
    }

    // Fence(Load); Fence(Store) -> neither subsumes the other
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      B.IR()._Fence(FEXCore::IR::FenceType::Load);
      B.IR()._Fence(FEXCore::IR::FenceType::Store);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 2);
    }

    // Fault-exactness: Fence(Store); GuestLoad; Fence(LoadStore) -> must keep Fence(Store) because GuestLoad may fault
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A = B.IR()._Constant(0x1000);
      B.IR()._Fence(FEXCore::IR::FenceType::Store);
      (void)B.IR()._LoadMem(FEXCore::IR::RegClass::GPR, FEXCore::IR::OpSize::i64Bit, A, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                            FEXCore::IR::MemOffsetType::SXTX, 1);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 2);
    }

    // Fence(Load); GuestStore; Fence(LoadStore) -> must keep Fence(Load) to order prior loads before GuestStore
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A = B.IR()._Constant(0x1000);
      auto V = B.IR()._Constant(1);
      B.IR()._Fence(FEXCore::IR::FenceType::Load);
      B.IR()._StoreMem(FEXCore::IR::RegClass::GPR, FEXCore::IR::OpSize::i64Bit, V, A, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                       FEXCore::IR::MemOffsetType::SXTX, 1);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 2);
    }
  }

  SECTION("Opaque boundaries: atomics, non-temporal stores, CycleCounter, Fence(Inst), cross-block") {
    // Atomics are Opaque: fences around AtomicFetchAdd and CAS are never eliminated
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A = B.IR()._Constant(0x1000);
      auto V = B.IR()._Constant(1);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      (void)B.IR()._AtomicFetchAdd(FEXCore::IR::OpSize::i64Bit, V, A);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      (void)B.IR()._CAS(FEXCore::IR::OpSize::i64Bit, V, V, A);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 3);
    }

    // Non-temporal store + SFENCE preserved
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A = B.IR()._Constant(0x1000);
      auto V = B.IR()._VectorImm(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i8Bit, 0);
      B.IR()._Fence(FEXCore::IR::FenceType::Store);
      B.IR()._VStoreNonTemporal(FEXCore::IR::OpSize::i128Bit, V, A, 0);
      B.IR()._Fence(FEXCore::IR::FenceType::Store);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 2);
    }

    // CycleCounter (RDTSC) is Opaque
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      B.IR()._Fence(FEXCore::IR::FenceType::Load);
      (void)B.IR()._CycleCounter(false);
      B.IR()._Fence(FEXCore::IR::FenceType::Load);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 2);
    }

    // Fence(Inst) is never eliminated and blocks elimination across it
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      B.IR()._Fence(FEXCore::IR::FenceType::Inst);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      B.EndCurrentBlock(Blk);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 3);
    }

    // Cross-block: fences in separate blocks are kept conservatively
    {
      TestIRBuilder B;
      auto Blk1 = B.NewBlock();
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      auto Jmp = B.IR()._Jump();
      B.EndCurrentBlock(Blk1);

      auto Blk2 = B.NewBlock();
      B.IR().SetJumpTarget(Jmp, Blk2);
      B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
      B.EndCurrentBlock(Blk2);

      CHECK(FEXCore::IR::EliminateRedundantExplicitFences(&B.IR()).EliminatedExplicitFences == 0);
      CHECK(B.CollectFences().size() == 2);
    }
  }
}

TEST_CASE("RedundantBarrierElimination - Phase 2 vector TSO half-barrier analysis") {
  SECTION("LoadMemTSO(FPR) -> pure vector ALU -> StoreMemTSO(FPR) skips trailing dmb ishld") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto A1 = B.IR()._Constant(0x1000);
    auto A2 = B.IR()._Constant(0x2000);
    auto Ld = B.IR()._LoadMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, A1, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                                 FEXCore::IR::MemOffsetType::SXTX, 1);
    auto Computed = B.IR()._VFAdd(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i32Bit, Ld, Ld);
    auto St = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, Computed, A2, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    B.EndCurrentBlock(Blk);

    auto View = B.IR().ViewIR();
    FEXCore::IR::BarrierAnalysisResult Res;
    const auto Stats = FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

    CHECK(Stats.SkippedVectorLoadBarriers == 1);
    CHECK(Stats.SkippedVectorStoreBarriers == 0);
    CHECK(Stats.WeakenedVectorStoreBarriers == 0);
    CHECK(Res.GetMode(View.GetID(Ld.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
    CHECK(Res.GetMode(View.GetID(St.Node)) == FEXCore::IR::VectorBarrierMode::Default);
  }

  SECTION("VLoadVectorElement -> VStoreVectorElement skips load barrier; Store -> Fence(Store) -> Store skips second store barrier") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto A1 = B.IR()._Constant(0x1000);
    auto A2 = B.IR()._Constant(0x2000);
    auto A3 = B.IR()._Constant(0x3000);
    auto Init = B.IR()._VectorImm(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i8Bit, 0);
    auto LdEl = B.IR()._VLoadVectorElement(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i32Bit, Init, 0, A1);
    auto StEl1 = B.IR()._VStoreVectorElement(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i32Bit, LdEl, 0, A2);
    B.IR()._Fence(FEXCore::IR::FenceType::Store);
    auto StEl2 = B.IR()._VStoreVectorElement(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i32Bit, LdEl, 0, A3);
    B.EndCurrentBlock(Blk);

    auto View = B.IR().ViewIR();
    FEXCore::IR::BarrierAnalysisResult Res;
    const auto Stats = FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

    CHECK(Stats.SkippedVectorLoadBarriers == 1);
    CHECK(Stats.SkippedVectorStoreBarriers == 1);
    CHECK(Res.GetMode(View.GetID(LdEl.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
    CHECK(Res.GetMode(View.GetID(StEl1.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    CHECK(Res.GetMode(View.GetID(StEl2.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
  }

  SECTION("Chakraborty §2.7: LoadMemTSO(FPR); MFENCE; StoreMemTSO(FPR) reduces 3 barriers to 1") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto A1 = B.IR()._Constant(0x1000);
    auto A2 = B.IR()._Constant(0x2000);
    auto Ld = B.IR()._LoadMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, A1, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                                 FEXCore::IR::MemOffsetType::SXTX, 1);
    B.IR()._Fence(FEXCore::IR::FenceType::LoadStore);
    auto St = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, Ld, A2, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    B.EndCurrentBlock(Blk);

    auto View = B.IR().ViewIR();
    FEXCore::IR::BarrierAnalysisResult Res;
    const auto Stats = FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

    CHECK(Stats.SkippedVectorLoadBarriers == 1);
    CHECK(Stats.SkippedVectorStoreBarriers == 1);
    CHECK(Res.GetMode(View.GetID(Ld.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
    CHECK(Res.GetMode(View.GetID(St.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
  }

  SECTION("Load -> Load -> Store keeps Ld1->Ld2 barrier and skips Ld2 trailing barrier") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto A1 = B.IR()._Constant(0x1000);
    auto A2 = B.IR()._Constant(0x2000);
    auto A3 = B.IR()._Constant(0x3000);
    auto Ld1 = B.IR()._LoadMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, A1, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    auto Ld2 = B.IR()._VBroadcastFromMem(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i32Bit, A2);
    auto Sum = B.IR()._VAdd(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i32Bit, Ld1, Ld2);
    auto St = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, Sum, A3, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    B.EndCurrentBlock(Blk);

    auto View = B.IR().ViewIR();
    FEXCore::IR::BarrierAnalysisResult Res;
    (void)FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

    CHECK(Res.GetMode(View.GetID(Ld1.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    CHECK(Res.GetMode(View.GetID(Ld2.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
    CHECK(Res.GetMode(View.GetID(St.Node)) == FEXCore::IR::VectorBarrierMode::Default);
  }

  SECTION("Consecutive vector stores weaken subsequent dmb ish -> dmb ishst (Chakraborty Thm 10/11)") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto A1 = B.IR()._Constant(0x1000);
    auto A2 = B.IR()._Constant(0x2000);
    auto A3 = B.IR()._Constant(0x3000);
    auto V = B.IR()._VectorImm(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i8Bit, 7);
    auto St1 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, V, A1, B.IR().Invalid(),
                                   FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    auto St2 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, V, A2, B.IR().Invalid(),
                                   FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    auto St3 = B.IR()._VStoreVectorElement(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i32Bit, V, 0, A3);
    B.EndCurrentBlock(Blk);

    auto View = B.IR().ViewIR();
    FEXCore::IR::BarrierAnalysisResult Res;
    const auto Stats = FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

    CHECK(Stats.WeakenedVectorStoreBarriers == 2);
    CHECK(Res.GetMode(View.GetID(St1.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    CHECK(Res.GetMode(View.GetID(St2.Node)) == FEXCore::IR::VectorBarrierMode::WeakenToStore);
    CHECK(Res.GetMode(View.GetID(St3.Node)) == FEXCore::IR::VectorBarrierMode::WeakenToStore);
  }

  SECTION("Same-address 8-bit stores skip second barrier, while 128-bit same-address only weakens") {
    TestIRBuilder B;
    auto Blk = B.NewBlock();
    auto A1 = B.IR()._Constant(0x1000);
    auto A2 = B.IR()._Constant(0x2000);
    auto V = B.IR()._VectorImm(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i8Bit, 3);
    auto B1 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i8Bit, V, A1, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    auto B2 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i8Bit, V, A1, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    auto Q1 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, V, A2, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    auto Q2 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, V, A2, B.IR().Invalid(),
                                  FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
    B.EndCurrentBlock(Blk);

    auto View = B.IR().ViewIR();
    FEXCore::IR::BarrierAnalysisResult Res;
    (void)FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

    CHECK(Res.GetMode(View.GetID(B1.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    CHECK(Res.GetMode(View.GetID(B2.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
    CHECK(Res.GetMode(View.GetID(Q1.Node)) == FEXCore::IR::VectorBarrierMode::WeakenToStore);
    CHECK(Res.GetMode(View.GetID(Q2.Node)) == FEXCore::IR::VectorBarrierMode::WeakenToStore);
  }

  SECTION("Safety boundaries: intervening load, atomic, Div, and GPR StoreMemTSO preserve full barriers") {
    // Intervening load resets FullBarrierNoLoads
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A1 = B.IR()._Constant(0x1000);
      auto A2 = B.IR()._Constant(0x2000);
      auto V = B.IR()._VectorImm(FEXCore::IR::OpSize::i128Bit, FEXCore::IR::OpSize::i8Bit, 1);
      auto St1 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, V, A1, B.IR().Invalid(),
                                     FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      auto Ld = B.IR()._LoadMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, A2, B.IR().Invalid(),
                                   FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      auto St2 = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, Ld, A1, B.IR().Invalid(),
                                     FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      B.EndCurrentBlock(Blk);

      auto View = B.IR().ViewIR();
      FEXCore::IR::BarrierAnalysisResult Res;
      (void)FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

      CHECK(Res.GetMode(View.GetID(St1.Node)) == FEXCore::IR::VectorBarrierMode::Default);
      CHECK(Res.GetMode(View.GetID(Ld.Node)) == FEXCore::IR::VectorBarrierMode::Skip);
      CHECK(Res.GetMode(View.GetID(St2.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    }

    // Intervening atomic blocks both load-skip and store-weakening
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A1 = B.IR()._Constant(0x1000);
      auto V = B.IR()._Constant(1);
      auto Ld = B.IR()._LoadMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, A1, B.IR().Invalid(),
                                   FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      (void)B.IR()._AtomicFetchAdd(FEXCore::IR::OpSize::i64Bit, V, A1);
      auto St = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, Ld, A1, B.IR().Invalid(),
                                    FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      B.EndCurrentBlock(Blk);

      auto View = B.IR().ViewIR();
      FEXCore::IR::BarrierAnalysisResult Res;
      (void)FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

      CHECK(Res.GetMode(View.GetID(Ld.Node)) == FEXCore::IR::VectorBarrierMode::Default);
      CHECK(Res.GetMode(View.GetID(St.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    }

    // GPR StoreMemTSO (stlr) does NOT subsume vector load's trailing dmb ishld
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A1 = B.IR()._Constant(0x1000);
      auto V = B.IR()._Constant(1);
      auto Ld = B.IR()._LoadMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, A1, B.IR().Invalid(),
                                   FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      B.IR()._StoreMemTSO(FEXCore::IR::RegClass::GPR, FEXCore::IR::OpSize::i64Bit, V, A1, B.IR().Invalid(), FEXCore::IR::OpSize::i8Bit,
                          FEXCore::IR::MemOffsetType::SXTX, 1);
      B.EndCurrentBlock(Blk);

      auto View = B.IR().ViewIR();
      FEXCore::IR::BarrierAnalysisResult Res;
      (void)FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

      CHECK(Res.GetMode(View.GetID(Ld.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    }

    // Trapping op (Div) stops load-skip
    {
      TestIRBuilder B;
      auto Blk = B.NewBlock();
      auto A1 = B.IR()._Constant(0x1000);
      auto D1 = B.IR()._Constant(10);
      auto D2 = B.IR()._Constant(2);
      auto Ld = B.IR()._LoadMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, A1, B.IR().Invalid(),
                                   FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      auto Q = B.IR()._AllocateGPR(false);
      auto R = B.IR()._AllocateGPR(false);
      (void)B.IR()._Div(FEXCore::IR::OpSize::i64Bit, D1, D1, D2, Q, R);
      auto St = B.IR()._StoreMemTSO(FEXCore::IR::RegClass::FPR, FEXCore::IR::OpSize::i128Bit, Ld, A1, B.IR().Invalid(),
                                    FEXCore::IR::OpSize::i8Bit, FEXCore::IR::MemOffsetType::SXTX, 1);
      B.EndCurrentBlock(Blk);

      auto View = B.IR().ViewIR();
      FEXCore::IR::BarrierAnalysisResult Res;
      (void)FEXCore::IR::AnalyzeVectorTSOBarriers(&View, Res);

      CHECK(Res.GetMode(View.GetID(Ld.Node)) == FEXCore::IR::VectorBarrierMode::Default);
      CHECK(Res.GetMode(View.GetID(St.Node)) == FEXCore::IR::VectorBarrierMode::Default);
    }
  }
}

#if defined(__aarch64__)
TEST_CASE("RedundantBarrierElimination - ARM64 multithreaded ordering litmus checks") {
  constexpr uint32_t Iterations = 100000;

  SECTION("MP litmus: weakened dmb ishst between producer stores + dmb ishld between consumer loads") {
    alignas(64) uint64_t Data = 0;
    alignas(64) uint64_t Flag = 0;
    std::atomic<uint32_t> Epoch {0};
    std::atomic<uint32_t> Done {0};
    uint64_t Forbidden = 0;

    std::thread Consumer([&]() {
      for (uint32_t i = 1; i <= Iterations; ++i) {
        while (Epoch.load(std::memory_order_acquire) < i) {}
        uint64_t f = 0;
        uint64_t d = 0;
        // Mirrors: LoadMemTSO(Flag) [ldr; dmb ishld] ; LoadMemTSO(Data) [ldr]
        asm volatile(
          "ldr %0, [%2]\n"
          "dmb ishld\n"
          "ldr %1, [%3]\n"
          : "=&r"(f), "=&r"(d)
          : "r"(&Flag), "r"(&Data)
          : "memory");
        if (f == 1 && d == 0) {
          ++Forbidden;
        }
        Done.store(i, std::memory_order_release);
      }
    });

    for (uint32_t i = 1; i <= Iterations; ++i) {
      Data = 0;
      Flag = 0;
      asm volatile("dmb ish" ::: "memory");
      Epoch.store(i, std::memory_order_release);
      // Mirrors: StoreMemTSO(Data) [dmb ish; str] ; StoreMemTSO(Flag) [dmb ishst; str]
      asm volatile(
        "dmb ish\n"
        "str %2, [%0]\n"
        "dmb ishst\n"
        "str %2, [%1]\n"
        :
        : "r"(&Data), "r"(&Flag), "r"(uint64_t {1})
        : "memory");
      while (Done.load(std::memory_order_acquire) < i) {}
    }
    Consumer.join();
    CHECK(Forbidden == 0);
  }

  SECTION("SB litmus: preserved dmb sy prevents Store-Load reordering") {
    alignas(64) uint64_t X = 0;
    alignas(64) uint64_t Y = 0;
    std::atomic<uint32_t> Epoch {0};
    std::atomic<uint32_t> Done {0};
    uint64_t R1 = 0;
    uint64_t Forbidden = 0;

    std::thread T1([&]() {
      for (uint32_t i = 1; i <= Iterations; ++i) {
        while (Epoch.load(std::memory_order_acquire) < i) {}
        uint64_t r = 0;
        // Mirrors: Store(Y, 1); Fence(LoadStore) [dmb sy]; Load(X)
        asm volatile(
          "str %2, [%1]\n"
          "dmb sy\n"
          "ldr %0, [%3]\n"
          : "=&r"(r)
          : "r"(&Y), "r"(uint64_t {1}), "r"(&X)
          : "memory");
        R1 = r;
        Done.store(i, std::memory_order_release);
      }
    });

    for (uint32_t i = 1; i <= Iterations; ++i) {
      X = 0;
      Y = 0;
      asm volatile("dmb sy" ::: "memory");
      Epoch.store(i, std::memory_order_release);
      uint64_t R0 = 0;
      asm volatile(
        "str %2, [%1]\n"
        "dmb sy\n"
        "ldr %0, [%3]\n"
        : "=&r"(R0)
        : "r"(&X), "r"(uint64_t {1}), "r"(&Y)
        : "memory");
      while (Done.load(std::memory_order_acquire) < i) {}
      if (R0 == 0 && R1 == 0) {
        ++Forbidden;
      }
    }
    T1.join();
    CHECK(Forbidden == 0);
  }

  SECTION("LB litmus: skipped trailing dmb ishld + kept leading dmb ish preserves Load-Store ordering") {
    alignas(64) uint64_t X = 0;
    alignas(64) uint64_t Y = 0;
    std::atomic<uint32_t> Epoch {0};
    std::atomic<uint32_t> Done {0};
    uint64_t R1 = 0;
    uint64_t Forbidden = 0;

    std::thread T1([&]() {
      for (uint32_t i = 1; i <= Iterations; ++i) {
        while (Epoch.load(std::memory_order_acquire) < i) {}
        uint64_t r = 0;
        // Mirrors: LoadMemTSO(Y) [Skip dmb ishld] ; StoreMemTSO(X) [Default dmb ish]
        asm volatile(
          "ldr %0, [%1]\n"
          "dmb ish\n"
          "str %3, [%2]\n"
          : "=&r"(r)
          : "r"(&Y), "r"(&X), "r"(uint64_t {1})
          : "memory");
        R1 = r;
        Done.store(i, std::memory_order_release);
      }
    });

    for (uint32_t i = 1; i <= Iterations; ++i) {
      X = 0;
      Y = 0;
      asm volatile("dmb ish" ::: "memory");
      Epoch.store(i, std::memory_order_release);
      uint64_t R0 = 0;
      asm volatile(
        "ldr %0, [%1]\n"
        "dmb ish\n"
        "str %3, [%2]\n"
        : "=&r"(R0)
        : "r"(&X), "r"(&Y), "r"(uint64_t {1})
        : "memory");
      while (Done.load(std::memory_order_acquire) < i) {}
      if (R0 == 1 && R1 == 1) {
        ++Forbidden;
      }
    }
    T1.join();
    CHECK(Forbidden == 0);
  }
}
#endif
