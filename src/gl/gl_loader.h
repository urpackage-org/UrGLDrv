// Self-contained OpenGL 4.3 Core loader. No system GL headers, no windowing API.
#pragma once

#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#define URGL_APIENTRY __stdcall
#else
#define URGL_APIENTRY
#endif

namespace urgl {

using GLenum = unsigned int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLint = int;
using GLuint = unsigned int;
using GLsizei = int;
using GLubyte = unsigned char;
using GLfloat = float;
using GLchar = char;
using GLintptr = std::ptrdiff_t;
using GLsizeiptr = std::ptrdiff_t;
using GLuint64 = std::uint64_t;
struct GLSyncObject;
using GLsync = GLSyncObject*;
using GLDEBUGPROC = void(URGL_APIENTRY*)(GLenum, GLenum, GLuint, GLenum, GLsizei,
                                         const GLchar*, const void*);

constexpr GLboolean GL_FALSE = 0, GL_TRUE = 1;
constexpr GLenum GL_VENDOR = 0x1F00, GL_RENDERER = 0x1F01, GL_VERSION = 0x1F02,
                 GL_EXTENSIONS = 0x1F03, GL_SHADING_LANGUAGE_VERSION = 0x8B8C,
                 GL_MAJOR_VERSION = 0x821B, GL_MINOR_VERSION = 0x821C,
                 GL_NUM_EXTENSIONS = 0x821D;
constexpr GLbitfield GL_DEPTH_BUFFER_BIT = 0x100, GL_STENCIL_BUFFER_BIT = 0x400,
                     GL_COLOR_BUFFER_BIT = 0x4000;
constexpr GLenum GL_SCISSOR_TEST = 0x0C11, GL_DEPTH_TEST = 0x0B71, GL_STENCIL_TEST = 0x0B90,
                 GL_BLEND = 0x0BE2, GL_CULL_FACE = 0x0B44, GL_CLIP_DISTANCE0 = 0x3000,
                 GL_POLYGON_OFFSET_FILL = 0x8037,
                 GL_SAMPLE_ALPHA_TO_COVERAGE = 0x809E,
                 GL_POLYGON_OFFSET_LINE = 0x2A02, GL_TEXTURE_CUBE_MAP_SEAMLESS = 0x884F,
                 GL_PACK_ALIGNMENT = 0x0D05, GL_UNPACK_ALIGNMENT = 0x0CF5,
                 GL_TEXTURE_BINDING_2D = 0x8069,
                 GL_DEBUG_OUTPUT = 0x92E0, GL_DEBUG_TYPE_ERROR = 0x824C;
constexpr GLenum GL_UNSIGNED_BYTE = 0x1401, GL_UNSIGNED_SHORT = 0x1403,
                 GL_UNSIGNED_INT = 0x1405, GL_FLOAT = 0x1406;
constexpr GLenum GL_ARRAY_BUFFER = 0x8892, GL_ELEMENT_ARRAY_BUFFER = 0x8893,
                 GL_PIXEL_PACK_BUFFER = 0x88EB, GL_PIXEL_UNPACK_BUFFER = 0x88EC,
                 GL_PIXEL_UNPACK_BUFFER_BINDING = 0x88EF, GL_UNIFORM_BUFFER = 0x8A11,
                 GL_STREAM_DRAW = 0x88E0, GL_STATIC_DRAW = 0x88E4, GL_DYNAMIC_DRAW = 0x88E8;
constexpr GLenum GL_UNPACK_SWAP_BYTES = 0x0CF0, GL_UNPACK_ROW_LENGTH = 0x0CF2,
                 GL_UNPACK_SKIP_ROWS = 0x0CF3, GL_UNPACK_SKIP_PIXELS = 0x0CF4,
                 GL_UNPACK_COMPRESSED_BLOCK_WIDTH = 0x9127,
                 GL_UNPACK_COMPRESSED_BLOCK_HEIGHT = 0x9128,
                 GL_UNPACK_COMPRESSED_BLOCK_DEPTH = 0x9129,
                 GL_UNPACK_COMPRESSED_BLOCK_SIZE = 0x912A;
constexpr GLbitfield GL_MAP_WRITE_BIT = 0x0002, GL_MAP_UNSYNCHRONIZED_BIT = 0x0020,
                     GL_MAP_PERSISTENT_BIT = 0x0040, GL_MAP_COHERENT_BIT = 0x0080,
                     GL_CLIENT_STORAGE_BIT = 0x0200,
                     GL_SYNC_FLUSH_COMMANDS_BIT = 0x0001;
constexpr GLenum GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117, GL_ALREADY_SIGNALED = 0x911A,
                 GL_TIMEOUT_EXPIRED = 0x911B, GL_CONDITION_SATISFIED = 0x911C,
                 GL_WAIT_FAILED = 0x911D;
constexpr GLenum GL_POINTS = 0x0000, GL_LINES = 0x0001, GL_TRIANGLES = 0x0004,
                 GL_TRIANGLE_STRIP = 0x0005, GL_TRIANGLE_FAN = 0x0006;
constexpr GLenum GL_FRONT = 0x0404, GL_BACK = 0x0405, GL_FRONT_AND_BACK = 0x0408,
                 GL_CW = 0x0900, GL_CCW = 0x0901, GL_LINE = 0x1B01, GL_FILL = 0x1B02;
constexpr GLenum GL_FUNC_ADD = 0x8006, GL_FUNC_SUBTRACT = 0x800A,
                 GL_FUNC_REVERSE_SUBTRACT = 0x800B;
constexpr GLenum GL_ZERO = 0, GL_ONE = 1, GL_SRC_COLOR = 0x0300,
                 GL_ONE_MINUS_SRC_COLOR = 0x0301, GL_SRC_ALPHA = 0x0302,
                 GL_ONE_MINUS_SRC_ALPHA = 0x0303, GL_DST_ALPHA = 0x0304,
                 GL_ONE_MINUS_DST_ALPHA = 0x0305, GL_DST_COLOR = 0x0306,
                 GL_ONE_MINUS_DST_COLOR = 0x0307;
constexpr GLenum GL_NEVER = 0x0200, GL_LESS = 0x0201, GL_EQUAL = 0x0202, GL_LEQUAL = 0x0203,
                 GL_GREATER = 0x0204, GL_NOTEQUAL = 0x0205, GL_GEQUAL = 0x0206,
                 GL_ALWAYS = 0x0207;
constexpr GLenum GL_KEEP = 0x1E00, GL_REPLACE = 0x1E01, GL_INCR = 0x1E02, GL_DECR = 0x1E03,
                 GL_INVERT = 0x150A, GL_INCR_WRAP = 0x8507, GL_DECR_WRAP = 0x8508;
constexpr GLenum GL_VERTEX_SHADER = 0x8B31, GL_FRAGMENT_SHADER = 0x8B30,
                 GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82,
                 GL_INFO_LOG_LENGTH = 0x8B84;
constexpr GLenum GL_TEXTURE0 = 0x84C0, GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE_CUBE_MAP = 0x8513,
                 GL_TEXTURE_2D_MULTISAMPLE = 0x9100,
                 GL_TEXTURE_CUBE_MAP_POSITIVE_X = 0x8515, GL_TEXTURE_MIN_FILTER = 0x2801,
                 GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_WRAP_S = 0x2802,
                 GL_TEXTURE_WRAP_T = 0x2803, GL_TEXTURE_WRAP_R = 0x8072,
                 GL_TEXTURE_BASE_LEVEL = 0x813C, GL_TEXTURE_MAX_LEVEL = 0x813D,
                 GL_TEXTURE_SWIZZLE_RGBA = 0x8E46;
constexpr GLenum GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_NEAREST_MIPMAP_NEAREST = 0x2700,
                 GL_LINEAR_MIPMAP_NEAREST = 0x2701, GL_NEAREST_MIPMAP_LINEAR = 0x2702,
                 GL_LINEAR_MIPMAP_LINEAR = 0x2703, GL_REPEAT = 0x2901,
                 GL_CLAMP_TO_EDGE = 0x812F, GL_TEXTURE_LOD_BIAS = 0x8501,
                 GL_TEXTURE_MAX_ANISOTROPY = 0x84FE, GL_MAX_TEXTURE_MAX_ANISOTROPY = 0x84FF;
constexpr GLenum GL_RED = 0x1903, GL_GREEN = 0x1904, GL_BLUE = 0x1905, GL_ALPHA = 0x1906,
                 GL_RG = 0x8227, GL_RGB = 0x1907, GL_RGBA = 0x1908, GL_BGRA = 0x80E1,
                 GL_R8 = 0x8229, GL_R16 = 0x822A, GL_RG16F = 0x822F, GL_RGB8 = 0x8051,
                 GL_RGBA8 = 0x8058, GL_RGB10_A2 = 0x8059,
                 GL_COMPRESSED_RGBA_S3TC_DXT1_EXT = 0x83F1,
                 GL_COMPRESSED_RGBA_S3TC_DXT3_EXT = 0x83F2,
                 GL_COMPRESSED_RGBA_S3TC_DXT5_EXT = 0x83F3,
                 GL_COMPRESSED_RED_RGTC1 = 0x8DBB,
                 GL_COMPRESSED_RG_RGTC2 = 0x8DBD,
                 GL_COMPRESSED_RGBA_BPTC_UNORM = 0x8E8C;
constexpr GLenum GL_NONE = 0, GL_COLOR = 0x1800;
constexpr GLenum GL_FRAMEBUFFER = 0x8D40, GL_READ_FRAMEBUFFER = 0x8CA8,
                 GL_DRAW_FRAMEBUFFER = 0x8CA9, GL_RENDERBUFFER = 0x8D41,
                 GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_COLOR_ATTACHMENT1 = 0x8CE1,
                 GL_DEPTH_STENCIL_ATTACHMENT = 0x821A,
                 GL_DEPTH_STENCIL = 0x84F9, GL_UNSIGNED_INT_24_8 = 0x84FA,
                 GL_DEPTH24_STENCIL8 = 0x88F0, GL_FRAMEBUFFER_COMPLETE = 0x8CD5;
constexpr GLenum GL_RGBA16F = 0x881A, GL_MAX_SAMPLES = 0x8D57;

// X(return type, name without "gl", argument list)
#define URGL_FUNCTIONS(X) \
    X(const GLubyte*, GetString, (GLenum)) \
    X(const GLubyte*, GetStringi, (GLenum, GLuint)) \
    X(void, GetIntegerv, (GLenum, GLint*)) \
    X(void, GetFloatv, (GLenum, GLfloat*)) \
    X(GLenum, GetError, ()) \
    X(void, Enable, (GLenum)) \
    X(void, Disable, (GLenum)) \
    X(void, Enablei, (GLenum, GLuint)) \
    X(void, Disablei, (GLenum, GLuint)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, ClearDepthf, (GLfloat)) \
    X(void, ClearStencil, (GLint)) \
    X(void, Clear, (GLbitfield)) \
    X(void, ClearBufferfv, (GLenum, GLint, const GLfloat*)) \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, ColorMaski, (GLuint, GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, DrawBuffers, (GLsizei, const GLenum*)) \
    X(void, ReadBuffer, (GLenum)) \
    X(void, DepthMask, (GLboolean)) \
    X(void, StencilMask, (GLuint)) \
    X(void, DepthFunc, (GLenum)) \
    X(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void, BlendEquationSeparate, (GLenum, GLenum)) \
    X(void, StencilFuncSeparate, (GLenum, GLenum, GLint, GLuint)) \
    X(void, StencilOpSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void, CullFace, (GLenum)) \
    X(void, FrontFace, (GLenum)) \
    X(void, PolygonMode, (GLenum, GLenum)) \
    X(void, PolygonOffset, (GLfloat, GLfloat)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)) \
    X(void, Finish, ()) \
    X(GLsync, FenceSync, (GLenum, GLbitfield)) \
    X(GLenum, ClientWaitSync, (GLsync, GLbitfield, GLuint64)) \
    X(void, DeleteSync, (GLsync)) \
    X(void, GenBuffers, (GLsizei, GLuint*)) \
    X(void, DeleteBuffers, (GLsizei, const GLuint*)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void*, GLenum)) \
    X(void, BufferSubData, (GLenum, GLintptr, GLsizeiptr, const void*)) \
    X(void*, MapBufferRange, (GLenum, GLintptr, GLsizeiptr, GLbitfield)) \
    X(GLboolean, UnmapBuffer, (GLenum)) \
    X(void, GenVertexArrays, (GLsizei, GLuint*)) \
    X(void, DeleteVertexArrays, (GLsizei, const GLuint*)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, DisableVertexAttribArray, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
    X(void, VertexAttribIPointer, (GLuint, GLint, GLenum, GLsizei, const void*)) \
    X(void, VertexAttrib3f, (GLuint, GLfloat, GLfloat, GLfloat)) \
    X(void, VertexAttrib4f, (GLuint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, DrawElements, (GLenum, GLsizei, GLenum, const void*)) \
    X(void, DrawElementsBaseVertex, (GLenum, GLsizei, GLenum, const void*, GLint)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint*)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, ()) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint*)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, UseProgram, (GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const GLchar*)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform1f, (GLint, GLfloat)) \
    X(void, Uniform4fv, (GLint, GLsizei, const GLfloat*)) \
    X(void, UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*)) \
    X(void, GenTextures, (GLsizei, GLuint*)) \
    X(void, DeleteTextures, (GLsizei, const GLuint*)) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    X(void, TexImage2DMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean)) \
    X(void, TexStorage2D, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, CompressedTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void*)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*)) \
    X(void, CompressedTexImage2D, (GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, TexParameteriv, (GLenum, GLenum, const GLint*)) \
    X(void, GenerateMipmap, (GLenum)) \
    X(void, GenSamplers, (GLsizei, GLuint*)) \
    X(void, DeleteSamplers, (GLsizei, const GLuint*)) \
    X(void, BindSampler, (GLuint, GLuint)) \
    X(void, SamplerParameteri, (GLuint, GLenum, GLint)) \
    X(void, SamplerParameterf, (GLuint, GLenum, GLfloat)) \
    X(void, GenFramebuffers, (GLsizei, GLuint*)) \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint*)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, GenRenderbuffers, (GLsizei, GLuint*)) \
    X(void, DeleteRenderbuffers, (GLsizei, const GLuint*)) \
    X(void, BindRenderbuffer, (GLenum, GLuint)) \
    X(void, RenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) \
    X(void, RenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) \
    X(void, DebugMessageCallback, (GLDEBUGPROC, const void*))

struct GLApi {
#define URGL_DECLARE(ret, name, args) ret(URGL_APIENTRY* name) args = nullptr;
    URGL_FUNCTIONS(URGL_DECLARE)
#undef URGL_DECLARE
    // OpenGL 4.4 / ARB_buffer_storage, optional on the 4.3 baseline.
    void(URGL_APIENTRY* BufferStorage)(GLenum, GLsizeiptr, const void*, GLbitfield) = nullptr;
};

// The callback must resolve GL 1.x names too (on Windows the adapter has to fall
// back to opengl32.dll, since wglGetProcAddress does not return those).
using GetProcFn = void* (*)(const char*);

// Returns nullptr on success, otherwise the name of the first missing function.
const char* LoadGL(GLApi& api, GetProcFn getProc);

} // namespace urgl
