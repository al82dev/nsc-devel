#pragma once

#include <string>

namespace llvm::object
{
class ObjectFile;
}

namespace llvm::lto
{
struct Config;
}

namespace nativesharp::llvm_backend
{
// EN: Object-format steps of ThinLTO for the default target. The platform box the build selects defines them
//     (src/Platform/<Box>/LLVM/Internal/ThinLtoTargetFormat.cpp), compiled without RTTI like ThinLtoBackend.
// ES: Pasos de ThinLTO que dependen del formato de objeto del destino por defecto. Los define la caja de
//     plataforma que elige el build (src/Platform/<Caja>/LLVM/Internal/ThinLtoTargetFormat.cpp), compilada sin
//     RTTI como ThinLtoBackend.
class ThinLtoTargetFormat final
{
public:
    // EN: True when the first 20 bytes of a backend cache entry start a native object of the target.
    // ES: Verdadero cuando los primeros 20 bytes de una entrada del cache de backends inician un objeto nativo
    //     del destino.
    static bool usableCachedObject(const unsigned char* header) noexcept;
    // EN: Checks a native object carried by a ThinLTO sidecar.
    // ES: Verifica un objeto nativo que lleva un sidecar ThinLTO.
    static bool validateNativeObject(const llvm::object::ObjectFile& object, std::string& error);
    // EN: Options of the target for the LTO configuration.
    // ES: Opciones del destino para la configuracion de LTO.
    static void configure(llvm::lto::Config& config);
};
}
