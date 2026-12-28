// ABI invariants (static_asserts in the header) and backend logic against a fake GL.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "../include/ue2_abi_3374_linux.h"
#include "../src/gl/gl_backend.h"
#include "fake_gl.h"

static int failures = 0;
#define CHECK(x)                                                          \
    do {                                                                  \
        if (!(x)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);      \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

namespace {

using namespace urgl;

struct FakeGLState {
    int viewportArgs[4]{};
    int packAlignment = 0;
    GLuint nextId = 1;
    GLenum lastDrawMode = 0;
    GLsizei lastDrawCount = 0;
    GLint lastBaseVertex = 0;
    int drawArraysCalls = 0;
    int drawElementsCalls = 0;
    int drawElementsBaseVertexCalls = 0;
    int bufferDataCalls = 0;
    int dynVboOrphanCalls = 0;
    int bufferSubDataCalls = 0;
    int arrayBufferSubDataCalls = 0;
    int uboSubDataCalls = 0;
    int lastUboSubDataSize = 0;
    int texImage2DCalls = 0;
    int compressedTexImage2DCalls = 0;
    int deleteBuffersCalls = 0;
    int deleteTexturesCalls = 0;
    int deleteSamplersCalls = 0;
    int deleteFboCalls = 0;
    int deleteRboCalls = 0;
    int deleteProgramCalls = 0;
    int genSamplersCalls = 0;
    int elementArrayBindCalls = 0;
    int bindVertexArrayCalls = 0;
    int bindTextureCalls = 0;
    int activeTextureCalls = 0;
    int useProgramCalls = 0;
    int disableAttribCalls = 0;
    int debugCallbackCalls = 0;
    int depthFuncCalls = 0;
    int stencilMaskCalls = 0;
    GLuint lastStencilMask = 0;
    GLenum activeTexUnit = GL_TEXTURE0;
    GLuint lastBoundTex2DUnit[16]{};
    GLuint forcedNextTexId = 0;
    GLuint boundVao = 0;
    GLuint boundArrayBuffer = 0;
    GLuint boundUniformBuffer = 0;
    GLuint uboBindings[4]{};
    ViewFogUBO lastViewFog{};
    ObjectLightUBO lastObjectLight{};
    MaterialUBO lastMaterial{};
    GLuint lastArraySubDataBuffer = 0;
    GLintptr lastArraySubDataOffset = -1;
    std::unordered_map<GLuint, float> samplerLodBias;
    GLuint samplerIds[9]{};
    GLenum lastCullFace = 0;
    GLenum lastDepthFunc = 0;
    GLboolean lastDepthMask = GL_TRUE;
    GLint lastFlipY = -1;
    GLint lastSwizzle[4]{};
    GLenum lastSwizzleTarget = 0;
    GLenum lastBlendSrcRGB = 0;
    GLenum lastBlendDstRGB = 0;
    GLuint lastVertexAttribPtrBase = 0;
    const void* lastVertexAttribPtr = nullptr;
    GLuint lastBoundSampler[16]{};
    bool blendEnabled = false;
    bool cullEnabled = false;
    bool depthEnabled = false;
    bool stencilEnabled = false;
    bool polygonOffsetEnabled = false;
    GLuint boundFbo = 0;
    GLint lastUniform1i = -1;
    int msStorageCalls = 0;
    GLsizei lastSamples = 0;
    int texImage2DMultisampleCalls = 0;
    GLsizei lastTexMsSamples = 0;
    int blitCalls = 0;
    int deleteVaoCalls = 0;
    int colorTex16FCalls = 0;
    GLuint lastDrawArraysFbo = 0;
    bool failFbo = false;
    bool failLink = false;
    int createShaderCalls = 0;
    std::unordered_map<GLuint, GLuint> fboColor1Tex;
    bool ssrFeedbackLoopSeen = false;
    float lastCompositeParams[12]{};
    float firstCompositeParams[12]{};
    int compositeUniformCalls = 0;
    float lastPost1Params[4]{};
    int drawBuffersCalls = 0;
    GLsizei lastDrawBuffersCount = 0;
    int readBufferCalls = 0;
    GLenum lastReadBuffer = 0;
    int colorMaskiCalls = 0;
    GLboolean lastColorMask1 = GL_TRUE;
    int clearBufferfvCalls = 0;
};

FakeGLState gFake;

const GLubyte* FakeGetString(GLenum) { return reinterpret_cast<const GLubyte*>("fake"); }
const GLubyte* FakeGetStringi(GLenum name, GLuint index) {
    if (name == GL_EXTENSIONS && index == 0) {
        return reinterpret_cast<const GLubyte*>("GL_EXT_texture_compression_s3tc");
    }
    return nullptr;
}
void FakeGetIntegerv(GLenum name, GLint* out) {
    *out = name == GL_MAJOR_VERSION ? 4 : name == GL_MAX_SAMPLES ? 8 : name == GL_NUM_EXTENSIONS ? 1 : 6;
}
void FakeGetFloatv(GLenum, GLfloat* out) { *out = 0.0f; }
GLenum FakeCheckFramebufferStatus(GLenum) {
    return gFake.failFbo ? 0 : GL_FRAMEBUFFER_COMPLETE;
}
void FakeRenderbufferStorageMultisample(GLenum, GLsizei samples, GLenum, GLsizei, GLsizei) {
    ++gFake.msStorageCalls;
    gFake.lastSamples = samples;
}
void FakeTexImage2DMultisample(GLenum, GLsizei samples, GLenum, GLsizei, GLsizei, GLboolean) {
    ++gFake.texImage2DMultisampleCalls;
    gFake.lastTexMsSamples = samples;
}
void FakeBlitFramebuffer(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield,
                         GLenum) {
    ++gFake.blitCalls;
}
void FakeDeleteVertexArrays(GLsizei n, const GLuint*) { gFake.deleteVaoCalls += n; }
void FakeViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    gFake.viewportArgs[0] = x;
    gFake.viewportArgs[1] = y;
    gFake.viewportArgs[2] = w;
    gFake.viewportArgs[3] = h;
}
void FakePixelStorei(GLenum name, GLint value) {
    if (name == GL_PACK_ALIGNMENT) gFake.packAlignment = value;
}
// Writes the GL row number (0 = bottom) into the blue channel.
void FakeReadPixels(GLint, GLint, GLsizei w, GLsizei h, GLenum, GLenum, void* out) {
    auto* p = static_cast<std::uint8_t*>(out);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) p[(y * w + x) * 4] = static_cast<std::uint8_t>(y);
}
void FakeGenIds(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) out[i] = gFake.nextId++;
}
void FakeGenTextures(GLsizei n, GLuint* out) {
    for (GLsizei i = 0; i < n; ++i) {
        if (gFake.forcedNextTexId != 0) {
            out[i] = gFake.forcedNextTexId;
            gFake.forcedNextTexId = 0;
        } else {
            out[i] = gFake.nextId++;
        }
    }
}
void FakeGenSamplers(GLsizei n, GLuint* out) {
    gFake.genSamplersCalls += n;
    for (GLsizei i = 0; i < n; ++i) {
        out[i] = gFake.nextId++;
        if (i < 9) gFake.samplerIds[i] = out[i];
    }
}
void FakeDeleteSamplers(GLsizei n, const GLuint*) { gFake.deleteSamplersCalls += n; }
void FakeSamplerParameterf(GLuint sampler, GLenum pname, GLfloat param) {
    if (pname == GL_TEXTURE_LOD_BIAS) gFake.samplerLodBias[sampler] = param;
}
void FakeBindSampler(GLuint unit, GLuint sampler) {
    if (unit < 16) gFake.lastBoundSampler[unit] = sampler;
}
void FakeDeleteBuffers(GLsizei n, const GLuint*) { gFake.deleteBuffersCalls += n; }
void FakeDeleteTextures(GLsizei n, const GLuint*) { gFake.deleteTexturesCalls += n; }
void FakeDeleteFramebuffers(GLsizei n, const GLuint*) { gFake.deleteFboCalls += n; }
void FakeDeleteRenderbuffers(GLsizei n, const GLuint*) { gFake.deleteRboCalls += n; }
void FakeDeleteProgram(GLuint) { ++gFake.deleteProgramCalls; }
void FakeBindVertexArray(GLuint vao) {
    ++gFake.bindVertexArrayCalls;
    gFake.boundVao = vao;
}
void FakeBindBuffer(GLenum target, GLuint buf) {
    if (target == GL_ELEMENT_ARRAY_BUFFER) ++gFake.elementArrayBindCalls;
    if (target == GL_ARRAY_BUFFER) gFake.boundArrayBuffer = buf;
    if (target == GL_UNIFORM_BUFFER) gFake.boundUniformBuffer = buf;
}
void FakeBindBufferBase(GLenum target, GLuint index, GLuint buf) {
    if (target == GL_UNIFORM_BUFFER && index < 4) gFake.uboBindings[index] = buf;
}
void FakeActiveTexture(GLenum tex) {
    ++gFake.activeTextureCalls;
    gFake.activeTexUnit = tex;
}
void FakeBindTexture(GLenum target, GLuint tex) {
    ++gFake.bindTextureCalls;
    if (target == GL_TEXTURE_2D && gFake.activeTexUnit >= GL_TEXTURE0 &&
        gFake.activeTexUnit < GL_TEXTURE0 + 16) {
        gFake.lastBoundTex2DUnit[gFake.activeTexUnit - GL_TEXTURE0] = tex;
    }
}
void FakeUseProgram(GLuint) { ++gFake.useProgramCalls; }
void FakeDisableVertexAttribArray(GLuint) { ++gFake.disableAttribCalls; }
void FakeVertexAttribPointer(GLuint loc, GLint, GLenum, GLboolean, GLsizei, const void* ptr) {
    if (loc == 0) {
        gFake.lastVertexAttribPtrBase = gFake.boundArrayBuffer;
        gFake.lastVertexAttribPtr = ptr;
    }
}
void FakeDebugMessageCallback(GLDEBUGPROC, const void*) { ++gFake.debugCallbackCalls; }
void FakeCullFace(GLenum mode) { gFake.lastCullFace = mode; }
void FakeDepthFunc(GLenum fn) {
    ++gFake.depthFuncCalls;
    gFake.lastDepthFunc = fn;
}
void FakeDepthMask(GLboolean flag) { gFake.lastDepthMask = flag; }
void FakeStencilMask(GLuint mask) {
    ++gFake.stencilMaskCalls;
    gFake.lastStencilMask = mask;
}
void FakeTexParameteriv(GLenum target, GLenum pname, const GLint* params) {
    if (pname == GL_TEXTURE_SWIZZLE_RGBA && params) {
        gFake.lastSwizzleTarget = target;
        std::memcpy(gFake.lastSwizzle, params, sizeof(gFake.lastSwizzle));
    }
}
void FakeBindFramebuffer(GLenum, GLuint fbo) { gFake.boundFbo = fbo; }
void FakeFramebufferTexture2D(GLenum, GLenum attachment, GLenum, GLuint tex, GLint) {
    if (attachment == GL_COLOR_ATTACHMENT1) gFake.fboColor1Tex[gFake.boundFbo] = tex;
}
GLuint FakeCreateShader(GLenum) {
    ++gFake.createShaderCalls;
    return gFake.nextId++;
}
GLuint FakeCreateProgram() { return gFake.nextId++; }
void FakeGetShaderiv(GLuint, GLenum pname, GLint* out) {
    *out = (pname == GL_COMPILE_STATUS) ? 1 : 0;
}
void FakeGetProgramiv(GLuint, GLenum pname, GLint* out) {
    *out = (pname == GL_LINK_STATUS) ? (gFake.failLink ? 0 : 1) : 0;
}
GLint FakeGetUniformLocation(GLuint, const GLchar*) { return 1; }
void FakeUniform1i(GLint, GLint v) { gFake.lastUniform1i = v; }
void FakeUniform4fv(GLint, GLsizei count, const GLfloat* value) {
    if (!value) return;
    if (count == 3) {
        if (gFake.compositeUniformCalls == 0) {
            std::memcpy(gFake.firstCompositeParams, value, sizeof(gFake.firstCompositeParams));
        }
        std::memcpy(gFake.lastCompositeParams, value, sizeof(gFake.lastCompositeParams));
        ++gFake.compositeUniformCalls;
    } else if (count == 1) {
        std::memcpy(gFake.lastPost1Params, value, sizeof(gFake.lastPost1Params));
    }
}
void FakeBufferData(GLenum target, GLsizeiptr, const void* data, GLenum usage) {
    ++gFake.bufferDataCalls;
    if (target == GL_ARRAY_BUFFER && data == nullptr && usage == GL_DYNAMIC_DRAW)
        ++gFake.dynVboOrphanCalls;
}
void FakeBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    ++gFake.bufferSubDataCalls;
    if (target == GL_ARRAY_BUFFER) {
        ++gFake.arrayBufferSubDataCalls;
        gFake.lastArraySubDataBuffer = gFake.boundArrayBuffer;
        gFake.lastArraySubDataOffset = offset;
    } else if (target == GL_UNIFORM_BUFFER) {
        ++gFake.uboSubDataCalls;
        gFake.lastUboSubDataSize = static_cast<int>(size);
        if (gFake.boundUniformBuffer == gFake.uboBindings[0] && data &&
            size == static_cast<GLsizeiptr>(sizeof(ViewFogUBO))) {
            std::memcpy(&gFake.lastViewFog, data, sizeof(ViewFogUBO));
            gFake.lastFlipY = gFake.lastViewFog.viewFlags[0];
        } else if (gFake.boundUniformBuffer == gFake.uboBindings[1] && data &&
                   size == static_cast<GLsizeiptr>(sizeof(ObjectLightUBO))) {
            std::memcpy(&gFake.lastObjectLight, data, sizeof(ObjectLightUBO));
        } else if (gFake.boundUniformBuffer == gFake.uboBindings[2] && data &&
                   size == static_cast<GLsizeiptr>(sizeof(MaterialUBO))) {
            std::memcpy(&gFake.lastMaterial, data, sizeof(MaterialUBO));
        }
    }
}
void FakeTexImage2D(GLenum, GLint, GLint internalFormat, GLsizei, GLsizei, GLint, GLenum, GLenum,
                    const void*) {
    ++gFake.texImage2DCalls;
    if (internalFormat == static_cast<GLint>(GL_RGBA16F)) ++gFake.colorTex16FCalls;
}
void FakeCompressedTexImage2D(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei,
                              const void*) {
    ++gFake.compressedTexImage2DCalls;
}
void FakeDrawArrays(GLenum mode, GLint, GLsizei count) {
    gFake.lastDrawMode = mode;
    gFake.lastDrawCount = count;
    gFake.lastDrawArraysFbo = gFake.boundFbo;
    ++gFake.drawArraysCalls;
    auto it = gFake.fboColor1Tex.find(gFake.boundFbo);
    if (it != gFake.fboColor1Tex.end() && it->second != 0) {
        for (int u = 0; u < 3; ++u) {
            if (gFake.lastBoundTex2DUnit[u] == it->second) gFake.ssrFeedbackLoopSeen = true;
        }
    }
}
void FakeDrawElements(GLenum mode, GLsizei count, GLenum, const void*) {
    gFake.lastDrawMode = mode;
    gFake.lastDrawCount = count;
    ++gFake.drawElementsCalls;
}
void FakeDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum, const void*, GLint base) {
    gFake.lastDrawMode = mode;
    gFake.lastDrawCount = count;
    gFake.lastBaseVertex = base;
    ++gFake.drawElementsBaseVertexCalls;
}
void FakeEnable(GLenum cap) {
    if (cap == GL_BLEND) gFake.blendEnabled = true;
    if (cap == GL_CULL_FACE) gFake.cullEnabled = true;
    if (cap == GL_DEPTH_TEST) gFake.depthEnabled = true;
    if (cap == GL_STENCIL_TEST) gFake.stencilEnabled = true;
    if (cap == GL_POLYGON_OFFSET_FILL) gFake.polygonOffsetEnabled = true;
}
void FakeDisable(GLenum cap) {
    if (cap == GL_BLEND) gFake.blendEnabled = false;
    if (cap == GL_CULL_FACE) gFake.cullEnabled = false;
    if (cap == GL_DEPTH_TEST) gFake.depthEnabled = false;
    if (cap == GL_STENCIL_TEST) gFake.stencilEnabled = false;
    if (cap == GL_POLYGON_OFFSET_FILL) gFake.polygonOffsetEnabled = false;
}
void FakeBlendFuncSeparate(GLenum srcRGB, GLenum dstRGB, GLenum, GLenum) {
    gFake.lastBlendSrcRGB = srcRGB;
    gFake.lastBlendDstRGB = dstRGB;
}
void FakeDrawBuffers(GLsizei n, const GLenum*) {
    ++gFake.drawBuffersCalls;
    gFake.lastDrawBuffersCount = n;
}
void FakeReadBuffer(GLenum src) {
    ++gFake.readBufferCalls;
    gFake.lastReadBuffer = src;
}
void FakeColorMaski(GLuint index, GLboolean r, GLboolean, GLboolean, GLboolean) {
    ++gFake.colorMaskiCalls;
    if (index == 1) gFake.lastColorMask1 = r;
}
void FakeClearBufferfv(GLenum, GLint, const GLfloat*) { ++gFake.clearBufferfvCalls; }

void* FakeProc(const char* name) {
    const auto is = [name](const char* n) { return std::strcmp(name, n) == 0; };
    if (is("glRenderbufferStorageMultisample"))
        return reinterpret_cast<void*>(&FakeRenderbufferStorageMultisample);
    if (is("glTexImage2DMultisample"))
        return reinterpret_cast<void*>(&FakeTexImage2DMultisample);
    if (is("glBlitFramebuffer")) return reinterpret_cast<void*>(&FakeBlitFramebuffer);
    if (is("glDeleteVertexArrays")) return reinterpret_cast<void*>(&FakeDeleteVertexArrays);
    if (is("glGetString")) return reinterpret_cast<void*>(&FakeGetString);
    if (is("glGetStringi")) return reinterpret_cast<void*>(&FakeGetStringi);
    if (is("glGetIntegerv")) return reinterpret_cast<void*>(&FakeGetIntegerv);
    if (is("glGetFloatv")) return reinterpret_cast<void*>(&FakeGetFloatv);
    if (is("glCheckFramebufferStatus"))
        return reinterpret_cast<void*>(&FakeCheckFramebufferStatus);
    if (is("glViewport")) return reinterpret_cast<void*>(&FakeViewport);
    if (is("glPixelStorei")) return reinterpret_cast<void*>(&FakePixelStorei);
    if (is("glReadPixels")) return reinterpret_cast<void*>(&FakeReadPixels);
    if (is("glGenSamplers")) return reinterpret_cast<void*>(&FakeGenSamplers);
    if (is("glDeleteSamplers")) return reinterpret_cast<void*>(&FakeDeleteSamplers);
    if (is("glSamplerParameterf")) return reinterpret_cast<void*>(&FakeSamplerParameterf);
    if (is("glBindSampler")) return reinterpret_cast<void*>(&FakeBindSampler);
    if (is("glGenTextures")) return reinterpret_cast<void*>(&FakeGenTextures);
    if (is("glGenBuffers") || is("glGenVertexArrays") ||
        is("glGenFramebuffers") || is("glGenRenderbuffers"))
        return reinterpret_cast<void*>(&FakeGenIds);
    if (is("glDeleteBuffers")) return reinterpret_cast<void*>(&FakeDeleteBuffers);
    if (is("glDeleteTextures")) return reinterpret_cast<void*>(&FakeDeleteTextures);
    if (is("glDeleteFramebuffers")) return reinterpret_cast<void*>(&FakeDeleteFramebuffers);
    if (is("glDeleteRenderbuffers")) return reinterpret_cast<void*>(&FakeDeleteRenderbuffers);
    if (is("glDeleteProgram")) return reinterpret_cast<void*>(&FakeDeleteProgram);
    if (is("glBindVertexArray")) return reinterpret_cast<void*>(&FakeBindVertexArray);
    if (is("glBindBuffer")) return reinterpret_cast<void*>(&FakeBindBuffer);
    if (is("glBindBufferBase")) return reinterpret_cast<void*>(&FakeBindBufferBase);
    if (is("glActiveTexture")) return reinterpret_cast<void*>(&FakeActiveTexture);
    if (is("glBindTexture")) return reinterpret_cast<void*>(&FakeBindTexture);
    if (is("glUseProgram")) return reinterpret_cast<void*>(&FakeUseProgram);
    if (is("glDisableVertexAttribArray")) return reinterpret_cast<void*>(&FakeDisableVertexAttribArray);
    if (is("glVertexAttribPointer")) return reinterpret_cast<void*>(&FakeVertexAttribPointer);
    if (is("glDebugMessageCallback")) return reinterpret_cast<void*>(&FakeDebugMessageCallback);
    if (is("glCullFace")) return reinterpret_cast<void*>(&FakeCullFace);
    if (is("glDepthFunc")) return reinterpret_cast<void*>(&FakeDepthFunc);
    if (is("glDepthMask")) return reinterpret_cast<void*>(&FakeDepthMask);
    if (is("glStencilMask")) return reinterpret_cast<void*>(&FakeStencilMask);
    if (is("glTexParameteriv")) return reinterpret_cast<void*>(&FakeTexParameteriv);
    if (is("glBindFramebuffer")) return reinterpret_cast<void*>(&FakeBindFramebuffer);
    if (is("glFramebufferTexture2D")) return reinterpret_cast<void*>(&FakeFramebufferTexture2D);
    if (is("glCreateShader")) return reinterpret_cast<void*>(&FakeCreateShader);
    if (is("glCreateProgram")) return reinterpret_cast<void*>(&FakeCreateProgram);
    if (is("glGetShaderiv")) return reinterpret_cast<void*>(&FakeGetShaderiv);
    if (is("glGetProgramiv")) return reinterpret_cast<void*>(&FakeGetProgramiv);
    if (is("glGetUniformLocation")) return reinterpret_cast<void*>(&FakeGetUniformLocation);
    if (is("glUniform1i")) return reinterpret_cast<void*>(&FakeUniform1i);
    if (is("glUniform4fv")) return reinterpret_cast<void*>(&FakeUniform4fv);
    if (is("glBufferData")) return reinterpret_cast<void*>(&FakeBufferData);
    if (is("glBufferSubData")) return reinterpret_cast<void*>(&FakeBufferSubData);
    if (is("glTexImage2D")) return reinterpret_cast<void*>(&FakeTexImage2D);
    if (is("glCompressedTexImage2D")) return reinterpret_cast<void*>(&FakeCompressedTexImage2D);
    if (is("glDrawArrays")) return reinterpret_cast<void*>(&FakeDrawArrays);
    if (is("glDrawElements")) return reinterpret_cast<void*>(&FakeDrawElements);
    if (is("glDrawElementsBaseVertex")) return reinterpret_cast<void*>(&FakeDrawElementsBaseVertex);
    if (is("glEnable")) return reinterpret_cast<void*>(&FakeEnable);
    if (is("glDisable")) return reinterpret_cast<void*>(&FakeDisable);
    if (is("glBlendFuncSeparate")) return reinterpret_cast<void*>(&FakeBlendFuncSeparate);
    if (is("glDrawBuffers")) return reinterpret_cast<void*>(&FakeDrawBuffers);
    if (is("glReadBuffer")) return reinterpret_cast<void*>(&FakeReadBuffer);
    if (is("glColorMaski")) return reinterpret_cast<void*>(&FakeColorMaski);
    if (is("glClearBufferfv")) return reinterpret_cast<void*>(&FakeClearBufferfv);
    if (is("glGetError")) {
        static auto fakeGetError = +[]() -> urgl::GLenum { return 0; };
        return reinterpret_cast<void*>(fakeGetError);
    }
    static const GLApi others = FakeGL();
    return FindGLProc(others, name);
}

void* MissingProc(const char*) { return nullptr; }
void Quiet(const char*) {}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

// M1.3 A2 ABI offsets (v3374 Linux x86_64).
static_assert(kUObjectOuterOffset == 0x38);
static_assert(kUClientBrightnessOffset == 0xc4);
static_assert(kUClientContrastOffset == 0xc8);
static_assert(kUClientGammaOffset == 0xcc);
static_assert(kUTextureDetailOffset == 0x90);
static_assert(kUTextureDetailScaleOffset == 0x98);

// URenderDevice capability flags and material/actor offsets (v3374 Linux x86_64).
static_assert(kRenderDeviceHighDetailActorsOffset == 0x64);
static_assert(kRenderDeviceSuperHighDetailActorsOffset == 0x68);
static_assert(kRenderDeviceDetailTexturesOffset == 0x70);
static_assert(kRenderDeviceSupportsCubemapsOffset == 0x78);
static_assert(kRenderDeviceSupportsZTrickOffset == 0x7c);
static_assert(kRenderDeviceSupportsRenderTargetsOffset == 0x80);
static_assert(kRenderDeviceSupportsAuxRenderTargetsOffset == 0x84);
static_assert(kRenderDeviceSupportsNpotOffset == 0x88);
static_assert(kRenderDeviceSupportsNpotOffset + sizeof(UBOOL) <= kRenderDeviceSize);
static_assert(kUProjectorMaterialGradientMatrixOffset == 0xcc);
static_assert(kUProjectorMaterialGradientMatrixOffset ==
              kUProjectorMaterialMatrixOffset + sizeof(FMatrix));
static_assert(kUProjectorMaterialGradientMatrixOffset + sizeof(FMatrix) ==
              kUProjectorMaterialFlagsOffset);
static_assert(kActorLightConeOffset == 0x5e);
static_assert(kUMaterialFallbackMaterialOffset == 0x50);

void TestWriteOffset() {
    alignas(8) BYTE device[kRenderDeviceSize]{};
    WriteOffset(device, kRenderDeviceSupportsZTrickOffset, UBOOL{1});
    CHECK(ReadOffset<UBOOL>(device, kRenderDeviceSupportsZTrickOffset) == 1);
    CHECK(ReadOffset<UBOOL>(device, kRenderDeviceSupportsCubemapsOffset) == 0);
    CHECK(ReadOffset<UBOOL>(device, kRenderDeviceSupportsRenderTargetsOffset) == 0);

    // Unaligned destinations work, and a null base is ignored.
    WriteOffset(device, 1, DWORD{0x11223344u});
    CHECK(ReadOffset<DWORD>(device, 1) == 0x11223344u);
    CHECK(device[0] == 0 && device[5] == 0);
    WriteOffset(nullptr, 0, UBOOL{1});
}

// ViewFogBlock std140 layout: mat4 = 64 bytes, vec4/ivec4 = 16 bytes.
static_assert(alignof(ViewFogUBO) == 16);
static_assert(offsetof(ViewFogUBO, view) == 0);
static_assert(offsetof(ViewFogUBO, proj) == 64);
static_assert(offsetof(ViewFogUBO, camWorldPos) == 128);
static_assert(offsetof(ViewFogUBO, fogParams) == 144);
static_assert(offsetof(ViewFogUBO, fogColor) == 160);
static_assert(offsetof(ViewFogUBO, viewFlags) == 176);
static_assert(offsetof(ViewFogUBO, clipPlane) == 192);
static_assert(offsetof(ViewFogUBO, upDir) == 208);
static_assert(sizeof(ViewFogUBO) == 224);

// ObjectLightBlock std140 layout: mat4 = 64 bytes, vec4/ivec4 = 16 bytes.
static_assert(alignof(ObjectLightUBO) == 16);
static_assert(offsetof(ObjectLightUBO, model) == 0);
static_assert(offsetof(ObjectLightUBO, ambientColor) == 64);
static_assert(offsetof(ObjectLightUBO, globalColor) == 80);
static_assert(offsetof(ObjectLightUBO, lightFlags) == 96);
static_assert(offsetof(ObjectLightUBO, objectFlags) == 112);
static_assert(offsetof(ObjectLightUBO, lightPos) == 128);
static_assert(offsetof(ObjectLightUBO, lightDir) == 256);
static_assert(offsetof(ObjectLightUBO, lightColor) == 384);
static_assert(offsetof(ObjectLightUBO, lightEnabled) == 512);
static_assert(offsetof(ObjectLightUBO, lightDirectional) == 544);
static_assert(offsetof(ObjectLightUBO, lightmapBounds) == 576);
static_assert(sizeof(ObjectLightUBO) == 592);

// MaterialBlock std140 layout: mat4 = 64 bytes, vec4/ivec4 = 16 bytes.
static_assert(kMaxTexStages == 6);
static_assert(alignof(MaterialUBO) == 16);
static_assert(offsetof(MaterialUBO, texMatrix) == 0);
static_assert(offsetof(MaterialUBO, texConstColor) == 384);
static_assert(offsetof(MaterialUBO, constantColor) == 480);
static_assert(offsetof(MaterialUBO, colorModTint) == 496);
static_assert(offsetof(MaterialUBO, matParams) == 512);
static_assert(offsetof(MaterialUBO, texCoordSource) == 528);
static_assert(offsetof(MaterialUBO, texValid) == 560);
static_assert(offsetof(MaterialUBO, texIsCube) == 592);
static_assert(offsetof(MaterialUBO, texProjected) == 624);
static_assert(offsetof(MaterialUBO, texHasConst) == 656);
static_assert(offsetof(MaterialUBO, matFlags0) == 688);
static_assert(offsetof(MaterialUBO, matFlags1) == 704);
static_assert(offsetof(MaterialUBO, matFlags2) == 720);
static_assert(offsetof(MaterialUBO, matFlags3) == 736);
static_assert(offsetof(MaterialUBO, pbrParams) == 752);
static_assert(offsetof(MaterialUBO, combineOps) == 768);
static_assert(offsetof(MaterialUBO, combineArgs) == 896);
static_assert(offsetof(MaterialUBO, extraConstColors) == 1024);
static_assert(offsetof(MaterialUBO, exprRefs) == 1088);
static_assert(offsetof(MaterialUBO, combineInfo) == 1104);
static_assert(offsetof(MaterialUBO, fxParams) == 1120);
static_assert(offsetof(MaterialUBO, fxParams2) == 1136);
static_assert(offsetof(MaterialUBO, rimParams) == 1152);
static_assert(sizeof(MaterialUBO) == 1168);
static_assert(kSoftDepthTexUnit == kNormalMapTexUnit);
static_assert(kMaxCombineNodes == 8 && kMaxExtraConstColors == 4);
// Operand ranges must not overlap.
static_assert(kExprStageBase + static_cast<int>(kMaxTexStages) <= kExprConstBase);
static_assert(kExprConstBase + static_cast<int>(kMaxExtraConstColors) <= kExprVertexColor);
static_assert(kExprVertexColor < kExprNodeBase);

// FName lookup offsets (Core.so _ZNK7UObject11GetFullNameEPw).
static_assert(kUObjectNameOffset == 0x44);
static_assert(kFNameEntryNameOffset == 0x10);

// Sampler units must not collide and must stay within GL's guaranteed 16.
static_assert(kDetailTexUnit == kMaxTexStages);
static_assert(kLightmapTexUnit == kDetailTexUnit + 1);
static_assert(kCubeTexUnitBase == kLightmapTexUnit + 1);
static_assert(kNormalMapTexUnit == kCubeTexUnitBase + kMaxTexStages);
static_assert(kPbrOrmTexUnit == kNormalMapTexUnit + 1);
static_assert(kTexUnitCount == kPbrOrmTexUnit + 1 && kTexUnitCount <= 16);

// M1.3 A2: detail and normal-map binding and MaterialBlock flags.
void TestDetailAndNormalMap() {
    gFake = FakeGLState{};
    UrGLBackend b(&Quiet);
    CHECK(b.Init(&FakeProc));
    b.BeginFrame(8, 8);

    const std::uint8_t pixel[4] = {128, 128, 128, 255};
    TextureUploadDesc desc{};
    desc.revision = 1;
    desc.width = desc.height = desc.numMips = 1;
    desc.format = TexFormat::RGBA8;
    desc.mips[0][0] = {pixel, sizeof(pixel), 1, 1};
    desc.cacheId = 0x11;
    const GLuint detail = b.UploadTexture2D(desc);
    desc.cacheId = 0x22;
    const GLuint normal = b.UploadTexture2D(desc);
    CHECK(detail != 0 && normal != 0);

    const float verts[9] = {0};
    StreamLayout layout{};
    layout.streamCount = 1;
    layout.streams[0].vbo = b.UploadVertexBuffer(0x33, 1, verts, sizeof(verts));
    layout.streams[0].stride = 12;
    layout.streams[0].attribCount = 1;
    layout.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                    static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
    b.BindVertexStreams(layout);
    const auto draw = [&b](const MaterialDesc& m) {
        b.SetMaterial(m);
        b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    };

    MaterialDesc mat{};
    mat.hasDetail = true;
    mat.detailCacheId = 0x11;
    mat.detailScale = 4.0f;
    draw(mat);
    CHECK(gFake.lastMaterial.matFlags3[0] == 1 && gFake.lastMaterial.matFlags3[1] == 0);
    CHECK(Near(gFake.lastMaterial.matParams[1], 4.0f));
    CHECK(gFake.lastBoundTex2DUnit[kDetailTexUnit] == detail);

    mat = MaterialDesc{};
    mat.hasNormalMap = true;
    mat.normalMapCacheId = 0x22;
    draw(mat);
    CHECK(gFake.lastMaterial.matFlags3[0] == 0 && gFake.lastMaterial.matFlags3[1] == 1);
    CHECK(gFake.lastBoundTex2DUnit[kNormalMapTexUnit] == normal);

    // ORM goes to unit 15; its channel bits and scalars reach MaterialBlock.
    desc.cacheId = 0x44;
    const GLuint orm = b.UploadTexture2D(desc);
    mat = MaterialDesc{};
    mat.hasPbrOrm = true;
    mat.pbrOrmCacheId = 0x44;
    mat.ormChannels = 2;
    mat.roughness = 0.9f;
    mat.bareSkinMatte = true;
    mat.alphaCutout = 0.5f;
    mat.flipNormalY = true;
    draw(mat);
    CHECK(gFake.lastBoundTex2DUnit[kPbrOrmTexUnit] == orm);
    CHECK(gFake.lastMaterial.matFlags3[2] == 10 && gFake.lastMaterial.matFlags3[3] == 1);
    CHECK(Near(gFake.lastMaterial.matParams[2], 0.5f));
    CHECK(Near(gFake.lastMaterial.matParams[3], 1.0f));
    CHECK(Near(gFake.lastMaterial.pbrParams[0], 0.9f));

    // INI-only PBR has no texture: enabled, with no channel bits.
    mat.pbrOrmCacheId = 0;
    draw(mat);
    CHECK(gFake.lastMaterial.matFlags3[2] == 8);

    // The stock default leaves every modern feature off.
    draw(MaterialDesc{});
    CHECK(gFake.lastMaterial.matFlags3[1] == 0 && gFake.lastMaterial.matFlags3[2] == 0);
    CHECK(Near(gFake.lastMaterial.matParams[2], 0.0f));

    // Combine nodes reach MaterialBlock; the stock default has none.
    CHECK(gFake.lastMaterial.combineInfo[0] == 0 && gFake.lastMaterial.combineInfo[1] == 0x3f);
    for (int i = 0; i < 4; ++i) CHECK(gFake.lastMaterial.exprRefs[i] == kExprUnused);
    mat = MaterialDesc{};
    mat.mode = MaterialMode::Shader;
    mat.numCombineNodes = 1;
    mat.combineNodes[0].op = CombineOp::Add;
    mat.combineNodes[0].invertMask = true;
    mat.combineNodes[0].modulate4X = true;
    mat.combineNodes[0].arg1 = kExprConstBase;
    mat.combineNodes[0].arg2 = kExprVertexColor;
    mat.extraConstColors[0] = {0.25f, 0.5f, 0.75f, 1.0f};
    mat.diffuseExprRef = kExprNodeBase;
    mat.legacySlotMask = 0x0a;
    draw(mat);
    CHECK(gFake.lastMaterial.combineInfo[0] == 1 && gFake.lastMaterial.combineInfo[1] == 0x0a);
    CHECK(gFake.lastMaterial.combineOps[0][0] == 3 && gFake.lastMaterial.combineOps[0][2] == 5);
    CHECK(gFake.lastMaterial.combineArgs[0][0] == 8 && gFake.lastMaterial.combineArgs[0][1] == 12 &&
          gFake.lastMaterial.combineArgs[0][2] == -1);
    CHECK(Near(gFake.lastMaterial.extraConstColors[0][2], 0.75f));
    CHECK(gFake.lastMaterial.exprRefs[0] == 16 && gFake.lastMaterial.exprRefs[1] == -1);

    // A texture that is not cached leaves the feature off.
    mat = MaterialDesc{};
    mat.hasDetail = true;
    mat.detailCacheId = 0x99;
    draw(mat);
    CHECK(gFake.lastMaterial.matFlags3[0] == 0 && gFake.lastMaterial.matFlags3[1] == 0);
    b.Shutdown();
}

// M1.3 A1: scene FBO, MSAA, color correction and bloom.
void TestPostProcess() {
    gFake = FakeGLState{};
    UrGLBackend p(&Quiet);
    CHECK(p.Init(&FakeProc));

    // Fast path: render straight to FBO 0 with no extra pass.
    p.BeginFrame(64, 32);
    CHECK(gFake.boundFbo == 0);
    p.EndFrame();
    CHECK(gFake.drawArraysCalls == 0 && gFake.msStorageCalls == 0);

    // Color correction turns on the scene FBO and one composite pass into FBO 0.
    p.SetColorCorrection(0.6f, 0.5f, 1.0f);
    p.BeginFrame(64, 32);
    const GLuint scene = gFake.boundFbo;
    CHECK(scene != 0);
    p.EndFrame();
    CHECK(gFake.drawArraysCalls == 1 && gFake.lastDrawArraysFbo == 0 && gFake.boundFbo == 0);

    // ReadPixels mid-frame composites offscreen, then restores the scene FBO.
    p.BeginFrame(64, 32);
    std::vector<std::uint8_t> px(2 * 2 * 4);
    p.ReadPixels(2, 2, px.data(), false);
    CHECK(gFake.drawArraysCalls == 2 && gFake.lastDrawArraysFbo != 0 &&
          gFake.lastDrawArraysFbo != scene);
    CHECK(gFake.boundFbo == scene);

    // Leaving a render target returns to the scene FBO, including through PopState.
    CHECK(p.SetRenderTarget(0x1, 16, 16));
    CHECK(gFake.boundFbo != scene && gFake.boundFbo != 0);
    CHECK(p.SetRenderTarget(0, 0, 0));
    CHECK(gFake.boundFbo == scene);
    p.PushState();
    CHECK(p.SetRenderTarget(0x1, 16, 16));
    p.PopState();
    CHECK(gFake.boundFbo == scene);

    // Back to identity: scene buffers are released.
    int fbos = gFake.deleteFboCalls;
    int rbos = gFake.deleteRboCalls;
    int texs = gFake.deleteTexturesCalls;
    p.SetColorCorrection(0.5f, 0.5f, 1.0f);
    p.BeginFrame(64, 32);
    CHECK(gFake.boundFbo == 0);
    CHECK(gFake.deleteFboCalls == fbos + 1 && gFake.deleteRboCalls == rbos + 1 &&
          gFake.deleteTexturesCalls == texs + 1);

    // MSAA: multisample color + depth, resolve blit, then the copy blit.
    p.SetMsaaSamples(4);
    p.BeginFrame(64, 32);
    CHECK(gFake.boundFbo != 0 && gFake.msStorageCalls == 2 && gFake.lastSamples == 4);
    p.BeginFrame(64, 32);
    CHECK(gFake.msStorageCalls == 2); // unchanged config is reused
    const int blits = gFake.blitCalls;
    p.EndFrame();
    CHECK(gFake.blitCalls == blits + 2);
    p.SetMsaaSamples(64);
    p.BeginFrame(64, 32);
    CHECK(gFake.lastSamples == 8); // clamped to GL_MAX_SAMPLES

    // Viewport resize recreates the scene, resolve and copy buffers.
    fbos = gFake.deleteFboCalls;
    const int msBefore = gFake.msStorageCalls;
    p.BeginFrame(80, 40);
    CHECK(gFake.deleteFboCalls == fbos + 3 && gFake.msStorageCalls == msBefore + 2);

    // Helper perspective matrix and triangle vertex stream for 3D scene draws.
    Mat4 perspProj{};
    perspProj.m[0] = 1.0f;
    perspProj.m[5] = 1.0f;
    perspProj.m[10] = 1.002f;
    perspProj.m[11] = 1.0f;
    perspProj.m[14] = -2.002f;
    const float tri[9] = {0};
    StreamLayout sl{};
    sl.streamCount = 1;
    sl.streams[0].vbo = p.UploadVertexBuffer(0x9001, 1, tri, sizeof(tri));
    sl.streams[0].stride = 12;
    sl.streams[0].attribCount = 1;
    sl.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                static_cast<std::uint8_t>(VertexAttribType::Float3), 0};

    // Bloom (3D perspective frame): UI FBO, bright + two blur + scene->UI + UI->FBO0.
    p.SetMsaaSamples(0);
    p.SetBloom(true, 0.8f, 0.5f);
    int draws = 0;
    int endBlits = 0;
    for (const int toneMap : {0, 1}) {
        p.SetToneMap(toneMap, 1.0f);
        const int hdrBefore = gFake.colorTex16FCalls;
        p.BeginFrame(80, 40);
        // Two blur buffers; the scene itself is only HDR for tone mapping.
        CHECK(gFake.colorTex16FCalls == hdrBefore + (toneMap ? 3 : 2));
        p.SetTransform(TransformType::CameraToScreen, perspProj);
        p.BindVertexStreams(sl);
        p.SetMaterial(MaterialDesc{});
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(p.HasPerspectiveDraw());
        // BlendMode::Translucent in an active HDR scene uses additive (GL_ONE, GL_ONE), and
        // screen blend (GL_ONE, GL_ONE_MINUS_SRC_COLOR) in a 0..1 scene, offscreen RT / UI phase.
        const GLenum sceneDst = toneMap ? GL_ONE : GL_ONE_MINUS_SRC_COLOR;
        MaterialDesc trMat{};
        trMat.blendMode = BlendMode::Translucent;
        p.SetMaterial(trMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.lastBlendSrcRGB == GL_ONE && gFake.lastBlendDstRGB == sceneDst);
        CHECK(p.SetRenderTarget(0x2, 16, 16));
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.lastBlendSrcRGB == GL_ONE && gFake.lastBlendDstRGB == GL_ONE_MINUS_SRC_COLOR);
        CHECK(p.SetRenderTarget(0, 0, 0));
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.lastBlendSrcRGB == GL_ONE && gFake.lastBlendDstRGB == sceneDst);
        draws = gFake.drawArraysCalls;
        endBlits = gFake.blitCalls;
        gFake.compositeUniformCalls = 0;
        p.EndFrame();
        // Identity grade fast-blits ui_.fbo -> FBO 0 (4 fullscreen draws: bright + 2 blur + scene->UI).
        CHECK(gFake.drawArraysCalls == draws + 4 && gFake.blitCalls == endBlits + 2);
        CHECK(Near(gFake.firstCompositeParams[3], 0.5f)); // bloomIntensity active for 3D scene
        CHECK(Near(gFake.firstCompositeParams[4], static_cast<float>(toneMap)));
    }

    // Menu-only frame (0 perspective draws): skips bloom and tone mapping completely.
    p.SetToneMap(1, 1.5f);
    p.BeginFrame(80, 40);
    p.BindVertexStreams(sl);
    p.SetMaterial(MaterialDesc{});
    p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2); // affine identity proj only
    CHECK(!p.HasPerspectiveDraw());
    draws = gFake.drawArraysCalls;
    endBlits = gFake.blitCalls;
    gFake.compositeUniformCalls = 0;
    p.EndFrame();
    CHECK(gFake.drawArraysCalls == draws + 1 && gFake.blitCalls == endBlits + 2); // no bright/blur, fast blit
    CHECK(Near(gFake.firstCompositeParams[3], 0.0f)); // bloom skipped on menu-only frame
    CHECK(Near(gFake.firstCompositeParams[4], 0.0f)); // toneMap skipped on menu-only frame

    p.SetToneMap(0, 1.0f);
    fbos = gFake.deleteFboCalls;
    p.SetBloom(false, 0.8f, 0.5f);
    p.BeginFrame(80, 40);
    CHECK(gFake.boundFbo == 0 && gFake.deleteFboCalls == fbos + 4); // scene, 2 bloom, ui

    // ToneMap without Bloom: HDR scene + UI FBO, NO bloom targets.
    // Non-identity gamma runs GradeTexture into FBO 0 (2 draws: HDR->UI, UI->FBO0).
    p.SetToneMap(1, 1.5f);
    p.SetColorCorrection(0.5f, 0.5f, 1.2f);
    const int tmHdrBefore = gFake.colorTex16FCalls;
    p.BeginFrame(80, 40);
    CHECK(gFake.boundFbo != 0 && gFake.colorTex16FCalls == tmHdrBefore + 1);
    p.SetTransform(TransformType::CameraToScreen, perspProj);
    p.BindVertexStreams(sl);
    p.SetMaterial(MaterialDesc{});
    p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    draws = gFake.drawArraysCalls;
    gFake.compositeUniformCalls = 0;
    p.EndFrame();
    CHECK(gFake.drawArraysCalls == draws + 2 && gFake.lastDrawArraysFbo == 0); // HDR->UI, UI->FBO0
    CHECK(Near(gFake.firstCompositeParams[4], 1.0f));
    p.SetColorCorrection(0.5f, 0.5f, 1.0f);
    p.SetToneMap(0, 1.0f);

    // SoftParticles: creates depth-resolve FBO, rejects affine draws, selects URGL_SOFT on
    // perspective draws, caches depth, and re-blits after an interleaved zWrite draw.
    p.SetSoftParticles(true, 32.0f);
    p.BeginFrame(80, 40);
    CHECK(gFake.boundFbo != 0 && p.SoftShaderHandle() != 0);
    {
        p.BindVertexStreams(sl);
        MaterialDesc sm{};
        sm.softParticle = true;
        sm.zTest = true;
        sm.zWrite = false;
        sm.blendMode = BlendMode::Additive;
        p.SetMaterial(sm);
        const int blitsBefore = gFake.blitCalls;
        // Affine draw is excluded from soft particles.
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.blitCalls == blitsBefore);
        CHECK(p.ActiveProgramHandle() == p.ShaderHandle());
        // Perspective draw enables soft particles and blits scene depth once.
        p.SetTransform(TransformType::CameraToScreen, perspProj);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.blitCalls == blitsBefore + 1);
        CHECK(p.ActiveProgramHandle() == p.SoftShaderHandle());
        CHECK(gFake.lastBoundSampler[kSoftDepthTexUnit] == 0);
        CHECK(Near(gFake.lastMaterial.fxParams2[0], 32.0f));
        // Second soft draw reuses cached depth copy (no second blit).
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.blitCalls == blitsBefore + 1);
        // Interleaved opaque zWrite draw invalidates softDepthValid_ -> next soft draw re-blits.
        MaterialDesc opaque{};
        opaque.zTest = true;
        opaque.zWrite = true;
        p.SetMaterial(opaque);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        p.SetMaterial(sm);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.blitCalls == blitsBefore + 2);
    }
    p.SetSoftParticles(false, 24.0f);

    // Phase 3.4: SSR MRT ColorMaski / ClearBufferfv, StateDepth in-world sprite guard,
    // and full shutdown cleanup with every Phase 3.4 target active.
    {
        p.SetMsaaSamples(4);
        p.SetBloom(true, 0.8f, 0.5f);
        p.SetToneMap(1, 1.0f);
        p.SetSoftParticles(true, 24.0f);
        p.SetGtao(true, 0.75f, 24.0f);
        p.SetSsr(true, 1.0f);
        p.SetFxaa(true);
        p.SetSharpen(0.4f);

        const int clearBufsBefore = gFake.clearBufferfvCalls;
        p.BeginFrame(80, 40);
        CHECK(gFake.clearBufferfvCalls > clearBufsBefore);
        const int clearBufsAfterCreate = gFake.clearBufferfvCalls;
        // Lazy gbuf clear: Clear() masks off attachment 1 while clean and skips ClearBufferfv.
        p.Clear(true, 0, 0, 0, 1, true, 1, false, 0);
        CHECK(gFake.lastColorMask1 == GL_FALSE);
        CHECK(gFake.clearBufferfvCalls == clearBufsAfterCreate);

        StreamLayout ssrLayout{};
        ssrLayout.streamCount = 1;
        ssrLayout.streams[0].vbo = 1;
        ssrLayout.streams[0].stride = 12;
        ssrLayout.streams[0].attribCount = 1;
        ssrLayout.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                           static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
        p.BindVertexStreams(ssrLayout);

        // Perspective draw at StateDepth() == 1: stock draw BEFORE any glossy PBR keeps
        // ColorMaski(1) disabled and uses stock shader_.
        p.PushState();
        Mat4 persp = Mat4::Identity();
        persp.m[11] = 1.0f;
        persp.m[15] = 0.0f;
        p.SetTransform(TransformType::CameraToScreen, persp);
        MaterialDesc opMat{};
        opMat.blendMode = BlendMode::Overwrite;
        opMat.zTest = true;
        opMat.zWrite = true;
        p.SetMaterial(opMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(p.ActiveProgramHandle() == p.ShaderHandle());
        CHECK(gFake.lastColorMask1 == GL_FALSE);

        // Glossy PBR draw activates gbuf (pbrSsrShader_ + ColorMaski(1) = GL_TRUE).
        MaterialDesc pbrMat = opMat;
        pbrMat.hasPbrOrm = true;
        pbrMat.hasPbrRm = true;
        p.SetMaterial(pbrMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(p.ActiveProgramHandle() == p.PbrSsrShaderHandle());
        CHECK(gFake.lastColorMask1 == GL_TRUE);

        // Subsequent stock zWrite draw after glossy PBR uses stockSsrShader_ + ColorMaski(1)=TRUE.
        p.SetMaterial(opMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(p.ActiveProgramHandle() == p.StockSsrShaderHandle());
        CHECK(gFake.lastColorMask1 == GL_TRUE);

        // Invisible depth-writing portal keeps ColorMaski(1) enabled so stale gbuf is cleared.
        MaterialDesc invMat = opMat;
        invMat.blendMode = BlendMode::Invisible;
        invMat.zWrite = true;
        p.SetMaterial(invMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(p.ActiveProgramHandle() == p.StockSsrShaderHandle());
        CHECK(gFake.lastColorMask1 == GL_TRUE);

        // Transparent draw disables ColorMaski(1).
        MaterialDesc trMat = opMat;
        trMat.blendMode = BlendMode::AlphaBlend;
        trMat.zWrite = false;
        p.SetMaterial(trMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(gFake.lastColorMask1 == GL_FALSE);

        // It also applied the reflections and cleared the gbuf: stock draws are lean again.
        p.SetMaterial(opMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(p.ActiveProgramHandle() == p.ShaderHandle());
        CHECK(gFake.lastColorMask1 == GL_FALSE);

        // In-world affine sprite pushed deeper than perspective scope must NOT open UI phase early.
        p.PushState();
        p.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        p.SetMaterial(opMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(!p.InUiPhase());
        p.PopState();
        p.PopState(); // unwind back to depth 0 <= minPerspectiveDepth (1)

        // HUD affine draw at outer depth opens UI phase cleanly.
        p.SetTransform(TransformType::CameraToScreen, Mat4::Identity());
        p.SetMaterial(opMat);
        p.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        CHECK(p.InUiPhase());
        p.EndFrame();
    }

    // Shutdown with everything active releases every object.
    p.BeginFrame(80, 40);
    fbos = gFake.deleteFboCalls;
    rbos = gFake.deleteRboCalls;
    texs = gFake.deleteTexturesCalls;
    const int progs = gFake.deleteProgramCalls;
    const int vaos = gFake.deleteVaoCalls;
    p.Shutdown();
    // FBOs: scene, colorOnly, resolve, gbufResolve, 2 bloom, 2 gtao, ssr, ldr, ui, depthResolve,
    // appliedDepth, copy, 2 RTs = 16
    CHECK(gFake.deleteFboCalls == fbos + 16);
    // RBOs: MS color, ui depth, copy, 2 RT depths = 5 (MS depth uses depthTexMs)
    CHECK(gFake.deleteRboCalls == rbos + 5);
    // Texs: color, msaaGbuf, gbuf, depthTexMs, 2 bloom, 2 gtao, ssr, ldr, ui, depthResolve,
    // appliedDepth, 2 RTs, white, black cube = 17
    CHECK(gFake.deleteTexturesCalls == texs + 17);
    // Programs: 5 scene (stock, stockSsr, pbr, pbrSsr, soft) + 12 post = 17
    CHECK(gFake.deleteProgramCalls == progs + 17 && gFake.deleteVaoCalls == vaos + 2);

    // Environment variables (including Phase 3.3 & 3.4), fallback to FBO 0 when buffers fail, and
    // re-evaluation of failedConfig_ when color-grading requirement changes.
    setenv("URGL_MSAA", "4", 1);
    setenv("URGL_BLOOM", "1", 1);
    setenv("URGL_TONEMAP", "2", 1);
    setenv("URGL_EXPOSURE", "1.5", 1);
    setenv("URGL_SOFT_PARTICLES", "1", 1);
    setenv("URGL_SOFT_PARTICLE_DEPTH", "40", 1);
    setenv("URGL_GTAO", "1", 1);
    setenv("URGL_GTAO_STRENGTH", "1.0", 1);
    setenv("URGL_GTAO_RADIUS", "32", 1);
    setenv("URGL_SSR", "1", 1);
    setenv("URGL_SSR_STRENGTH", "0.8", 1);
    setenv("URGL_FXAA", "1", 1);
    setenv("URGL_SHARPEN", "0.5", 1);
    UrGLBackend e(&Quiet);
    CHECK(e.Init(&FakeProc));
    unsetenv("URGL_MSAA");
    unsetenv("URGL_BLOOM");
    unsetenv("URGL_TONEMAP");
    unsetenv("URGL_EXPOSURE");
    unsetenv("URGL_SOFT_PARTICLES");
    unsetenv("URGL_SOFT_PARTICLE_DEPTH");
    unsetenv("URGL_GTAO");
    unsetenv("URGL_GTAO_STRENGTH");
    unsetenv("URGL_GTAO_RADIUS");
    unsetenv("URGL_SSR");
    unsetenv("URGL_SSR_STRENGTH");
    unsetenv("URGL_FXAA");
    unsetenv("URGL_SHARPEN");
    int ms = gFake.msStorageCalls;
    const int msTex = gFake.texImage2DMultisampleCalls;
    e.BeginFrame(64, 32);
    CHECK(gFake.boundFbo != 0 && gFake.msStorageCalls == ms + 1 &&
          gFake.texImage2DMultisampleCalls == msTex + 2 && gFake.lastTexMsSamples == 4);
    gFake.failFbo = true;
    e.SetMsaaSamples(2);
    e.BeginFrame(64, 32);
    CHECK(gFake.boundFbo == 0);
    ms = gFake.msStorageCalls;
    e.BeginFrame(64, 32);
    CHECK(gFake.msStorageCalls == ms); // failed config is not retried every frame
    draws = gFake.drawArraysCalls;
    e.EndFrame();
    CHECK(gFake.drawArraysCalls == draws);
    // Changing grading requirement (identity -> non-identity) must retry target creation.
    gFake.failFbo = false;
    e.SetColorCorrection(0.5f, 0.5f, 1.5f);
    e.BeginFrame(64, 32);
    CHECK(gFake.boundFbo != 0);

    // Non-MSAA SSR draw + apply must NEVER sample a texture attached to COLOR_ATTACHMENT1 of the
    // currently bound draw FBO (no OpenGL 4.3 §9.3.1 feedback loop).
    e.SetMsaaSamples(0);
    e.SetSsr(true, 1.0f);
    gFake.ssrFeedbackLoopSeen = false;
    e.BeginFrame(64, 32);
    {
        StreamLayout ssrSl{};
        ssrSl.streamCount = 1;
        ssrSl.streams[0].vbo = 1;
        ssrSl.streams[0].stride = 12;
        ssrSl.streams[0].attribCount = 1;
        ssrSl.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                       static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
        e.BindVertexStreams(ssrSl);
        e.SetTransform(TransformType::CameraToScreen, perspProj);
        MaterialDesc pbr{};
        pbr.zTest = true;
        pbr.zWrite = true;
        pbr.hasPbrOrm = true;
        pbr.hasPbrRm = true;
        pbr.roughness = 0.05f;
        pbr.metallic = 1.0f;
        e.SetMaterial(pbr);
        e.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
        e.EndFrame();
    }
    CHECK(!gFake.ssrFeedbackLoopSeen);
    e.Shutdown();

    // Failed post shader initialization must not be retried every frame.
    {
        UrGLBackend f(&Quiet);
        CHECK(f.Init(&FakeProc));
        f.SetBloom(true, 0.8f, 0.5f);
        gFake.failLink = true;
        f.BeginFrame(64, 32);
        CHECK(gFake.boundFbo == 0);
        const int shadersAfterFail = gFake.createShaderCalls;
        f.BeginFrame(64, 32);
        CHECK(gFake.createShaderCalls == shadersAfterFail);
        gFake.failLink = false;
        f.Shutdown();
    }
}

} // namespace

int main() {
    // M1.1 & M1.2 ABI layout invariants.
    CHECK(sizeof(UObject) == 0x50);
    CHECK(sizeof(URenderDevice) == 0xe8);
    CHECK(sizeof(FRenderCaps) == 16);
    // Terrain layers are drawn one by one with their alpha maps, never as summed weights.
    CHECK(offsetof(FRenderCaps, TerrainWeightMaps) == 0xc);
    CHECK(kRenderCaps.TerrainWeightMaps == 0);
    CHECK(sizeof(FVertexComponent) == 8);
    CHECK(offsetof(FVertexComponent, Type) == 0);
    CHECK(offsetof(FVertexComponent, Function) == 4);
    CHECK(sizeof(FDynamicLight) == 0x48);
    CHECK(offsetof(FDynamicLight, Actor) == 0x00);
    CHECK(offsetof(FDynamicLight, ColorR) == 0x0c);
    CHECK(offsetof(FDynamicLight, Position) == 0x1c);
    CHECK(offsetof(FDynamicLight, Direction) == 0x28);
    CHECK(offsetof(FDynamicLight, Radius) == 0x34);
    CHECK(offsetof(FDynamicLight, Alpha) == 0x44);
    CHECK(kVtEntries == 47);
    CHECK(kViewportResizeSlot == 34);
    CHECK(kViewportGetWindowSlot == 40);
    CHECK(kUMaterialPreSetMaterialSlot == 29);
    CHECK(kUMaterialCheckFallbackSlot == 36);
    CHECK(kUBitmapGetRenderInterfaceSlot == 38);
    CHECK(kUBitmapGetSlot == 39);
    CHECK(CT_Float4 == 0 && CT_Float3 == 1 && CT_Float2 == 2 && CT_Float1 == 3 && CT_Color == 4);
    CHECK(CF_Never == 1 && CF_Always == 8);
    CHECK(SO_Keep == 1 && SO_Decrement == 8);
    CHECK(TEXF_DXT1 == 3 && TEXF_RGBA8 == 5 && TEXF_DXT3 == 7 && TEXF_DXT5 == 8);

    // ViewportTimeSeconds helper chain.
    alignas(8) BYTE fakeLevel[0x580]{};
    const float expectedTime = 42.5f;
    std::memcpy(fakeLevel + kLevelTimeSecondsOffset, &expectedTime, sizeof(expectedTime));
    alignas(8) BYTE fakeActor[0x100]{};
    void* levelPtr = fakeLevel;
    std::memcpy(fakeActor + kActorLevelOffset, &levelPtr, sizeof(levelPtr));
    fakeActor[kActorLightEffectOffset] = LE_Sunlight;
    alignas(8) BYTE fakeViewport[0x100]{};
    void* actorPtr = fakeActor;
    std::memcpy(fakeViewport + kViewportActorOffset, &actorPtr, sizeof(actorPtr));
    CHECK(Near(ViewportTimeSeconds(reinterpret_cast<const UViewport*>(fakeViewport)), 42.5f));
    FDynamicLight dl{};
    dl.Actor = fakeActor;
    CHECK(LightEffectOf(&dl) == LE_Sunlight);

    // Mat4 row-major multiply: translate(1, 2, 3) * scale(2, 3, 4) -> translation (2, 6, 12).
    Mat4 tr = Mat4::Identity();
    tr.m[12] = 1.0f;
    tr.m[13] = 2.0f;
    tr.m[14] = 3.0f;
    Mat4 sc = Mat4::Identity();
    sc.m[0] = 2.0f;
    sc.m[5] = 3.0f;
    sc.m[10] = 4.0f;
    const Mat4 prod = Mat4::Multiply(tr, sc);
    CHECK(Near(prod.m[0], 2.0f) && Near(prod.m[5], 3.0f) && Near(prod.m[10], 4.0f));
    CHECK(Near(prod.m[12], 2.0f) && Near(prod.m[13], 6.0f) && Near(prod.m[14], 12.0f));

    // Color4f BGRA round-trip.
    const Color4f c = Color4f::FromBGRA(0x80ff4000u); // A=128, R=255, G=64, B=0
    CHECK(Near(c.r, 1.0f) && Near(c.b, 0.0f) && c.ToBGRA() == 0x80ff4000u);

    UrGLBackend broken(&Quiet);
    CHECK(!broken.Init(&MissingProc));
    CHECK(!broken.Ready());

    gFake = FakeGLState{};
    unsetenv("URGL_GL_DEBUG");
    unsetenv("URGL_MSAA");
    unsetenv("URGL_BLOOM");
    UrGLBackend b(&Quiet);
    CHECK(b.Init(&FakeProc));
    CHECK(b.ShaderHandle() != 0);
    CHECK(b.QuadIndexBuffer() != 0);
    CHECK(gFake.debugCallbackCalls == 0); // P-7: debug output gated on URGL_GL_DEBUG
    // V10: 4 trilinear + lightmap/RT + 4 nearest (noSmooth) + nearest clamp
    CHECK(gFake.genSamplersCalls == 10);
    CHECK(Near(gFake.samplerLodBias[gFake.samplerIds[0]], -0.5f));
    CHECK(Near(gFake.samplerLodBias[gFake.samplerIds[3]], -0.5f));
    CHECK(Near(gFake.samplerLodBias[gFake.samplerIds[4]], 0.0f));
    CHECK(gFake.samplerIds[8] != 0 &&
          Near(gFake.samplerLodBias[gFake.samplerIds[5]], 0.0f) &&
          Near(gFake.samplerLodBias[gFake.samplerIds[8]], 0.0f));
    CHECK(gFake.uboBindings[0] != 0 && gFake.uboBindings[1] != 0 && gFake.uboBindings[2] != 0);

    gFake.stencilMaskCalls = 0;
    gFake.lastStencilMask = 0;
    b.BeginFrame(4, 10);
    CHECK(b.State().viewport.w == 4 && b.State().viewport.h == 10);
    CHECK(gFake.stencilMaskCalls == 1 && gFake.lastStencilMask == 0xffffffffu);

    // Top-left engine rectangle becomes bottom-left GL rectangle.
    b.SetViewport(1, 2, 3, 4);
    CHECK(gFake.viewportArgs[0] == 1 && gFake.viewportArgs[1] == 4 && gFake.viewportArgs[2] == 3 &&
          gFake.viewportArgs[3] == 4);

    // Push/Pop transforms, lights, fog, and materials.
    b.SetTransform(TransformType::LocalToWorld, tr);
    LightDesc sun{};
    sun.enabled = true;
    sun.directional = true;
    sun.color = {1.0f, 0.9f, 0.8f};
    b.SetLight(0, sun);
    FogDesc fog{true, 100.0f, 500.0f, {0.1f, 0.2f, 0.3f, 1.0f}};
    b.SetFog(fog);
    MaterialDesc mat{};
    mat.mode = MaterialMode::Shader;
    mat.blendMode = BlendMode::AlphaBlend;
    mat.detailScale = 4.0f;
    b.SetMaterial(mat);

    b.PushState();
    b.SetViewport(0, 0, 2, 2);
    b.State().zBias = 7;
    b.SetTransform(TransformType::LocalToWorld, sc);
    b.SetLight(0, LightDesc{});
    b.SetFog(FogDesc{});
    b.SetMaterial(MaterialDesc{});
    b.PopState();
    CHECK(b.State().viewport.w == 3 && b.State().zBias == 0);
    CHECK(gFake.viewportArgs[1] == 4);
    CHECK(Near(b.State().model.m[12], 1.0f));
    CHECK(b.State().lights[0].enabled && b.State().lights[0].directional);
    CHECK(b.State().fog.enabled && Near(b.State().fog.end, 500.0f));
    CHECK(b.State().material.mode == MaterialMode::Shader &&
          Near(b.State().material.detailScale, 4.0f));

    b.PopState(); // underflow is ignored
    CHECK(b.StateDepth() == 0);
    for (std::size_t i = 0; i < UrGLBackend::kMaxStateDepth + 3; ++i) b.PushState();
    CHECK(b.StateDepth() == UrGLBackend::kMaxStateDepth + 3);
    for (std::size_t i = 0; i < UrGLBackend::kMaxStateDepth + 3; ++i) b.PopState();
    CHECK(b.StateDepth() == 0);

    // ReadPixels orientation & alpha forcing.
    std::vector<std::uint8_t> px(2 * 3 * 4);
    b.ReadPixels(2, 3, px.data(), false);
    CHECK(gFake.packAlignment == 1);
    CHECK(px[0] == 2 && px[2 * 2 * 4] == 0); // top row first
    CHECK(px[3] == 0xff);
    b.ReadPixels(2, 3, px.data(), true);
    CHECK(px[0] == 0 && px[2 * 2 * 4] == 2);

    // Resource caches: hit, revision update, flush, and FlushAllResources.
    const float verts[12] = {0};
    const int bufCallsBefore = gFake.bufferDataCalls;
    const GLuint vbo1 = b.UploadVertexBuffer(0x101, 1, verts, sizeof(verts));
    CHECK(vbo1 != 0 && !b.ResourceCached(0x999) && b.ResourceCached(0x101));
    CHECK(b.UploadVertexBuffer(0x101, 1, verts, sizeof(verts)) == vbo1);
    CHECK(gFake.bufferDataCalls == bufCallsBefore + 1); // cache hit skips upload
    CHECK(b.UploadVertexBuffer(0x101, 2, verts, sizeof(verts)) == vbo1);
    CHECK(gFake.bufferDataCalls == bufCallsBefore + 2); // revision change re-uploads

    const std::uint16_t indices[3] = {0, 1, 2};
    CHECK(gFake.elementArrayBindCalls == 0); // Init uploads quadIbo via GL_ARRAY_BUFFER
    const GLuint ibo1 = b.UploadIndexBuffer(0x202, 1, indices, sizeof(indices), 2);
    CHECK(ibo1 != 0 && b.ResourceCached(0x202));
    CHECK(b.UploadDynamicIndexBuffer(indices, sizeof(indices), 2) != 0);
    CHECK(gFake.elementArrayBindCalls == 0); // IBO uploads never touch GL_ELEMENT_ARRAY_BUFFER

    // Compressed DXT1 2D texture + cubemap cache.
    const std::uint8_t dxtBlock[8]{};
    TextureUploadDesc tdesc{};
    tdesc.cacheId = 0x303;
    tdesc.revision = 1;
    tdesc.width = 4;
    tdesc.height = 4;
    tdesc.numMips = 1;
    tdesc.format = TexFormat::DXT1;
    tdesc.mips[0][0] = {dxtBlock, sizeof(dxtBlock), 4, 4};
    const int compBefore = gFake.compressedTexImage2DCalls;
    const GLuint tex1 = b.UploadTexture2D(tdesc);
    CHECK(tex1 != 0 && b.LookupTexture(0x303) == tex1);
    CHECK(gFake.compressedTexImage2DCalls == compBefore + 1);
    CHECK(b.UploadTexture2D(tdesc) == tex1);
    CHECK(gFake.compressedTexImage2DCalls == compBefore + 1); // cache hit

    const std::uint8_t pixel4[4] = {255, 0, 0, 255};
    TextureUploadDesc cdesc{};
    cdesc.cacheId = 0x404;
    cdesc.revision = 1;
    cdesc.width = 1;
    cdesc.height = 1;
    cdesc.numMips = 1;
    cdesc.format = TexFormat::RGBA8;
    cdesc.isCubemap = true;
    for (std::size_t f = 0; f < kMaxCubemapFaces; ++f) {
        cdesc.mips[f][0] = {pixel4, sizeof(pixel4), 1, 1};
    }
    const int tex2dBefore = gFake.texImage2DCalls;
    const GLuint cube1 = b.UploadCubemap(cdesc);
    bool isCube = false;
    CHECK(cube1 != 0 && b.LookupTexture(0x404, &isCube) == cube1 && isCube);
    CHECK(gFake.texImage2DCalls == tex2dBefore + 6);

    // Render target FBO cache + bind/restore.
    CHECK(b.SetRenderTarget(0x505, 64, 32));
    CHECK(b.ResourceCached(0x505) && b.State().offscreenTarget && gFake.boundFbo != 0);
    CHECK(b.State().viewport.w == 64 && b.State().viewport.h == 32);
    CHECK(b.LookupTexture(0x505) != 0);
    b.ResolveRenderTarget(0x505);
    CHECK(b.SetRenderTarget(0, 0, 0));
    CHECK(!b.State().offscreenTarget && gFake.boundFbo == 0);
    // Restores the saved main sub-viewport rather than clobbering to full window size.
    CHECK(b.State().viewport.x == 1 && b.State().viewport.y == 2 &&
          b.State().viewport.w == 3 && b.State().viewport.h == 4);
    CHECK(gFake.viewportArgs[0] == 1 && gFake.viewportArgs[1] == 4 &&
          gFake.viewportArgs[2] == 3 && gFake.viewportArgs[3] == 4);

    // Draw calls: indexed DrawPrimitive, non-indexed DrawPrimitive, DrawQuads, DrawDynQuads.
    StreamLayout layout{};
    layout.streamCount = 1;
    layout.streams[0].cacheId = 0x101;
    layout.streams[0].vbo = vbo1;
    layout.streams[0].stride = 24;
    layout.streams[0].attribCount = 3;
    layout.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                    static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
    layout.streams[0].attribs[1] = {static_cast<std::uint8_t>(VertexAttribFunc::Diffuse),
                                    static_cast<std::uint8_t>(VertexAttribType::Color), 12};
    layout.streams[0].attribs[2] = {static_cast<std::uint8_t>(VertexAttribFunc::TexCoord0),
                                    static_cast<std::uint8_t>(VertexAttribType::Float2), 16};
    b.BindVertexStreams(layout);
    b.BindIndexBuffer(0x202, ibo1, 2, 5);
    b.State().zBias = 2;
    b.State().stencil.compareFunc = CF_Equal;
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.drawElementsBaseVertexCalls == 1 && gFake.lastDrawCount == 3 &&
          gFake.lastBaseVertex == 5 && gFake.blendEnabled &&
          gFake.lastBlendSrcRGB == GL_SRC_ALPHA && gFake.polygonOffsetEnabled &&
          gFake.stencilEnabled);

    b.BindIndexBuffer(0, 0, 2, 0);
    b.DrawPrimitive(PrimitiveType::TriangleStrip, 2, 3, 0, 4);
    CHECK(gFake.drawArraysCalls == 1 && gFake.lastDrawMode == GL_TRIANGLE_STRIP &&
          gFake.lastDrawCount == 5);

    b.DrawQuads(10, 4);
    CHECK(gFake.drawElementsBaseVertexCalls == 2 && gFake.lastDrawCount == 24 &&
          gFake.lastBaseVertex == 10);

    std::uint8_t* dynBuf = nullptr;
    CHECK(b.LockScratch(&dynBuf, 100, 32) == 100 && dynBuf != nullptr);
    CHECK(b.ScratchSize() >= 100 * 64);
    CHECK(b.LockScratch(&dynBuf, 10, 32) == 0); // double lock rejected cleanly
    b.UnlockScratch();
    CHECK(b.LockScratch(&dynBuf, -5, -5) == 0 && dynBuf == nullptr);
    const int subDataBefore = gFake.arrayBufferSubDataCalls;
    b.DrawDynQuads(2, 24, DBC_Position | DBC_Diffuse | DBC_TexCoord0);
    CHECK(gFake.drawElementsCalls == 1 && gFake.lastDrawCount == 12 &&
          gFake.arrayBufferSubDataCalls == subDataBefore + 1);
    const GLintptr firstDynOff = gFake.lastArraySubDataOffset;
    const int orphansBefore = gFake.dynVboOrphanCalls;
    b.DrawDynQuads(2, 24, DBC_Position | DBC_Diffuse | DBC_TexCoord0);
    CHECK(gFake.dynVboOrphanCalls == orphansBefore); // P-2: ring buffer does not orphan per draw
    const GLintptr secondDynOff = gFake.lastArraySubDataOffset;
    CHECK(secondDynOff > firstDynOff && (secondDynOff % 16) == 0); // 16-byte aligned append

    // P-2 legacy compatibility: UploadDynamicVertexBuffer without outByteOffset + BindVertexStreams(baseOffset=0).
    std::int32_t explicitOff = -1;
    const GLuint dynV = b.UploadDynamicVertexBuffer(verts, sizeof(verts), &explicitOff);
    CHECK(dynV != 0 && explicitOff > secondDynOff && (explicitOff % 16) == 0);
    const GLuint dynLegacy = b.UploadDynamicVertexBuffer(verts, sizeof(verts));
    CHECK(dynLegacy == dynV);
    StreamLayout legLayout{};
    legLayout.streamCount = 1;
    legLayout.streams[0].vbo = dynLegacy;
    legLayout.streams[0].stride = 12;
    legLayout.streams[0].baseOffset = 0;
    legLayout.streams[0].attribCount = 1;
    legLayout.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                       static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
    b.BindVertexStreams(legLayout);
    CHECK(b.State().streams.streams[0].baseOffset > explicitOff);

    // P-1/P-3/P-4: identical repeat draw skips UBO uploads, VAO rebind, program rebind, texture binds.
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    const int uboBefore = gFake.uboSubDataCalls;
    const int vaoBefore = gFake.bindVertexArrayCalls;
    const int progBefore = gFake.useProgramCalls;
    const int texBefore = gFake.bindTextureCalls;
    const int activeBefore = gFake.activeTextureCalls;
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.uboSubDataCalls == uboBefore);
    CHECK(gFake.bindVertexArrayCalls == vaoBefore);
    CHECK(gFake.useProgramCalls == progBefore);
    CHECK(gFake.bindTextureCalls == texBefore);
    CHECK(gFake.activeTextureCalls == activeBefore);

    // P-1 + V7: changing only MaterialDesc specular flags uploads only MaterialBlock.
    MaterialDesc specMat = b.State().material;
    specMat.mode = MaterialMode::Shader;
    specMat.performLightingOnSpecular = true;
    specMat.modulateSpecular2X = true;
    b.SetMaterial(specMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.uboSubDataCalls == uboBefore + 1);
    CHECK(gFake.lastUboSubDataSize == static_cast<int>(sizeof(MaterialUBO)));
    CHECK(gFake.lastMaterial.matFlags0[0] == static_cast<std::int32_t>(MaterialMode::Shader));
    CHECK(gFake.lastMaterial.matFlags2[2] == 1 && gFake.lastMaterial.matFlags2[3] == 1);

    // P2: zTest=false && zWrite=true keeps GL_DEPTH_TEST enabled with GL_ALWAYS.
    MaterialDesc zwMat = specMat;
    zwMat.zTest = false;
    zwMat.zWrite = true;
    b.SetMaterial(zwMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.depthEnabled && gFake.lastDepthFunc == GL_ALWAYS && gFake.lastDepthMask == GL_TRUE);
    zwMat.zWrite = false;
    b.SetMaterial(zwMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(!gFake.depthEnabled && gFake.lastDepthMask == GL_FALSE);

    // P-3: dropping attributes calls DisableVertexAttribArray only for dropped bits.
    b.BindVertexStreams(layout); // 3 attribs (0, 2, 4)
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    const int disBefore = gFake.disableAttribCalls;
    b.BindVertexStreams(legLayout); // 1 attrib (0) -> drops 2 and 4
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.disableAttribCalls == disBefore + 2);

    // Texture swizzle reset when reusing a texture handle across grayscale and RGBA8.
    const std::uint8_t l8px[1] = {128};
    TextureUploadDesc sdesc{};
    sdesc.cacheId = 0x606;
    sdesc.revision = 1;
    sdesc.width = 1;
    sdesc.height = 1;
    sdesc.numMips = 1;
    sdesc.format = TexFormat::L8;
    sdesc.mips[0][0] = {l8px, sizeof(l8px), 1, 1};
    const GLuint l8Tex = b.UploadTexture2D(sdesc);
    CHECK(l8Tex != 0 && gFake.lastSwizzleTarget == GL_TEXTURE_2D &&
          gFake.lastSwizzle[0] == static_cast<GLint>(GL_RED) &&
          gFake.lastSwizzle[1] == static_cast<GLint>(GL_RED) &&
          gFake.lastSwizzle[2] == static_cast<GLint>(GL_RED) &&
          gFake.lastSwizzle[3] == static_cast<GLint>(GL_ONE));
    sdesc.revision = 2;
    sdesc.format = TexFormat::RGBA8;
    sdesc.mips[0][0] = {pixel4, sizeof(pixel4), 1, 1};
    CHECK(b.UploadTexture2D(sdesc) == l8Tex &&
          gFake.lastSwizzle[0] == static_cast<GLint>(GL_RED) &&
          gFake.lastSwizzle[1] == static_cast<GLint>(GL_GREEN) &&
          gFake.lastSwizzle[2] == static_cast<GLint>(GL_BLUE) &&
          gFake.lastSwizzle[3] == static_cast<GLint>(GL_ALPHA));
    const std::uint16_t g16px[1] = {32768};
    sdesc.revision = 3;
    sdesc.format = TexFormat::G16;
    sdesc.mips[0][0] = {g16px, sizeof(g16px), 1, 1};
    CHECK(b.UploadTexture2D(sdesc) == l8Tex &&
          gFake.lastSwizzle[1] == static_cast<GLint>(GL_RED) &&
          gFake.lastSwizzle[3] == static_cast<GLint>(GL_ONE));

    TextureUploadDesc scube{};
    scube.cacheId = 0x707;
    scube.revision = 1;
    scube.width = 1;
    scube.height = 1;
    scube.numMips = 1;
    scube.format = TexFormat::L8;
    scube.isCubemap = true;
    for (std::size_t f = 0; f < kMaxCubemapFaces; ++f) scube.mips[f][0] = {l8px, 1, 1, 1};
    const GLuint l8Cube = b.UploadCubemap(scube);
    CHECK(l8Cube != 0 && gFake.lastSwizzleTarget == GL_TEXTURE_CUBE_MAP &&
          gFake.lastSwizzle[1] == static_cast<GLint>(GL_RED) &&
          gFake.lastSwizzle[3] == static_cast<GLint>(GL_ONE));
    scube.revision = 2;
    scube.format = TexFormat::RGBA8;
    for (std::size_t f = 0; f < kMaxCubemapFaces; ++f) scube.mips[f][0] = {pixel4, 4, 1, 1};
    CHECK(b.UploadCubemap(scube) == l8Cube &&
          gFake.lastSwizzle[1] == static_cast<GLint>(GL_GREEN) &&
          gFake.lastSwizzle[3] == static_cast<GLint>(GL_ALPHA));

    // Offscreen Y-flip uniform and cull-face inversion.
    b.State().material.twoSided = false;
    b.State().cullMode = static_cast<int>(CullMode::CW);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastFlipY == 0 && gFake.lastCullFace == GL_BACK);
    CHECK(b.SetRenderTarget(0x505, 64, 32));
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastFlipY == 1 && gFake.lastCullFace == GL_FRONT);
    b.State().cullMode = static_cast<int>(CullMode::CCW);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastFlipY == 1 && gFake.lastCullFace == GL_BACK);
    CHECK(b.SetRenderTarget(0, 0, 0));

    // Flush single resource & FlushAllResources also clear handles saved in PushState stack.
    b.BindVertexStreams(layout);
    b.BindIndexBuffer(0x202, ibo1, 2, 5);
    b.PushState();
    const int delBufBefore = gFake.deleteBuffersCalls;
    const int delTexBefore = gFake.deleteTexturesCalls;
    const int delFboBefore = gFake.deleteFboCalls;
    b.FlushResource(0x101);
    CHECK(!b.ResourceCached(0x101) && gFake.deleteBuffersCalls == delBufBefore + 1);
    b.PopState();
    CHECK(b.State().streams.streams[0].cacheId == 0 && b.State().streams.streams[0].vbo == 0);
    CHECK(b.State().indexBufferCacheId == 0x202 && b.State().indexBufferHandle == ibo1);

    b.PushState();
    b.FlushAllResources();
    b.PopState();
    CHECK(b.State().indexBufferCacheId == 0 && b.State().indexBufferHandle == 0);
    CHECK(b.State().streams.streamCount == 0);
    CHECK(!b.ResourceCached(0x202) && !b.ResourceCached(0x303) && !b.ResourceCached(0x404) &&
          !b.ResourceCached(0x505) && !b.ResourceCached(0x606) && !b.ResourceCached(0x707));
    CHECK(gFake.deleteBuffersCalls == delBufBefore + 2);
    CHECK(gFake.deleteTexturesCalls == delTexBefore + 5); // dxt + cube + rt + l8tex + l8cube
    CHECK(gFake.deleteFboCalls == delFboBefore + 1);

    // Final M1.2 sign-off regressions: (1) modulateLighting2X, (3) StencilMask on BeginFrame,
    // (4) RT resize clears cached texture binding, (5) double-buffered dynamic VBO rotation.
    const GLuint regVbo = b.UploadVertexBuffer(0x750, 1, verts, sizeof(verts));
    StreamLayout regLayout = layout;
    regLayout.streams[0].cacheId = 0x750;
    regLayout.streams[0].vbo = regVbo;
    b.BindVertexStreams(regLayout);
    // Flushed index buffer must suppress draws until explicitly rebound (including nullptr).
    CHECK(b.State().indexBufferInvalid);
    b.BindIndexBuffer(0, 0, 2, 0);
    CHECK(!b.State().indexBufferInvalid);
    StencilDesc stMask{};
    stMask.compareFunc = CF_Equal;
    stMask.writeMask = 0x0fu;
    b.SetStencil(stMask);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastStencilMask == 0x0fu);

    gFake.stencilMaskCalls = 0;
    gFake.lastStencilMask = 0;
    b.BeginFrame(4, 10);
    CHECK(gFake.stencilMaskCalls == 1 && gFake.lastStencilMask == 0xffffffffu);

    // (1) MaterialDesc::modulateLighting2X updates ObjectLightUBO::lightFlags[2] without SetLighting.
    b.BindVertexStreams(regLayout);
    b.SetLighting(false, true, true, 0, false);
    MaterialDesc modMat{};
    modMat.modulateLighting2X = true;
    b.SetMaterial(modMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastObjectLight.lightFlags[2] == 1);
    modMat.modulateLighting2X = false;
    b.SetMaterial(modMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastObjectLight.lightFlags[2] == 0);
    b.State().material.modulateLighting2X = true;
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastObjectLight.lightFlags[2] == 1);

    // (1b) 3D TexCoord0 stream sets ObjectLightUBO::objectFlags[2] and resets on 2D stream;
    //      preserveSpecularOverlay sets bit 7 (128) in MaterialUBO::combineInfo[3].
    static_assert(kRenderDeviceSupportsCubemapsOffset == 0x78);
    static_assert(kRenderDeviceSupportsZTrickOffset == 0x7c);
    static_assert(kRenderDeviceSupportsRenderTargetsOffset == 0x80);
    static_assert(kRenderDeviceSupportsAuxRenderTargetsOffset == 0x84);
    static_assert(kRenderDeviceSupportsNpotOffset == 0x88);
    static_assert(kRenderDeviceSupportsNpotOffset + sizeof(UBOOL) <= kRenderDeviceSize);
    static_assert(kUMaterialFallbackMaterialOffset == 0x50);
    static_assert(kUProjectorMaterialGradientMatrixOffset == 0xcc);

    StreamLayout uv3Layout = regLayout;
    uv3Layout.streams[0].attribCount = 2;
    uv3Layout.streams[0].attribs[0] = {static_cast<std::uint8_t>(VertexAttribFunc::Position),
                                       static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
    uv3Layout.streams[0].attribs[1] = {static_cast<std::uint8_t>(VertexAttribFunc::TexCoord0),
                                       static_cast<std::uint8_t>(VertexAttribType::Float3), 0};
    b.BindVertexStreams(uv3Layout);
    MaterialDesc ovMat{};
    ovMat.preserveSpecularOverlay = true;
    b.SetMaterial(ovMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastObjectLight.objectFlags[2] == 1);
    CHECK((gFake.lastMaterial.combineInfo[3] & 128) != 0);

    b.BindVertexStreams(regLayout);
    ovMat.preserveSpecularOverlay = false;
    b.SetMaterial(ovMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastObjectLight.objectFlags[2] == 0);
    CHECK((gFake.lastMaterial.combineInfo[3] & 128) == 0);

    // (4) Resizing a render target forgets its old texture handle so a reused ID is rebound.
    CHECK(b.SetRenderTarget(0x555, 32, 32));
    const GLuint rtTex1 = b.LookupTexture(0x555);
    CHECK(rtTex1 != 0);
    TextureUploadDesc auxDesc{};
    auxDesc.cacheId = 0x556;
    auxDesc.revision = 1;
    auxDesc.width = 1;
    auxDesc.height = 1;
    auxDesc.numMips = 1;
    auxDesc.format = TexFormat::RGBA8;
    auxDesc.mips[0][0] = {pixel4, sizeof(pixel4), 1, 1};
    const GLuint auxTex = b.UploadTexture2D(auxDesc);
    CHECK(auxTex != 0);
    CHECK(b.SetRenderTarget(0, 0, 0));
    MaterialDesc rtMat{};
    rtMat.stages[0].isValid = true;
    rtMat.stages[0].texCacheId = 0x555;
    rtMat.stages[1].isValid = true;
    rtMat.stages[1].texCacheId = 0x556;
    b.SetMaterial(rtMat);
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    CHECK(gFake.lastBoundTex2DUnit[0] == rtTex1 && gFake.activeTexUnit == GL_TEXTURE0 + 1);
    gFake.forcedNextTexId = rtTex1;
    CHECK(b.SetRenderTarget(0x555, 64, 64));
    CHECK(b.LookupTexture(0x555) == rtTex1);
    CHECK(b.SetRenderTarget(0, 0, 0));
    const int rtRebindBefore = gFake.bindTextureCalls;
    gFake.lastBoundTex2DUnit[0] = 0;
    gFake.lastBoundTex2DUnit[1] = 0;
    b.DrawPrimitive(PrimitiveType::TriangleList, 0, 1, 0, 2);
    // Unit 0 was cleared by ForgetTextureHandle on resize; unit 1 was active during RT recreation.
    CHECK(gFake.bindTextureCalls == rtRebindBefore + 2 && gFake.lastBoundTex2DUnit[0] == rtTex1 &&
          gFake.lastBoundTex2DUnit[1] == auxTex);

    // (5) Wrapping the triple-buffered dynamic VBO rotates through all 3 handles before reusing slot 0.
    const std::vector<std::uint8_t> halfRing(4608u * 1024u, 0x5au); // 4.5 MiB
    std::int32_t dynOff1 = -1;
    std::int32_t dynOff2 = -1;
    std::int32_t dynOff3 = -1;
    std::int32_t dynOff4 = -1;
    const GLuint dynH1 = b.UploadDynamicVertexBuffer(halfRing.data(), halfRing.size(), &dynOff1);
    CHECK(dynH1 != 0 && dynOff1 >= 0);
    const int wrapOrphansBefore = gFake.dynVboOrphanCalls;
    const GLuint dynH2 = b.UploadDynamicVertexBuffer(halfRing.data(), halfRing.size(), &dynOff2);
    CHECK(dynH2 != 0 && dynH2 != dynH1 && dynOff2 == 0 &&
          gFake.lastArraySubDataBuffer == dynH2 &&
          gFake.dynVboOrphanCalls == wrapOrphansBefore + 1);
    const GLuint dynH3 = b.UploadDynamicVertexBuffer(halfRing.data(), halfRing.size(), &dynOff3);
    CHECK(dynH3 != 0 && dynH3 != dynH1 && dynH3 != dynH2 && dynOff3 == 0 &&
          gFake.lastArraySubDataBuffer == dynH3 &&
          gFake.dynVboOrphanCalls == wrapOrphansBefore + 2);
    const GLuint dynH4 = b.UploadDynamicVertexBuffer(halfRing.data(), halfRing.size(), &dynOff4);
    CHECK(dynH4 == dynH1 && dynOff4 == 0 && gFake.lastArraySubDataBuffer == dynH1 &&
          gFake.dynVboOrphanCalls == wrapOrphansBefore + 3);

    // Context re-init clears caches and resets handles without calling glDelete*.
    CHECK(b.UploadVertexBuffer(0x808, 1, verts, sizeof(verts)) != 0);
    CHECK(b.UploadIndexBuffer(0x909, 1, indices, sizeof(indices), 2) != 0);
    CHECK(b.SetRenderTarget(0xa0a, 16, 16));
    const int reDelBuf = gFake.deleteBuffersCalls;
    const int reDelTex = gFake.deleteTexturesCalls;
    const int reDelFbo = gFake.deleteFboCalls;
    const int reDelRbo = gFake.deleteRboCalls;
    const int reDelProg = gFake.deleteProgramCalls;
    const int reDelSamp = gFake.deleteSamplersCalls;
    CHECK(b.Init(&FakeProc));
    CHECK(!b.ResourceCached(0x808) && !b.ResourceCached(0x909) && !b.ResourceCached(0xa0a));
    CHECK(gFake.deleteBuffersCalls == reDelBuf && gFake.deleteTexturesCalls == reDelTex &&
          gFake.deleteFboCalls == reDelFbo && gFake.deleteRboCalls == reDelRbo &&
          gFake.deleteProgramCalls == reDelProg && gFake.deleteSamplersCalls == reDelSamp);

    const int shDelSamp = gFake.deleteSamplersCalls;
    b.Shutdown();
    CHECK(!b.Ready());
    CHECK(gFake.deleteSamplersCalls == shDelSamp + 10);

    TestPostProcess();
    TestDetailAndNormalMap();
    TestWriteOffset();

    if (failures) return 1;
    std::printf("all checks passed\n");
    return 0;
}
