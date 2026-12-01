#pragma once

#include "nativesharp/Frontend/NamespaceFunctionSymbol.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"

#include <functional>
#include <set>
#include <span>
#include <string>
#include <string_view>

namespace nativesharp::frontend
{
// EN: L18. The C function pointer types whose callbacks let a NativeSharp exception cross the C++ frames that call
//     them: the types that a C++ header declares (in a function, a method or a record field of a `Language="C++"`
//     reference) and no C header does. A type that both declare keeps the terminating boundary of a C type.
// ES: L18. Los tipos de puntero a funcion C cuyos callbacks dejan pasar una excepcion NativeSharp por los frames C++
//     que los llaman: los que declara un encabezado C++ (en una funcion, un metodo o un campo de un record de una
//     referencia `Language="C++"`) y ningun encabezado C. Un tipo que declaran ambos conserva el limite de C.
std::set<std::string, std::less<>> collectCppCallbackTypeKeys(
    std::span<const NamespaceFunctionSymbol> functions,
    const ProjectMemberModel& members,
    const ProjectNameLookup& lookup);

// EN: The key of a C function pointer type without its nullability, as the set above keeps it; empty when the key is
//     not a C function pointer type.
// ES: La clave de un tipo de puntero a funcion C sin su nulabilidad, como la guarda el conjunto; vacia si no lo es.
std::string cppCallbackTypeKey(std::string_view typeKey);
}
