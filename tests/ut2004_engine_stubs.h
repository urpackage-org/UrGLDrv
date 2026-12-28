// The Engine.so and Core.so symbols that material_translate.cpp links to.
#pragma once

#include "../include/ue2_abi_3374_linux.h"

extern "C" {
#define ENGINE_CLASS(name, symbol) \
    alignas(16) BYTE gStub##name##Class[kUClassStorage] __asm__(symbol){};
ENGINE_CLASS(UModifier, "_ZN9UModifier18PrivateStaticClassE")
ENGINE_CLASS(UTexModifier, "_ZN12UTexModifier18PrivateStaticClassE")
ENGINE_CLASS(UFinalBlend, "_ZN11UFinalBlend18PrivateStaticClassE")
ENGINE_CLASS(UColorModifier, "_ZN14UColorModifier18PrivateStaticClassE")
ENGINE_CLASS(UOpacityModifier, "_ZN16UOpacityModifier18PrivateStaticClassE")
ENGINE_CLASS(UShader, "_ZN7UShader18PrivateStaticClassE")
ENGINE_CLASS(UCombiner, "_ZN9UCombiner18PrivateStaticClassE")
ENGINE_CLASS(UBitmapMaterial, "_ZN15UBitmapMaterial18PrivateStaticClassE")
ENGINE_CLASS(UTexture, "_ZN8UTexture18PrivateStaticClassE")
ENGINE_CLASS(UCubemap, "_ZN8UCubemap18PrivateStaticClassE")
ENGINE_CLASS(UConstantMaterial, "_ZN17UConstantMaterial18PrivateStaticClassE")
ENGINE_CLASS(UVertexColor, "_ZN12UVertexColor18PrivateStaticClassE")
ENGINE_CLASS(UTerrainMaterial, "_ZN16UTerrainMaterial18PrivateStaticClassE")
ENGINE_CLASS(UParticleMaterial, "_ZN17UParticleMaterial18PrivateStaticClassE")
ENGINE_CLASS(UProjectorMaterial, "_ZN18UProjectorMaterial18PrivateStaticClassE")
#undef ENGINE_CLASS
FArray gStubFNameNames __asm__("_ZN5FName5NamesE"){};
}
