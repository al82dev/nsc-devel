#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace nativesharp::interop
{
// EN: T12-004. A member reached through inheritance or virtual dispatch is called through an adapter that
//     Clang generates: an extern "C" function with the physical ABI of an instance method (the object first,
//     a class result in memory after it) whose body is the C++ call on the derived type. Clang then applies
//     the this adjustment, the vtable of the Microsoft ABI and virtual bases. The adapter is named after the
//     Clang identities of the record and the method, so every session that emits it emits the same symbol.
// ES: T12-004. Un miembro alcanzado por herencia o por despacho virtual se llama mediante un adaptador que
//     genera Clang: una funcion extern "C" con el ABI fisico de un metodo de instancia (el objeto primero, un
//     resultado de clase en memoria despues) cuyo cuerpo es la llamada C++ sobre el tipo derivado. Asi Clang
//     aplica el ajuste de this, la vtable del ABI de Microsoft y las bases virtuales. El adaptador se nombra
//     con las identidades de Clang del record y del metodo, asi que toda sesion que lo emite emite el mismo
//     simbolo.
inline constexpr std::string_view cppMemberThunkPrefix = "__nsc_cpp_call_";

// A type test records both Clang identities in its symbol so only the
// requested pair is materialized by a C++ translation unit.
inline std::string cppDynamicTypeTestSymbol(std::string_view sourceUsr, std::string_view targetUsr)
{
    static constexpr char hex[] = "0123456789abcdef";
    std::string symbol(cppMemberThunkPrefix);
    symbol += "typecheck_";
    const auto append = [&](std::string_view value)
    {
        for (unsigned char c : value)
        {
            symbol.push_back(hex[c >> 4]);
            symbol.push_back(hex[c & 15]);
        }
    };
    append(sourceUsr);
    symbol.push_back('_');
    append(targetUsr);
    return symbol;
}

inline std::optional<std::pair<std::string, std::string>> cppDynamicTypeTestUsrs(std::string_view symbol)
{
    constexpr std::string_view prefix = "__nsc_cpp_call_typecheck_";
    if (!symbol.starts_with(prefix))
    {
        return std::nullopt;
    }
    symbol.remove_prefix(prefix.size());
    const auto separator = symbol.find('_');
    if (separator == std::string_view::npos)
    {
        return std::nullopt;
    }
    const auto decode = [](std::string_view text) -> std::optional<std::string>
    {
        if (text.empty() || (text.size() & 1U))
        {
            return std::nullopt;
        }
        std::string out;
        for (std::size_t i = 0; i < text.size(); i += 2)
        {
            const auto digit = [](char c) -> int
            {
                return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            };
            const int hi = digit(text[i]), lo = digit(text[i + 1]);
            if (hi < 0 || lo < 0)
            {
                return std::nullopt;
            }
            out.push_back(static_cast<char>((hi << 4) | lo));
        }
        return out;
    };
    auto source = decode(symbol.substr(0, separator));
    auto target = decode(symbol.substr(separator + 1));
    if (!source || !target)
    {
        return std::nullopt;
    }
    return std::pair{std::move(*source), std::move(*target)};
}

inline std::string cppMemberThunkSymbol(std::string_view ownerUsr, std::string_view methodUsr)
{
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&](std::string_view text)
    {
        for (const unsigned char c : text)
        {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
    };
    mix(ownerUsr);
    mix("#");
    mix(methodUsr);
    static constexpr char digits[] = "0123456789abcdef";
    std::string symbol(cppMemberThunkPrefix);
    for (int shift = 60; shift >= 0; shift -= 4)
    {
        symbol.push_back(digits[(hash >> shift) & 0xF]);
    }
    return symbol;
}

// Names the ABI type descriptor alias by its Clang record identity.
// It is a data symbol, not a callable function.
inline std::string cppExceptionDescriptorThunkSymbol(std::string_view recordUsr)
{
    return cppMemberThunkSymbol("#exception-descriptor", recordUsr);
}

// C++ throw-by-value adapter, identified by the static type of the operand.
inline std::string cppThrowValueThunkSymbol(std::string_view recordUsr, bool isConst)
{
    return cppMemberThunkSymbol(isConst ? "#throw-const-value" : "#throw-value", recordUsr);
}

// EN: X3b. Non-virtual base call adapter (`self->Base::m(args)`) for `base.m(args)` inside a NativeSharp class
//     deriving from a C++ class, bypassing the adapter's virtual override so it does not recurse.
// ES: X3b. Adaptador de llamada no virtual a la base (`self->Base::m(args)`) para `base.m(args)` desde una clase
//     NativeSharp derivada de una clase C++, sin pasar por la sobreescritura virtual del adaptador.
inline std::string cppNonVirtualMemberThunkSymbol(std::string_view memberSymbol)
{
    return cppMemberThunkSymbol("#nonvirtual", memberSymbol);
}

// EN: T12-004. The adapter of a member operator called as a free function: its first parameter is the object.
// ES: T12-004. El adaptador de un operador miembro llamado como funcion libre: su primer parametro es el objeto.
inline std::string cppMemberOperatorSymbol(std::string_view ownerUsr, std::string_view methodUsr)
{
    return cppMemberThunkSymbol(std::string(ownerUsr) + "#operator", methodUsr);
}

// EN: T19-006. The adapter that calls a C++ function or method with its first `arity` arguments, so Clang supplies
//     the remaining default arguments at each call, whatever they are (an enumerator, a record, a global, a
//     call). A free function has the owner `#function`.
// ES: T19-006. El adaptador que llama a una funcion o metodo C++ con sus primeros `arity` argumentos, para que Clang
//     ponga en cada llamada los argumentos predeterminados restantes, sean cuales sean (un enumerador, un record,
//     una global, una llamada). Una funcion libre tiene el propietario `#function`.
inline std::string cppDefaultArgumentThunkSymbol(std::string_view ownerUsr, std::string_view usr, std::size_t arity)
{
    return cppMemberThunkSymbol(std::string(ownerUsr) + "#default", std::string(usr) + "#" + std::to_string(arity));
}

// EN: X2-05. The adapter that takes a C++ function's non-trivial record parameters by `const T&` and calls it with
//     them, so Clang copy-constructs each by-value argument and the callee destroys it, as the Microsoft ABI requires.
// ES: X2-05. El adaptador que toma por `const T&` los parametros record no triviales de una funcion C++ y la llama con
//     ellos, asi Clang construye por copia cada argumento por valor y el llamado lo destruye, como exige el ABI de
//     Microsoft.
// EN: X3-04. The C++ adapter of a NativeSharp class that implements an abstract C++ interface (a final class
//     deriving from it whose overrides call the class's methods) and its `extern "C" void* bind(void* storage, void*
//     self)`, named after the class identity and the interface's USR.
// ES: X3-04. El adaptador C++ de una clase NativeSharp que implementa una interfaz C++ abstracta y su bind, nombrados
//     por la identidad de la clase y el USR de la interfaz.
inline std::string cppInterfaceAdapterName(std::string_view classKey, std::string_view interfaceUsr)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : classKey)
    {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    hash ^= '#';
    hash *= 1099511628211ULL;
    for (const unsigned char c : interfaceUsr)
    {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    static constexpr char digits[] = "0123456789abcdef";
    std::string name("__nsc_cpp_iface_");
    for (int shift = 60; shift >= 0; shift -= 4)
    {
        name.push_back(digits[(hash >> shift) & 0xF]);
    }
    return name;
}

inline std::string cppInterfaceBindSymbol(std::string_view classKey, std::string_view interfaceUsr)
{
    return cppInterfaceAdapterName(classKey, interfaceUsr) + "_bind";
}

// X3-01: the adapter's entry `void* f(void* storage, args...)` that constructs it with the base constructor whose
//     symbol is given (the same ABI as that constructor). / La entrada del adaptador que lo construye con ese
//     constructor de la base (la misma ABI que ese constructor).
inline std::string cppInterfaceConstructSymbol(std::string_view adapterName, std::string_view constructorSymbol)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : constructorSymbol)
    {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    static constexpr char digits[] = "0123456789abcdef";
    std::string name(adapterName);
    name += "_c";
    for (int shift = 60; shift >= 0; shift -= 4)
    {
        name.push_back(digits[(hash >> shift) & 0xF]);
    }
    return name;
}

inline std::string cppByValueThunkSymbol(std::string_view usr)
{
    return cppMemberThunkSymbol("#function#byvalue", usr);
}

// EN: X3-03. The adapter of a constructor or destructor of a record with virtual bases (`new (self) T(args)`,
//     `self->~T()`): Clang passes the Microsoft most-derived flag and emits the vbase destructor. An implicit member
//     is named by its kind.
// ES: X3-03. El adaptador de un constructor o destructor de un record con bases virtuales: Clang pasa el indicador
//     de objeto mas derivado de Microsoft y emite el destructor de bases virtuales. Un miembro implicito se nombra
//     por su clase.
inline std::string cppVirtualBaseLifetimeSymbol(std::string_view recordUsr, std::string_view memberUsr)
{
    return cppMemberThunkSymbol(std::string(recordUsr) + "#vbase-lifetime", memberUsr);
}

// X2-05: the adapter that constructs a function's non-trivial record result in place. / El adaptador que construye
//     en sitio el resultado record no trivial de una funcion.
inline std::string cppReturnThunkSymbol(std::string_view usr)
{
    return cppMemberThunkSymbol("#function#return", usr);
}

// EN: HN1. The adapter that creates a C++ object on the heap with a constructor: `T* f(T* unused, args...) { return new
//     T(args...); }`, with the parameters of the constructor whose symbol (or adapter symbol) is given, so a call
//     lowered for that constructor reaches it unchanged. Clang applies the class's operator new and alignment.
// ES: HN1. El adaptador que crea un objeto C++ en el heap con un constructor, con los parametros del constructor cuyo
//     simbolo (o simbolo de adaptador) se da, asi una llamada bajada para ese constructor lo alcanza sin cambios.
inline std::string cppHeapConstructSymbol(std::string_view constructorSymbol)
{
    return cppMemberThunkSymbol("#heap-new", constructorSymbol);
}

// EN: HN1. The adapter `void f(T* p) { delete p; }` of a C++ record: the virtual deleting destructor and the class's
//     operator delete are Clang's, so a pointer to a base deletes the most-derived object as C++ does.
// ES: HN1. El adaptador `void f(T* p) { delete p; }` de un record C++: el destructor virtual que libera y el operator
//     delete de la clase son de Clang, asi un puntero a una base borra el objeto mas derivado como en C++.
inline std::string cppHeapDeleteSymbol(std::string_view recordUsr)
{
    return cppMemberThunkSymbol(std::string(recordUsr) + "#heap-delete", "");
}

// T19-006: the identity of that adapter as a declaration. / La identidad de ese adaptador como declaracion.
inline std::string cppDefaultArgumentThunkUsr(std::string_view usr, std::size_t arity)
{
    return std::string(usr) + "@nsc-default:" + std::to_string(arity);
}
} // namespace nativesharp::interop
