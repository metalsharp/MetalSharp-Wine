// Objects shared with OpenCL (driver.h), without MetalCL: what can be shared,
// that its storage stays, and that OpenGL waits for returned objects.
#include "gpu.h"

namespace {

int shareError(wmgl_share_group* group, unsigned target, unsigned name, int level) {
    wmgl_shared_info info;
    int error = 0;
    wmgl_shared_object* object = wmgl_shared_create(group, target, name, level, &info, &error);
    CHECK((object != nullptr) == (error == 0));
    wmgl_shared_release(object);
    return error;
}

GLuint texture2D(GLenum internalformat, GLenum format, GLenum type, int size, const void* data) {
    GLuint name = 0;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internalformat), size, size, 0, format, type, data);
    return name;
}

}  // namespace

TEST(gpu_cl_sharing) {
    gpu::Fixture fixture(64, 64, true, 43);
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    wmgl_share_group* group = wmgl_share_group_of(fixture.context);
    CHECK(group != nullptr);

    std::vector<uint32_t> texels(64 * 64);
    for (size_t i = 0; i < texels.size(); ++i) texels[i] = static_cast<uint32_t>(i * 2654435761u);
    const GLuint rgba = texture2D(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 64, texels.data());
    const GLuint rgb = texture2D(GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE, 64, nullptr);
    const GLuint depth = texture2D(GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, 64, nullptr);
    GLuint buffer = 0, empty = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, 4096, texels.data(), GL_DYNAMIC_DRAW);
    glGenBuffers(1, &empty);

    CHECK_EQ(shareError(group, WMGL_SHARED_BUFFER, 0, 0), WMGL_SHARE_NO_OBJECT);
    CHECK_EQ(shareError(group, WMGL_SHARED_BUFFER, empty, 0), WMGL_SHARE_NO_OBJECT);
    CHECK_EQ(shareError(group, GL_TEXTURE_3D, rgba, 0), WMGL_SHARE_BAD_TARGET);
    CHECK_EQ(shareError(group, GL_TEXTURE_2D, rgba, 1), WMGL_SHARE_BAD_LEVEL);
    CHECK_EQ(shareError(group, GL_TEXTURE_2D, rgb, 0), WMGL_SHARE_BAD_FORMAT);
    CHECK_EQ(shareError(group, GL_TEXTURE_2D, depth, 0), WMGL_SHARE_BAD_FORMAT);

    // The storage changes once, with its contents, and then stays.
    wmgl_shared_info info[2], again;
    int error = 0;
    wmgl_shared_object* objects[2] = {wmgl_shared_create(group, GL_TEXTURE_2D, rgba, 0, &info[0], &error),
                                      wmgl_shared_create(group, WMGL_SHARED_BUFFER, buffer, 0, &info[1], &error)};
    CHECK(objects[0] && objects[1]);
    CHECK_EQ(info[0].width, 64u);
    CHECK_EQ(info[0].internal_format, static_cast<unsigned>(GL_RGBA8));
    CHECK_EQ(info[1].size, 4096ull);
    std::vector<uint32_t> back(texels.size());
    glBindTexture(GL_TEXTURE_2D, rgba);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
    CHECK(back == texels);
    glBufferSubData(GL_ARRAY_BUFFER, 0, 4, &texels[9]);
    wmgl_shared_object* second = wmgl_shared_create(group, GL_TEXTURE_2D, rgba, 0, &again, &error);
    CHECK(again.storage == info[0].storage);
    wmgl_shared_release(second);
    CHECK_EQ(wmgl_shared_acquire(objects, 2), 1);

    // OpenGL waits for what OpenCL has not finished, and acquiring does not.
    const unsigned long long ticket = wmgl_shared_return(objects, 2);
    CHECK(ticket != 0);
    CHECK_EQ(wmgl_shared_acquire(objects, 1), 1);
    const unsigned long long other = wmgl_shared_return(objects, 1);
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rgba, 0);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    CHECK_EQ(glClientWaitSync(sync, GL_SYNC_FLUSH_COMMANDS_BIT, 50000000), static_cast<GLenum>(GL_TIMEOUT_EXPIRED));
    wmgl_shared_finished(group, other);  // out of order
    CHECK_EQ(glClientWaitSync(sync, 0, 50000000), static_cast<GLenum>(GL_TIMEOUT_EXPIRED));
    wmgl_shared_finished(group, ticket);
    CHECK_EQ(glClientWaitSync(sync, 0, 5000000000ull), static_cast<GLenum>(GL_CONDITION_SATISFIED));
    glDeleteSync(sync);

    // Specified anew, the object is no longer the one that was shared.
    glBufferData(GL_ARRAY_BUFFER, 8192, nullptr, GL_DYNAMIC_DRAW);
    CHECK_EQ(wmgl_shared_acquire(objects, 2), 0);
    CHECK_EQ(wmgl_shared_acquire(objects, 1), 1);
    wmgl_shared_release(objects[0]);
    wmgl_shared_release(objects[1]);
    wmgl_share_group_release(group);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
}
