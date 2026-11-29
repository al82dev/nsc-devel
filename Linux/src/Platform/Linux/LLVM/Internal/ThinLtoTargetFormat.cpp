// EN: Linux box. ThinLTO objects of the default target are ELF objects for x86-64.
// ES: Caja Linux. Los objetos ThinLTO del destino por defecto son objetos ELF para x86-64.
#include "../../../../LLVM/Internal/ThinLtoTargetFormat.h"

#include "llvm/LTO/Config.h"
#include "llvm/Object/ELFObjectFile.h"

namespace nativesharp::llvm_backend
{
bool ThinLtoTargetFormat::usableCachedObject(const unsigned char* header) noexcept
{
    // EN: An x86-64 ELF64 object: e_ident magic, class 2 and e_machine 62 at byte 18.
    // ES: Un objeto ELF64 x86-64: magia de e_ident, clase 2 y e_machine 62 en el byte 18.
    if (header[0] != 0x7FU)
    {
        return false;
    }
    if (header[1] != 'E')
    {
        return false;
    }
    if (header[2] != 'L')
    {
        return false;
    }
    if (header[3] != 'F')
    {
        return false;
    }
    if (header[4] != 2U)
    {
        return false;
    }
    return header[18] == 62U;
}

bool ThinLtoTargetFormat::validateNativeObject(const llvm::object::ObjectFile& object, std::string& error)
{
    const auto* elf = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(&object);
    if (elf == nullptr)
    {
        error = "native object in ThinLTO sidecar is not an x86-64 ELF object";
        return false;
    }
    if (elf->getArch() != llvm::Triple::x86_64)
    {
        error = "native object in ThinLTO sidecar is not an x86-64 ELF object";
        return false;
    }
    if (elf->section_begin() == elf->section_end())
    {
        error = "native object in ThinLTO sidecar has no sections";
        return false;
    }
    error.clear();
    return true;
}

void ThinLtoTargetFormat::configure(llvm::lto::Config& config)
{
    // EN: Static constructors of ELF objects go in .init_array, the section the C library startup runs.
    // ES: Los constructores estaticos de los objetos ELF van en .init_array, la seccion que ejecuta el arranque
    //     de la biblioteca C.
    config.Options.UseInitArray = true;
}
}
