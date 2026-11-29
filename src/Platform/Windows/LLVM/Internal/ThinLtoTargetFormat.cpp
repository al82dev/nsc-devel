// EN: Windows box. ThinLTO objects of the default target are COFF objects for AMD64.
// ES: Caja Windows. Los objetos ThinLTO del destino por defecto son objetos COFF para AMD64.
#include "../../../../LLVM/Internal/ThinLtoTargetFormat.h"

#include "llvm/LTO/Config.h"
#include "llvm/Object/COFF.h"

namespace nativesharp::llvm_backend
{
bool ThinLtoTargetFormat::usableCachedObject(const unsigned char* header) noexcept
{
    // EN: LKF-437: a backend cache entry is a raw COFF object for x64 (AMD64 or bigobj).
    // ES: LKF-437: una entrada del cache de backends es un objeto COFF crudo de x64 (AMD64 o bigobj).
    const bool amd64 = header[0] == 0x64U && header[1] == 0x86U;
    const bool bigObject = header[0] == 0x00U && header[1] == 0x00U && header[2] == 0xFFU && header[3] == 0xFFU;
    return amd64 || bigObject;
}

bool ThinLtoTargetFormat::validateNativeObject(const llvm::object::ObjectFile& object, std::string& error)
{
    const auto* coff = llvm::dyn_cast<llvm::object::COFFObjectFile>(&object);
    if (!coff || coff->getMachine() != llvm::COFF::IMAGE_FILE_MACHINE_AMD64 || coff->getNumberOfSections() == 0)
    {
        error = "native object in ThinLTO sidecar is not an AMD64 COFF object with sections";
        return false;
    }
    error.clear();
    return true;
}

void ThinLtoTargetFormat::configure(llvm::lto::Config& config)
{
    (void)config;
}
}
