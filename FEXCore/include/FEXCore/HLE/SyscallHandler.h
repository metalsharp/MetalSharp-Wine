// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <optional>

#include <FEXCore/Core/CodeCache.h>
#include <FEXCore/IR/IR.h>
#include <FEXCore/fextl/string.h>

namespace FEXCore::Context {
class Context;
}

namespace FEXCore::Core {
struct InternalThreadState;
struct CpuStateFrame;
} // namespace FEXCore::Core

namespace FEXCore::HLE {
enum class Arm64ECFastLeafKind : uint8_t {
  None = 0,
  Direct0Arg,  // 0-arg or non-pointer 1-arg zero-SP pure-integer native EC leaf
  Direct1Arg,  // 1-arg pointer deref (<= 32B span) zero-SP pure-integer native EC leaf
  FastQPC,     // RtlQueryPerformanceCounter (inline via __wine_qpc_arm64_info)
  FastEnterCS, // RtlEnterCriticalSection (uncontended inline acquire)
  FastLeaveCS, // RtlLeaveCriticalSection (uncontended inline release)
};

struct ExecutableRangeInfo {
  uint64_t Base;
  uint64_t Size;
  bool Writable;
  // MetalSharp: the range may change without a write FEX can trap (another view of its section is written), so its
  // code is checked against its bytes before each instruction.
  bool Validate {};
  // Writes to the range are not trapped, so code decoded from it must validate itself before running.
  bool NeedsInlineSMCChecks {};
};

class SyscallHandler;
class SourcecodeResolver;

class SyscallHandler {
public:
  virtual ~SyscallHandler() = default;

  virtual void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) = 0;

  virtual void MarkGuestExecutableRange(FEXCore::Core::InternalThreadState* Thread, uint64_t Start, uint64_t Length) {}
  virtual void InvalidateGuestCodeRange(FEXCore::Core::InternalThreadState* Thread, uint64_t Start, uint64_t Length) {}
  virtual void MarkOvercommitRange(uint64_t Start, uint64_t Length) {}
  virtual void UnmarkOvercommitRange(uint64_t Start, uint64_t Length) {}
  virtual ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState* Thread, uint64_t Address) = 0;
  virtual std::optional<ExecutableFileSectionInfo> LookupExecutableFileSection(Core::InternalThreadState* Thread, uint64_t GuestAddr) = 0;

  virtual void PreCompile() {}

  // MetalSharp: whether some thread has (or had) an instruction breakpoint on Address, so instructions there are
  // compiled with a check of the running thread's breakpoints.
  virtual bool IsGuestBreakpointAddress(uint64_t Address) {
    return false;
  }
  virtual bool HasGuestBreakpoints() {
    return false;
  }

  virtual SourcecodeResolver* GetSourcecodeResolver() {
    return nullptr;
  }

  virtual void SleepThread(FEXCore::Context::Context* CTX, FEXCore::Core::CpuStateFrame* Frame) {}

  virtual Arm64ECFastLeafKind ClassifyArm64ECFastLeaf(uint64_t NativeECAddress) const {
    return Arm64ECFastLeafKind::None;
  }
};
} // namespace FEXCore::HLE
