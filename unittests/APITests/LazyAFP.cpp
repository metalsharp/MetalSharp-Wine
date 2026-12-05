// SPDX-License-Identifier: MIT
#include "Common/HostFeatures.h"
#include "Windows/Common/Arm64ECFPCRState.h"

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/Allocator.h>
#include <FEXCore/Utils/LogManager.h>
#include <FEXCore/Utils/SignalScopeGuards.h>
#include <FEXCore/fextl/fmt.h>
#include <FEXCore/fextl/string.h>
#include <FEXCore/fextl/vector.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <sys/mman.h>

namespace {
class EmptyLayer final : public FEXCore::Config::Layer {
public:
  EmptyLayer()
    : FEXCore::Config::Layer(FEXCore::Config::LayerType::LAYER_MAIN) { }

  void Load() override { }
};

class DummySignalDelegator final : public FEXCore::SignalDelegator { };

class DummySyscallHandler final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame*) override { }

  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }

  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return {0, UINT64_MAX, true};
  }
};

struct DisasmCapture {
  bool Capturing {};
  fextl::vector<fextl::string> Lines;

  void Reset() {
    Capturing = false;
    Lines.clear();
  }
};

DisasmCapture* ActiveCapture {};

void CaptureMsgHandler(LogMan::DebugLevels, const char* Message) {
  if (!ActiveCapture) {
    return;
  }
  std::string_view View {Message};
  if (View.find("Disassemble Begin") != std::string_view::npos) {
    ActiveCapture->Lines.clear();
    ActiveCapture->Capturing = true;
    return;
  }
  if (View.find("Disassemble End") != std::string_view::npos) {
    ActiveCapture->Capturing = false;
    return;
  }
  if (ActiveCapture->Capturing) {
    ActiveCapture->Lines.emplace_back(View);
  }
}

struct JITCompileEnv {
  fextl::unique_ptr<FEXCore::Context::Context> CTX;
  DummySignalDelegator SignalDelegation;
  DummySyscallHandler SyscallHandler;
  FEXCore::Core::InternalThreadState* Thread {};
  FEXCore::Core::CPUState::gdt_segment GDT[32] {};
  void* CodeBuf {};
  DisasmCapture Capture;
  static constexpr size_t CodeBufSize = 4096;

  JITCompileEnv(bool EnableAFP, bool EnableLazyAFP, bool EnableRPRES = true, bool X87ReducedPrecision = false) {
    FEXCore::Config::Shutdown();
    FEXCore::Config::Initialize();
    FEXCore::Config::AddLayer(fextl::make_unique<EmptyLayer>());
    FEXCore::Config::ReloadMetaLayer();
    FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");
    FEXCore::Config::Set(FEXCore::Config::CONFIG_DISASSEMBLE,
                         fextl::fmt::format("{}", static_cast<uint64_t>(FEXCore::Config::Disassemble::BLOCKS)));
    FEXCore::Config::Set(FEXCore::Config::CONFIG_DISABLETELEMETRY, "1");
    FEXCore::Config::Set(FEXCore::Config::CONFIG_DISABLE_VIXL_INDIRECT_RUNTIME_CALLS, "1");
    FEXCore::Config::Set(FEXCore::Config::CONFIG_TSOENABLED, "0");
    FEXCore::Config::Set(FEXCore::Config::CONFIG_X87REDUCEDPRECISION, X87ReducedPrecision ? "1" : "0");

    auto HostFeatures = FEX::FetchHostFeatures(true);
    HostFeatures.IsInstCountCI = true;
    HostFeatures.SupportsAFP = EnableAFP;
    HostFeatures.SupportsRPRES = EnableAFP && EnableRPRES;
    HostFeatures.ProcessFeatures.SupportsAVX = true;
    HostFeatures.ProcessFeatures.SupportsSVE128 = false;
    HostFeatures.ProcessFeatures.SupportsSVE256 = false;
    HostFeatures.ProcessFeatures.LazyAFP = EnableLazyAFP;

    ActiveCapture = &Capture;
    LogMan::Msg::InstallHandler(CaptureMsgHandler);

    CTX = FEXCore::Context::Context::CreateNewContext(HostFeatures);
    CTX->SetSignalDelegator(&SignalDelegation);
    CTX->SetSyscallHandler(&SyscallHandler);
    REQUIRE(CTX->InitCore());
    Thread = CTX->CreateThread();
    REQUIRE(Thread != nullptr);

    auto* Frame = Thread->CurrentFrame;
    Frame->State.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_GDT] = &GDT[0];
    Frame->State.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_LDT] = &GDT[0];
    Frame->State.cs_idx = FEXCore::Core::CPUState::DEFAULT_USER_CS << 3;
    auto* CSGDT = FEXCore::Core::CPUState::GetSegmentFromIndex(Frame->State, Frame->State.cs_idx);
    FEXCore::Core::CPUState::SetGDTBase(CSGDT, 0);
    FEXCore::Core::CPUState::SetGDTLimit(CSGDT, 0xF'FFFFU);
    CSGDT->L = 1;
    CSGDT->D = 0;
    Frame->State.cs_cached = FEXCore::Core::CPUState::CalculateGDTBase(*CSGDT);

    CodeBuf = FEXCore::Allocator::mmap(nullptr, CodeBufSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REQUIRE(CodeBuf != MAP_FAILED);
  }

  ~JITCompileEnv() {
    ActiveCapture = nullptr;
    if (CodeBuf && CodeBuf != MAP_FAILED) {
      FEXCore::Allocator::munmap(CodeBuf, CodeBufSize);
    }
    if (Thread) {
      CTX->DestroyThread(Thread);
    }
    CTX.reset();
    FEXCore::Config::Shutdown();
  }

  fextl::vector<fextl::string> CompileBytes(std::initializer_list<uint8_t> Bytes, int32_t MaxInst = -1) {
    REQUIRE(Bytes.size() <= CodeBufSize);
    {
      auto CodeInvalidationlk = FEXCore::GuardSignalDeferringSection(CTX->GetCodeInvalidationMutex(), Thread);
      CTX->InvalidateCodeBuffersCodeRange(reinterpret_cast<uint64_t>(CodeBuf), CodeBufSize);
      CTX->InvalidateThreadCachedCodeRange(Thread, reinterpret_cast<uint64_t>(CodeBuf), CodeBufSize);
    }
    std::memcpy(CodeBuf, Bytes.begin(), Bytes.size());
    Capture.Reset();
    if (MaxInst > 0) {
      CTX->CompileRIPCount(Thread, reinterpret_cast<uint64_t>(CodeBuf), static_cast<uint64_t>(MaxInst));
    } else {
      CTX->CompileRIP(Thread, reinterpret_cast<uint64_t>(CodeBuf));
    }
    return Capture.Lines;
  }
};

std::string AFPActiveOffsetToken() {
  const auto Str = fextl::fmt::format("[x28, #{}]", offsetof(FEXCore::Core::CpuStateFrame, AFPActive));
  return std::string(Str.data(), Str.size());
}

size_t CountContaining(const fextl::vector<fextl::string>& Lines, std::string_view Needle) {
  size_t Count = 0;
  for (const auto& Line : Lines) {
    if (Line.find(Needle) != fextl::string::npos) {
      ++Count;
    }
  }
  return Count;
}

std::optional<size_t> FindFirstContaining(const fextl::vector<fextl::string>& Lines, std::string_view Needle) {
  for (size_t i = 0; i < Lines.size(); ++i) {
    if (Lines[i].find(Needle) != fextl::string::npos) {
      return i;
    }
  }
  return std::nullopt;
}

void VerifySingleLazyAFPGuardBeforeOp(const fextl::vector<fextl::string>& Lines, std::string_view ExpectedOpMnemonic) {
  const auto OffsetTok = AFPActiveOffsetToken();
  const auto LoadGuard = std::string("ldrb w0, ") + OffsetTok;
  const auto StoreStub = std::string("strb w0, ") + OffsetTok;

  REQUIRE(CountContaining(Lines, LoadGuard) == 1);
  REQUIRE(CountContaining(Lines, StoreStub) == 1);
  REQUIRE(CountContaining(Lines, "mrs x0, fpcr") == 1);
  REQUIRE(CountContaining(Lines, "orr x0, x0, #0x6") == 1);
  REQUIRE(CountContaining(Lines, "msr fpcr, x0") == 1);

  const auto LoadIdx = FindFirstContaining(Lines, LoadGuard);
  const auto OpIdx = FindFirstContaining(Lines, ExpectedOpMnemonic);
  const auto StoreIdx = FindFirstContaining(Lines, StoreStub);
  const auto MrsIdx = FindFirstContaining(Lines, "mrs x0, fpcr");
  const auto MsrIdx = FindFirstContaining(Lines, "msr fpcr, x0");

  REQUIRE(LoadIdx.has_value());
  REQUIRE(OpIdx.has_value());
  REQUIRE(StoreIdx.has_value());
  REQUIRE(MrsIdx.has_value());
  REQUIRE(MsrIdx.has_value());

  // Fast-path guard (ldrb + cbz) must precede the FP op.
  CHECK(*LoadIdx + 1 < *OpIdx);
  CHECK(Lines[*LoadIdx + 1].find("cbz w0,") != fextl::string::npos);

  // Cold stub must set AFPActive = 1 BEFORE msr fpcr so hardware NEP|AH == 1 is never observed with AFPActive == 0.
  CHECK(*StoreIdx < *MrsIdx);
  CHECK(*MrsIdx < *MsrIdx);
}
} // namespace

TEST_CASE("LazyAFP - ProcessFeaturesHash and CpuStateFrame layout") {
  static_assert(sizeof(FEXCore::HostFeatures::ProcessFeaturesHash) == 1);
  static_assert(offsetof(FEXCore::Core::CpuStateFrame, AFPActive) <= 4095);

  FEXCore::Core::CpuStateFrame Frame {};
  CHECK(Frame.AFPActive == 0);

  FEXCore::HostFeatures Base {};
  Base.SupportsAFP = true;
  Base.ProcessFeatures.HostType = FEXCore::HostFeatures::HostTypeEnum::Arm64ec;
  Base.ProcessFeatures.Is64BitMode = true;
  Base.ProcessFeatures.LazyAFP = false;

  FEXCore::HostFeatures Lazy = Base;
  Lazy.ProcessFeatures.LazyAFP = true;

  const auto BaseHash = Base.HashForCaching();
  const auto LazyHash = Lazy.HashForCaching();
  CHECK(std::memcmp(&BaseHash.ProcessFeaturesHash, &LazyHash.ProcessFeaturesHash, sizeof(BaseHash.ProcessFeaturesHash)) != 0);
  // MachineBucketHash must stay identical across LazyAFP configurations.
  CHECK(BaseHash.HostFeaturesHash == LazyHash.HostFeaturesHash);
}

TEST_CASE("LazyAFP - Integer-only and bitwise vector blocks emit zero FPCR or AFPActive guards") {
  SECTION("Integer-only block") {
    JITCompileEnv Env(/*EnableAFP=*/true, /*EnableLazyAFP=*/true);
    // add rax, rbx; xor ecx, edx; imul rax, rcx; ud2
    const auto Lines = Env.CompileBytes({
      0x48, 0x01, 0xd8,       // add rax, rbx
      0x31, 0xd1,             // xor ecx, edx
      0x48, 0x0f, 0xaf, 0xc1, // imul rax, rcx
      0x0f, 0x0b,             // ud2
    });
    REQUIRE(!Lines.empty());
    CHECK(CountContaining(Lines, AFPActiveOffsetToken()) == 0);
    CHECK(CountContaining(Lines, "fpcr") == 0);
  }

  SECTION("Bitwise vector moves and logic remain unguarded") {
    JITCompileEnv Env(/*EnableAFP=*/true, /*EnableLazyAFP=*/true);
    // movaps xmm0, xmm1; pxor xmm0, xmm2; pand xmm0, xmm3; ud2
    const auto Lines = Env.CompileBytes({
      0x0f, 0x28, 0xc1,       // movaps xmm0, xmm1
      0x66, 0x0f, 0xef, 0xc2, // pxor xmm0, xmm2
      0x66, 0x0f, 0xdb, 0xc3, // pand xmm0, xmm3
      0x0f, 0x0b,             // ud2
    });
    REQUIRE(!Lines.empty());
    CHECK(CountContaining(Lines, AFPActiveOffsetToken()) == 0);
    CHECK(CountContaining(Lines, "fpcr") == 0);
  }

  SECTION("Non-LazyAFP mode (Linux/WOW64 default) emits zero AFPActive guards") {
    JITCompileEnv NonLazyEnv(/*EnableAFP=*/true, /*EnableLazyAFP=*/false);
    // addss xmm0, xmm1; ud2
    const auto Lines = NonLazyEnv.CompileBytes({0xf3, 0x0f, 0x58, 0xc1, 0x0f, 0x0b});
    REQUIRE(!Lines.empty());
    CHECK(CountContaining(Lines, AFPActiveOffsetToken()) == 0);
    CHECK(CountContaining(Lines, "fpcr") == 0);
  }
}

TEST_CASE("LazyAFP - Every FP arithmetic, conv, compare, min/max, RPRES, FMA, and x87 F64 op activates FPCR.AH|NEP") {
  SECTION("SSE/AVX/FMA/F16C guarded FP ops") {
    JITCompileEnv Env(/*EnableAFP=*/true, /*EnableLazyAFP=*/true, /*EnableRPRES=*/true);

    // Scalar & packed FP arithmetic
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x58, 0xc1, 0x0f, 0x0b}), "fadd ");  // addss xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf2, 0x0f, 0x5c, 0xc1, 0x0f, 0x0b}), "fsub ");  // subsd xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0x59, 0xc1, 0x0f, 0x0b}), "fmul ");        // mulps xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x66, 0x0f, 0x5e, 0xc1, 0x0f, 0x0b}), "fdiv ");  // divpd xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x51, 0xc1, 0x0f, 0x0b}), "fsqrt "); // sqrtss xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0x51, 0xc1, 0x0f, 0x0b}), "fsqrt ");       // sqrtps xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf2, 0x0f, 0x7c, 0xc1, 0x0f, 0x0b}), "faddp "); // haddps xmm0, xmm1

    // Min / Max (require FPCR.AH == 1 for x86 NaN/signed-zero semantics)
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x5d, 0xc1, 0x0f, 0x0b}), "fmin "); // minss xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf2, 0x0f, 0x5f, 0xc1, 0x0f, 0x0b}), "fmax "); // maxsd xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0x5d, 0xc1, 0x0f, 0x0b}), "fmin ");       // minps xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x66, 0x0f, 0x5f, 0xc1, 0x0f, 0x0b}), "fmax "); // maxpd xmm0, xmm1

    // Reciprocal / Rsqrt (RPRES requires FPCR.AH == 1 for 12-bit precision)
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x53, 0xc1, 0x0f, 0x0b}), "frecpe ");  // rcpss xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x52, 0xc1, 0x0f, 0x0b}), "frsqrte "); // rsqrtss xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0x53, 0xc1, 0x0f, 0x0b}), "frecpe ");        // rcpps xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0x52, 0xc1, 0x0f, 0x0b}), "frsqrte ");       // rsqrtps xmm0, xmm1

    // Comparisons (require FPCR.AH == 1 so FTZ without DAZ does not flush subnormal inputs)
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0x2e, 0xc1, 0x0f, 0x0b}), "fcmp ");               // ucomiss xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0xc2, 0xc1, 0x00, 0x0f, 0x0b}), "fcmeq ");  // cmpss xmm0, xmm1, 0
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0xc2, 0xc1, 0x01, 0x0f, 0x0b}), "fcmgt ");        // cmpps xmm0, xmm1, 1

    // Conversions & rounding
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x2a, 0xc0, 0x0f, 0x0b}), "scvtf ");              // cvtsi2ss xmm0, eax
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x2c, 0xc0, 0x0f, 0x0b}), "fcvtzs ");             // cvttss2si eax, xmm0
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x5a, 0xc1, 0x0f, 0x0b}), "fcvt ");               // cvtss2sd xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x0f, 0x5b, 0xc1, 0x0f, 0x0b}), "scvtf ");                    // cvtdq2ps xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xf3, 0x0f, 0x5b, 0xc1, 0x0f, 0x0b}), "fcvtzs ");             // cvttps2dq xmm0, xmm1
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x66, 0x0f, 0x3a, 0x0a, 0xc1, 0x00, 0x0f, 0x0b}), "frintn "); // roundss xmm0, xmm1, 0
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0x66, 0x0f, 0x3a, 0x08, 0xc1, 0x01, 0x0f, 0x0b}), "frintm "); // roundps xmm0, xmm1, 1

    // Scalar & packed FMA (FPCR.NEP + FPCR.AH)
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xc4, 0xe2, 0x71, 0xa9, 0xc2, 0x0f, 0x0b}), "fmadd "); // vfmadd213ss xmm0, xmm1, xmm2
    VerifySingleLazyAFPGuardBeforeOp(Env.CompileBytes({0xc4, 0xe2, 0x71, 0xa8, 0xc2, 0x0f, 0x0b}), "fmla ");  // vfmadd213ps xmm0, xmm1, xmm2

    // PushRoundingMode / PopRoundingMode (vcvtps2ph xmm0, xmm1, 0 with explicit rounding mode):
    // EnsureAFPActive runs before PushRoundingMode so SavedFPCR preserves NEP|AH, and PopRoundingMode
    // keeps AFPActive synchronized across msr fpcr.
    {
      const auto Lines = Env.CompileBytes({0xc4, 0xe3, 0x79, 0x1d, 0xc8, 0x00, 0x0f, 0x0b}); // vcvtps2ph xmm0, xmm1, 0
      const auto OffsetTok = AFPActiveOffsetToken();
      const auto LoadGuard = std::string("ldrb w0, ") + OffsetTok;
      const auto LoadIdx = FindFirstContaining(Lines, LoadGuard);
      const auto FcvtnIdx = FindFirstContaining(Lines, "fcvtn ");
      REQUIRE(LoadIdx.has_value());
      REQUIRE(FcvtnIdx.has_value());
      CHECK(*LoadIdx < *FcvtnIdx);
      // PopRoundingMode updates AFPActive from bits [2:1] (#0x6) of the restored FPCR.
      CHECK(CountContaining(Lines, "and x0, ") >= 1);
    }
  }

  SECTION("x87 F64 reduced precision helper guards before call and invalidates BlockAFPEnsured after call") {
    JITCompileEnv X87Env(/*EnableAFP=*/true, /*EnableLazyAFP=*/true, /*EnableRPRES=*/true, /*X87ReducedPrecision=*/true);
    // fsin; fadd st0, st1; ud2
    const auto Lines = X87Env.CompileBytes({0xd9, 0xfe, 0xd8, 0xc1, 0x0f, 0x0b});
    const auto OffsetTok = AFPActiveOffsetToken();
    const auto LoadGuard = std::string("ldrb w0, ") + OffsetTok;
    // Two guards: one before F64SIN, and one after F64SIN before the subsequent fadd because F64SIN's
    // out-of-range fallback path can call ABIHandler (SpillStaticRegs/FillStaticRegs).
    CHECK(CountContaining(Lines, LoadGuard) == 2);
  }
}

TEST_CASE("LazyAFP - Per-block amortization and multi-block shared cold stub") {
  JITCompileEnv Env(/*EnableAFP=*/true, /*EnableLazyAFP=*/true, /*EnableRPRES=*/true);

  SECTION("Multiple FP ops in one basic block emit only ONE guard and ONE cold stub") {
    // addss xmm0, xmm1; mulss xmm0, xmm2; minss xmm0, xmm3; ucomiss xmm0, xmm4; ud2
    const auto Lines = Env.CompileBytes({
      0xf3, 0x0f, 0x58, 0xc1, // addss xmm0, xmm1
      0xf3, 0x0f, 0x59, 0xc2, // mulss xmm0, xmm2
      0xf3, 0x0f, 0x5d, 0xc3, // minss xmm0, xmm3
      0x0f, 0x2e, 0xc4,       // ucomiss xmm0, xmm4
      0x0f, 0x0b,             // ud2
    });
    const auto OffsetTok = AFPActiveOffsetToken();
    CHECK(CountContaining(Lines, std::string("ldrb w0, ") + OffsetTok) == 1);
    CHECK(CountContaining(Lines, "msr fpcr, x0") == 1);
  }

  SECTION("Multiple FP basic blocks in one multiblock share one EnableAFP body") {
    // test eax, eax; jz +4; addss xmm0, xmm1; ud2; mulss xmm0, xmm2; ud2
    const auto Lines = Env.CompileBytes({
      0x85, 0xc0,             // test eax, eax
      0x74, 0x06,             // jz +6 (over addss + ud2)
      0xf3, 0x0f, 0x58, 0xc1, // addss xmm0, xmm1
      0x0f, 0x0b,             // ud2
      0xf3, 0x0f, 0x59, 0xc2, // mulss xmm0, xmm2
      0x0f, 0x0b,             // ud2
    });
    const auto OffsetTok = AFPActiveOffsetToken();
    CHECK(CountContaining(Lines, std::string("ldrb w0, ") + OffsetTok) == 2);
    // Shared cold body: only ONE msr fpcr, x0 shared via adr x1 + b -> br x1.
    CHECK(CountContaining(Lines, "msr fpcr, x0") == 1);
    CHECK(CountContaining(Lines, "br x1") == 1);
  }
}

TEST_CASE("LazyAFP - ARM64EC native exception pass-through preserves FPCR and AFPActive") {
  using namespace FEX::Windows::ARM64EC;

  // Pass-through native exception (!IsJIT && !IsDispatcherAddress) must NEVER clear FPCR or AFPActive.
  {
    uint32_t NativeFPCR = (1U << 24) | (2U << 22) | (1U << 2) | (1U << 1) | (1U << 0); // FZ | RM=2 | NEP | AH | FIZ
    uint8_t AFPActive = 1;
    const bool ShouldClear = ShouldClearLazyAFPOnExceptionExit(/*IsJIT=*/false, /*IsDispatcherAddress=*/false);
    CHECK_FALSE(ShouldClear);
    if (ShouldClear) {
      ClearLazyAFPStateOnJITExit(NativeFPCR, AFPActive);
    }
    CHECK(NativeFPCR == ((1U << 24) | (2U << 22) | (1U << 2) | (1U << 1) | (1U << 0)));
    CHECK(AFPActive == 1);
  }

  // JIT or dispatcher exit MUST clear only NEP|AH (bits [2:1]), preserving FIZ (bit 0), FZ (bit 24), RM (bits [23:22]),
  // and clear AFPActive to 0.
  for (const auto [IsJIT, IsDisp] : std::initializer_list<std::pair<bool, bool>> {{true, false}, {false, true}, {true, true}}) {
    uint32_t ContextFPCR = (1U << 24) | (3U << 22) | (1U << 2) | (1U << 1) | (1U << 0);
    uint8_t AFPActive = 1;
    const bool ShouldClear = ShouldClearLazyAFPOnExceptionExit(IsJIT, IsDisp);
    CHECK(ShouldClear);
    ClearLazyAFPStateOnJITExit(ContextFPCR, AFPActive);
    CHECK((ContextFPCR & FPCR_AFP_MASK) == 0);
    CHECK(ContextFPCR == ((1U << 24) | (3U << 22) | (1U << 0)));
    CHECK(AFPActive == 0);
  }
}
