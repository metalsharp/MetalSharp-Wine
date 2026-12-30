// Program pipelines whose stages come from different separable programs
// (shader::linkPipeline): every stage keeps its own program's uniforms.
#include <TargetConditionals.h>
#include <dirent.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "gpu.h"

extern char** environ;

namespace {

GLuint separable(GLenum type, const char* source, std::initializer_list<const char*> varyings = {}) {
    GLuint p = glCreateProgram();
    glProgramParameteri(p, GL_PROGRAM_SEPARABLE, GL_TRUE);
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &source, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    CHECK(ok);
    glAttachShader(p, s);
    if (varyings.size()) {
        std::vector<const char*> names(varyings);
        glTransformFeedbackVaryings(p, static_cast<GLsizei>(names.size()), names.data(), GL_INTERLEAVED_ATTRIBS);
    }
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  link failed:\n%s\n", log);
    }
    CHECK(ok);
    glDeleteShader(s);
    return p;
}

void setUniform(GLuint program, const char* name, float value) {
    auto programUniform1f = reinterpret_cast<PFN_glProgramUniform1f>(wmgl_get_proc_address("glProgramUniform1f"));
    programUniform1f(program, glGetUniformLocation(program, name), value);
}

// Captures `floats` floats of the pipeline's output with rasterization off.
std::vector<float> capture(GLuint pipeline, GLenum mode, GLenum drawMode, int vertices, size_t floats) {
    GLuint vao = 0, buffer = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
    std::vector<float> fill(floats, -1.0f);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, static_cast<GLsizeiptr>(floats * 4), fill.data(), GL_STATIC_READ);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffer);
    glUseProgram(0);
    glBindProgramPipeline(pipeline);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginTransformFeedback(mode);
    glDrawArrays(drawMode, 0, vertices);
    glEndTransformFeedback();
    glDisable(GL_RASTERIZER_DISCARD);
    CHECK_GL();
    std::vector<float> out(floats);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, static_cast<GLsizeiptr>(floats * 4), out.data());
    glBindProgramPipeline(0);
    glDeleteBuffers(1, &buffer);
    glDeleteVertexArrays(1, &vao);
    return out;
}

const char* kVertex = R"(#version 410 core
uniform float bias;
out float vid;
void main() { vid = float(gl_VertexID) + bias; gl_Position = vec4(0.0); })";

}  // namespace

GPU_TEST_VERSION(gpu_pipeline_tessellation_stages_from_three_programs, 41) {
    // Vertex, control and evaluation stages from three programs; "bias" is a
    // different uniform in the vertex and evaluation programs.
    const char* tcs = R"(#version 410 core
layout(vertices = 2) out;
in float vid[];
out float v[];
uniform float level;
void main() {
    v[gl_InvocationID] = vid[gl_InvocationID];
    gl_TessLevelOuter[0] = 1.0;
    gl_TessLevelOuter[1] = level;
})";
    const char* tes = R"(#version 410 core
layout(isolines, point_mode) in;
in float v[];
uniform float bias;
out vec2 result;
void main() { result = vec2(v[0] + v[1] + bias, gl_TessCoord.x); gl_Position = vec4(0.0); })";
    GLuint vs = separable(GL_VERTEX_SHADER, kVertex), tc = separable(GL_TESS_CONTROL_SHADER, tcs),
           te = separable(GL_TESS_EVALUATION_SHADER, tes, {"result"});
    setUniform(vs, "bias", 10.0f);
    setUniform(tc, "level", 2.0f);
    setUniform(te, "bias", 1000.0f);
    GLuint pipeline = 0;
    glGenProgramPipelines(1, &pipeline);
    glUseProgramStages(pipeline, GL_VERTEX_SHADER_BIT, vs);
    glUseProgramStages(pipeline, GL_TESS_CONTROL_SHADER_BIT, tc);
    glUseProgramStages(pipeline, GL_TESS_EVALUATION_SHADER_BIT, te);
    GLint valid = 0;
    glValidateProgramPipeline(pipeline);
    glGetProgramPipelineiv(pipeline, GL_VALIDATE_STATUS, &valid);
    CHECK_EQ(valid, GL_TRUE);
    auto patchParameteri = reinterpret_cast<PFN_glPatchParameteri>(wmgl_get_proc_address("glPatchParameteri"));
    patchParameteri(GL_PATCH_VERTICES, 2);
    // One patch of two vertices; one isoline of two segments: three points.
    const std::vector<float> data = capture(pipeline, GL_POINTS, GL_PATCHES, 2, 2 * 4);
    for (int i = 0; i < 3; ++i) CHECK_EQ(data[i * 2], (0.0f + 10.0f) + (1.0f + 10.0f) + 1000.0f);
    CHECK_EQ(data[6], -1.0f);  // nothing beyond three points
    glDeleteProgramPipelines(1, &pipeline);
    for (GLuint p : {vs, tc, te}) glDeleteProgram(p);
}

GPU_TEST_VERSION(gpu_pipeline_geometry_stage_from_another_program, 41) {
    // A geometry stage from its own program, capturing transform feedback.
    const char* gs = R"(#version 410 core
layout(points) in;
layout(points, max_vertices = 2) out;
in float vid[];
uniform float bias;
out float emitted;
void main() {
    for (int i = 0; i < 2; ++i) {
        emitted = vid[0] + bias + float(i);
        gl_Position = vec4(0.0);
        EmitVertex();
    }
})";
    GLuint vs = separable(GL_VERTEX_SHADER, kVertex), geo = separable(GL_GEOMETRY_SHADER, gs, {"emitted"});
    setUniform(vs, "bias", 10.0f);
    setUniform(geo, "bias", 100.0f);
    GLuint pipeline = 0;
    glGenProgramPipelines(1, &pipeline);
    glUseProgramStages(pipeline, GL_VERTEX_SHADER_BIT, vs);
    glUseProgramStages(pipeline, GL_GEOMETRY_SHADER_BIT, geo);
    const std::vector<float> data = capture(pipeline, GL_POINTS, GL_POINTS, 2, 4);
    const float want[4] = {110, 111, 111, 112};
    for (int i = 0; i < 4; ++i) CHECK_EQ(data[i], want[i]);
    // Without a vertex stage the pipeline does not validate.
    glUseProgramStages(pipeline, GL_VERTEX_SHADER_BIT, 0);
    GLint valid = 1;
    glValidateProgramPipeline(pipeline);
    glGetProgramPipelineiv(pipeline, GL_VALIDATE_STATUS, &valid);
    CHECK_EQ(valid, GL_FALSE);
    glDeleteProgramPipelines(1, &pipeline);
    glDeleteProgram(vs);
    glDeleteProgram(geo);
}

// Render pipelines are predicted (PipelineCache): a render state a draw
// needed is built in the background for the other linked programs with the
// same vertex inputs and fragment outputs, so their first draw in that state
// does not compile a pipeline (DOOM's effects hitched on it, issue #36).
GPU_TEST_VERSION(gpu_pipeline_prediction, 46) {
    const char* vs = "#version 460 core\nlayout(location = 0) in vec2 p;\nvoid main() { gl_Position = vec4(p, 0.0, 1.0); }\n";
    GLuint a = gpu::program(vs, "#version 460 core\nout vec4 o;\nvoid main() { o = vec4(1.0, 0.0, 0.0, 1.0); }\n");
    GLuint b = gpu::program(vs, "#version 460 core\nout vec4 o;\nvoid main() { o = vec4(0.0, 1.0, 0.0, 1.0); }\n");
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    unsigned long long before = 0, predicted = 0;
    CHECK(wmgl_stats_counter("pipelinesPredicted", &before));
    // A render state no draw used yet: additive blending.
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glUseProgram(a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    for (int i = 0; i < 1000 && predicted <= before; ++i) {
        wmgl_stats_counter("pipelinesPredicted", &predicted);
        if (predicted <= before) usleep(10000);
    }
    CHECK(predicted > before);
    {
        gpu::Counters counters;
        glUseProgram(b);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
        CHECK_EQ(counters["pipelineMisses"], 0ull);
    }
    const uint8_t yellow[4] = {255, 255, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), yellow));
    glDisable(GL_BLEND);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(a);
    glDeleteProgram(b);
    CHECK_GL();
}

#if !TARGET_OS_SIMULATOR
#include <fcntl.h>
#include <sys/time.h>

namespace {

__attribute__((constructor)) void setArchiveChildHost() {
    if (std::getenv("WMGL_ARCHIVE_TEST_ROLE")) wmgl_log_set_host("java", "archive-test");
}

void runComputeArchiveChild(const char* role) {
    gpu::Fixture fixture(64, 64, true, 43);
    CHECK(fixture.ok);
    if (!fixture.ok) return;

    const char* cs = R"(#version 430 core
layout(local_size_x = 4) in;
layout(std430, binding = 0) buffer Out { uint values[]; };
void main() {
    uint i = gl_GlobalInvocationID.x;
    values[i] = i * 7u + 3u;
})";
    GLuint p = glCreateProgram();
    GLuint s = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(s, 1, &cs, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    CHECK(ok);
    glAttachShader(p, s);
    glDeleteShader(s);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    CHECK(ok);

    GLuint ssbo = 0;
    glGenBuffers(1, &ssbo);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
    const uint32_t zeros[4] = {};
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zeros), zeros, GL_DYNAMIC_COPY);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo);

    unsigned long long archivedBefore = 0;
    CHECK(wmgl_stats_counter("pipelinesArchived", &archivedBefore));
    {
        gpu::Counters counters;
        glUseProgram(p);
        glDispatchCompute(1, 1, 1);
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        glFinish();
        if (!std::strcmp(role, "warm")) CHECK_EQ(counters["pipelineArchiveHits"], 1ull);
    }

    uint32_t got[4] = {};
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(got), got);
    for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(got[i], i * 7u + 3u);

    if (!std::strcmp(role, "cold")) {
        unsigned long long archived = 0;
        for (int i = 0; i < 400 && archived <= archivedBefore; ++i) {
            wmgl_stats_counter("pipelinesArchived", &archived);
            if (archived <= archivedBefore) usleep(10000);
        }
        CHECK(archived > archivedBefore);
    }

    glDeleteBuffers(1, &ssbo);
    glDeleteProgram(p);
    CHECK_GL();
}

int spawnArchiveChild(const std::string& exe, const std::string& cacheDir, const char* role,
                      const std::string& gameDir = {}, const std::string& cwd = {}, int maxMb = 0,
                      const char* testFilter = "gpu_pipeline_archive_compute_and_naming", bool disablePredict = false) {
    std::vector<std::string> envStrings;
    for (char** e = environ; e && *e; ++e) {
        if (!std::strncmp(*e, "WINEMETALGL_PIPELINE_CACHE", 26) || !std::strncmp(*e, "WINEMETALGL_PREWARM=", 20) ||
            !std::strncmp(*e, "WINEMETALGL_SHADER_CACHE=", 25) || !std::strncmp(*e, "WINEMETALGL_PREDICT_PIPELINES=", 30) ||
            !std::strncmp(*e, "WMGL_ARCHIVE_TEST_", 18) || !std::strncmp(*e, "WMGL_GPU_FROM=", 14))
            continue;
        envStrings.emplace_back(*e);
    }
    envStrings.push_back("WINEMETALGL_PIPELINE_CACHE=" + cacheDir);
    if (maxMb > 0) envStrings.push_back("WINEMETALGL_PIPELINE_CACHE_MAX_MB=" + std::to_string(maxMb));
    envStrings.push_back("WINEMETALGL_PREWARM=0");
    envStrings.push_back("WINEMETALGL_SHADER_CACHE=0");
    if (disablePredict) envStrings.push_back("WINEMETALGL_PREDICT_PIPELINES=0");
    envStrings.push_back(std::string("WMGL_ARCHIVE_TEST_ROLE=") + role);

    std::vector<char*> envp;
    envp.reserve(envStrings.size() + 1);
    for (std::string& s : envStrings) envp.push_back(s.data());
    envp.push_back(nullptr);

    char gameDirFlag[] = "--gameDir";
    std::vector<char*> argv = {const_cast<char*>(exe.c_str()), const_cast<char*>(testFilter)};
    if (!gameDir.empty()) {
        argv.push_back(gameDirFlag);
        argv.push_back(const_cast<char*>(gameDir.c_str()));
    }
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (!cwd.empty()) posix_spawn_file_actions_addchdir_np(&actions, cwd.c_str());

    pid_t pid = 0;
    const int err = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    if (err != 0) return -1;
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

std::vector<std::string> listArchives(const std::string& dir) {
    std::vector<std::string> out;
    DIR* d = ::opendir(dir.c_str());
    if (!d) return out;
    while (dirent* e = ::readdir(d)) {
        const std::string name = e->d_name;
        if (name.size() > 9 && name.compare(name.size() - 9, 9, ".metallib") == 0) out.push_back(name);
    }
    ::closedir(d);
    return out;
}

void writeDummyFile(const std::string& path, size_t bytes, time_t mtime) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    std::vector<char> buf(bytes, 'x');
    (void)!::write(fd, buf.data(), buf.size());
    ::close(fd);
    timeval tv[2] = {{mtime, 0}, {mtime, 0}};
    ::utimes(path.c_str(), tv);
}

void removeTree(const std::string& dir) {
    if (DIR* d = ::opendir(dir.c_str())) {
        while (dirent* e = ::readdir(d)) {
            if (!std::strcmp(e->d_name, ".") || !std::strcmp(e->d_name, "..")) continue;
            ::unlink((dir + "/" + e->d_name).c_str());
        }
        ::closedir(d);
    }
    ::rmdir(dir.c_str());
}

}  // namespace

TEST(gpu_pipeline_archive_compute_and_naming) {
    if (const char* role = std::getenv("WMGL_ARCHIVE_TEST_ROLE")) {
        runComputeArchiveChild(role);
        return;
    }

    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string exe(size, '\0');
    CHECK_EQ(_NSGetExecutablePath(exe.data(), &size), 0);
    exe.resize(std::strlen(exe.c_str()));

    char tmpTemplate[] = "/tmp/wmgl-pipe-archive-XXXXXX";
    const char* rootPtr = ::mkdtemp(tmpTemplate);
    CHECK(rootPtr != nullptr);
    if (!rootPtr) return;
    const std::string root = rootPtr;
    const std::string cacheDir = root + "/cache";
    const std::string dirA = root + "/instanceA";
    const std::string dirB = root + "/instanceB";
    ::mkdir(cacheDir.c_str(), 0755);
    ::mkdir(dirA.c_str(), 0755);
    ::mkdir(dirB.c_str(), 0755);

    // Cold run archives the compute PSO; warm run with the same --gameDir hits it.
    CHECK_EQ(spawnArchiveChild(exe, cacheDir, "cold", dirA), 0);
    std::vector<std::string> first = listArchives(cacheDir);
    CHECK_EQ(first.size(), size_t(1));
    if (first.size() == 1) {
        CHECK(first[0].rfind("java-", 0) == 0);
        // Extract "java-<12hex>-" prefix, "-<gpu>-<osbuild>.metallib", and "-<osbuild>.metallib".
        const std::string instancePrefix = first[0].substr(0, 5 + 12 + 1);
        const size_t buildDash = first[0].rfind('-');
        const size_t gpuDash = first[0].rfind('-', buildDash - 1);
        const std::string buildSuffix = first[0].substr(buildDash);
        const std::string deviceBuildSuffix = first[0].substr(gpuDash);
        const time_t now = ::time(nullptr);
        const std::string nonWmgl = cacheDir + "/default.metallib";
        const std::string otherGpu = cacheDir + "/" + instancePrefix + "ver-Other_GPU" + buildSuffix;
        const std::string staleOs = cacheDir + "/java-000000000001-old-GPU-OldOSBuild.metallib";
        const std::string superseded = cacheDir + "/" + instancePrefix + "oldcommit" + deviceBuildSuffix;
        const std::string lruOld = cacheDir + "/java-000000000002-ver" + deviceBuildSuffix;
        const std::string lruRecent = cacheDir + "/java-000000000003-ver" + deviceBuildSuffix;
        writeDummyFile(nonWmgl, 64, now - 7200);
        writeDummyFile(otherGpu, 64, now - 10);
        writeDummyFile(staleOs, 64, now - 10);
        writeDummyFile(superseded, 64, now - 10);
        writeDummyFile(lruOld, 600 * 1024, now - 3600);
        writeDummyFile(lruRecent, 600 * 1024, now - 5);
        // Saves under way in other processes (issue #163), and ones that were cut short.
        const std::string savingFile = cacheDir + "/12F1AE23-44B7-4675-A62D-47E6C1CDFA89.metallib";
        const std::string staleFile = cacheDir + "/2B0BE73A-D1B4-42CC-A4E3-663C99D58910.metallib";
        const std::string savingFolder = cacheDir + "/.saving-1-fresh", staleFolder = cacheDir + "/.saving-1-stale";
        writeDummyFile(savingFile, 64, now - 10);
        writeDummyFile(staleFile, 64, now - 7200);
        ::mkdir(savingFolder.c_str(), 0700);
        ::mkdir(staleFolder.c_str(), 0700);
        writeDummyFile(staleFolder + "/archive.metallib", 64, now - 7200);
        const timeval old[2] = {{now - 7200, 0}, {now - 7200, 0}};
        ::utimes(staleFolder.c_str(), old);

        // Warm run hits the compute PSO, removes stale-OS and same-GPU superseded files,
        // trims lruOld under a 1 MB cap, and leaves non-WMGL and other-GPU files intact.
        CHECK_EQ(spawnArchiveChild(exe, cacheDir, "warm", dirA, {}, 1), 0);
        struct stat st;
        CHECK(::stat(nonWmgl.c_str(), &st) == 0);
        CHECK(::stat(otherGpu.c_str(), &st) == 0);
        CHECK(::stat(staleOs.c_str(), &st) != 0);
        CHECK(::stat(superseded.c_str(), &st) != 0);
        CHECK(::stat(lruOld.c_str(), &st) != 0);
        CHECK(::stat(lruRecent.c_str(), &st) == 0);
        CHECK(::stat((cacheDir + "/" + first[0]).c_str(), &st) == 0);
        CHECK(::stat(savingFile.c_str(), &st) == 0);
        CHECK(::stat(staleFile.c_str(), &st) != 0);
        CHECK(::stat(savingFolder.c_str(), &st) == 0);
        CHECK(::stat(staleFolder.c_str(), &st) != 0);
        ::unlink(savingFile.c_str());
        ::rmdir(savingFolder.c_str());
        ::unlink(nonWmgl.c_str());
        ::unlink(otherGpu.c_str());
        ::unlink(lruRecent.c_str());
    }

    // A second instance (by working directory) gets its own distinct java-<hash> archive.
    CHECK_EQ(spawnArchiveChild(exe, cacheDir, "cold", {}, dirB), 0);
    CHECK_EQ(listArchives(cacheDir).size(), size_t(2));

    removeTree(cacheDir);
    removeTree(dirA);
    removeTree(dirB);
    ::rmdir(root.c_str());
}

// Another process's cleanup takes the files Metal is saving an archive
// through out of the cache folder: the save neither crashes nor fails (issue #163).
TEST(gpu_pipeline_archive_save_survives_cleanup) {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string exe(size, '\0');
    CHECK_EQ(_NSGetExecutablePath(exe.data(), &size), 0);
    exe.resize(std::strlen(exe.c_str()));

    char tmpTemplate[] = "/tmp/wmgl-pipe-archive-XXXXXX";
    const char* rootPtr = ::mkdtemp(tmpTemplate);
    CHECK(rootPtr != nullptr);
    if (!rootPtr) return;
    const std::string root = rootPtr, cacheDir = root + "/cache", dir = root + "/instance";
    ::mkdir(cacheDir.c_str(), 0755);
    ::mkdir(dir.c_str(), 0755);

    std::atomic<bool> stop{false};
    std::thread cleaner([&] {
        while (!stop) {
            for (const std::string& name : listArchives(cacheDir))
                if (name.rfind("java-", 0) != 0) ::unlink((cacheDir + "/" + name).c_str());
        }
    });
    CHECK_EQ(spawnArchiveChild(exe, cacheDir, "cold", dir), 0);
    stop = true;
    cleaner.join();
    CHECK_EQ(listArchives(cacheDir).size(), size_t(1));

    removeTree(cacheDir);
    removeTree(dir);
    ::rmdir(root.c_str());
}

namespace {

// Program `variant`: each has a fragment shader of its own, and so a pipeline
// of its own in an archive. (Blend states are not enough: with those of
// GitHub's virtual GPU, several find one archived pipeline.)
GLuint archiveVariantProgram(int variant) {
    return gpu::program("#version 410 core\nin vec4 position;\nvoid main() { gl_Position = position; }\n",
                        ("#version 410 core\nout vec4 o;\nvoid main() { o = vec4(" + std::to_string(variant) +
                         ".0 / 256.0, 0.5, 0.75, 1.0); }\n").c_str());
}

void drawArchiveVariants(int first, int count) {
    for (int i = first; i < first + count; ++i) {
        const GLuint program = archiveVariantProgram(i);
        glUseProgram(program);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glUseProgram(0);
        glDeleteProgram(program);
    }
    glFinish();
}

void runShardedArchiveChild(const char* role) {
    gpu::Fixture fixture(64, 64, true, 41);
    CHECK(fixture.ok);
    if (!fixture.ok) return;

    const GLuint vao = gpu::quad();

    constexpr int kInitial = 70;  // > 2 shards at 32 pipelines/shard (s0, s1, s2)
    unsigned long long archivedBefore = 0;
    CHECK(wmgl_stats_counter("pipelinesArchived", &archivedBefore));
    if (!std::strcmp(role, "cold")) {
        drawArchiveVariants(0, kInitial);
        unsigned long long archived = 0;
        // (A slow GPU's archiver takes a while to save a shard between them.)
        for (int i = 0; i < 6000 && archived < archivedBefore + kInitial; ++i) {
            wmgl_stats_counter("pipelinesArchived", &archived);
            if (archived < archivedBefore + kInitial) usleep(10000);
        }
        if (archived != archivedBefore + kInitial)
            std::fprintf(stderr, "  %llu of %d pipelines archived\n", archived - archivedBefore, kInitial);
        CHECK_EQ(archived - archivedBefore, static_cast<unsigned long long>(kInitial));
    } else if (!std::strcmp(role, "warm-add")) {
        {
            gpu::Counters counters;
            drawArchiveVariants(0, kInitial);
            CHECK_EQ(counters["pipelineArchiveHits"], static_cast<unsigned long long>(kInitial));
        }
        // One new pipeline goes to a fresh shard without rewriting existing shards.
        drawArchiveVariants(kInitial, 1);
        unsigned long long archived = 0;
        for (int i = 0; i < 400 && archived <= archivedBefore; ++i) {
            wmgl_stats_counter("pipelinesArchived", &archived);
            if (archived <= archivedBefore) usleep(10000);
        }
        CHECK_EQ(archived - archivedBefore, 1ull);
    } else if (!std::strcmp(role, "warm-all")) {
        gpu::Counters counters;
        drawArchiveVariants(0, kInitial + 1);
        CHECK_EQ(counters["pipelineArchiveHits"], static_cast<unsigned long long>(kInitial + 1));
    }

    glDeleteVertexArrays(1, &vao);
    CHECK_GL();
}

}  // namespace

// Pipelines are sharded across immutable archives (32 per shard) and never
// reopened for writing, preventing Metal's quadratic load/re-save blowup (#183).
TEST(gpu_pipeline_archive_sharding_and_reload) {
    if (const char* role = std::getenv("WMGL_ARCHIVE_TEST_ROLE")) {
        runShardedArchiveChild(role);
        return;
    }

    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string exe(size, '\0');
    CHECK_EQ(_NSGetExecutablePath(exe.data(), &size), 0);
    exe.resize(std::strlen(exe.c_str()));

    char tmpTemplate[] = "/tmp/wmgl-pipe-shards-XXXXXX";
    const char* rootPtr = ::mkdtemp(tmpTemplate);
    CHECK(rootPtr != nullptr);
    if (!rootPtr) return;
    const std::string root = rootPtr, cacheDir = root + "/cache", dir = root + "/instance";
    ::mkdir(cacheDir.c_str(), 0755);
    ::mkdir(dir.c_str(), 0755);

    const char* kTest = "gpu_pipeline_archive_sharding_and_reload";
    CHECK_EQ(spawnArchiveChild(exe, cacheDir, "cold", dir, {}, 0, kTest, true), 0);
    std::vector<std::string> shards = listArchives(cacheDir);
    std::sort(shards.begin(), shards.end());
    CHECK_EQ(shards.size(), size_t(3));  // 70 pipelines -> s0 (32), s1 (32), s2 (6)

    std::vector<off_t> initialSizes;
    for (const std::string& name : shards) {
        struct stat st{};
        CHECK_EQ(::stat((cacheDir + "/" + name).c_str(), &st), 0);
        CHECK(st.st_size > 0);
        initialSizes.push_back(st.st_size);
    }

    // Plant a legacy unsharded archive for the same build: warm launch must
    // ignore it and remove it during directory maintenance.
    std::string legacyPath;
    if (!shards.empty()) {
        const size_t sPos = shards[0].find("-s0-");
        CHECK(sPos != std::string::npos);
        if (sPos != std::string::npos) {
            legacyPath = cacheDir + "/" + shards[0].substr(0, sPos) + shards[0].substr(sPos + 3);
            writeDummyFile(legacyPath, 128, ::time(nullptr) - 10);
        }
    }

    // Warm run hits all 70 pipelines from s0..s2, writes the 71st to a new
    // shard s3, and leaves s0..s2 untouched on disk.
    CHECK_EQ(spawnArchiveChild(exe, cacheDir, "warm-add", dir, {}, 0, kTest, true), 0);
    if (!legacyPath.empty()) {
        struct stat st{};
        CHECK(::stat(legacyPath.c_str(), &st) != 0);
    }
    std::vector<std::string> afterAdd = listArchives(cacheDir);
    CHECK_EQ(afterAdd.size(), size_t(4));
    for (size_t i = 0; i < shards.size(); ++i) {
        struct stat st{};
        CHECK_EQ(::stat((cacheDir + "/" + shards[i]).c_str(), &st), 0);
        CHECK_EQ(st.st_size, initialSizes[i]);
    }

    // Second warm run hits all 71 pipelines across all 4 shards.
    CHECK_EQ(spawnArchiveChild(exe, cacheDir, "warm-all", dir, {}, 0, kTest, true), 0);

    removeTree(cacheDir);
    removeTree(dir);
    ::rmdir(root.c_str());
}

namespace {

// Role "<first> <count> <rounds> <hits>": draws with `count` pipelines from
// the `first` on, `rounds` times, each with the programs linked again and the
// additions done; the last round finds at least `hits` in the archive.
void runArchiveDrawChild(const char* role) {
    int first = 0, count = 0, rounds = 0, wantedHits = 0;
    CHECK_EQ(std::sscanf(role, "%d %d %d %d", &first, &count, &rounds, &wantedHits), 4);
    gpu::Fixture fixture(64, 64, true, 41);
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    const GLuint vao = gpu::quad();
    for (int round = 0; round < rounds; ++round) {
        unsigned long long before = 0, hits = 0;
        wmgl_stats_counter("pipelinesArchived", &before);
        {
            gpu::Counters counters;
            drawArchiveVariants(first, count);
            hits = counters["pipelineArchiveHits"];
        }
        // Every pipeline is added once at most: until all of them are, which
        // saving a shard between them can hold up, and then until the additions stop.
        const unsigned long long wanted = round ? 0ull : static_cast<unsigned long long>(count) - hits;
        unsigned long long archived = before;
        for (int i = 0; i < 6000 && archived < before + wanted; ++i) {
            usleep(10000);
            wmgl_stats_counter("pipelinesArchived", &archived);
        }
        for (int i = 0, still = 0; i < 1000 && still < 50; ++i) {
            const unsigned long long last = archived;
            usleep(10000);
            wmgl_stats_counter("pipelinesArchived", &archived);
            still = archived == last ? still + 1 : 0;
        }
        if (archived - before != wanted)
            std::fprintf(stderr, "  round %d: %llu pipelines archived, not %llu\n", round, archived - before, wanted);
        CHECK_EQ(archived - before, wanted);
        if (round == rounds - 1) CHECK(hits >= static_cast<unsigned long long>(wantedHits));
    }
    glDeleteVertexArrays(1, &vao);
    CHECK_GL();
}

}  // namespace

// The shards of several processes, of a program linked again and of many
// short runs: none is lost, repeated without end, or in the way of new ones.
TEST(gpu_pipeline_archive_shards_shared_relinked_and_partial) {
    if (const char* role = std::getenv("WMGL_ARCHIVE_TEST_ROLE")) {
        runArchiveDrawChild(role);
        return;
    }

    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string exe(size, '\0');
    CHECK_EQ(_NSGetExecutablePath(exe.data(), &size), 0);
    exe.resize(std::strlen(exe.c_str()));

    char tmpTemplate[] = "/tmp/wmgl-pipe-shards-XXXXXX";
    const char* rootPtr = ::mkdtemp(tmpTemplate);
    CHECK(rootPtr != nullptr);
    if (!rootPtr) return;
    const std::string root = rootPtr, dir = root + "/instance";
    const std::string shared = root + "/shared", relinked = root + "/relinked", partial = root + "/partial";
    for (const std::string& d : {dir, shared, relinked, partial}) ::mkdir(d.c_str(), 0755);
    auto run = [&](const std::string& cache, const char* role) {
        return spawnArchiveChild(exe, cache, role, dir, {}, 0, "gpu_pipeline_archive_shards_shared_relinked_and_partial", true);
    };

    // Two processes at once, each with pipelines of its own: both are kept.
    int results[2] = {-1, -1};
    std::thread other([&] { results[1] = run(shared, "50 40 1 0"); });
    results[0] = run(shared, "0 40 1 0");
    other.join();
    CHECK_EQ(results[0], 0);
    CHECK_EQ(results[1], 0);
    CHECK_EQ(run(shared, "0 40 1 40"), 0);
    CHECK_EQ(run(shared, "50 40 1 40"), 0);

    // A program linked six times in a run: its sealed shard serves the later
    // ones, and none of its pipelines is added again.
    CHECK_EQ(run(relinked, "0 40 6 32"), 0);
    CHECK_EQ(listArchives(relinked).size(), size_t(2));

    // More short runs than there may be shards, each with one new pipeline
    // (copies of one shard stand in for them): new pipelines are still kept.
    CHECK_EQ(run(partial, "0 1 1 0"), 0);
    std::vector<std::string> one = listArchives(partial);
    CHECK_EQ(one.size(), size_t(1));
    const size_t at = one.empty() ? std::string::npos : one[0].find("-s0");
    CHECK(at != std::string::npos);
    if (at != std::string::npos) {
        std::string bytes;
        if (FILE* f = std::fopen((partial + "/" + one[0]).c_str(), "rb")) {
            char buffer[65536];
            for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) bytes.append(buffer, n);
            std::fclose(f);
        }
        for (int i = 1; i < 140; ++i) {
            const std::string name = one[0].substr(0, at + 2) + std::to_string(i) + one[0].substr(at + 3);
            if (FILE* f = std::fopen((partial + "/" + name).c_str(), "wb")) {
                std::fwrite(bytes.data(), 1, bytes.size(), f);
                std::fclose(f);
            }
        }
        CHECK_EQ(run(partial, "10 40 1 0"), 0);
        CHECK(listArchives(partial).size() <= size_t(18));
        CHECK_EQ(run(partial, "10 40 1 40"), 0);
    }

    for (const std::string& d : {dir, shared, relinked, partial}) removeTree(d);
    ::rmdir(root.c_str());
}
#endif
