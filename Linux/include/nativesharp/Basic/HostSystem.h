#pragma once

#include <filesystem>
#include <string_view>

namespace nativesharp::basic
{
// EN: Services of the operating system that runs nsc (the host, not the target). CMake compiles the
//     implementation of the host: src/Basic/Host/Windows on Windows, src/Basic/Host/Posix elsewhere.
// ES: Servicios del sistema operativo que ejecuta nsc (el host, no el destino). CMake compila la implementacion
//     del host: src/Basic/Host/Windows en Windows, src/Basic/Host/Posix en los demas.

// EN: Id of the running compiler process, used to keep the temporary names of concurrent compilers apart.
// ES: Id del proceso del compilador, usado para separar los nombres temporales de compiladores concurrentes.
unsigned long hostProcessId() noexcept;

// EN: Path of a UTF-8 path text written in a project file. Project files may use '\' as separator; hosts whose
//     separator is '/' convert it.
// ES: Ruta de un texto de ruta UTF-8 escrito en un archivo de proyecto. Los archivos de proyecto pueden usar '\'
//     como separador; los hosts cuyo separador es '/' lo convierten.
std::filesystem::path hostProjectPath(std::string_view utf8);
}
