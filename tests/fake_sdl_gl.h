#pragma once

#include <map>

// Include after the Linux adapter. Each test executable has its own SDL state.
namespace {
std::map<int, int> requestedAttributes;
int requestedInterval = -1;
unsigned intervalChanges = 0;
int windowWidth = 0, windowHeight = 0; // in pixels, 0 makes the query fail
struct {
    int width, height;
    urgl::GLenum filter;
} lastBlit{};

// The last copy of a frame is the one into the window.
void RecordBlit(urgl::GLint, urgl::GLint, urgl::GLint, urgl::GLint, urgl::GLint, urgl::GLint,
                urgl::GLint x1, urgl::GLint y1, urgl::GLbitfield, urgl::GLenum filter) {
    lastBlit = {x1, y1, filter};
}

bool RequestedCoreContext() {
    const std::map<int, int> expected{
        {kSdlMajorVersion, 4}, {kSdlMinorVersion, 3}, {kSdlProfileMask, kSdlProfileCore},
        {kSdlRedSize, 8}, {kSdlGreenSize, 8}, {kSdlBlueSize, 8}, {kSdlAlphaSize, 8},
        {kSdlDepthSize, 24}, {kSdlStencilSize, 8}, {kSdlDoubleBuffer, 1}};
    return requestedAttributes == expected;
}
} // namespace

// A query that fails may leave anything behind.
bool SDL_GetWindowSizeInPixels(SDL_Window*, int* w, int* h) {
    *w = windowWidth ? windowWidth : 77;
    *h = windowHeight ? windowHeight : 77;
    return windowWidth > 0;
}
void SDL_GL_ResetAttributes() { requestedAttributes.clear(); }
bool SDL_GL_SetAttribute(int attr, int value) {
    requestedAttributes[attr] = value;
    return true;
}
bool SDL_GL_SetSwapInterval(int value) {
    requestedInterval = value;
    ++intervalChanges;
    return true;
}
