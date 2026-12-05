// SPDX-License-Identifier: MIT
#include "Interface/Context/Context.h"
#include "Interface/Core/ArchHelpers/Arm64Emitter.h"

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/fextl/fmt.h>
#include <FEXCore/fextl/string.h>
#include <FEXCore/fextl/vector.h>

#include <aarch64/disasm-aarch64.h>
#include <aarch64/instructions-aarch64.h>
#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <memory>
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

class TestArm64Emitter final : public FEXCore::CPU::Arm64Emitter {
public:
  explicit TestArm64Emitter(FEXCore::Context::ContextImpl* ctx)
    : Arm64Emitter(ctx) {
    Buf = reinterpret_cast<uint8_t*>(mmap(nullptr, BufSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    REQUIRE(Buf != MAP_FAILED);
    SetBuffer(Buf, BufSize);
  }

  ~TestArm64Emitter() {
    if (Buf && Buf != MAP_FAILED) {
      munmap(Buf, BufSize);
    }
  }

  fextl::vector<fextl::string> EmitFillSpecialRegs(bool SetFIZ, bool SetAFP = true) {
    SetCursorOffset(0);
    FillSpecialRegs(FEXCore::CPU::TMP1, FEXCore::CPU::TMP2, {.SetFIZ = SetFIZ, .SetPredRegs = false, .SetAFP = SetAFP});
    return DisassembleEmitted();
  }

  fextl::vector<fextl::string> EmitSpillFPCR() {
    SetCursorOffset(0);
    SpillStaticRegs(FEXCore::CPU::TMP1, {.GPRSpillMask = 0, .FPRs = false, .NZCV = false, .FPCR = true});
    return DisassembleEmitted();
  }

private:
  fextl::vector<fextl::string> DisassembleEmitted() {
    FILE* fp = tmpfile();
    REQUIRE(fp != nullptr);
    vixl::aarch64::PrintDisassembler Disasm(fp);
    const auto* Begin = reinterpret_cast<const vixl::aarch64::Instruction*>(Buf);
    const auto* End = GetCursorAddress<const vixl::aarch64::Instruction*>();
    Disasm.DisassembleBuffer(Begin, End);
    fseek(fp, 0, SEEK_SET);

    fextl::vector<fextl::string> Lines;
    char Tmp[512];
    uint64_t Addr {};
    uint32_t Encoding {};
    while (fscanf(fp, "0x%lx %x %[^\n]\n", &Addr, &Encoding, Tmp) == 3) {
      Lines.emplace_back(Tmp);
    }
    fclose(fp);
    return Lines;
  }

  static constexpr size_t BufSize = 64 * 1024;
  uint8_t* Buf {};
};

std::optional<size_t> FindFirst(const fextl::vector<fextl::string>& Lines, std::string_view Needle) {
  for (size_t i = 0; i < Lines.size(); ++i) {
    if (Lines[i].find(Needle) != fextl::string::npos) {
      return i;
    }
  }
  return std::nullopt;
}

struct EmitterScope {
  fextl::unique_ptr<FEXCore::Context::Context> CTX;
  std::unique_ptr<TestArm64Emitter> Emitter;

  EmitterScope(bool SupportsAFP, bool LazyAFP) {
    FEXCore::Config::Shutdown();
    FEXCore::Config::Initialize();
    FEXCore::Config::AddLayer(fextl::make_unique<EmptyLayer>());
    FEXCore::Config::ReloadMetaLayer();
    FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");

    FEXCore::HostFeatures Features {};
    Features.SupportsAFP = SupportsAFP;
    Features.LazyAFP = LazyAFP;
    Features.ProcessFeatures.Is64BitMode = true;

    CTX = FEXCore::Context::Context::CreateNewContext(Features);
    Emitter = std::make_unique<TestArm64Emitter>(static_cast<FEXCore::Context::ContextImpl*>(CTX.get()));
  }

  ~EmitterScope() {
    Emitter.reset();
    CTX.reset();
    FEXCore::Config::Shutdown();
  }
};
} // namespace

TEST_CASE("Arm64Emitter - LazyAFP FillSpecialRegs and SpillStaticRegs") {
  const auto ClearAFPActive = fextl::fmt::format("strb wzr, [x28, #{}]", offsetof(FEXCore::Core::CpuStateFrame, AFPActive));

  SECTION("LazyAFP=true, SetFIZ=false (DispatcherLoopTopEnterEC) skips FPCR completely") {
    EmitterScope Scope(/*SupportsAFP=*/true, /*LazyAFP=*/true);
    const auto Lines = Scope.Emitter->EmitFillSpecialRegs(/*SetFIZ=*/false);
    CHECK(Lines.empty());
  }

  SECTION("LazyAFP=true, SetFIZ=true (FillStaticRegs) syncs FIZ, clears NEP|AH, and zeroes AFPActive after msr") {
    EmitterScope Scope(/*SupportsAFP=*/true, /*LazyAFP=*/true);
    const auto Lines = Scope.Emitter->EmitFillSpecialRegs(/*SetFIZ=*/true);
    const auto MrsIdx = FindFirst(Lines, "mrs x0, fpcr");
    const auto MsrIdx = FindFirst(Lines, "msr fpcr, x0");
    const auto StrbIdx = FindFirst(Lines, ClearAFPActive);
    REQUIRE(MrsIdx.has_value());
    REQUIRE(MsrIdx.has_value());
    REQUIRE(StrbIdx.has_value());
    // Must NOT eagerly set NEP|AH (#0x6).
    CHECK_FALSE(FindFirst(Lines, "#0x6").has_value());
    // AFPActive must be cleared AFTER msr fpcr so hardware NEP|AH == 1 is never observed with AFPActive == 0.
    CHECK(*MrsIdx < *MsrIdx);
    CHECK(*MsrIdx < *StrbIdx);
  }

  SECTION("LazyAFP=true, SpillStaticRegs clears FPCR.NEP|AH|FIZ and zeroes AFPActive after msr") {
    EmitterScope Scope(/*SupportsAFP=*/true, /*LazyAFP=*/true);
    const auto Lines = Scope.Emitter->EmitSpillFPCR();
    const auto MrsIdx = FindFirst(Lines, "mrs x0, fpcr");
    const auto MsrIdx = FindFirst(Lines, "msr fpcr, x0");
    const auto StrbIdx = FindFirst(Lines, ClearAFPActive);
    REQUIRE(MrsIdx.has_value());
    REQUIRE(MsrIdx.has_value());
    REQUIRE(StrbIdx.has_value());
    CHECK(*MrsIdx < *MsrIdx);
    CHECK(*MsrIdx < *StrbIdx);
  }

  SECTION("LazyAFP=false (Linux/WOW64 default) eagerly enables NEP|AH and never writes AFPActive") {
    EmitterScope Scope(/*SupportsAFP=*/true, /*LazyAFP=*/false);
    const auto EnterLines = Scope.Emitter->EmitFillSpecialRegs(/*SetFIZ=*/false);
    CHECK(FindFirst(EnterLines, "orr x1, x0, #0x6").has_value());
    CHECK(FindFirst(EnterLines, "msr fpcr, x1").has_value());
    CHECK_FALSE(FindFirst(EnterLines, ClearAFPActive).has_value());

    const auto SpillLines = Scope.Emitter->EmitSpillFPCR();
    CHECK(FindFirst(SpillLines, "msr fpcr, x0").has_value());
    CHECK_FALSE(FindFirst(SpillLines, ClearAFPActive).has_value());
  }
}
