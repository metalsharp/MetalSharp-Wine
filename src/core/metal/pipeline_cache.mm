#include "core/metal/pipeline_cache.h"

#include <TargetConditionals.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <limits.h>
#include <mutex>
#include <cstdlib>
#include <cctype>
#include <iterator>
#include <optional>
#include <strings.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#if TARGET_OS_OSX
#include <crt_externs.h>
#endif

#import <objc/message.h>

#include "core/metal/device.h"
#include "core/program.h"
#include "core/shader/compiler.h"
#include "core/util/log.h"
#include "core/stats.h"

namespace wmgl {

namespace {

bool predictionEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("WINEMETALGL_PREDICT_PIPELINES");
        return !v || v[0] != '0';
    }();
    return enabled;
}

std::string fileSafe(const char* text) {
    std::string out;
    for (const char* c = text ? text : ""; *c; ++c)
        out += (std::isalnum(static_cast<unsigned char>(*c)) || *c == '.' || *c == '-' || *c == '_') ? *c : '_';
    return out;
}

// JVM hosts ("java") share one executable name across every Minecraft instance
// or Java program: append a hash of --gameDir (or the working directory) so
// instances do not overwrite or fill one shared archive.
std::string archiveProgramKey(bool& hasInstanceHash) {
    hasInstanceHash = false;
    std::string name = logProgramName();
    if (::strcasecmp(name.c_str(), "java") && ::strcasecmp(name.c_str(), "javaw") &&
        ::strcasecmp(name.c_str(), "java.exe") && ::strcasecmp(name.c_str(), "javaw.exe"))
        return name;
    const char* dir = nullptr;
#if TARGET_OS_OSX
    if (int* argc = _NSGetArgc(); argc && _NSGetArgv() && *_NSGetArgv()) {
        char** argv = *_NSGetArgv();
        for (int i = 1; i < *argc && argv[i]; ++i) {
            if (!std::strcmp(argv[i], "--")) break;
            if (!std::strcmp(argv[i], "--gameDir") && i + 1 < *argc && argv[i + 1] && argv[i + 1][0]) dir = argv[++i];
            else if (!std::strncmp(argv[i], "--gameDir=", 10) && argv[i][10]) dir = argv[i] + 10;
        }
    }
#endif
    char resolved[PATH_MAX];
    std::string scope;
    if (dir && ::realpath(dir, resolved)) scope = resolved;
    else if (dir && dir[0] == '/') scope = dir;
    else if (::realpath(".", resolved)) scope = dir ? std::string(resolved) + "/" + dir : std::string(resolved);
    if (scope.empty()) return name;
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : scope) hash = (hash ^ c) * 1099511628211ull;
    char hex[16];
    std::snprintf(hex, sizeof(hex), "-%012llx", static_cast<unsigned long long>(hash & 0xffffffffffffull));
    hasInstanceHash = true;
    return name + hex;
}

// A save's private folder in the cache folder (PipelineArchive::save).
constexpr char kSavePrefix[] = ".saving-";

// "<UUID>.metallib": the file Metal writes an archive to before it moves it
// into place, beside the file it was asked for.
bool isMetalTemporary(const std::string& name) {
    if (name.size() != 36 + 9 || name.compare(36, 9, ".metallib") != 0) return false;
    for (size_t i = 0; i < 36; ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? name[i] != '-' : !std::isxdigit(static_cast<unsigned char>(name[i]))) return false;
    }
    return true;
}

void removeSaveFolder(const std::string& folder) {
    if (DIR* d = ::opendir(folder.c_str())) {
        while (dirent* e = ::readdir(d))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) ::unlink((folder + "/" + e->d_name).c_str());
        ::closedir(d);
    }
    ::rmdir(folder.c_str());
}

// The render and compute pipelines of a program, compiled, in sharded Metal
// binary archives on disk: ~/Library/Caches/WineMetalGL/pipelines
// (WINEMETALGL_PIPELINE_CACHE names another directory; 0 turns it off), scoped
// per program instance, WineMetalGL build, GPU and macOS build (a compiled
// pipeline is only valid for those). A pipeline in a loaded shard is created
// without compiling.
//
// Each shard holds at most kMaxPipelinesPerShard pipelines and is never
// reopened for writing: Metal's MTLMetalScriptBuilderImpl::initFromData grows
// quadratically in the number of pipelines per archive on load, and
// re-serializing a loaded archive duplicates its pipeline scripts on disk and
// can crash in initFromData (issue #183). Loaded shards are read-only for any
// thread; new pipelines compiled in this run go to a fresh empty writing_
// archive on a serial queue and seal into a new shard file once full. A
// sealed shard is loaded in its turn, so a program linked again (or another
// share group) finds its pipelines rather than adding them once more.
//
// A shard is "s<N>" once sealed and "s<N>p" while it has fewer pipelines, as
// a run's last one stays. Processes with one cache take different numbers.
class PipelineArchive {
public:
    static PipelineArchive& get() {
        static PipelineArchive* archive = new PipelineArchive();  // never destroyed: queued work may run at exit
        return *archive;
    }

    // Starts reading the archive shards in the background.
    static void start() { get(); }

    // Creates the render pipeline from the archive, or compiles it and adds it.
    id<MTLRenderPipelineState> create(MTLRenderPipelineDescriptor* desc, NSError** error) {
        id<MTLDevice> device = Device::get().mtl();
        if (id<MTLRenderPipelineState> state = find(desc, loadedArchives())) {
            stats::count(&stats::Frame::pipelineArchiveHits);
            return state;
        }
        id<MTLRenderPipelineState> state = [device newRenderPipelineStateWithDescriptor:desc error:error];
        if (state) add(desc);
        return state;
    }

    // Creates the compute pipeline from the archive, or compiles it and adds it.
    id<MTLComputePipelineState> create(MTLComputePipelineDescriptor* desc, NSError** error) {
        id<MTLDevice> device = Device::get().mtl();
        if (id<MTLComputePipelineState> state = find(desc, loadedArchives())) {
            stats::count(&stats::Frame::pipelineArchiveHits);
            return state;
        }
        id<MTLComputePipelineState> state = [device newComputePipelineStateWithDescriptor:desc
                                                                                  options:MTLPipelineOptionNone
                                                                               reflection:nil
                                                                                    error:error];
        if (state) add(desc);
        return state;
    }

private:
    // The pipeline from one of the archives, or nil: it is not compiled.
    static id<MTLRenderPipelineState> find(MTLRenderPipelineDescriptor* desc, NSArray<id<MTLBinaryArchive>>* archives) {
        if (!archives) return nil;
        desc.binaryArchives = archives;
        id<MTLRenderPipelineState> state =
            [Device::get().mtl() newRenderPipelineStateWithDescriptor:desc
                                                              options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                           reflection:nil
                                                                error:nil];
        desc.binaryArchives = nil;
        return state;
    }
    static id<MTLComputePipelineState> find(MTLComputePipelineDescriptor* desc, NSArray<id<MTLBinaryArchive>>* archives) {
        if (!archives) return nil;
        desc.binaryArchives = archives;
        id<MTLComputePipelineState> state =
            [Device::get().mtl() newComputePipelineStateWithDescriptor:desc
                                                               options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                            reflection:nil
                                                                 error:nil];
        desc.binaryArchives = nil;
        return state;
    }

    NSArray<id<MTLBinaryArchive>>* loadedArchives() {
        if (!loadedReady_.load(std::memory_order_acquire)) {
            // Still reading (started when the context was made, usually before
            // the first draw): a short wait, then a compile, which Metal's own
            // shader cache often makes quick, rather than holding the draw.
            // One wait in all: a game's first frames make many pipelines.
            if (!waited_.exchange(true, std::memory_order_relaxed)) {
                std::unique_lock<std::mutex> lock(loadMutex_);
                loadDone_.wait_for(lock, std::chrono::milliseconds(50),
                                   [&] { return loadedReady_.load(std::memory_order_acquire); });
            }
        }
        if (!loadedReady_.load(std::memory_order_acquire)) return nil;
        std::lock_guard<std::mutex> lock(loadMutex_);
        return loaded_;
    }

    bool parseShardIndex(const std::string& name, int& index, bool* partial = nullptr) const {
        if (name.size() <= shardPrefix_.size() + shardSuffix_.size() ||
            name.compare(0, shardPrefix_.size(), shardPrefix_) != 0 ||
            name.compare(name.size() - shardSuffix_.size(), shardSuffix_.size(), shardSuffix_) != 0)
            return false;
        const char* start = name.c_str() + shardPrefix_.size();
        char* end = nullptr;
        const long value = std::isdigit(static_cast<unsigned char>(*start)) ? std::strtol(start, &end, 10) : -1;
        const bool part = value >= 0 && *end == 'p';
        if (part) ++end;
        if (end != name.c_str() + name.size() - shardSuffix_.size() || value < 0 || value > 999999999L) return false;
        index = static_cast<int>(value);
        if (partial) *partial = part;
        return true;
    }

    std::string shardPath(int index, bool partial) const {
        return dir_ + "/" + shardPrefix_ + std::to_string(index) + (partial ? "p" : "") + shardSuffix_;
    }

    PipelineArchive() {
#if TARGET_OS_SIMULATOR
        return;  // the simulator's Metal cannot write binary archives (it aborts)
#endif
        const char* v = std::getenv("WINEMETALGL_PIPELINE_CACHE");
        if (v && !std::strcmp(v, "0")) return;
        std::string dir;
        if (v && *v) dir = v;
        else if (const char* home = std::getenv("HOME")) dir = std::string(home) + "/Library/Caches/WineMetalGL/pipelines";
        else return;
        const bool defaultDir = !(v && *v);
        for (size_t at = 1; at <= dir.size(); ++at)
            if (at == dir.size() || dir[at] == '/') ::mkdir(dir.substr(0, at).c_str(), 0755);
        id<MTLDevice> device = Device::get().mtl();
        char build[64] = "";
        size_t size = sizeof(build);
        sysctlbyname("kern.osversion", build, &size, nullptr, 0);
#ifdef WMGL_VERSION
        const std::string version = fileSafe(WMGL_COMMIT[0] ? WMGL_COMMIT : WMGL_VERSION);
#else
        const std::string version = "dev";
#endif
        // Functions compiled with another math mode (program.mm) are kept apart.
        const char* math = std::getenv("WINEMETALGL_SAFE_MATH");
        const std::string mathSuffix = math && (math[0] == '0' || math[0] == '1') ? std::string("-math") + math[0] : "";
        bool hasInstanceHash = false;
        const std::string programKey = archiveProgramKey(hasInstanceHash);
        const std::string buildSuffix = "-" + fileSafe(build) + ".metallib";
        const std::string deviceBuildSuffix = "-" + fileSafe(device.name.UTF8String) + buildSuffix;
        const std::string legacyFileName = programKey + "-" + version + mathSuffix + deviceBuildSuffix;
        const std::string instancePrefix = hasInstanceHash ? programKey + "-" : std::string();
        shardPrefix_ = programKey + "-" + version + mathSuffix + "-s";
        shardSuffix_ = deviceBuildSuffix;
        dir_ = dir;
        queue_ = dispatch_queue_create_with_target("winemetalgl.pipeline-archive", DISPATCH_QUEUE_SERIAL,
                                                  dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        enabled_ = true;
        loadedReady_.store(false, std::memory_order_relaxed);
        // Read on a queue of its own (the archive queue may be saving).
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            @autoreleasepool {
                struct ShardFile {
                    int index;
                    std::string path;
                    off_t bytes;
                    bool partial;
                };
                std::vector<ShardFile> shards;
                size_t partials = 0;
                if (DIR* d = ::opendir(dir_.c_str())) {
                    while (dirent* e = ::readdir(d)) {
                        int index = -1;
                        bool partial = false;
                        if (!parseShardIndex(e->d_name, index, &partial)) continue;
                        const std::string full = dir_ + "/" + e->d_name;
                        struct stat st;
                        if (::stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
                            shards.push_back({index, full, st.st_size, partial});
                            partials += partial;
                        }
                    }
                    ::closedir(d);
                }
                // Runs that each add a few pipelines leave a partial shard each,
                // which would use up kMaxShards: past kMaxPartialShards the
                // smaller half goes, and this run puts those of its pipelines
                // it still needs together in one shard.
                if (partials > kMaxPartialShards) {
                    std::sort(shards.begin(), shards.end(), [](const ShardFile& a, const ShardFile& b) {
                        return a.partial != b.partial ? a.partial : a.bytes < b.bytes;
                    });
                    const auto kept = shards.begin() + static_cast<std::ptrdiff_t>(partials - kMaxPartialShards / 2);
                    for (auto shard = shards.begin(); shard != kept; ++shard) ::unlink(shard->path.c_str());
                    shards.erase(shards.begin(), kept);
                }
                std::sort(shards.begin(), shards.end(), [](const ShardFile& a, const ShardFile& b) { return a.index < b.index; });
                NSMutableArray<id<MTLBinaryArchive>>* loaded = [NSMutableArray arrayWithCapacity:shards.size()];
                off_t loadedBytes = 0;
                int maxIndex = -1;
                for (const ShardFile& shard : shards) {
                    if (shard.index > maxIndex) maxIndex = shard.index;
                    id<MTLBinaryArchive> archive = openFromDisk(shard.path);
                    if (!archive) {
                        ::unlink(shard.path.c_str());
                        continue;
                    }
                    ::utimes(shard.path.c_str(), nullptr);  // recently used: kept by maintainDirectory
                    [loaded addObject:archive];
                    loadedBytes += shard.bytes;
                }
                const int loadedCount = static_cast<int>(loaded.count);
                WMGL_INFO(Pipeline, "pipeline cache %s/%s*%s (%d shards, %.1f MB)", dir_.c_str(), shardPrefix_.c_str(),
                          shardSuffix_.c_str(), loadedCount, loadedBytes / 1048576.0);
                {
                    std::lock_guard<std::mutex> lock(loadMutex_);
                    loaded_ = loadedCount ? [loaded copy] : nil;
                    nextShard_ = maxIndex + 1;
                    shardCount_ = loadedCount;
                    totalBytes_ = loadedBytes;
                    full_ = loadedBytes > kMaxBytes || shardCount_ >= kMaxShards;
                    loadedReady_.store(true, std::memory_order_release);
                }
                loadDone_.notify_all();
                dispatch_async(queue_, ^{
                    if (!stopping_)
                        maintainDirectory(legacyFileName, buildSuffix, deviceBuildSuffix, instancePrefix, defaultDir);
                });
            }
        });
        // Saved at exit too (a short session ends before the delayed save),
        // without the additions still queued.
        std::atexit([] { get().finish(); });
    }

    // Loads one shard from disk (nil on error).
    id<MTLBinaryArchive> openFromDisk(const std::string& path) {
        MTLBinaryArchiveDescriptor* d = [MTLBinaryArchiveDescriptor new];
        d.url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
        NSError* error = nil;
        id<MTLBinaryArchive> archive = [Device::get().mtl() newBinaryArchiveWithDescriptor:d error:&error];
        if (!archive)
            WMGL_WARN(Pipeline, "pipeline cache %s unreadable (%s); removing shard", path.c_str(),
                      error.localizedDescription.UTF8String);
        return archive;
    }

    // Creates a fresh empty archive for new pipelines (never loads from disk).
    id<MTLBinaryArchive> openEmpty() {
        MTLBinaryArchiveDescriptor* d = [MTLBinaryArchiveDescriptor new];
        NSError* error = nil;
        return [Device::get().mtl() newBinaryArchiveWithDescriptor:d error:&error];
    }

    // Cleans stale temporary files and save folders (>1h: newer ones can be
    // another process's save under way), removes any legacy unsharded archive
    // of this instance, and in the default cache directory (or when
    // WINEMETALGL_PIPELINE_CACHE_MAX_MB is set) removes archives from previous
    // macOS builds, superseded WineMetalGL builds of this JVM instance on the
    // same GPU, and least recently used archives past kMaxDirectoryBytes.
    void maintainDirectory(const std::string& legacyFileName, const std::string& buildSuffix,
                           const std::string& deviceBuildSuffix, const std::string& instancePrefix, bool defaultDir) {
        DIR* d = ::opendir(dir_.c_str());
        if (!d) return;
        const char* envMb = std::getenv("WINEMETALGL_PIPELINE_CACHE_MAX_MB");
        const long long configuredMb = envMb ? std::atoll(envMb) : 0;
        const bool pruneArchives = defaultDir || configuredMb > 0;
        const time_t now = ::time(nullptr);
        struct File {
            std::string path;
            uint64_t bytes;
            time_t mtime;
        };
        std::vector<File> archives;
        uint64_t total = 0;
        while (dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            const std::string full = dir_ + "/" + name;
            struct stat st;
            if (::lstat(full.c_str(), &st) != 0) continue;
            const bool stale = now - st.st_mtimespec.tv_sec > 3600;
            if (S_ISDIR(st.st_mode) && name.rfind(kSavePrefix, 0) == 0) {
                if (stale) removeSaveFolder(full);
                continue;
            }
            if (!S_ISREG(st.st_mode)) continue;
            if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".tmp") == 0 &&
                name.find(".metallib.") != std::string::npos) {
                if (stale) ::unlink(full.c_str());
                continue;
            }
            // (Earlier versions save in this folder itself.)
            if (isMetalTemporary(name)) {
                if (pruneArchives && stale) ::unlink(full.c_str());
                continue;
            }
            if (name == legacyFileName) {
                ::unlink(full.c_str());
                continue;
            }
            if (!pruneArchives || name.size() <= 9 || name.compare(name.size() - 9, 9, ".metallib") != 0 ||
                std::count(name.begin(), name.end(), '-') < 3)
                continue;
            int shardIndex = -1;
            if (parseShardIndex(name, shardIndex)) {
                total += static_cast<uint64_t>(st.st_size);
                continue;
            }
            const bool staleOsBuild = name.size() <= buildSuffix.size() ||
                                      name.compare(name.size() - buildSuffix.size(), buildSuffix.size(), buildSuffix) != 0;
            const bool sameDevice =
                name.size() > deviceBuildSuffix.size() &&
                name.compare(name.size() - deviceBuildSuffix.size(), deviceBuildSuffix.size(), deviceBuildSuffix) == 0;
            const bool superseded = sameDevice && !instancePrefix.empty() && name.rfind(instancePrefix, 0) == 0;
            if (staleOsBuild || superseded) {
                ::unlink(full.c_str());
                continue;
            }
            const uint64_t bytes = static_cast<uint64_t>(st.st_size);
            total += bytes;
            archives.push_back({full, bytes, st.st_mtimespec.tv_sec});
        }
        ::closedir(d);

        const uint64_t maxBytes = configuredMb > 0 ? (static_cast<uint64_t>(configuredMb) << 20) : kMaxDirectoryBytes;
        if (!pruneArchives || total <= maxBytes) return;
        const uint64_t keepBytes = maxBytes - (maxBytes >> 2);
        std::sort(archives.begin(), archives.end(), [](const File& a, const File& b) { return a.mtime < b.mtime; });
        for (const File& file : archives) {
            if (total <= keepBytes) break;
            if (::unlink(file.path.c_str()) == 0) total -= file.bytes;
        }
    }

    void finish() {
        if (!enabled_) return;
        {
            std::lock_guard<std::mutex> lock(loadMutex_);
            stopping_ = true;
        }
        // The process does not wait for an archive still being read: nothing
        // was added to it yet.
        loadDone_.notify_all();
        if (!loadedReady_.load(std::memory_order_acquire)) return;
        // The last chance for this session's pipelines: a few tries (see save()).
        dispatch_sync(queue_, ^{
            for (int attempt = 0; attempt < 3 && unsaved_ && !save(attempt == 2); ++attempt) usleep(200000);
        });
    }

    // `held`: whether one of the archives has the pipeline already.
    void addFunctions(BOOL (^op)(id<MTLBinaryArchive>, NSError**), BOOL (^held)(NSArray<id<MTLBinaryArchive>>*)) {
        if (full_ || !enabled_) return;
        dispatch_async(queue_, ^{
            if (stopping_) return;
            @autoreleasepool {
                if (!loadedReady_.load(std::memory_order_acquire)) {
                    std::unique_lock<std::mutex> lock(loadMutex_);
                    loadDone_.wait(lock, [&] { return stopping_ || loadedReady_.load(std::memory_order_acquire); });
                }
                if (stopping_ || full_) return;
                // A full shard Metal has not managed to save yet: no more go in
                // than load well (they are archived in a later run).
                if (writing_ && writingCount_ >= kMaxPipelinesUnsealed) return;
                if (!writing_) {
                    writing_ = openEmpty();
                    if (!writing_) return;
                    writingPath_.clear();
                    writingCount_ = 0;
                    writingSavedBytes_ = 0;
                }
                // Added since it was compiled, for a program linked again or
                // another share group: once is enough.
                {
                    NSArray<id<MTLBinaryArchive>>* archives = loadedArchives();
                    if (held(archives ? [archives arrayByAddingObject:writing_] : @[ writing_ ])) return;
                }
                NSError* error = nil;
                const uint64_t start = stats::nowNanos();
                const BOOL added = op(writing_, &error);
                stats::g_predictNanos.fetch_add(stats::nowNanos() - start, std::memory_order_relaxed);
                if (added) {
                    ++unsaved_;
                    ++writingCount_;
                    stats::g_pipelinesArchived.fetch_add(1, std::memory_order_relaxed);
                } else {
                    WMGL_INFO(Pipeline, "pipeline cache: not added (%s)", error.localizedDescription.UTF8String);
                }
                if (writingCount_ >= kMaxPipelinesPerShard && !failures_) {
                    save();
                } else if (!saveScheduled_ && unsaved_) {
                    saveScheduled_ = true;
                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), queue_, ^{ save(); });
                }
            }
        });
    }

    void add(MTLRenderPipelineDescriptor* desc) {
        addFunctions(^BOOL(id<MTLBinaryArchive> archive, NSError** error) {
            return [archive addRenderPipelineFunctionsWithDescriptor:desc error:error];
        }, ^BOOL(NSArray<id<MTLBinaryArchive>>* archives) {
            return find(desc, archives) != nil;
        });
    }

    void add(MTLComputePipelineDescriptor* desc) {
        addFunctions(^BOOL(id<MTLBinaryArchive> archive, NSError** error) {
            return [archive addComputePipelineFunctionsWithDescriptor:desc error:error];
        }, ^BOOL(NSArray<id<MTLBinaryArchive>>* archives) {
            return find(desc, archives) != nil;
        });
    }

    // Moves a saved archive into place as the current shard, and keeps its path
    // in writingPath_: over this shard's earlier save, or under a number that
    // no other process with this cache has taken since the shards were read.
    bool place(const std::string& temporary, bool partial) {
        if (partial && !writingPath_.empty()) return ::rename(temporary.c_str(), writingPath_.c_str()) == 0;
        for (;; ++nextShard_) {
            const std::string path = shardPath(nextShard_, partial);
            if (::renamex_np(temporary.c_str(), path.c_str(), RENAME_EXCL) != 0) {
                if (errno == EEXIST) continue;
                // (A file system without exclusive renames.)
                if (errno != ENOTSUP && errno != EINVAL) return false;
                if (::access(path.c_str(), F_OK) == 0) continue;
                if (::rename(temporary.c_str(), path.c_str()) != 0) return false;
            }
            if (writingPath_.empty()) ++shardCount_;
            else ::unlink(writingPath_.c_str());  // its partial shard
            writingPath_ = path;
            return true;
        }
    }

    // On queue_: writes the current shard (to a temporary file renamed into
    // place, so a reader never sees half of it). Metal's archiver fails now
    // and then while the process compiles other pipelines ("cannot pack ...
    // gpuarchiver", a different pipeline each time in DOOM (2016)); the same
    // shard saves on a later try, which comes a few seconds on. `last`: no try
    // follows (a failure is a warning). False on failure.
    //
    // The temporary file is in a folder of this save's own. Metal writes
    // <UUID>.metallib beside the file it is asked for and moves it into place
    // on a thread of its own; when that move fails, it retains the move's
    // error after that thread's autorelease pool has freed it, and the process
    // crashes (issue #163; seen on macOS 26.2 to 27.3). Nothing else touches
    // the folder, so another process cleaning the cache cannot make it fail.
    bool save(bool last = false) {
        @autoreleasepool {
            saveScheduled_ = false;
            if (!writing_ || !unsaved_) return true;
            std::string folder = dir_ + "/" + kSavePrefix + std::to_string(getpid()) + "-XXXXXX";
            if (!::mkdtemp(folder.data())) {
                WMGL_WARN(Pipeline, "pipeline cache: %d new pipelines not saved (no folder in %s: %s)", unsaved_, dir_.c_str(),
                          std::strerror(errno));
                unsaved_ = 0;  // (still in writing_, for the save after the next new pipelines)
                if (writingCount_ >= kMaxPipelinesUnsealed) writing_ = nil;
                return false;
            }
            const std::string temporary = folder + "/archive.metallib";
            NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:temporary.c_str()]];
            NSError* error = nil;
            const bool sealed = writingCount_ >= kMaxPipelinesPerShard;
            const bool saved = [writing_ serializeToURL:url error:&error] && place(temporary, !sealed);
            removeSaveFolder(folder);
            bool done = saved;
            if (saved) {
                WMGL_INFO(Pipeline, "pipeline cache: saved %d new pipelines to shard %d", unsaved_, nextShard_);
                struct stat st;
                const off_t newSize = ::stat(writingPath_.c_str(), &st) == 0 ? st.st_size : 0;
                totalBytes_ += newSize - writingSavedBytes_;
                writingSavedBytes_ = newSize;
            } else {
                // Metal had none of the additions to write (they were in the
                // archive already): nothing is lost, and trying again finds the same.
                const char* reason = error.localizedDescription.UTF8String;
                if (reason && std::strstr(reason, "Nothing to serialize")) {
                    done = true;
                } else if (last) {
                    WMGL_WARN(Pipeline, "pipeline cache: %d new pipelines not saved (%s)", unsaved_, reason ? reason : "");
                    return false;
                } else if (++failures_ > 3) {
                    // Each try runs Metal's archiver over the current shard: 3, 6,
                    // then 12 s apart, then not again until new pipelines come.
                    WMGL_INFO(Pipeline, "pipeline cache: not saved after %d tries (%s); saving again with the next new pipelines",
                              failures_ - 1, reason ? reason : "");
                    unsaved_ = 0;  // (still in writing_ for that save, unless that is as large as it gets)
                    failures_ = 0;
                    if (writingCount_ >= kMaxPipelinesUnsealed) writing_ = nil;
                    return false;
                } else {
                    WMGL_INFO(Pipeline, "pipeline cache: not saved, trying again (%s)", reason ? reason : "");
                    if (!stopping_ && !saveScheduled_) {
                        saveScheduled_ = true;
                        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t{3} << (failures_ - 1)) * NSEC_PER_SEC), queue_,
                                       ^{ save(); });
                    }
                    return false;
                }
            }
            unsaved_ = 0;
            failures_ = 0;
            if (sealed || totalBytes_ > kMaxBytes) {
                if (saved) {
                    if (id<MTLBinaryArchive> archive = openFromDisk(writingPath_)) {
                        std::lock_guard<std::mutex> lock(loadMutex_);
                        loaded_ = loaded_ ? [loaded_ arrayByAddingObject:archive] : @[ archive ];
                    }
                }
                writing_ = nil;
                if (totalBytes_ > kMaxBytes || shardCount_ >= kMaxShards) {
                    full_ = true;
                    WMGL_INFO(Pipeline, "pipeline cache %s is full", dir_.c_str());
                }
            }
            return done;
        }
    }

    // Each shard caps at kMaxPipelinesPerShard pipelines so Metal's archive
    // loader stays linear in memory and startup time (issue #183). Past
    // kMaxBytes or kMaxShards a program takes no more pipelines; past
    // kMaxDirectoryBytes the directory drops the least recently used archives
    // down to 75% (768 MB).
    static constexpr int kMaxPipelinesPerShard = 32;
    static constexpr int kMaxPipelinesUnsealed = 4 * kMaxPipelinesPerShard;  // while its saves fail
    static constexpr int kMaxShards = 128;
    static constexpr size_t kMaxPartialShards = 16;
    static constexpr off_t kMaxBytes = off_t(256) << 20;
    static constexpr uint64_t kMaxDirectoryBytes = uint64_t(1024) << 20;
    std::string dir_, shardPrefix_, shardSuffix_;
    bool enabled_ = false;
    NSArray<id<MTLBinaryArchive>>* loaded_ = nil;  // under loadMutex_ (the archives: read only, any thread)
    std::atomic<bool> loadedReady_{true};          // false while a read is under way
    std::atomic<bool> waited_{false};              // a draw has waited for that read
    std::mutex loadMutex_;
    std::condition_variable loadDone_;
    id<MTLBinaryArchive> writing_ = nil;  // queue_ only (always a fresh archive)
    std::string writingPath_;             // queue_ only: its file, empty before its first save
    int nextShard_ = 0;                   // queue_ only (after loadedReady_)
    int shardCount_ = 0;                  // queue_ only (after loadedReady_)
    int writingCount_ = 0;                // queue_ only
    off_t totalBytes_ = 0;                // queue_ only (after loadedReady_)
    off_t writingSavedBytes_ = 0;         // queue_ only
    dispatch_queue_t queue_ = nil;
    std::atomic<bool> full_{false}, stopping_{false};
    int unsaved_ = 0;             // queue_ only
    int failures_ = 0;            // queue_ only: saves that failed since the last success
    bool saveScheduled_ = false;  // queue_ only
};

}  // namespace

void startPipelineArchive() { PipelineArchive::start(); }

id<MTLComputePipelineState> createComputePipeline(MTLComputePipelineDescriptor* desc, NSError** error) {
    return PipelineArchive::get().create(desc, error);
}

namespace {

// The interface a pipeline's render state depends on in a program: its
// vertex inputs (location, kind, attribute) and fragment outputs. Programs
// with the same one take the same states. Empty for programs whose
// pipelines depend on more (geometry and tessellation stages, captures,
// clip and cull distances, sample masks, layers and viewports).
std::string interfaceSignature(LinkedProgram& program) {
    if (program.pipeline || !program.hasStage(shader::Stage::Vertex) || !program.hasStage(shader::Stage::Fragment) ||
        program.hasStage(shader::Stage::Geometry) || program.hasStage(shader::Stage::TessControl) ||
        program.hasStage(shader::Stage::TessEval) || program.link.geometry.active || program.link.xfbVertexCapture ||
        program.cullDistances() || program.writesLayerOrViewport() || program.writesSampleMask())
        return {};
    std::string signature = "v";
    for (const shader::StageOutput::VertexInput& in : program.stage(shader::Stage::Vertex).vertexInputs)
        signature += std::to_string(in.location) + in.kind + std::to_string(in.source()) + "." + std::to_string(in.part) + ",";
    signature += "f";
    for (const shader::StageOutput::FragOutput& out : program.stage(shader::Stage::Fragment).fragOutputs)
        signature += std::to_string(out.location) + ":" + std::to_string(out.index) + out.kind + ",";
    return signature;
}

// Whether a draw's pipeline key is a plain render state that suits any
// program of the same interface (no program- or texture-specific variant).
bool predictableState(const PipelineKey& key) {
    return key.rasterization && !key.geometryPass && !key.tessellation && !key.borders[0] && !key.borders[1] &&
           !key.sampleMask && !key.logicOp && !key.ignoreSampleMask && !key.cull && !key.topologyClass &&
           !key.countFragments && !key.vertexOrder;
}

constexpr size_t kMaxStates = 4096, kStatesPerSignature = 96, kMaxPredicted = 12000;

dispatch_queue_t predictionQueue(size_t index) {
    // Two serial queues: a few compiles at a time, beside the game's threads.
    static dispatch_queue_t queues[2] = {
        dispatch_queue_create_with_target("winemetalgl.predict.0", DISPATCH_QUEUE_SERIAL,
                                          dispatch_get_global_queue(QOS_CLASS_UTILITY, 0)),
        dispatch_queue_create_with_target("winemetalgl.predict.1", DISPATCH_QUEUE_SERIAL,
                                          dispatch_get_global_queue(QOS_CLASS_UTILITY, 0)),
    };
    return queues[index & 1];
}

}  // namespace

PipelineCache::PipelineCache() : predictions_(dispatch_group_create()) {}

PipelineCache::~PipelineCache() {
    closing_ = true;
    dispatch_group_wait(predictions_, DISPATCH_TIME_FOREVER);
}

template <class K>
size_t PipelineCache::Hash<K>::operator()(const K& k) const {
    // Eight key bytes a step (keys are hundreds of bytes, hashed per draw).
    const auto* bytes = reinterpret_cast<const uint8_t*>(&k);
    uint64_t hash = 1469598103934665603ull ^ sizeof(K);
    size_t i = 0;
    for (; i + 8 <= sizeof(K); i += 8) {
        uint64_t word;
        std::memcpy(&word, bytes + i, 8);
        hash = (hash ^ word) * 0x9e3779b97f4a7c15ull;
        hash ^= hash >> 29;
    }
    for (; i < sizeof(K); ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
    return static_cast<size_t>(hash ^ (hash >> 32));
}

id<MTLRenderPipelineState> PipelineCache::render(const PipelineKey& key, LinkedProgram& program) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = render_.find(key);
        if (it != render_.end()) return it->second;
    }
    return build(key, program, false);
}

id<MTLRenderPipelineState> PipelineCache::build(const PipelineKey& key, LinkedProgram& program, bool predicted) {
    if (!Device::get().caps().emptyPipelines && !key.depthFormat && !key.stencilFormat &&
        std::none_of(std::begin(key.colorFormats), std::end(key.colorFormats), [](auto format) { return format != 0; })) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true)) WMGL_WARN(Pipeline, "this GPU draws nothing into a framebuffer with no attachments");
        return nil;
    }
    std::promise<id<MTLRenderPipelineState>> promise;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = render_.find(key);
        if (it != render_.end()) return it->second;
        auto building = building_.find(key);
        if (building != building_.end()) {
            // Another thread (a prediction) is creating it: wait for that.
            if (predicted) return nil;
            Future future = building->second;
            lock.unlock();
            stats::count(&stats::Frame::pipelineWaits);
            stats::Timer timer(&stats::Frame::pipelineNanos);
            if (id<MTLRenderPipelineState> state = future.get()) return state;
            lock.lock();
            it = render_.find(key);
            if (it != render_.end()) return it->second;
        }
        building_[key] = promise.get_future().share();
    }
    id<MTLRenderPipelineState> state = nil;
    @autoreleasepool {
        std::optional<stats::Timer> timer;
        if (!predicted) {
            stats::count(&stats::Frame::pipelineMisses);
            timer.emplace(&stats::Frame::pipelineNanos);
        }
        NSError* error = nil;
        MTLRenderPipelineDescriptor* desc = describe(key, program);
        if (desc && key.geometryPass == 7) {
            // GL_EXT_mesh_shader: the task stage as the object function, the
            // mesh stage as the mesh function.
            const shader::LinkResult::MeshLayout& layout = program.link.mesh;
            MTLMeshRenderPipelineDescriptor* mesh = [MTLMeshRenderPipelineDescriptor new];
            const bool task = program.hasStage(shader::Stage::Task);
            // Without a task stage, the driver's object function may launch
            // the mesh work groups (shader::meshLaunched).
            const bool launched = !task && (key.meshStatistics & 8);
            const unsigned meshCounters = ((key.meshStatistics & 2) ? shader::kMeshCountInvocations : 0u) |
                                          ((key.meshStatistics & 4) ? shader::kMeshCountPrimitives : 0u) |
                                          (launched ? shader::kMeshLaunched : 0u);
            mesh.meshFunction = program.meshStageFunction(shader::Stage::Mesh, key.borders[0], meshCounters);
            mesh.objectFunction = task ? program.meshStageFunction(shader::Stage::Task, static_cast<uint16_t>(key.vertexSignFlip),
                                                                   (key.meshStatistics & 1) ? shader::kMeshCountInvocations : 0u)
                                  : launched ? meshLauncherFunction()
                                             : nil;
            if (mesh.meshFunction && ((!task && !launched) || mesh.objectFunction)) {
                mesh.fragmentFunction = desc.fragmentFunction;
                auto threads = [](const uint32_t* size) {
                    return std::max<NSUInteger>(1, NSUInteger{size[0]} * NSUInteger{size[1]} * NSUInteger{size[2]});
                };
                mesh.maxTotalThreadsPerMeshThreadgroup = threads(layout.meshLocalSize);
                if (task) {
                    mesh.maxTotalThreadsPerObjectThreadgroup = threads(layout.taskLocalSize);
                    mesh.payloadMemoryLength = std::max<NSUInteger>(16, (layout.payloadSize + 15) & ~NSUInteger{15});
                    mesh.maxTotalThreadgroupsPerMeshGrid = Device::get().caps().meshGridThreadgroups;
                } else if (launched) {
                    mesh.maxTotalThreadsPerObjectThreadgroup = 1;
                    mesh.payloadMemoryLength = shader::kMeshLaunchPayloadBytes;
                    mesh.maxTotalThreadgroupsPerMeshGrid = Device::get().caps().meshGridThreadgroups;
                }
                mesh.rasterSampleCount = desc.rasterSampleCount;
                mesh.alphaToCoverageEnabled = desc.alphaToCoverageEnabled;
                mesh.alphaToOneEnabled = desc.alphaToOneEnabled;
                mesh.rasterizationEnabled = desc.rasterizationEnabled;
                for (NSUInteger i = 0; i < 8; ++i) mesh.colorAttachments[i] = [desc.colorAttachments[i] copy];
                mesh.depthAttachmentPixelFormat = desc.depthAttachmentPixelFormat;
                mesh.stencilAttachmentPixelFormat = desc.stencilAttachmentPixelFormat;
                state = [Device::get().mtl() newRenderPipelineStateWithMeshDescriptor:mesh
                                                                               options:MTLPipelineOptionNone
                                                                            reflection:nil
                                                                                 error:&error];
            } else {
                desc = nil;  // (the function's compile error was reported)
            }
        } else if (desc && key.geometryPass >= 5) {
            // The geometry shader as a mesh function (shader/geometry_mesh.h)
            // in place of the pass-through vertex function, the rest as
            // described for the draw.
            // A mesh too large for Metal is tried again with fewer input
            // primitives to a threadgroup.
            bool function = false;
            for (;;) {
                uint32_t threads = 1;
                MTLMeshRenderPipelineDescriptor* mesh = [MTLMeshRenderPipelineDescriptor new];
                mesh.meshFunction = program.geometryMesh(key, &threads);
                function = mesh.meshFunction != nil;
                if (!function) break;
                mesh.fragmentFunction = desc.fragmentFunction;
                mesh.maxTotalThreadsPerMeshThreadgroup = threads;
                mesh.rasterSampleCount = desc.rasterSampleCount;
                mesh.alphaToCoverageEnabled = desc.alphaToCoverageEnabled;
                mesh.alphaToOneEnabled = desc.alphaToOneEnabled;
                mesh.rasterizationEnabled = YES;
                for (NSUInteger i = 0; i < 8; ++i) mesh.colorAttachments[i] = [desc.colorAttachments[i] copy];
                mesh.depthAttachmentPixelFormat = desc.depthAttachmentPixelFormat;
                mesh.stencilAttachmentPixelFormat = desc.stencilAttachmentPixelFormat;
                error = nil;
                state = [Device::get().mtl() newRenderPipelineStateWithMeshDescriptor:mesh
                                                                               options:MTLPipelineOptionNone
                                                                            reflection:nil
                                                                                 error:&error];
                if (state || ![error.localizedDescription containsString:@"mesh size"] || !program.shrinkGeometryMesh(threads)) break;
            }
            if (!function) desc = nil;  // (no function: no error to report)
        } else
        state = desc ? PipelineArchive::get().create(desc, &error) : nil;
        if (desc && !state && !predicted) WMGL_ERR(Pipeline, "render pipeline creation failed: %s", error.localizedDescription.UTF8String);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // A failed guess is not kept: the draw that needs the key (if one
        // does) tries again and reports its error.
        if (state || !predicted) render_.emplace(key, state);
        building_.erase(key);
    }
    promise.set_value(state);
    if (state && !predicted) learn(key, program);
    if (state && predicted) stats::g_pipelinesPredicted.fetch_add(1, std::memory_order_relaxed);
    return state;
}

MTLRenderPipelineDescriptor* PipelineCache::describe(const PipelineKey& key, LinkedProgram& program) {
    const bool pointSizeAllowed = key.topologyClass == MTLPrimitiveTopologyClassUnspecified ||
                                  key.topologyClass == MTLPrimitiveTopologyClassPoint;
    // geometryPass 2 to 4: the geometry emulation's kernel, its input
    // expansion and its strips' provoking vertex rotation as vertex
    // functions with rasterization off (drawGeometry).
    static id<MTLFunction> expandVertex = [Device::get().utilityLibrary() newFunctionWithName:@"wmgl_gs_expand_vertex"];
    static id<MTLFunction> rotateVertex =
        [Device::get().utilityLibrary() newFunctionWithName:@"wmgl_strips_provoking_last_vertex"];
    id<MTLFunction> vertex = key.geometryPass == 7 ? nil  // GL_EXT_mesh_shader: no vertex function
                             : key.geometryPass == 2 ? program.geometryKernelVertex(key.borders[0])
                             : key.geometryPass == 3 ? expandVertex
                             : key.geometryPass == 4 ? rotateVertex
                             : key.tessellation ? program.postTessellationVertex(key.tessellation & 2, key.borders[0])
                             : key.vertexSignFlip && !key.geometryPass
                                 ? program.vertexWithSignFlip(key.rasterization, pointSizeAllowed, key.borders[0], key.vertexSignFlip)
                             : key.borders[0] && !key.geometryPass
                                 ? program.vertexWithBorders(key.rasterization, pointSizeAllowed, key.borders[0])
                             : !key.rasterization ? program.vertexNoRaster()
                             : !pointSizeAllowed  ? program.vertexWithoutPointSize(key.geometryPass)
                             : key.geometryPass   ? program.geometryPassthrough()
                                                  : program.function(shader::Stage::Vertex);
    id<MTLFunction> fragment =
        key.sampleMask || key.logicOp || key.sampleShading || key.ignoreSampleMask || key.cull || key.borders[1] ||
                key.countFragments || key.vertexOrder
            ? program.fragmentVariant(key.sampleMask, key.logicOp, key.colorFormats, key.sampleShading, key.ignoreSampleMask,
                                      key.cull, key.borders[1], key.countFragments, key.vertexOrder)
            : program.function(shader::Stage::Fragment);
    // (GL_EXT_mesh_shader pipelines have no vertex function: render() takes
    // the rest from the description.)
    if (!vertex && key.geometryPass != 7) return nil;
    MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
    desc.vertexFunction = vertex;
    desc.fragmentFunction = key.rasterization ? fragment : nil;
    if (fragment && key.rasterization && !key.alphaToCoverage && !key.countFragments && !key.sampleMask &&
        std::all_of(std::begin(key.colorFormats), std::end(key.colorFormats), [](uint16_t f) { return f == 0; })) {
        // Depth-only pass (Foundation's shadow maps, issue #12): no fragment
        // shading for a fragment stage that can change nothing there
        // (WINEMETALGL_DEPTH_ONLY_FRAGMENT=1 keeps it).
        static const bool enabled = [] {
            const char* v = std::getenv("WINEMETALGL_DEPTH_ONLY_FRAGMENT");
            return !v || v[0] != '1';
        }();
        if (program.fragmentDepthOnlyRemovable.load() < 0) {
            const shader::StageOutput& fs = program.stage(shader::Stage::Fragment);
            bool writes = fs.discards || !program.link.images.empty() || !program.link.atomicBuffers.empty();
            for (const shader::StageOutput::StorageArg& arg : fs.storageArgs) writes |= arg.writes || arg.counterBinding >= 0;
            const std::string& m = fs.msl;
            writes |= m.find("[[depth(") != std::string::npos || m.find("[[stencil]]") != std::string::npos || m.find("[[sample_mask]]") != std::string::npos ||
                      m.find("atomic") != std::string::npos || m.find("access::write") != std::string::npos ||
                      m.find("access::read_write") != std::string::npos || m.find("discard_fragment") != std::string::npos;
            program.fragmentDepthOnlyRemovable.store(writes ? 0 : 1);
        }
        if (enabled && program.fragmentDepthOnlyRemovable.load() == 1) {
            desc.fragmentFunction = nil;
            // Nothing reads the other outputs either: a vertex function that
            // writes only the position, for depth textures never drawn with
            // colour (DrawState sets positionOnly; WINEMETALGL_POSITION_ONLY=0 keeps it).
            static const bool positionOnly = [] {
                const char* v = std::getenv("WINEMETALGL_POSITION_ONLY");
                return !v || v[0] != '0';
            }();
            if (positionOnly && key.positionOnly && !key.borders[0] && !key.geometryPass) {
                id<MTLFunction> reduced = key.tessellation
                                              ? program.postTessellationVertex(key.tessellation & 2, 0, true)
                                              : key.vertexSignFlip
                                                  ? program.vertexWithSignFlip(true, pointSizeAllowed, 0, key.vertexSignFlip, true)
                                                  : program.positionOnlyVertex(pointSizeAllowed);
                if (reduced) {
                    desc.vertexFunction = reduced;
                    stats::count(&stats::Frame::positionOnlyPipelines);
                }
            }
        }
    }
    MTLVertexDescriptor* vd = [MTLVertexDescriptor vertexDescriptor];
    for (uint32_t i = 0; i < std::size(key.attributes); ++i) {
        if (!key.attributes[i].format) continue;
        vd.attributes[i].format = static_cast<MTLVertexFormat>(key.attributes[i].format);
        vd.attributes[i].offset = key.attributes[i].offset;
        vd.attributes[i].bufferIndex = shader::kSlotFirstVertexBuffer + key.attributes[i].layout;
    }
    for (uint32_t l = 0; l < key.layoutCount; ++l) {
        MTLVertexBufferLayoutDescriptor* layout = vd.layouts[shader::kSlotFirstVertexBuffer + l];
        layout.stride = key.layouts[l].stride;
        layout.stepFunction = static_cast<MTLVertexStepFunction>(key.layouts[l].stepFunction);
        layout.stepRate = key.layouts[l].stepFunction == MTLVertexStepFunctionConstant ? 0 : key.layouts[l].stepRate;
    }
    // (A mesh function that runs the vertex stage fetches the attributes
    // itself, from layouts Metal's vertex fetch need not accept.)
    if (key.geometryPass != 6) desc.vertexDescriptor = vd;
    desc.rasterSampleCount = key.sampleCount ? key.sampleCount : 1;
    desc.alphaToCoverageEnabled = key.alphaToCoverage;
    desc.alphaToOneEnabled = key.alphaToOne;
    desc.rasterizationEnabled = key.rasterization;
    desc.inputPrimitiveTopology = static_cast<MTLPrimitiveTopologyClass>(key.topologyClass);
    if (key.tessellation) {
        desc.tessellationPartitionMode = static_cast<MTLTessellationPartitionMode>((key.tessellation >> 2) & 3);
        desc.tessellationOutputWindingOrder = key.tessellation & 16 ? MTLWindingClockwise : MTLWindingCounterClockwise;
        desc.tessellationFactorFormat = MTLTessellationFactorFormatHalf;
        desc.tessellationFactorStepFunction = MTLTessellationFactorStepFunctionPerPatch;
        desc.tessellationControlPointIndexType = MTLTessellationControlPointIndexTypeNone;
        desc.maxTessellationFactor = 64;  // GL_MAX_TESS_GEN_LEVEL
    }
    for (int i = 0; i < 8; ++i) {
        desc.colorAttachments[i].pixelFormat = static_cast<MTLPixelFormat>(key.colorFormats[i]);
        if (!key.colorFormats[i]) continue;
        const auto& b = key.blend[i];
        desc.colorAttachments[i].writeMask = b.writeMask;
        desc.colorAttachments[i].blendingEnabled = b.enabled;
        desc.colorAttachments[i].sourceRGBBlendFactor = static_cast<MTLBlendFactor>(b.srcRGB);
        desc.colorAttachments[i].destinationRGBBlendFactor = static_cast<MTLBlendFactor>(b.dstRGB);
        desc.colorAttachments[i].sourceAlphaBlendFactor = static_cast<MTLBlendFactor>(b.srcAlpha);
        desc.colorAttachments[i].destinationAlphaBlendFactor = static_cast<MTLBlendFactor>(b.dstAlpha);
        desc.colorAttachments[i].rgbBlendOperation = static_cast<MTLBlendOperation>(b.opRGB);
        desc.colorAttachments[i].alphaBlendOperation = static_cast<MTLBlendOperation>(b.opAlpha);
    }
    desc.depthAttachmentPixelFormat = static_cast<MTLPixelFormat>(key.depthFormat);
    desc.stencilAttachmentPixelFormat = static_cast<MTLPixelFormat>(key.stencilFormat);
    return desc;
}

void PipelineCache::learn(const PipelineKey& key, LinkedProgram& program) {
    if (!predictionEnabled() || !predictableState(key)) return;
    const std::string signature = interfaceSignature(program);
    if (signature.empty()) return;
    PipelineKey state = key;
    state.programId = 0;
    std::vector<std::pair<PipelineKey, std::shared_ptr<LinkedProgram>>> work;
    {
        std::lock_guard<std::mutex> lock(predictMutex_);
        if (states_.size() >= kMaxStates || !states_.insert(state).second) return;
        std::vector<PipelineKey>& states = statesBySignature_[signature];
        if (states.size() >= kStatesPerSignature) return;
        states.push_back(state);
        auto programs = programsBySignature_.find(signature);
        if (programs == programsBySignature_.end()) return;
        std::vector<std::weak_ptr<LinkedProgram>>& list = programs->second;
        for (size_t i = 0; i < list.size();) {
            std::shared_ptr<LinkedProgram> target = list[i].lock();
            if (!target) {
                list[i] = list.back();
                list.pop_back();
                continue;
            }
            if (target->uid != program.uid) {
                PipelineKey k = state;
                k.programId = target->uid;
                work.emplace_back(k, std::move(target));
            }
            ++i;
        }
    }
    for (auto& [k, target] : work) predict(k, target);
}

void PipelineCache::linked(const std::shared_ptr<LinkedProgram>& program) {
    if (!predictionEnabled() || !program) return;
    const std::string signature = interfaceSignature(*program);
    if (signature.empty()) return;
    std::vector<PipelineKey> keys;
    {
        std::lock_guard<std::mutex> lock(predictMutex_);
        programsBySignature_[signature].push_back(program);
        auto states = statesBySignature_.find(signature);
        if (states != statesBySignature_.end()) keys = states->second;
    }
    for (PipelineKey k : keys) {
        k.programId = program->uid;
        predict(k, program);
    }
}

void PipelineCache::predict(const PipelineKey& key, const std::shared_ptr<LinkedProgram>& program) {
    size_t queue;
    {
        std::lock_guard<std::mutex> lock(predictMutex_);
        if (predicted_.size() >= kMaxPredicted || !predicted_.insert(key).second) return;
        queue = nextQueue_++;
    }
    std::shared_ptr<LinkedProgram> target = program;
    const PipelineKey k = key;
    dispatch_group_async(predictions_, predictionQueue(queue), ^{
        if (closing_) return;
        const uint64_t start = stats::nowNanos();
        build(k, *target, true);
        stats::g_predictNanos.fetch_add(stats::nowNanos() - start, std::memory_order_relaxed);
    });
}

id<MTLDepthStencilState> PipelineCache::depthStencil(const DepthStencilKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = depth_.find(key);
    if (it != depth_.end()) return it->second;
    MTLDepthStencilDescriptor* desc = [MTLDepthStencilDescriptor new];
    desc.depthCompareFunction = static_cast<MTLCompareFunction>(key.depthCompare);
    desc.depthWriteEnabled = key.depthWrite;
    if (key.stencilEnabled) {
        auto face = [](const DepthStencilKey::Face& f) {
            MTLStencilDescriptor* s = [MTLStencilDescriptor new];
            s.stencilCompareFunction = static_cast<MTLCompareFunction>(f.compare);
            s.stencilFailureOperation = static_cast<MTLStencilOperation>(f.fail);
            s.depthFailureOperation = static_cast<MTLStencilOperation>(f.depthFail);
            s.depthStencilPassOperation = static_cast<MTLStencilOperation>(f.pass);
            s.readMask = f.readMask;
            s.writeMask = f.writeMask;
            return s;
        };
        desc.frontFaceStencil = face(key.front);
        desc.backFaceStencil = face(key.back);
    }
    id<MTLDepthStencilState> state = [Device::get().mtl() newDepthStencilStateWithDescriptor:desc];
    depth_.emplace(key, state);
    return state;
}

id<MTLSamplerState> PipelineCache::sampler(const SamplerKey& key) {
    // Draws look sampler states up for every sampler: recent ones per thread,
    // before the lock. A state depends on its key only, so one made for
    // another share group serves as well.
    struct Recent {
        SamplerKey key;
        id<MTLSamplerState> state;
    };
    thread_local Recent recent[16];
    Recent& slot = recent[Hash<SamplerKey>()(key) & 15];
    if (slot.state && std::memcmp(&slot.key, &key, sizeof(key)) == 0) return slot.state;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = samplers_.find(key);
    if (it != samplers_.end()) {
        slot = {key, it->second};
        return it->second;
    }
    MTLSamplerDescriptor* desc = [MTLSamplerDescriptor new];
    desc.minFilter = static_cast<MTLSamplerMinMagFilter>(key.minFilter);
    desc.magFilter = static_cast<MTLSamplerMinMagFilter>(key.magFilter);
    desc.mipFilter = static_cast<MTLSamplerMipFilter>(key.mipFilter);
    desc.sAddressMode = static_cast<MTLSamplerAddressMode>(key.sAddress);
    desc.tAddressMode = static_cast<MTLSamplerAddressMode>(key.tAddress);
    desc.rAddressMode = static_cast<MTLSamplerAddressMode>(key.rAddress);
    desc.compareFunction = static_cast<MTLCompareFunction>(key.compare);
    desc.borderColor = static_cast<MTLSamplerBorderColor>(key.border);
    desc.maxAnisotropy = std::max<uint8_t>(1, key.maxAnisotropy);
    desc.normalizedCoordinates = key.normalized;
    desc.lodMinClamp = key.lodMin;
    desc.lodMaxClamp = key.lodMax;
    // MTLSamplerDescriptor.lodBias is macOS 26 API; set it through the
    // runtime so builds with older SDKs (CI) keep it on systems that have it
    // (without it, the shader applies the bias: DrawState::borderVariant).
    static const SEL setLodBias = NSSelectorFromString(@"setLodBias:");
    if (key.lodBias != 0.0f && Device::get().caps().samplerLodBias)
        reinterpret_cast<void (*)(id, SEL, float)>(objc_msgSend)(desc, setLodBias, key.lodBias);
    // reductionMode is macOS 26 API too (DeviceCaps::samplerReduction).
    static const SEL setReductionMode = NSSelectorFromString(@"setReductionMode:");
    if (key.reduction && [desc respondsToSelector:setReductionMode])
        reinterpret_cast<void (*)(id, SEL, NSUInteger)>(objc_msgSend)(desc, setReductionMode, key.reduction);
    desc.supportArgumentBuffers = key.argument ? YES : NO;
    id<MTLSamplerState> state = [Device::get().mtl() newSamplerStateWithDescriptor:desc];
    samplers_.emplace(key, state);
    if (state) {
        samplerKeys_.emplace((__bridge void*)state, key);
        slot = {key, state};
    }
    return state;
}

id<MTLSamplerState> PipelineCache::argumentSampler(id<MTLSamplerState> state) {
    SamplerKey key;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = samplerKeys_.find((__bridge void*)state);
        if (it == samplerKeys_.end()) return state;
        key = it->second;
    }
    if (key.argument) return state;
    key.argument = 1;
    return sampler(key);
}

}  // namespace wmgl
