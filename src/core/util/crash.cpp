#include "core/util/crash.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <TargetConditionals.h>
#include <mach/mach.h>
#if TARGET_OS_OSX
#include <mach/mach_vm.h>
#endif
#include <pthread.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <typeinfo>

#include "core/util/log.h"

// libdyld exports it (dyld_priv.h): the shared cache's address and size.
extern "C" const void* _dyld_get_shared_cache_range(size_t* length);

namespace wmgl {
namespace {

// The mapped region holding (or, unmapped, after) address. iOS does not give
// apps mach_vm_region; its vm_region_64 is the same call there.
bool regionAt(uintptr_t address, uintptr_t& start, uintptr_t& size, vm_region_basic_info_data_64_t& region) {
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
#if TARGET_OS_OSX
    mach_vm_address_t a = address;
    mach_vm_size_t n = 0;
    if (mach_vm_region(mach_task_self(), &a, &n, VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&region),
                       &count, &object) != KERN_SUCCESS)
        return false;
#else
    vm_address_t a = address;
    vm_size_t n = 0;
    if (vm_region_64(mach_task_self(), &a, &n, VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&region),
                     &count, &object) != KERN_SUCCESS)
        return false;
#endif
    start = static_cast<uintptr_t>(a);
    size = static_cast<uintptr_t>(n);
    return true;
}

// WineMetalGL's images' __TEXT ranges, and the section in each that holds onSignal and chain. A
// fault in the handler chain() passes a signal to (Wine's, a JVM's) has their frames in its stack,
// and past them the frames of the code that signal interrupted: neither is where that fault is.
#define WMGL_HANDLER_SECTION __attribute__((noinline, section("__TEXT,__wmgl_handler,regular,pure_instructions")))

struct Range {
    uintptr_t start, end;
};
constexpr int kMaxRanges = 8;
Range g_ranges[kMaxRanges];
std::atomic<int> g_rangeCount{0};
Range g_handlerRanges[kMaxRanges];
std::atomic<int> g_handlerRangeCount{0};

constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT};
struct sigaction g_previous[NSIG];
std::terminate_handler g_previousTerminate;
// Reports written (a fault the program survives may come back: the first few are enough).
std::atomic<int> g_reports{0};
constexpr int kMaxReports = 4;
std::atomic<bool> g_reporting{false};
// An uncaught exception was reported: the abort that follows is the same crash.
std::atomic<bool> g_exceptionReported{false};

// The signals this handler is passing on, by thread, until chain() returns: a fault in the
// handler it passes one to is reported as happening in that signal's handling. Wine's, on a
// thread Wine didn't create, faulted reading thread data the thread doesn't have, and its
// SIGSEGV at 0x8 was all a report showed of a GStreamer thread's SIGTRAP.
struct Chained {
    std::atomic<uint64_t> thread{0};
    int sig = 0;
    uintptr_t pc = 0;
    bool ours = false;
};
constexpr int kMaxChained = 16;
Chained g_chained[kMaxChained];

// Only the thread that claimed a record reads its fields, so they need no ordering of their own.
Chained* chainedClaim(uint64_t thread, int sig, uintptr_t pc, bool ours) {
    for (Chained& c : g_chained) {
        uint64_t expected = 0;
        if (c.thread.compare_exchange_strong(expected, thread)) {
            c.sig = sig;
            c.pc = pc;
            c.ours = ours;
            return &c;
        }
    }
    return nullptr;
}

const Chained* chainedFind(uint64_t thread) {
    for (const Chained& c : g_chained)
        if (c.thread.load() == thread) return &c;
    return nullptr;
}

// A breakpoint instruction trapped: in host code, that's an assertion or glib's g_error()
// ending the process, not a debugger's single step.
bool hitBreakpoint(int sig, uintptr_t pc) {
    if (sig != SIGTRAP || !pc) return false;
#if defined(__aarch64__)
    if (pc & 3) return false;
    return (*reinterpret_cast<const uint32_t*>(pc) & 0xffe0001f) == 0xd4200000;  // brk #imm, at the pc
#elif defined(__x86_64__)
    return *reinterpret_cast<const uint8_t*>(pc - 1) == 0xcc;  // int3, just before the pc
#else
    return false;
#endif
}

void addRangeTo(Range* ranges, std::atomic<int>& countAtom, uintptr_t start, size_t size) {
    if (!start || !size) return;
    const int count = countAtom.load();
    for (int i = 0; i < count; ++i)
        if (ranges[i].start == start) return;
    if (count >= kMaxRanges) return;
    ranges[count] = {start, start + size};
    countAtom.store(count + 1, std::memory_order_release);
}

void addRange(const mach_header* header) {
    if (!header) return;
    const auto* header64 = reinterpret_cast<const mach_header_64*>(header);
    unsigned long size = 0;
    const uint8_t* text = getsegmentdata(header64, "__TEXT", &size);
    if (!text || !size) return;
    addRangeTo(g_ranges, g_rangeCount, reinterpret_cast<uintptr_t>(text), size);
    unsigned long handlerSize = 0;
    const uint8_t* handler = getsectiondata(header64, "__TEXT", "__wmgl_handler", &handlerSize);
    if (handler && handlerSize) {
        addRangeTo(g_handlerRanges, g_handlerRangeCount, reinterpret_cast<uintptr_t>(handler), handlerSize);
    }
}

// Code that runs with the host's thread state: macOS's shared cache and every
// image dyld loaded (Wine's unix libraries, WineMetalGL, Metal's plugins).
// Windows code is in none of them: Wine maps PE images itself, and runs them
// with GSBASE at the TEB in some processes, where anything reading the
// pthread TSD (errno, pthread_self, Mach calls) reads or writes the TEB.
constexpr int kMaxHostRanges = 2048;
Range g_hostRanges[kMaxHostRanges];
std::atomic<int> g_hostRangeCount{0};
uintptr_t g_sharedCacheStart, g_sharedCacheEnd;

void addHostImage(const mach_header* header, intptr_t) {
    unsigned long size = 0;
    const uint8_t* text = getsegmentdata(reinterpret_cast<const mach_header_64*>(header), "__TEXT", &size);
    const int count = g_hostRangeCount.load();
    if (!text || !size || count >= kMaxHostRanges) return;
    g_hostRanges[count] = {reinterpret_cast<uintptr_t>(text), reinterpret_cast<uintptr_t>(text) + size};
    g_hostRangeCount.store(count + 1, std::memory_order_release);
}

bool ours(uintptr_t address);

bool hostCode(uintptr_t pc) {
    if (pc >= g_sharedCacheStart && pc < g_sharedCacheEnd) return true;
    if (ours(pc)) return true;
    const int count = g_hostRangeCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
        if (pc >= g_hostRanges[i].start && pc < g_hostRanges[i].end) return true;
    return false;
}

bool ours(uintptr_t address) {
    const int count = g_rangeCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
        if (address >= g_ranges[i].start && address < g_ranges[i].end) return true;
    return false;
}

bool inHandler(uintptr_t address) {
    const int count = g_handlerRangeCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
        if (address >= g_handlerRanges[i].start && address < g_handlerRanges[i].end) return true;
    return false;
}

// A line built without allocating (the handler cannot).
struct Text {
    char data[1024] = {};  // always terminated
    size_t size = 0;
    Text& add(const char* s) {
        while (s && *s && size < sizeof(data) - 1) data[size++] = *s++;
        return *this;
    }
    Text& hex(uintptr_t v) {
        char digits[2 + 16];
        int n = 0;
        do {
            digits[n++] = "0123456789abcdef"[v & 15];
            v >>= 4;
        } while (v);
        add("0x");
        while (n && size < sizeof(data) - 1) data[size++] = digits[--n];
        data[size] = 0;
        return *this;
    }
    Text& dec(long long v) {
        char digits[24];
        int n = 0;
        const bool negative = v < 0;
        unsigned long long u = negative ? 0ull - static_cast<unsigned long long>(v) : static_cast<unsigned long long>(v);
        do {
            digits[n++] = static_cast<char>('0' + u % 10);
            u /= 10;
        } while (u);
        if (negative) add("-");
        while (n && size < sizeof(data) - 1) data[size++] = digits[--n];
        data[size] = 0;
        return *this;
    }
    void write(int fd) const {
        const char* p = data;
        size_t left = size;
        while (left) {
            const ssize_t n = ::write(fd, p, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return;
            p += n;
            left -= static_cast<size_t>(n);
        }
    }
};

const char* signalName(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGTRAP: return "SIGTRAP";
    case SIGABRT: return "SIGABRT";
    default: return "signal";
    }
}

// "image+0xoffset (symbol+0xoffset)" for an address.
void describe(Text& t, uintptr_t address) {
    t.hex(address);
    Dl_info info;
    if (!dladdr(reinterpret_cast<void*>(address), &info) || !info.dli_fname) return;
    const char* image = std::strrchr(info.dli_fname, '/');
    t.add(" ").add(image ? image + 1 : info.dli_fname).add("+").hex(address - reinterpret_cast<uintptr_t>(info.dli_fbase));
    if (info.dli_sname) t.add(" (").add(info.dli_sname).add("+").hex(address - reinterpret_cast<uintptr_t>(info.dli_saddr)).add(")");
}

// The interrupted code's frames, from its frame pointer: return addresses
// read within the stack it ran on only. That is this thread's own stack, or
// (Wine runs unix calls on a stack of its own) the mapped region holding sp.
int walkFrames(uintptr_t fp, uintptr_t sp, uintptr_t* frames, int max) {
    pthread_t self = pthread_self();
    uintptr_t top = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(self));
    uintptr_t bottom = top - pthread_get_stacksize_np(self);
    if (sp && (sp < bottom || sp >= top)) {
        uintptr_t address = 0, size = 0;
        vm_region_basic_info_data_64_t region;
        if (!regionAt(sp, address, size, region) || address > sp || !(region.protection & VM_PROT_READ)) return 0;
        bottom = address;
        top = address + size;
    }
    int n = 0;
    while (n < max && fp >= bottom && fp + 2 * sizeof(uintptr_t) <= top && !(fp & (sizeof(uintptr_t) - 1))) {
        const uintptr_t* frame = reinterpret_cast<const uintptr_t*>(fp);
        const uintptr_t ret = frame[1];
        if (!ret) break;
        frames[n++] = ret;
        if (frame[0] <= fp) break;  // frames go up the stack
        fp = frame[0];
    }
    return n;
}

// The faulting pc, frame and stack pointers and (arm64) link register: a
// leaf function keeps its return address there, not in a frame.
void registersOf(void* context, uintptr_t& pc, uintptr_t& fp, uintptr_t& sp, uintptr_t& lr) {
    pc = fp = sp = lr = 0;
    if (!context) return;
    const ucontext_t* uc = static_cast<const ucontext_t*>(context);
    if (!uc->uc_mcontext) return;
#if defined(__x86_64__)
    pc = uc->uc_mcontext->__ss.__rip;
    fp = uc->uc_mcontext->__ss.__rbp;
    sp = uc->uc_mcontext->__ss.__rsp;
#elif defined(__aarch64__)
    pc = __darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    fp = __darwin_arm_thread_state64_get_fp(uc->uc_mcontext->__ss);
    lr = __darwin_arm_thread_state64_get_lr(uc->uc_mcontext->__ss);
    sp = __darwin_arm_thread_state64_get_sp(uc->uc_mcontext->__ss);
#endif
}

// A protection fault on a mapped page whose protection Wine narrowed (write
// watches, guard pages, its own bookkeeping): Wine resolves those and the
// code goes on, so they are not reported.
bool wineMayResolve(int sig, const siginfo_t* info) {
    if ((sig != SIGSEGV && sig != SIGBUS) || !info) return false;
    const uintptr_t target = reinterpret_cast<uintptr_t>(info->si_addr);
    if (target < 0x10000) return false;  // the null page
    uintptr_t address = 0, size = 0;
    vm_region_basic_info_data_64_t region;
    if (!regionAt(target, address, size, region)) return false;
    if (address > target) return false;  // unmapped: the region found is the next one
    return (region.protection & region.max_protection) != region.max_protection;
}

// The report: to the log file (with the history) and, shorter, to stderr.
__attribute__((noinline)) void writeReport(const Text& title, bool ours, const uintptr_t* frames, int frameCount, uintptr_t pc) {
    const bool wasOpen = logFileOpen();
    const int fd = logFileDescriptor();  // opening it writes the banner and history
    Text head;
    head.add(ours ? "==== WineMetalGL crash: " : "==== process crash, outside WineMetalGL's code: ").add(title.data).add(" (thread ");
    uint64_t tid = 0;
    pthread_threadid_np(nullptr, &tid);
    head.dec(static_cast<long long>(tid)).add(") ====\n");
    for (int out : {fd, STDERR_FILENO}) {
        if (out < 0) continue;
        head.write(out);
        if (pc) {
            Text line;
            line.add("at ");
            describe(line, pc);
            line.add("\n");
            line.write(out);
        }
        for (int i = 0; i < frameCount; ++i) {
            Text line;
            line.add("  #").dec(i).add(" ");
            describe(line, frames[i]);
            line.add("\n");
            line.write(out);
        }
    }
    if (fd >= 0) {
        if (wasOpen) {
            Text t;
            t.add("---- recent history ----\n").write(fd);
            logWriteHistory(fd);
        }
        Text t;
        t.add("==== end of crash report; the process's own handling follows ====\n").write(fd);
        Text where;
        where.add("winemetalgl:err: crash report and recent history in ").add(logFilePath()).add("\n").write(STDERR_FILENO);
    }
}

WMGL_HANDLER_SECTION void chain(int sig, siginfo_t* info, void* context) {
    const struct sigaction& previous = g_previous[sig];
    if (previous.sa_flags & SA_SIGINFO) {
        if (previous.sa_sigaction) previous.sa_sigaction(sig, info, context);
        return;
    }
    if (previous.sa_handler == SIG_IGN) return;
    if (previous.sa_handler == SIG_DFL || !previous.sa_handler) {
        // The default action: the faulting instruction runs again and kills
        // the process; a signal sent (abort, raise) is sent again.
        struct sigaction dfl = {};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(sig, &dfl, nullptr);
        if (!info || info->si_code == SI_USER || sig == SIGABRT) raise(sig);
        return;
    }
    previous.sa_handler(sig);
}

WMGL_HANDLER_SECTION void onSignal(int sig, siginfo_t* info, void* context) {
    uintptr_t pc, fp, sp, lr;
    registersOf(context, pc, fp, sp, lr);
    // Windows code: not WineMetalGL's, and the thread state may be the TEB's.
    // Wine's handler, next, sorts out GSBASE; nothing here may run first.
    if (!hostCode(pc)) {
        chain(sig, info, context);
        return;
    }
    const int savedErrno = errno;
    uint64_t thread = 0;
    pthread_threadid_np(nullptr, &thread);
    const Chained* outer = chainedFind(thread);
    uintptr_t frames[48];
    int frameCount = 0;
    if (lr) frames[frameCount++] = lr;
    // Cheap (a region lookup at most): Wine takes many faults of its own
    // (guest code, write watches), which pass through here too.
    frameCount += walkFrames(fp, sp, frames + frameCount, 48 - frameCount);
    if (frameCount > 1 && frames[0] == frames[1]) {  // not a leaf: its frame has the same return address
        for (int i = 1; i < frameCount; ++i) frames[i - 1] = frames[i];
        --frameCount;
    }
    // A return address in this handler: the fault is in the handling of a signal it passed on,
    // and the frames from there on are this handler's and that signal's, not this fault's.
    bool inHandling = false;
    for (int i = 0; i < frameCount; ++i) {
        if (inHandler(frames[i])) {
            frameCount = i;
            inHandling = true;
            break;
        }
    }
    const bool ours = crashIsOurs(pc, frames, frameCount) || (outer && outer->ours);
    const bool breakpoint = hitBreakpoint(sig, pc);
    // An abort or a breakpoint in host code is the process ending, wherever it comes from; a
    // fault only in WineMetalGL's code, or in the handling of a signal from host code.
    bool report;
    if (sig == SIGABRT)
        report = !g_exceptionReported.load();
    else if (breakpoint)
        report = true;
    else
        report = (ours || outer) && !wineMayResolve(sig, info);
    if (report && g_reports.fetch_add(1) < kMaxReports && !g_reporting.exchange(true)) {
        Text title;
        title.add(signalName(sig));
        if (breakpoint) title.add(" (breakpoint)");
        if (info) {
            title.add(" code ").dec(info->si_code);
            if (sig != SIGABRT && !breakpoint) title.add(" address ").hex(reinterpret_cast<uintptr_t>(info->si_addr));
        }
        if (outer) {
            title.add(", in the handling of ").add(signalName(outer->sig)).add(" at ");
            describe(title, outer->pc);
        } else if (inHandling) {
            title.add(", in the handling of an earlier signal");
        }
        writeReport(title, ours, frames, frameCount, pc);
        g_reporting.store(false);
    }
    Chained* passing = chainedClaim(thread, sig, pc, ours);
    errno = savedErrno;
    chain(sig, info, context);
    if (passing) passing->thread.store(0);
}

void onTerminate() {
    const char* what = "no exception";
    std::string text;
    if (std::exception_ptr current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& e) {
            text = std::string(typeid(e).name()) + ": " + e.what();
            what = text.c_str();
        } catch (...) {
            what = "an exception that is not a std::exception";
        }
    }
    crashReport("uncaught C++ exception (std::terminate)", what);
    if (g_previousTerminate) g_previousTerminate();
    std::abort();
}

}  // namespace

void registerCrashImage(const void* addressInImage) {
    Dl_info info;
    if (dladdr(addressInImage, &info) && info.dli_fbase) addRange(static_cast<const mach_header*>(info.dli_fbase));
}

bool crashIsOurs(uintptr_t pc, const uintptr_t* frames, int frameCount) {
    if (ours(pc)) return true;
    for (int i = 0; i < frameCount; ++i)
        if (ours(frames[i]) && !inHandler(frames[i])) return true;
    return false;
}

void crashReport(const char* title, const char* detail) {
    if (g_reports.fetch_add(1) >= kMaxReports || g_reporting.exchange(true)) return;
    void* raw[48];
    const int n = backtrace(raw, 48);
    uintptr_t frames[48];
    // The first frames are this function and its caller's handler.
    int count = 0;
    for (int i = 1; i < n; ++i) frames[count++] = reinterpret_cast<uintptr_t>(raw[i]);
    Text t;
    t.add(title);
    if (detail && *detail) t.add(": ").add(detail);
    writeReport(t, true, frames, count, 0);
    g_exceptionReported.store(true);
    g_reporting.store(false);
}

void installCrashHandlers() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (const char* v = std::getenv("WINEMETALGL_CRASH_HANDLER"); v && !std::strcmp(v, "0")) return;
        registerCrashImage(reinterpret_cast<const void*>(&installCrashHandlers));
        for (uint32_t i = 0, n = _dyld_image_count(); i < n; ++i) {
            const char* name = _dyld_get_image_name(i);
            if (name && strcasestr(name, "winemetalgl")) addRange(_dyld_get_image_header(i));
        }
        size_t cacheSize = 0;
        if (const void* cache = _dyld_get_shared_cache_range(&cacheSize)) {
            g_sharedCacheStart = reinterpret_cast<uintptr_t>(cache);
            g_sharedCacheEnd = g_sharedCacheStart + cacheSize;
        }
        _dyld_register_func_for_add_image(addHostImage);  // also called for the images loaded now
        logFilePath();  // chosen (and its directory made) now: the handler cannot
        struct sigaction action = {};
        action.sa_sigaction = onSignal;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&action.sa_mask);
        for (int sig : kSignals) sigaction(sig, &action, &g_previous[sig]);
        g_previousTerminate = std::set_terminate(onTerminate);
        WMGL_INFO(Crash, "crash handler installed (WINEMETALGL_CRASH_HANDLER=0 turns it off)");
    });
}

}  // namespace wmgl
