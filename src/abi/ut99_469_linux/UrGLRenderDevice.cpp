// Only the loadable module registers the device with the engine.
#include "device_impl.h"

extern "C" {
const TCHAR* GPackageUrGLDrv = L"UrGLDrv";
BYTE GLoadedUrGLDrv = 0;
}

UClass UUrGLRenderDevice::PrivateStaticClass(
    EC_NativeConstructor, CheckedInstanceSize(), 0x4u /* CLASS_Config */,
    &URenderDeviceOldUnreal469::PrivateStaticClass, &UObject::PrivateStaticClass,
    FGuid{0, 0, 0, 0}, L"UrGLRenderDevice", GPackageUrGLDrv,
    L"System" /* the game's own INI, like stock */,
    0x04084004u /* Public | Standalone | Transient | Native | Marked */,
    &UUrGLRenderDevice::InternalConstructor,
    static_cast<void (UObject::*)()>(&UUrGLRenderDevice::StaticConstructor));

extern "C" {
UClass* autoclassUUrGLRenderDevice = &UUrGLRenderDevice::PrivateStaticClass;
}
