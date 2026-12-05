#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <unistd.h>

#include "gpu.h"

#define WMGL_DEFINE_FUNC(name) PFN_##name name = nullptr;
WMGL_GPU_FUNCS(WMGL_DEFINE_FUNC)
#undef WMGL_DEFINE_FUNC

namespace wmgl_test {
std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}
int failures = 0;
}  // namespace wmgl_test

namespace gpu {
namespace {

// WMGL_GPU_QUIET_CRASH=1: a test that crashes prints "CRASH <index> <name>"
// and the run exits, without a crash report (each of which macOS shows in a
// dialog; the iOS Simulator's Metal aborts on what devices allow).
// WMGL_GPU_FROM=<index> starts at that test, to go on after one.
const char* g_currentTest = "";
int g_currentIndex = 0;

void quietCrash(int sig) {
    char line[256];
    const int n = std::snprintf(line, sizeof(line), "CRASH %d %s (signal %d)\n", g_currentIndex, g_currentTest, sig);
    if (n > 0) (void)!write(STDOUT_FILENO, line, static_cast<size_t>(n) < sizeof(line) ? static_cast<size_t>(n) : sizeof(line) - 1);
    _exit(70);
}

int pickFormat(int depthBits, bool srgb) {
    std::vector<wmgl_pixel_format> formats(256);
    unsigned onscreen = 0;
    const unsigned count = wmgl_get_pixel_formats(formats.data(), static_cast<unsigned>(formats.size()), &onscreen);
    for (unsigned i = 0; i < count && i < formats.size(); ++i) {
        const wmgl_pixel_format& f = formats[i];
        if (f.draw_to_pbuffer && f.red_bits == 8 && f.alpha_bits == 8 && f.depth_bits == depthBits && f.stencil_bits == 8 &&
            f.samples <= 1 && !f.srgb_capable == !srgb && !f.float_components)
            return static_cast<int>(i + 1);
    }
    return 0;
}

bool loadFunctions() {
    bool ok = true;
#define WMGL_LOAD_FUNC(name)                                                     \
    name = reinterpret_cast<PFN_##name>(wmgl_get_proc_address(#name));          \
    if (!name) { std::fprintf(stderr, "missing entry point %s\n", #name); ok = false; }
    WMGL_GPU_FUNCS(WMGL_LOAD_FUNC)
#undef WMGL_LOAD_FUNC
    return ok;
}

}  // namespace

Fixture::Fixture(int width, int height, bool core, int version, bool es, int depthBits, bool srgb) {
    static const bool initialized = wmgl_initialize(WMGL_DRIVER_ABI_VERSION) == 0 && loadFunctions();
    if (!initialized) return;
    format = pickFormat(depthBits, srgb);
    if (!format) return;
    surface = wmgl_surface_create_pbuffer(format, width, height);
    const int attribs[] = {0x2091 /* MAJOR */, version / 10, 0x2092 /* MINOR */, version % 10, 0x9126 /* PROFILE_MASK */,
                           es ? 4 : core ? 1 : 2, 0};
    int error = 0;
    if (version > 46) {
        char value[8];
        std::snprintf(value, sizeof(value), "%d.%d", version / 10, version % 10);
        setenv("WINEMETALGL_DEV_MAX_VERSION", value, 1);
    }
    context = wmgl_context_create(format, nullptr, attribs, &error);
    if (version > 46) unsetenv("WINEMETALGL_DEV_MAX_VERSION");
    ok = surface && context && wmgl_make_current(context, surface, surface);
    if (ok) glViewport(0, 0, width, height);
}

Fixture::~Fixture() {
    wmgl_make_current(nullptr, nullptr, nullptr);
    if (context) wmgl_context_destroy(context);
    if (surface) wmgl_surface_destroy(surface);
}

GLuint program(const char* vs, const char* fs) {
    auto compile = [](GLenum type, const char* source) {
        GLuint shader = glCreateShader(type);
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint status = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
        if (!status) {
            char log[2048] = {};
            glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
            std::fprintf(stderr, "  shader compile failed:\n%s\n", log);
            ++wmgl_test::failures;
        }
        return shader;
    };
    GLuint p = glCreateProgram();
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "position");
    glLinkProgram(p);
    GLint status = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &status);
    if (!status) {
        char log[2048] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  program link failed:\n%s\n", log);
        ++wmgl_test::failures;
    }
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}

GLuint quad() {
    static const float vertices[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    return vao;
}

std::vector<uint8_t> readRGBA8(int x, int y, int width, int height) {
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(x, y, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    return pixels;
}

bool near(const uint8_t* got, const uint8_t want[4], int tolerance) {
    for (int i = 0; i < 4; ++i)
        if (std::abs(static_cast<int>(got[i]) - static_cast<int>(want[i])) > tolerance) {
            std::fprintf(stderr, "  pixel (%d, %d, %d, %d), expected (%d, %d, %d, %d)\n", got[0], got[1], got[2], got[3],
                         want[0], want[1], want[2], want[3]);
            return false;
        }
    return true;
}

}  // namespace gpu

// Loading the core makes no Metal device: Metal takes a shader cache path only
// before a process's first device, so a process that initializes the core
// (a program importing opengl32) and never draws must leave Metal alone for
// its other Metal users (issue #121). Before every other test, which make
// contexts: initializing, the pixel formats, the versions and the entry
// points make none; the first context does.
static void startupMakesNoMetalDevice() {
    const int before = wmgl_test::failures;
    unsigned long long devices = 99;
    CHECK(wmgl_initialize(WMGL_DRIVER_ABI_VERSION) == 0);
    std::vector<wmgl_pixel_format> formats(256);
    unsigned onscreen = 0;
    CHECK(wmgl_get_pixel_formats(formats.data(), static_cast<unsigned>(formats.size()), &onscreen) > 0);
    int major = 0, minor = 0;
    wmgl_max_versions(&major, &minor, nullptr, nullptr);
    CHECK(major >= 3);
    CHECK(wmgl_get_proc_address("glClear") != nullptr);
    CHECK(wmgl_stats_counter("metalDevices", &devices));
    CHECK_EQ(devices, 0ull);
    {
        gpu::Fixture fixture(16, 16);
        CHECK(fixture.ok);
        CHECK(wmgl_stats_counter("metalDevices", &devices));
        CHECK_EQ(devices, 1ull);
    }
    std::printf("%s %s\n", wmgl_test::failures == before ? "PASS" : "FAIL", "startup_makes_no_metal_device");
}

int main(int argc, char** argv) {
    // WMGL_GPU_NOT_REQUIRED: comma-separated tests that run and report, but
    // whose failures do not fail the run (CI on a device that lacks what
    // they test).
    const char* notRequired = std::getenv("WMGL_GPU_NOT_REQUIRED");
    auto required = [&](const char* name) {
        if (!notRequired) return true;
        const std::string list = std::string(",") + notRequired + ",";
        return list.find(std::string(",") + name + ",") == std::string::npos;
    };
    if (const char* quiet = std::getenv("WMGL_GPU_QUIET_CRASH"); quiet && quiet[0] == '1')
        for (int sig : {SIGABRT, SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE}) std::signal(sig, gpu::quietCrash);
    startupMakesNoMetalDevice();
    const char* fromEnv = std::getenv("WMGL_GPU_FROM");
    const int from = fromEnv ? std::atoi(fromEnv) : 0;
    int run = 0, ignored = 0, index = -1;
    for (const auto& test : wmgl_test::registry()) {
        ++index;
        if (index < from) continue;
        if (argc > 1 && !std::strstr(test.name, argv[1])) continue;
        gpu::g_currentTest = test.name;
        gpu::g_currentIndex = index;
        const int before = wmgl_test::failures;
        test.body();
        const bool passed = wmgl_test::failures == before;
        if (!passed && !required(test.name)) {
            ignored += wmgl_test::failures - before;
            wmgl_test::failures = before;
            std::printf("FAIL %s (not required)\n", test.name);
        } else {
            std::printf("%s %s\n", passed ? "PASS" : "FAIL", test.name);
        }
        std::fflush(stdout);
        ++run;
    }
    std::printf("%d tests, %d failed checks", run, wmgl_test::failures);
    if (ignored) std::printf(" (%d more in tests not required)", ignored);
    std::printf("\n");
    return wmgl_test::failures ? 1 : 0;
}
