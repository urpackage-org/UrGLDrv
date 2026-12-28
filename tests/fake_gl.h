// A GL that accepts every call, for tests that run the backend without a GPU.
#pragma once

#include <cstring>
#include <new>

#include "../src/gl/gl_loader.h"

inline urgl::GLuint gNextGlId = 1;
inline int gGlDeletes = 0;         // how many objects the backend has deleted
inline bool gFailNextInit = false; // makes the next backend set-up run out of memory

inline urgl::GLApi FakeGL() {
    using namespace urgl;
    GLApi gl{};
    // Give each unused entry point a no-op with its actual calling signature.
#define STUB(ret, name, args) gl.name = [] args -> ret { using R = ret; return R(); };
    URGL_FUNCTIONS(STUB)
#undef STUB
    gl.GetIntegerv = [](GLenum name, GLint* out) {
        *out = name == GL_MAJOR_VERSION ? 4 : name == GL_MINOR_VERSION ? 3 : 0;
    };
    gl.CreateProgram = [] { return gNextGlId++; };
    gl.CreateShader = [](GLenum) { return gNextGlId++; };
    gl.GetShaderiv = gl.GetProgramiv = [](GLuint, GLenum, GLint* out) { *out = 1; };
    gl.GenBuffers = gl.GenTextures = gl.GenSamplers = gl.GenFramebuffers = gl.GenRenderbuffers =
        [](GLsizei n, GLuint* ids) {
            for (int i = 0; i < n; ++i) ids[i] = gNextGlId++;
        };
    gl.GenVertexArrays = [](GLsizei n, GLuint* ids) {
        if (gFailNextInit) {
            gFailNextInit = false;
            throw std::bad_alloc();
        }
        for (int i = 0; i < n; ++i) ids[i] = gNextGlId++;
    };
    gl.DeleteBuffers = gl.DeleteTextures = gl.DeleteSamplers = gl.DeleteFramebuffers =
        gl.DeleteRenderbuffers = gl.DeleteVertexArrays =
            [](GLsizei n, const GLuint*) { gGlDeletes += n; };
    gl.DeleteProgram = gl.DeleteShader = [](GLuint) { ++gGlDeletes; };
    gl.CheckFramebufferStatus = [](GLenum) { return GL_FRAMEBUFFER_COMPLETE; };
    return gl;
}

// Looks an entry point up by name, like SDL_GL_GetProcAddress.
inline void* FindGLProc(const urgl::GLApi& gl, const char* name) {
#define LOOKUP(ret, fn, args) \
    if (!std::strcmp(name, "gl" #fn)) return reinterpret_cast<void*>(gl.fn);
    URGL_FUNCTIONS(LOOKUP)
#undef LOOKUP
    return nullptr;
}
