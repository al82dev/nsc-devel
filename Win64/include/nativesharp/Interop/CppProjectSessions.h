#pragma once

#include "nativesharp/Compilation/CppLibraryReference.h"
#include "nativesharp/Interop/CppInteropSessionFactory.h"

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace nativesharp::compilation
{
class Project;
class ProjectGraph;
} // namespace nativesharp::compilation

namespace nativesharp::driver
{
class CompilationWorkerPool;
}

namespace nativesharp::interop
{
struct CppProjectSessionEnvironment
{
    std::string targetTriple;
    std::filesystem::path driverReferencePath;
    std::filesystem::path resourceDirectory;
    std::filesystem::path workingDirectory;
    std::vector<std::filesystem::path> systemIncludePaths;
    bool capturePreprocessingFingerprint = false;
    // EN: T19-036. Clang's -march for the compilation's CPU level; empty for the base target.
    // ES: T19-036. El -march de Clang del nivel de CPU de la compilacion; vacio para el destino base.
    std::string targetCpu{};
};

struct CppProjectSessions
{
    // Populated by the project overload; the span overload has no project identity.
    std::filesystem::path projectFile;
    // Same order as the supplied references; identical configurations may share one session.
    std::vector<std::shared_ptr<CppInteropSession>> sessions;
};

struct CppProjectSessionFailure
{
    std::size_t referenceIndex = 0;
    CppSessionOpenFailure failure;
};

using CppProjectSessionsResult = std::variant<CppProjectSessions, CppProjectSessionFailure>;

// EN: H1. The translation unit Clang analyzes for a reference: its header file, or for a group of headers a virtual
//     unit beside the first one that includes each header by absolute path in declaration order. The unit's path
//     and contents are part of the session's configuration identity, so the order and the headers distinguish it.
// ES: H1. La unidad que Clang analiza para una referencia: su archivo de encabezado o, para un grupo, una unidad
//     virtual junto al primero que incluye cada encabezado por ruta absoluta en el orden declarado. Su ruta y
//     contenido forman parte de la identidad de configuracion de la sesion.
std::variant<CppFileInput, CppBufferInput> cppLibraryReferenceInput(const compilation::CppLibraryReference& reference);

// EN: H1. Whether a session input is the one cppLibraryReferenceInput gives for the reference.
// ES: H1. Si una entrada de sesion es la que cppLibraryReferenceInput da para la referencia.
bool isCppLibraryReferenceInput(const std::variant<CppFileInput, CppBufferInput>& input,
                                const compilation::CppLibraryReference& reference);

CppSessionOptions buildCppLibraryReferenceOptions(const compilation::CppLibraryReference& reference,
                                                  const CppProjectSessionEnvironment& environment);

CppProjectSessionsResult openCppProjectSessions(std::span<const compilation::CppLibraryReference> references,
                                                const CppProjectSessionEnvironment& environment,
                                                CppInteropSessionFactory& factory, CppCancellationToken cancellation,
                                                driver::CompilationWorkerPool* workerPool = nullptr);

CppProjectSessionsResult openCppProjectSessions(const compilation::Project& project,
                                                const CppProjectSessionEnvironment& environment,
                                                CppInteropSessionFactory& factory, CppCancellationToken cancellation,
                                                driver::CompilationWorkerPool* workerPool = nullptr);

struct CppGraphSessions
{
    // In graph order; projects without C/C++ references have no group.
    std::vector<CppProjectSessions> projects;
};

struct CppGraphSessionFailure
{
    std::filesystem::path projectFile;
    CppProjectSessionFailure projectFailure;
};

using CppGraphSessionsResult = std::variant<CppGraphSessions, CppGraphSessionFailure>;

CppGraphSessionsResult openCppGraphSessions(const compilation::ProjectGraph& graph,
                                            const CppProjectSessionEnvironment& environment,
                                            CppInteropSessionFactory& factory, CppCancellationToken cancellation,
                                            driver::CompilationWorkerPool* workerPool = nullptr);
} // namespace nativesharp::interop
