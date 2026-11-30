// Thunk plugins (include/fexdarwin_thunks.h): native libraries that guest code calls through FEX's thunk opcode. Each
// one named in FEXDARWIN_THUNKS is loaded at startup; FEXCore looks their functions up by SHA-256 when it translates a
// thunk, and calls them with the guest's argument pointer.
#include "ThunkHost.h"
#include "BlockRecord.h"

#include <FEXCore/Core/Context.h>

#include <fexdarwin_thunks.h>
#include <lkd/lkd.h>

#include <FEXCore/Core/Thunks.h>
#include <FEXCore/IR/IR.h>
#include <FEXCore/Utils/GuestBase.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <string>

extern "C" uint64_t fexdarwin_lkd_window_size(void);

namespace {
int64_t GuestSyscall(int64_t Nr, int64_t A0, int64_t A1, int64_t A2, int64_t A3, int64_t A4, int64_t A5) {
  lkd_task* Task = lkd_current();
  if (!Task) return -38; // ENOSYS: no guest thread here
  lkd_sysreq Rq {};
  Rq.nr = static_cast<uint64_t>(Nr);
  Rq.a[0] = A0;
  Rq.a[1] = A1;
  Rq.a[2] = A2;
  Rq.a[3] = A3;
  Rq.a[4] = A4;
  Rq.a[5] = A5;
  for (;;) {
    int64_t Rax = 0;
    switch (lkd_syscall(Task, &Rq, &Rax)) {
    case LKD_RETURN: return Rax;
    case LKD_RESTART: continue;
    default: return -4; // EINTR: a plugin's call cannot replace the context or end the thread
    }
  }
}

class DarwinThunkHandler final : public FEXCore::ThunkHandler {
public:
  std::map<FEXCore::IR::SHA256Sum, FEXCore::ThunkedFunction*> Functions;

  FEXCore::ThunkedFunction* LookupThunk(const FEXCore::IR::SHA256Sum& Sum) override {
    auto It = Functions.find(Sum);
    return It == Functions.end() ? nullptr : It->second;
  }
};

DarwinThunkHandler* Handler;
fexdarwin_thunk_api Api;
} // namespace

FEXCore::ThunkHandler* FexdarwinLoadThunkPlugins() {
  const char* List = getenv("FEXDARWIN_THUNKS");
  const bool Record = FEXCore::Context::BlockRecordEnabled;
  if ((!List || !*List) && !Record) return nullptr;
  if (Handler) return Handler;
  Handler = new DarwinThunkHandler;
  if (Record) Handler->Functions[FEXCore::Context::BlockRecordHash] = fexdarwin_block_record_entry;
  if (!List) List = "";
  Api.version = FEXDARWIN_THUNK_API_VERSION;
  Api.guest_base = FEXCore::GuestBase;
  Api.window_size = fexdarwin_lkd_window_size();
  Api.guest_syscall = GuestSyscall;
  std::string All = List;
  size_t Pos = 0;
  while (Pos <= All.size()) {
    size_t End = All.find(':', Pos);
    if (End == std::string::npos) End = All.size();
    std::string Path = All.substr(Pos, End - Pos);
    Pos = End + 1;
    if (Path.empty()) continue;
    void* Lib = dlopen(Path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!Lib) {
      fprintf(stderr, "[fexdarwin] thunk plugin %s: %s\n", Path.c_str(), dlerror());
      continue;
    }
    auto* Init = reinterpret_cast<fexdarwin_thunk_init_fn*>(dlsym(Lib, FEXDARWIN_THUNK_INIT));
    size_t Count = 0;
    const fexdarwin_thunk_export* Exports = Init ? Init(&Api, &Count) : nullptr;
    if (!Exports) {
      fprintf(stderr, "[fexdarwin] thunk plugin %s exports nothing\n", Path.c_str());
      continue;
    }
    for (size_t I = 0; I < Count; I++) {
      FEXCore::IR::SHA256Sum Sum;
      memcpy(Sum.data, Exports[I].sha256, sizeof Sum.data);
      Handler->Functions[Sum] = reinterpret_cast<FEXCore::ThunkedFunction*>(Exports[I].function);
    }
  }
  return Handler;
}
