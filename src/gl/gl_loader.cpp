#include "gl_loader.h"

namespace urgl {

const char* LoadGL(GLApi& api, GetProcFn getProc) {
    if (!getProc) return "GetProc";
#define URGL_LOAD(ret, name, args) \
    api.name = reinterpret_cast<decltype(api.name)>(getProc("gl" #name)); \
    if (!api.name) return "gl" #name;
    URGL_FUNCTIONS(URGL_LOAD)
#undef URGL_LOAD
    api.BufferStorage = reinterpret_cast<decltype(api.BufferStorage)>(getProc("glBufferStorage"));
    return nullptr;
}

} // namespace urgl
