#pragma once

#include <map>

// Include after the Linux adapter. Each test executable has its own SDL state.
namespace {
std::map<int, int> requestedAttributes;
int requestedInterval = -1;
unsigned intervalChanges = 0;

bool RequestedCoreContext() {
    const std::map<int, int> expected{
        {kSdlMajorVersion, 4}, {kSdlMinorVersion, 3}, {kSdlProfileMask, kSdlProfileCore},
        {kSdlRedSize, 8}, {kSdlGreenSize, 8}, {kSdlBlueSize, 8}, {kSdlAlphaSize, 8},
        {kSdlDepthSize, 24}, {kSdlStencilSize, 8}, {kSdlDoubleBuffer, 1}};
    return requestedAttributes == expected;
}
} // namespace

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
