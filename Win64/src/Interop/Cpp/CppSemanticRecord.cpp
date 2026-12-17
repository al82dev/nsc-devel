#include "../Internal/CAtomicPointee.h"
#include "nativesharp/Interop/CppSemanticRecord.h"
#include "nativesharp/Interop/CppCRecordAbiReplay.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/ScopedSubPhaseTimer.h"
#include "nativesharp/Interop/CppSemanticFunction.h"
#include "nativesharp/Interop/CppSemanticEnumType.h"
#include "nativesharp/Frontend/CppAliasArrayType.h"
#include "nativesharp/Interop/CppSemanticFunctionGroups.h"
#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/QualifiedNameLadder.h"
#include "nativesharp/Frontend/CppMemberProjectionCache.h"
#include "nativesharp/Frontend/ProjectCompilation.h"
#include "nativesharp/Frontend/CppReferenceDemandScanner.h"
#include "nativesharp/Frontend/PrecompiledSyntaxModule.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Interop/CppNamespaceInventory.h"
#include "nativesharp/Interop/CppSemanticInventory.h"
#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/TypeNameBinding.h"
#include "nativesharp/Interop/LibraryMetadata.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "../Internal/CppCRecordMetadataCodec.h"
#include "../Internal/CppTemplateInstanceMethodSelection.h"
#include "../Internal/LibraryMetadataCodecSupport.h"
#include "CppPublicHeaderTypes.h"
#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticRenderer.h"
#include <algorithm>
#include <cctype>
#include <deque>
#include <sstream>
#include <functional>
#include <iterator>
#include <map>
#include <numeric>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace nativesharp::interop
{
namespace
{
class CanonicalPathCache
{
public:
    struct Entry
    {
        std::string normalized;
        bool exists = false;
    };

    const Entry& resolve(const std::filesystem::path& path)
    {
        std::string raw = path.generic_string();
        if (const auto found = cache_.find(raw); found != cache_.end())
        {
            return found->second;
        }
        Entry entry;
        std::error_code statusEc;
        const auto status = std::filesystem::status(path, statusEc);
        entry.exists = !statusEc && std::filesystem::exists(status);
        std::error_code canonEc;
        const auto canonical = std::filesystem::weakly_canonical(path, canonEc);
        entry.normalized = canonEc ? path.lexically_normal().generic_string() : canonical.generic_string();
#ifdef _WIN32
        for (char& ch : entry.normalized)
        {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
#endif
        auto [it, _] = cache_.emplace(std::move(raw), std::move(entry));
        return it->second;
    }

    bool equivalent(const std::filesystem::path& a, const std::filesystem::path& b)
    {
        if (a.empty() || b.empty())
        {
            return false;
        }
        const auto& ea = resolve(a);
        if (!ea.exists)
        {
            return false;
        }
        const auto& eb = resolve(b);
        return eb.exists && ea.normalized == eb.normalized;
    }

private:
    std::unordered_map<std::string, Entry> cache_;
};

std::string utf8SourcePath(const std::filesystem::path& path)
{
    const auto encoded = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

std::string cEnumeratorSourceDigest(const std::optional<CppSourcePoint>& location)
{
    if (!location || location->file.empty())
    {
        return {};
    }
    basic::Sha256Digest digest{};
    std::uintmax_t size = 0;
    std::string error;
    if (!basic::sha256File(location->file, digest, size, error))
    {
        return {};
    }
    return basic::sha256Hex(digest);
}

// EN: T08-D26. The installed C record that a field of a record of `projectOrdinal` names: its own record or, when
//     that one is reconciled with an equivalent declaration of another producer, the canonical one.
// ES: T08-D26. El record C instalado que nombra un campo de un record de `projectOrdinal`: su propio record o,
//     si este esta conciliado con una declaracion equivalente de otro productor, el canonico.
const frontend::CppImportedTypeDeclaration* fieldRecordType(const frontend::ProjectNameLookup& lookup,
                                                            const std::optional<compilation::TypeIdentity>& target,
                                                            std::size_t projectOrdinal)
{
    const auto ordinal = target ? lookup.typeOrdinalForIdentity(target->key()) : std::nullopt;
    const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
    if (!imported)
    {
        return nullptr;
    }
    return imported->projectOrdinal == projectOrdinal || lookup.isReconciledCppTypeIdentity(target->key()) ? imported
                                                                                                           : nullptr;
}

// EN: T13-007. A record type that is the C++ mirror of a NativeSharp struct maps to that struct, when the
//     program declares it; its value layout is the one Clang gave the mirror, checked against NativeSharp's.
// ES: T13-007. Un tipo record que es el espejo C++ de un struct NativeSharp corresponde a ese struct, si el
//     programa lo declara; su layout de valor es el que Clang dio al espejo, comprobado frente al de NativeSharp.
std::optional<std::string> nativeStructMirrorFieldKey(const CppType& type, const frontend::ProjectNameLookup* lookup)
{
    if (!lookup)
    {
        return std::nullopt;
    }
    const auto identity = nativeStructMirrorIdentity(type, *lookup); // NT1
    const auto ordinal = identity ? lookup->typeOrdinalForIdentity(identity->key()) : std::nullopt;
    if (!ordinal || lookup->cppImportedType(*ordinal))
    {
        return std::nullopt;
    }
    return "type:" + identity->key();
}

// EN: Items 4.1 and 4.3. The NativeSharp key of an unqualified C pointer used as an array element: `void*`,
//     `T*` of a scalar, enum or imported record, with any number of unqualified levels.
// ES: Items 4.1 y 4.3. La clave NativeSharp de un puntero C sin calificar usado como elemento de arreglo: `void*`,
//     `T*` de un escalar, enum o record importado, con cualquier numero de niveles sin calificar.
std::optional<std::string> cArrayPointerElementKey(const CppType& pointer, std::size_t projectOrdinal,
                                                   std::string_view moduleName,
                                                   const frontend::ProjectNameLookup* lookup)
{
    if (pointer.kind != CppTypeKind::Pointer || pointer.sizeBits != 64)
    {
        return std::nullopt;
    }
    const CppType* base = &pointer;
    std::string stars;
    while (base->kind == CppTypeKind::Pointer && base->element && stars.size() < 8)
    {
        if (base->isConst || base->isVolatile)
        {
            return std::nullopt;
        }
        stars += '*';
        base = base->element.get();
    }
    if (base->isConst || base->isVolatile)
    {
        return std::nullopt;
    }
    if (base->kind == CppTypeKind::Void)
    {
        return "builtin:void" + stars;
    }
    if (base->kind == CppTypeKind::Boolean || base->kind == CppTypeKind::SignedInteger ||
        base->kind == CppTypeKind::UnsignedInteger || base->kind == CppTypeKind::Floating)
    {
        if (const auto scalar = mapCppScalarType(*base))
        {
            return scalar->nativeSharpTypeKey + stars;
        }
    }
    if (base->kind == CppTypeKind::Enumeration)
    {
        if (const auto mapped = projectCppSemanticEnumType(*base, projectOrdinal, moduleName, lookup))
        {
            return mapped->nativeSharpTypeKey + stars;
        }
    }
    if (base->kind == CppTypeKind::Record && lookup)
    {
        const auto target = projectCppRecordTypeIdentity(*base, moduleName);
        const auto* imported = fieldRecordType(*lookup, target, projectOrdinal);
        if (target && imported &&
            (!base->recordIdentity || !base->recordIdentity->clangUsr || !imported->clangUsr ||
             base->recordIdentity->clangUsr == imported->clangUsr))
        {
            return "type:" + imported->identity.key() + stars;
        }
    }
    return std::nullopt;
}

std::optional<CppScalarTypeMapping> projectCArrayField(const CppType& type, std::size_t projectOrdinal,
                                                       std::string_view moduleName,
                                                       const frontend::ProjectNameLookup* lookup)
{
    const CppType* scalar = &type;
    std::vector<std::uint64_t> scalarDimensions;
    bool readonly = false;
    bool isVolatile = false;
    while (scalar && scalar->kind == CppTypeKind::Array && scalarDimensions.size() < 64)
    {
        if (!scalar->arrayCount || *scalar->arrayCount == 0 || !scalar->element)
        {
            return std::nullopt;
        }
        readonly |= scalar->isConst;
        isVolatile |= scalar->isVolatile;
        scalarDimensions.push_back(*scalar->arrayCount);
        scalar = scalar->element.get();
    }
    if (!scalarDimensions.empty() && scalar && scalar->kind != CppTypeKind::Array &&
        (scalar->kind == CppTypeKind::Boolean || scalar->kind == CppTypeKind::SignedInteger ||
         scalar->kind == CppTypeKind::UnsignedInteger || scalar->kind == CppTypeKind::Floating))
    {
        readonly |= scalar->isConst;
        isVolatile |= scalar->isVolatile;
        CppType unqualified = *scalar;
        unqualified.isConst = false;
        unqualified.isVolatile = false;
        auto mapped = mapCppScalarType(unqualified);
        if (!mapped)
        {
            return std::nullopt;
        }
        for (auto dimension = scalarDimensions.rbegin(); dimension != scalarDimensions.rend(); ++dimension)
        {
            mapped->nativeSharpTypeKey += "[" + std::to_string(*dimension) + "]";
        }
        mapped->canonicalCppType = type.canonicalSpelling;
        mapped->isConst = readonly;
        mapped->isVolatile = isVolatile;
        return mapped;
    }
    const auto array = frontend::cppAliasArrayType(type);
    std::string key;
    std::vector<std::uint64_t> dimensions;
    bool aggregateReadonly = false;
    bool aggregateVolatile = false;
    if (array)
    {
        // Item 4.1: `void*` elements are pointers. / Los elementos `void*` son punteros.
        if ((array->element.token == lexer::TokenKind::KwVoid && array->element.pointerDepth == 0) ||
            array->element.pointeeConst)
        {
            return std::nullopt;
        }
        key = "builtin:" + std::string(array->element.name) + std::string(array->element.pointerDepth, '*');
        dimensions = array->dimensions;
    }
    else
    {
        const CppType* element = &type;
        while (element && element->kind == CppTypeKind::Array && dimensions.size() < 64)
        {
            if (!element->arrayCount || *element->arrayCount == 0)
            {
                return std::nullopt;
            }
            aggregateReadonly |= element->isConst;
            aggregateVolatile |= element->isVolatile;
            dimensions.push_back(*element->arrayCount);
            element = element->element.get();
        }
        if (dimensions.empty() || !element)
        {
            return std::nullopt;
        }
        aggregateReadonly |= element->isConst;
        aggregateVolatile |= element->isVolatile;
        CppType unqualified = *element;
        unqualified.isConst = false;
        unqualified.isVolatile = false;
        const auto mapped = projectCppSemanticEnumType(unqualified, projectOrdinal, moduleName, lookup);
        if (mapped)
        {
            key = mapped->nativeSharpTypeKey;
        }
        // Item 4.1: an array of pointers (`void* pad[2]`). / Un arreglo de punteros.
        else if (const auto pointer = cArrayPointerElementKey(unqualified, projectOrdinal, moduleName, lookup))
        {
            key = *pointer;
        }
        else if (lookup && element->kind == CppTypeKind::Record)
        {
            const auto target = projectCppRecordTypeIdentity(*element, moduleName);
            const auto* imported = fieldRecordType(*lookup, target, projectOrdinal);
            if (!target || !imported || !imported->objectLayout ||
                (element->recordIdentity && element->recordIdentity->clangUsr && imported->clangUsr &&
                 element->recordIdentity->clangUsr != imported->clangUsr) ||
                imported->isIncomplete || !element->sizeBits || *element->sizeBits % 8 != 0 ||
                *element->sizeBits / 8 != imported->objectLayout->sizeBytes || !element->alignmentBits ||
                *element->alignmentBits % 8 != 0 ||
                *element->alignmentBits / 8 != imported->objectLayout->alignmentBytes)
            {
                return std::nullopt;
            }
            key = "type:" + imported->identity.key();
        }
        else
        {
            return std::nullopt;
        }
    }
    for (auto dimension = dimensions.rbegin(); dimension != dimensions.rend(); ++dimension)
    {
        key += "[" + std::to_string(*dimension) + "]";
    }
    return CppScalarTypeMapping{std::move(key), type.canonicalSpelling, aggregateReadonly, aggregateVolatile};
}

// EN: T19-012. A C++ field keeps its protected or private access, which NativeSharp checks at each use, as for
//     static fields and methods (T10-007); a C field is public.
// ES: T19-012. Un campo C++ conserva su acceso protegido o privado, que NativeSharp comprueba en cada uso, como
//     los campos estaticos y los metodos (T10-007); un campo C es publico.
bool projectedFieldAccess(const CppRecordDeclaration& record, const CppRecordField& field)
{
    if (field.access == CppAccess::Public)
    {
        return true;
    }
    return record.isCxx && (field.access == CppAccess::Protected || field.access == CppAccess::Private);
}

// EN: T19-004. A C++ union whose members are all scalars, pointers, enums or arrays of them has the layout and
//     the semantics of a C union: writing a member makes it the active one and no member has a constructor or
//     destructor. A union with a record member keeps it out, because its members may have lifetimes.
// ES: T19-004. Una union C++ cuyos miembros son todos escalares, punteros, enums o arreglos de ellos tiene el
//     layout y la semantica de una union C: escribir un miembro lo hace activo y ningun miembro tiene constructor
//     ni destructor. Una union con un miembro record queda fuera, porque sus miembros pueden tener vida.
bool cppUnionHasOnlyScalarMembers(const CppRecordDeclaration& record)
{
    if (record.fields.empty())
    {
        return false;
    }
    // EN: T19-004. A union that Clang finds trivially copyable, with a trivial default constructor and destructor,
    //     has only trivial members, records included, so it has the semantics of a C union too.
    // ES: T19-004. Una union que Clang encuentra trivialmente copiable, con constructor por defecto y destructor
    //     triviales, solo tiene miembros triviales, records incluidos, asi que tambien tiene la semantica de una
    //     union C.
    if (record.valueTraits && record.valueTraits->triviallyCopyable && record.valueTraits->trivialDefaultConstructor &&
        record.valueTraits->trivialDestructor &&
        std::all_of(record.fields.begin(), record.fields.end(),
                    [](const CppRecordField& field)
                    {
                        const CppType* type = &field.type;
                        while (type != nullptr && type->kind == CppTypeKind::Array)
                        {
                            type = type->element.get();
                        }
                        return type != nullptr && type->kind != CppTypeKind::Unsupported &&
                               type->kind != CppTypeKind::Void && type->kind != CppTypeKind::Function;
                    }))
    {
        return true;
    }
    for (const auto& field : record.fields)
    {
        const CppType* type = &field.type;
        while (type != nullptr && type->kind == CppTypeKind::Array)
        {
            type = type->element.get();
        }
        if (type == nullptr || type->kind == CppTypeKind::Record || type->kind == CppTypeKind::Unsupported ||
            type->kind == CppTypeKind::Void || type->kind == CppTypeKind::Function)
        {
            return false;
        }
    }
    return true;
}

// Project the final C flexible array member as NativeSharp's zero-storage T[*].
std::optional<CppSemanticInstanceField>
projectCFlexibleArrayField(const CppRecordDeclaration& record, std::size_t fieldIndex,
                           const std::string& ownerIdentityKey, std::size_t projectOrdinal, std::string_view moduleName,
                           const frontend::ProjectNameLookup* lookup)
{
    const auto& field = record.fields[fieldIndex];
    const CppType* element = field.type.element.get();
    if (record.isCxx || record.kind != CppRecordKind::Struct || fieldIndex + 1 != record.fields.size() ||
        field.name.empty() || field.access != CppAccess::Public || field.bitWidth || !field.offsetBits ||
        *field.offsetBits % 8 != 0 || *field.offsetBits > *record.sizeBits || !element ||
        (element->kind == CppTypeKind::Array && element->isIncompleteArray) || !element->sizeBits ||
        !element->alignmentBits || *element->sizeBits == 0 || *element->sizeBits % 8 != 0 ||
        *element->alignmentBits == 0 || *element->alignmentBits % 8 != 0)
    {
        return std::nullopt;
    }
    const auto naturalAlignment = *element->alignmentBits / 8;
    const auto recordAlignment = *record.alignmentBits / 8;
    if ((naturalAlignment & (naturalAlignment - 1)) != 0 || recordAlignment == 0 ||
        (recordAlignment & (recordAlignment - 1)) != 0)
    {
        return std::nullopt;
    }
    // EN: T08-D15: Clang's effective alignment of the member, guaranteed by the record's own alignment.
    // ES: T08-D15: alineacion efectiva de Clang para el miembro, garantizada por la alineacion del propio record.
    const auto effectiveAlignment = std::gcd(recordAlignment, *field.offsetBits / 8);
    if (effectiveAlignment == 0)
    {
        return std::nullopt;
    }
    bool isConst = field.type.isConst || element->isConst;
    bool isVolatile = field.type.isVolatile || element->isVolatile;
    CppType unqualified = *element;
    unqualified.isConst = false;
    unqualified.isVolatile = false;
    std::optional<CppScalarTypeMapping> mapped;
    // EN: C3-07. A flexible array of arrays (`int rows[][4]`) has fixed-array elements, mapped as array fields are.
    // ES: C3-07. Un arreglo flexible de arreglos (`int rows[][4]`) tiene elementos arreglo fijo, mapeados como los
    //     campos arreglo.
    if (element->kind == CppTypeKind::Array)
    {
        mapped = projectCArrayField(unqualified, projectOrdinal, moduleName, lookup);
        if (mapped)
        {
            isConst |= mapped->isConst;
            isVolatile |= mapped->isVolatile;
        }
    }
    else if (element->kind == CppTypeKind::Boolean || element->kind == CppTypeKind::SignedInteger ||
             element->kind == CppTypeKind::UnsignedInteger || element->kind == CppTypeKind::Floating)
    {
        mapped = mapCppScalarType(unqualified);
    }
    else if (element->kind == CppTypeKind::Enumeration)
    {
        mapped = projectCppSemanticEnumType(unqualified, projectOrdinal, moduleName, lookup);
    }
    // Item 4.3: a flexible array of pointers (`void* caps[]`). / Un arreglo flexible de punteros.
    else if (element->kind == CppTypeKind::Pointer)
    {
        if (const auto key = cArrayPointerElementKey(unqualified, projectOrdinal, moduleName, lookup))
        {
            mapped = CppScalarTypeMapping{*key, element->canonicalSpelling, false, false};
        }
    }
    else if (element->kind == CppTypeKind::Record && lookup)
    {
        const auto target = projectCppRecordTypeIdentity(*element, moduleName);
        const auto* imported = fieldRecordType(*lookup, target, projectOrdinal);
        if (target && imported && imported->objectLayout && !imported->isIncomplete &&
            (!element->recordIdentity || !element->recordIdentity->clangUsr || !imported->clangUsr ||
             element->recordIdentity->clangUsr == imported->clangUsr) &&
            *element->sizeBits / 8 == imported->objectLayout->sizeBytes &&
            naturalAlignment == imported->objectLayout->alignmentBytes)
        {
            mapped = CppScalarTypeMapping{"type:" + imported->identity.key(), element->canonicalSpelling, false, false};
        }
    }
    if (!mapped)
    {
        return std::nullopt;
    }
    return CppSemanticInstanceField{
        projectOrdinal,
        ownerIdentityKey,
        field.name,
        CppScalarTypeMapping{mapped->nativeSharpTypeKey + "[*]", field.type.canonicalSpelling, isConst, isVolatile},
        *field.offsetBits / 8,
        false,
        0,
        effectiveAlignment,
        field.clangUsr};
}
} // namespace

std::optional<CppSemanticInstanceField>
projectCppSemanticInstanceField(const CppRecordDeclaration& record, std::size_t fieldIndex, std::size_t projectOrdinal,
                                std::string_view moduleName, std::string_view targetTriple,
                                const frontend::ProjectNameLookup* lookup)
{
    if (targetTriple != "x86_64-pc-windows-msvc" || !record.complete || !record.sizeBits || !record.alignmentBits ||
        (record.kind == CppRecordKind::Union && record.isCxx && !cppUnionHasOnlyScalarMembers(record)) ||
        fieldIndex >= record.fields.size())
    {
        return std::nullopt;
    }
    const auto identity = projectCppRecordIdentity(record, moduleName);
    const auto& field = record.fields[fieldIndex];
    if (identity && field.type.kind == CppTypeKind::Array && field.type.isIncompleteArray)
    {
        return projectCFlexibleArrayField(record, fieldIndex, identity->key(), projectOrdinal, moduleName, lookup);
    }
    // EN: Item 4.5. A final `T x[0]` (GNU and Microsoft extension) is the old spelling of a flexible array member:
    //     same offset, no storage, indexed past its declared length.
    // ES: Item 4.5. Un `T x[0]` final (extension GNU y Microsoft) es la forma antigua de un miembro flexible: mismo
    //     offset, sin almacenamiento, indexado mas alla de su longitud declarada.
    if (identity && field.type.kind == CppTypeKind::Array && field.type.arrayCount && *field.type.arrayCount == 0 &&
        fieldIndex + 1 == record.fields.size())
    {
        return projectCFlexibleArrayField(record, fieldIndex, identity->key(), projectOrdinal, moduleName, lookup);
    }
    if (field.bitWidth)
    {
        // EN: T19-004. A bit-field of enum type (C or C++, scoped or not) is read and written through the enum's
        //     integer underlying type, whose signedness Clang already applied to the layout; the field keeps the
        //     enum type.
        // ES: T19-004. Un bit-field de tipo enum (C o C++, con o sin ambito) se lee y escribe por el tipo entero
        //     subyacente del enum, cuyo signo Clang ya aplico al layout; el campo conserva el tipo enum.
        const bool enumBitField = field.type.kind == CppTypeKind::Enumeration && field.type.enumUnderlying &&
                                  (field.type.enumUnderlying->kind == CppTypeKind::SignedInteger ||
                                   field.type.enumUnderlying->kind == CppTypeKind::UnsignedInteger ||
                                   field.type.enumUnderlying->kind == CppTypeKind::Boolean) &&
                                  field.type.enumUnderlying->sizeBits == field.type.sizeBits;
        // Clang supplies absolute coordinates; union members intentionally overlap.
        // Struct windows must not overlap independent fields or bit-field runs.
        // EN: T14-006. A C++ record's bit-fields have the same Microsoft layout Clang computes for C; the access
        //     windows are derived from Clang's coordinates in both languages.
        // ES: T14-006. Los bit-fields de un record C++ tienen el mismo layout de Microsoft que Clang calcula para C;
        //     las ventanas de acceso salen de las coordenadas de Clang en ambos lenguajes.
        if (!identity ||
            (record.kind != CppRecordKind::Struct && record.kind != CppRecordKind::Union &&
             !(record.isCxx && record.kind == CppRecordKind::Class)) ||
            field.name.empty() || !projectedFieldAccess(record, field) || !field.offsetBits || !*field.bitWidth ||
            !field.type.sizeBits || !field.type.alignmentBits || !*field.type.alignmentBits ||
            *field.type.alignmentBits % 8 || *field.type.sizeBits > 128 || *field.bitWidth > *field.type.sizeBits ||
            *field.offsetBits > *record.sizeBits || *field.bitWidth > *record.sizeBits - *field.offsetBits ||
            *record.sizeBits % 8 || *record.alignmentBits % 8 || !*record.alignmentBits ||
            (field.type.kind != CppTypeKind::SignedInteger && field.type.kind != CppTypeKind::UnsignedInteger &&
             field.type.kind != CppTypeKind::Boolean && !enumBitField))
        {
            return std::nullopt;
        }
        std::uint64_t byteOffset = *field.offsetBits / 8;
        std::uint64_t bitOffset = *field.offsetBits % 8;
        std::uint64_t neededBits = bitOffset + *field.bitWidth;
        std::uint64_t bytes = 1;
        // EN: T19-004. A bit-field of a 128-bit integer type is accessed through a window of up to 16 bytes.
        // ES: T19-004. Un bit-field de un tipo entero de 128 bits se accede por una ventana de hasta 16 bytes.
        const std::uint64_t widestWindow = *field.type.sizeBits > 64 ? 16 : 8;

        // EN: T19-044. A volatile bit-field of a 128-bit integer type uses its 16-byte storage unit, as Clang does
        //     (the Microsoft rule below); the access window reaches 16 bytes.
        // ES: T19-044. Un bit-field volatile de un tipo entero de 128 bits usa su unidad de 16 bytes, como Clang (la
        //     regla de Microsoft de abajo); la ventana de acceso llega a 16 bytes.
        // EN: C3-05. The Microsoft storage unit of the bit-field: the unit of its declared type that begins at the
        // first
        //     field of its run. A volatile access uses it, as Clang does, also through a volatile receiver.
        // ES: C3-05. La unidad de almacenamiento de Microsoft del bit-field: la unidad de su tipo declarado que empieza
        //     en el primer campo de su secuencia. Un acceso volatile la usa, como Clang, tambien por un receptor
        //     volatile.
        struct MsUnit
        {
            std::uint64_t byteOffset;
            std::uint64_t bitOffset;
            std::uint64_t bytes;
        };

        const auto msUnit = [&]() -> std::optional<MsUnit>
        {
            // MS CodeGen uses discrete storage units beginning at the first
            // field in each run, not the minimum window around the member.
            std::uint64_t start = 0, tail = 0;
            bool active = false;
            if (record.kind == CppRecordKind::Union)
            {
                if (*field.offsetBits != 0)
                {
                    return std::optional<MsUnit>{};
                }
                tail = *field.type.sizeBits;
                active = true;
            }
            else
            {
                for (std::size_t i = 0; i <= fieldIndex; ++i)
                {
                    const auto& candidate = record.fields[i];
                    if (!candidate.bitWidth || !*candidate.bitWidth)
                    {
                        active = false;
                        continue;
                    }
                    if (!candidate.offsetBits || !candidate.type.sizeBits || !*candidate.type.sizeBits ||
                        *candidate.type.sizeBits > 128 || *candidate.type.sizeBits % 8 ||
                        *candidate.offsetBits > *record.sizeBits)
                    {
                        return std::optional<MsUnit>{};
                    }
                    if (!active || *candidate.offsetBits >= tail)
                    {
                        start = *candidate.offsetBits;
                        if (*candidate.type.sizeBits > *record.sizeBits - start)
                        {
                            return std::optional<MsUnit>{};
                        }
                        tail = start + *candidate.type.sizeBits;
                        active = true;
                    }
                    if (*candidate.offsetBits < start || *candidate.offsetBits > tail ||
                        *candidate.bitWidth > tail - *candidate.offsetBits)
                    {
                        return std::optional<MsUnit>{};
                    }
                }
            }
            if (!active || start % 8 || tail <= start || (tail - start) % 8 || *field.offsetBits < start ||
                *field.offsetBits > tail || *field.bitWidth > tail - *field.offsetBits)
            {
                return std::optional<MsUnit>{};
            }
            const MsUnit unit{start / 8, *field.offsetBits - start, (tail - start) / 8};
            if (unit.bytes > widestWindow || (unit.bytes & (unit.bytes - 1)) != 0)
            {
                return std::optional<MsUnit>{};
            }
            return std::optional<MsUnit>{unit};
        };
        const auto unit = msUnit();
        if (field.type.isVolatile)
        {
            if (!unit)
            {
                return std::nullopt;
            }
            byteOffset = unit->byteOffset;
            bitOffset = unit->bitOffset;
            bytes = unit->bytes;
            neededBits = bitOffset + *field.bitWidth;
        }
        else
        {
            while (bytes < widestWindow && bytes * 8 < neededBits)
            {
                bytes *= 2;
            }
            // EN: The smallest window starting at the field's first byte can cross the end of the record (an
            //     `unsigned hi : 24` after one byte of bit fields in a 32-bit unit). Clang reads such a field
            //     through its allocation unit, so fall back to the smallest naturally aligned window that holds it.
            // ES: La ventana minima que empieza en el primer byte del campo puede cruzar el final del record (un
            //     `unsigned hi : 24` tras un byte de campos de bits en una unidad de 32 bits). Clang lee ese campo
            //     por su unidad de asignacion; se usa la ventana alineada naturalmente mas pequena que lo contiene.
            const auto availableBytes = *record.sizeBits / 8;
            if (bytes * 8 < neededBits || byteOffset > availableBytes || bytes > availableBytes - byteOffset)
            {
                for (std::uint64_t width = 1; width <= widestWindow; width *= 2)
                {
                    const std::uint64_t start = *field.offsetBits / (width * 8) * (width * 8);
                    if (*field.offsetBits + *field.bitWidth > start + width * 8 || start / 8 > availableBytes ||
                        width > availableBytes - start / 8)
                    {
                        continue;
                    }
                    byteOffset = start / 8;
                    bitOffset = *field.offsetBits - start;
                    bytes = width;
                    neededBits = bitOffset + *field.bitWidth;
                    break;
                }
            }
        }
        const auto recordBytes = *record.sizeBits / 8;
        if (bytes * 8 < neededBits || byteOffset > recordBytes || bytes > recordBytes - byteOffset)
        {
            return std::nullopt;
        }
        std::size_t runBegin = fieldIndex;
        std::size_t runEnd = fieldIndex + 1;
        while (runBegin > 0 && record.fields[runBegin - 1].bitWidth && *record.fields[runBegin - 1].bitWidth != 0)
        {
            --runBegin;
        }
        while (runEnd < record.fields.size() && record.fields[runEnd].bitWidth && *record.fields[runEnd].bitWidth != 0)
        {
            ++runEnd;
        }
        for (std::size_t i = 0; record.kind == CppRecordKind::Struct && i < record.fields.size(); ++i)
        {
            const auto& other = record.fields[i];
            if (other.bitWidth)
            {
                if (!*other.bitWidth || (i >= runBegin && i < runEnd))
                {
                    continue;
                }
                if (!other.offsetBits || *other.offsetBits > *record.sizeBits ||
                    *other.bitWidth > *record.sizeBits - *other.offsetBits)
                {
                    return std::nullopt;
                }
                if (*other.offsetBits < (byteOffset + bytes) * 8 &&
                    *other.offsetBits + *other.bitWidth > byteOffset * 8)
                {
                    return std::nullopt;
                }
                continue;
            }
            if (!other.offsetBits || *other.offsetBits % 8)
            {
                return std::nullopt;
            }
            const auto otherStart = *other.offsetBits / 8;
            if (otherStart >= byteOffset + bytes)
            {
                continue;
            }
            if (!other.type.sizeBits || *other.type.sizeBits % 8)
            {
                return std::nullopt;
            }
            if (otherStart > recordBytes || *other.type.sizeBits / 8 > recordBytes - otherStart)
            {
                return std::nullopt;
            }
            if (otherStart + *other.type.sizeBits / 8 > byteOffset)
            {
                return std::nullopt;
            }
        }
        auto mapped = enumBitField ? std::optional<CppScalarTypeMapping>() : mapCppScalarType(field.type);
        if (enumBitField)
        {
            CppType unqualified = field.type;
            unqualified.isVolatile = false;
            mapped = projectCppSemanticEnumType(unqualified, projectOrdinal, moduleName, lookup);
            // T19-005: an unnamed enum is its underlying type. / Un enum sin nombre es su tipo subyacente.
            if (!mapped && field.type.enumIdentity && field.type.enumIdentity->anonymousContext &&
                field.type.enumIdentity->name.empty())
            {
                CppType underlying = *field.type.enumUnderlying;
                underlying.isConst = field.type.isConst;
                mapped = mapCppScalarType(underlying);
            }
            if (mapped)
            {
                mapped->canonicalCppType = field.type.canonicalSpelling;
                mapped->isVolatile = field.type.isVolatile;
            }
        }
        if (!mapped)
        {
            return std::nullopt;
        }
        const auto alignment =
            std::min({bytes, *field.type.alignmentBits / 8, std::gcd(*record.alignmentBits / 8, byteOffset)});
        if (!alignment || (alignment & (alignment - 1)) != 0)
        {
            return std::nullopt;
        }
        CppSemanticInstanceField bitField{projectOrdinal, identity->key(), field.name,     *mapped,
                                          byteOffset,     false,           bytes,          alignment,
                                          field.clangUsr, bitOffset,       *field.bitWidth};
        bitField.access = field.access;
        // C3-05: the unit a volatile access uses when it differs from the field's window. / La unidad que usa un
        //     acceso volatile cuando difiere de la ventana del campo.
        if (unit && (unit->byteOffset != byteOffset || unit->bytes != bytes))
        {
            bitField.volatileUnitByteOffset = unit->byteOffset;
            bitField.volatileUnitBitOffset = unit->bitOffset;
            bitField.volatileUnitBytes = unit->bytes;
        }
        return bitField;
    }
    if (!identity || field.name.empty() || !projectedFieldAccess(record, field) || field.bitWidth ||
        !field.offsetBits || *field.offsetBits % 8 != 0 || !field.type.sizeBits || !field.type.alignmentBits ||
        *field.type.alignmentBits == 0 || *field.type.alignmentBits % 8 != 0 || *record.alignmentBits == 0 ||
        *record.alignmentBits % 8 != 0 || *field.type.sizeBits % 8 != 0 || *field.type.sizeBits == 0 ||
        *field.offsetBits > *record.sizeBits || *field.type.sizeBits > *record.sizeBits - *field.offsetBits)
    {
        return std::nullopt;
    }
    const auto naturalAlignment = *field.type.alignmentBits / 8;
    const auto recordAlignment = *record.alignmentBits / 8;
    if ((naturalAlignment & (naturalAlignment - 1)) != 0 || (recordAlignment & (recordAlignment - 1)) != 0)
    {
        return std::nullopt;
    }
    // EN: T08-D15: Clang's effective alignment for a member access, `alignmentAtOffset(record alignment, offset)`.
    //     The record's alignment is guaranteed for every object of the record: C storage and pointers by the C
    //     rules, and NativeSharp locals, globals and allocations by the record's object layout. Nested members and
    //     array elements combine it with their parent (fieldOrArrayAddressAlignment), so it is never assumed
    //     beyond what the containing object guarantees. It is computed from the record alignment and the member
    //     offset already carried by NSMETA, so the metadata does not change.
    // ES: T08-D15: alineacion efectiva de Clang para un acceso a miembro, `alignmentAtOffset(alineacion del record,
    //     offset)`. La alineacion del record esta garantizada para todo objeto del record: el almacenamiento y los
    //     punteros C por las reglas de C, y los locales, globales y reservas de NativeSharp por el layout de objeto
    //     del record. Los miembros anidados y los elementos de arreglo la combinan con su padre
    //     (fieldOrArrayAddressAlignment), asi que nunca se supone mas de lo que garantiza el objeto contenedor. Se
    //     calcula con la alineacion del record y el offset del miembro que NSMETA ya lleva; la metadata no cambia.
    const auto effectiveAlignment = std::gcd(recordAlignment, *field.offsetBits / 8);
    const CppType* arrayElement = &field.type;
    bool scalarArray = field.type.kind == CppTypeKind::Array;
    while (scalarArray && arrayElement && arrayElement->kind == CppTypeKind::Array)
    {
        if (!arrayElement->arrayCount || *arrayElement->arrayCount == 0 || !arrayElement->element)
        {
            scalarArray = false;
        }
        else
        {
            arrayElement = arrayElement->element.get();
        }
    }
    scalarArray = scalarArray && arrayElement &&
                  (arrayElement->kind == CppTypeKind::Boolean || arrayElement->kind == CppTypeKind::SignedInteger ||
                   arrayElement->kind == CppTypeKind::UnsignedInteger || arrayElement->kind == CppTypeKind::Floating);
    const bool recordArray =
        field.type.kind == CppTypeKind::Array && arrayElement && arrayElement->kind == CppTypeKind::Record;
    const bool enumArray =
        field.type.kind == CppTypeKind::Array && arrayElement && arrayElement->kind == CppTypeKind::Enumeration;
    // L5: a field of a C++ record is reached in its place through the owner, whose complete layout Clang fixed;
    //     whether the field's value may be copied or moved depends on the field's own type (the body analysis
    //     applies it), not on the owner's copy or destruction. Array, record, enum, fixed-vector and function
    //     pointer fields are therefore projected for every complete C++ owner, which replaces the T21 owner rule
    //     described below (that rule tested `cppTrivialValueEligible` on the owner).
    const bool cppPlaceFields = record.isCxx && record.complete;
    // EN: Item 15.1 (T21). Array, record, enum and function pointer fields of a C++ record are projected when the
    //     owner is a transport value (batch 10: its constructor may have a body). An owner with a non-trivial
    //     destructor or copy keeps them unimported, as the existing rejections of pruebas-tanda-09 require.
    // ES: Item 15.1 (T21). Los campos arreglo, record, enum y puntero a funcion de un record C++ se proyectan si el
    //     dueno es un valor transportable (tanda 10). Un dueno con destructor o copia no triviales no los importa,
    //     como exigen los rechazos existentes de pruebas-tanda-09.
    const auto pointerArray = frontend::cppAliasArrayType(field.type);
    const bool representablePointerArray = pointerArray && pointerArray->element.pointerDepth > 0 &&
                                           !pointerArray->element.pointeeConst &&
                                           pointerArray->element.token != lexer::TokenKind::KwVoid;
    // EN: T08-D23: an array of pointers whose element or pointee is qualified (projected below).
    // ES: T08-D23: un arreglo de punteros con el elemento o el dato apuntado calificado (se proyecta abajo).
    const bool qualifiedPointerArray = field.type.kind == CppTypeKind::Array && arrayElement &&
                                       arrayElement->kind == CppTypeKind::Pointer && !representablePointerArray;
    if (effectiveAlignment < naturalAlignment &&
        // T14-008: an under-aligned scalar or pointer of a packed C++ record is accessed as in C.
        // T14-008: un escalar o puntero subalineado de un record C++ empaquetado se accede como en C.
        ((record.isCxx && field.type.kind != CppTypeKind::FixedVector && field.type.kind != CppTypeKind::Boolean &&
          field.type.kind != CppTypeKind::SignedInteger && field.type.kind != CppTypeKind::UnsignedInteger &&
          field.type.kind != CppTypeKind::Floating && field.type.kind != CppTypeKind::Pointer) ||
         (!record.isCxx && field.type.kind != CppTypeKind::Boolean && field.type.kind != CppTypeKind::SignedInteger &&
          field.type.kind != CppTypeKind::UnsignedInteger && field.type.kind != CppTypeKind::Floating &&
          field.type.kind != CppTypeKind::Pointer && field.type.kind != CppTypeKind::Record &&
          field.type.kind != CppTypeKind::Enumeration && !scalarArray && !recordArray && !enumArray &&
          !representablePointerArray && !qualifiedPointerArray)))
    {
        return std::nullopt;
    }
    // EN: C3-02. A `_BitInt(N)` field with 64 < N < 128 is read and written as the 128-bit integer at Clang's offset
    //     and alignment (8 on Windows x64, not the carrier's 16); C keeps only its N bits, as for a function value.
    // ES: C3-02. Un campo `_BitInt(N)` con 64 < N < 128 se lee y escribe como el entero de 128 bits en el offset y la
    //     alineacion de Clang (8 en Windows x64, no los 16 del portador); C conserva solo sus N bits.
    CppType fieldType = field.type;
    if (fieldType.bitIntWidth && *fieldType.bitIntWidth > 64U && *fieldType.bitIntWidth < 128U &&
        fieldType.sizeBits == 128U)
    {
        fieldType.bitIntWidth.reset();
    }
    auto mapped = mapCppScalarType(fieldType);
    std::vector<std::uint64_t> arrayElementStrides;
    bool vectorArrayView = false;
    // A fixed vector exposes only its contiguous lanes, even if trailing padding
    // enlarges the physical field. The field retains Clang's own size,
    // offset and effective alignment; it is not a vector parameter conversion.
    // C3-10: also in a C record (a vector aggregate). / Tambien en un record C (un agregado vectorial).
    if (!mapped && (!record.isCxx || cppPlaceFields) && field.type.kind == CppTypeKind::FixedVector &&
        !field.type.isVolatile && field.type.arrayCount && *field.type.arrayCount > 0 &&
        *field.type.arrayCount <= (1U << 20) && field.type.element && !field.type.element->isConst &&
        !field.type.element->isVolatile && !field.type.element->isRestrict && field.type.element->sizeBits &&
        *field.type.element->sizeBits > 0 &&
        *field.type.element->sizeBits <= *field.type.sizeBits / *field.type.arrayCount &&
        (field.type.element->kind == CppTypeKind::SignedInteger ||
         field.type.element->kind == CppTypeKind::UnsignedInteger || field.type.element->kind == CppTypeKind::Floating))
    {
        if (auto lane = mapCppScalarType(*field.type.element))
        {
            mapped = CppScalarTypeMapping{lane->nativeSharpTypeKey + "[" + std::to_string(*field.type.arrayCount) + "]",
                                          field.type.canonicalSpelling, field.type.isConst, false};
            vectorArrayView = true;
            if (*field.type.element->sizeBits % 8 == 0 &&
                (*field.type.sizeBits / *field.type.arrayCount != *field.type.element->sizeBits ||
                 *field.type.sizeBits % *field.type.arrayCount != 0))
            {
                arrayElementStrides.push_back(*field.type.element->sizeBits / 8);
            }
        }
    }
    // Preserve physical strides when a vector has trailing padding; the logical
    // array type contains only the lanes that can be indexed.
    if (!mapped && (!record.isCxx || cppPlaceFields) && field.type.kind == CppTypeKind::Array)
    {
        const CppType* current = &field.type;
        std::vector<std::uint64_t> dimensions;
        std::vector<std::uint64_t> physicalStrides;
        bool readonly = false;
        bool valid = true;
        while (current && current->kind == CppTypeKind::Array && dimensions.size() < 64)
        {
            if (current->isVolatile || current->isRestrict || !current->arrayCount || !*current->arrayCount ||
                *current->arrayCount > (1U << 20) || !current->element || !current->sizeBits ||
                !current->element->sizeBits || *current->sizeBits % *current->arrayCount != 0 ||
                *current->sizeBits / *current->arrayCount != *current->element->sizeBits ||
                *current->element->sizeBits % 8 != 0)
            {
                valid = false;
                break;
            }
            physicalStrides.push_back(*current->element->sizeBits / 8);
            readonly |= current->isConst;
            dimensions.push_back(*current->arrayCount);
            current = current->element.get();
        }
        if (valid && current && current->kind == CppTypeKind::FixedVector && !current->isVolatile &&
            !current->isRestrict && current->arrayCount && *current->arrayCount > 0 &&
            *current->arrayCount <= (1U << 20) && current->element && current->sizeBits && current->element->sizeBits &&
            *current->element->sizeBits > 0 && !current->element->isConst && !current->element->isVolatile &&
            !current->element->isRestrict && *current->element->sizeBits % 8 == 0 &&
            *current->element->sizeBits <= *current->sizeBits / *current->arrayCount)
        {
            auto lane = mapCppScalarType(*current->element);
            if (lane && (current->element->kind == CppTypeKind::SignedInteger ||
                         current->element->kind == CppTypeKind::UnsignedInteger ||
                         current->element->kind == CppTypeKind::Floating))
            {
                std::string key = lane->nativeSharpTypeKey + "[" + std::to_string(*current->arrayCount) + "]";
                for (auto dimension = dimensions.rbegin(); dimension != dimensions.rend(); ++dimension)
                {
                    key += "[" + std::to_string(*dimension) + "]";
                }
                mapped = CppScalarTypeMapping{std::move(key), field.type.canonicalSpelling,
                                              readonly || current->isConst, false};
                vectorArrayView = true;
                if (*current->sizeBits / *current->arrayCount != *current->element->sizeBits ||
                    *current->sizeBits % *current->arrayCount != 0)
                {
                    physicalStrides.push_back(*current->element->sizeBits / 8);
                    arrayElementStrides = std::move(physicalStrides);
                }
            }
        }
    }
    // EN: C3-04. A C `_Atomic T` field (T a scalar or a pointer to a scalar, of the same size and alignment as T) is
    //     a T field whose every load and store is atomic, as C accesses it; its address is a pointer to atomic storage.
    // ES: C3-04. Un campo C `_Atomic T` (T escalar o puntero a escalar, del mismo tamano y alineacion que T) es un
    //     campo T cuyas cargas y escrituras son atomicas, como lo accede C; su direccion es un puntero a almacenamiento
    //     atomico.
    bool atomicStorage = false;
    if (!mapped && !record.isCxx && field.type.kind == CppTypeKind::Atomic && field.type.element &&
        field.type.sizeBits && field.type.element->sizeBits && *field.type.sizeBits == *field.type.element->sizeBits &&
        field.type.alignmentBits && field.type.element->alignmentBits &&
        *field.type.alignmentBits >= *field.type.element->alignmentBits &&
        (*field.type.sizeBits == 8 || *field.type.sizeBits == 16 || *field.type.sizeBits == 32 ||
         *field.type.sizeBits == 64))
    {
        CppType value = *field.type.element;
        value.isConst = field.type.isConst || value.isConst;
        value.isVolatile = field.type.isVolatile || value.isVolatile;
        if (value.kind == CppTypeKind::Pointer && value.element)
        {
            auto element = mapCppScalarType(*value.element);
            if (element && !value.element->isConst && !value.element->isVolatile)
            {
                mapped = CppScalarTypeMapping{element->nativeSharpTypeKey + "*", field.type.canonicalSpelling,
                                              value.isConst, value.isVolatile};
            }
        }
        else if (value.kind == CppTypeKind::Enumeration)
        {
            CppType unqualified = value;
            unqualified.isVolatile = false;
            mapped = projectCppSemanticEnumType(unqualified, projectOrdinal, moduleName, lookup);
        }
        else
        {
            mapped = mapCppScalarType(value);
        }
        if (mapped)
        {
            mapped->canonicalCppType = field.type.canonicalSpelling;
            atomicStorage = true;
        }
    }
    // Item 9.13: a function pointer field of a C++ record too (Assimp, ImGui, mmx). / Tambien un campo puntero a
    //     funcion de un record C++.
    if (!mapped && (!record.isCxx || cppPlaceFields))
    {
        mapped = projectCppStoredFunctionPointer(field.type, projectOrdinal, moduleName, lookup, record.isCxx);
    }
    // Arrays of unqualified pointers are field storage, even when the C++ owner is not a value type.
    // projectCArrayField validates each pointer's target identity and preserves the array dimensions.
    const bool cppPointerArray = record.isCxx && field.type.kind == CppTypeKind::Array && arrayElement &&
                                 arrayElement->kind == CppTypeKind::Pointer && !arrayElement->isConst &&
                                 !arrayElement->isVolatile;
    // Item 9.11: an array of enums in a C++ record (GameInput labels). / Un arreglo de enums en un record C++.
    if (!mapped &&
        (!record.isCxx || cppPointerArray || (cppPlaceFields && (scalarArray || enumArray || recordArray))) &&
        field.type.kind == CppTypeKind::Array)
    {
        mapped = projectCArrayField(field.type, projectOrdinal, moduleName, lookup);
    }
    if (!mapped && (!record.isCxx || (cppPlaceFields && !field.type.isVolatile)) &&
        field.type.kind == CppTypeKind::Enumeration)
    {
        CppType unqualified = field.type;
        unqualified.isVolatile = false;
        mapped = projectCppSemanticEnumType(unqualified, projectOrdinal, moduleName, lookup);
        if (mapped)
        {
            mapped->canonicalCppType = field.type.canonicalSpelling;
            mapped->isVolatile = field.type.isVolatile;
        }
    }
    // T19-005: a C++ field of an unnamed enum too. / Tambien un campo C++ de un enum sin nombre.
    if (!mapped && (!record.isCxx || (cppPlaceFields && !field.type.isVolatile)) &&
        field.type.kind == CppTypeKind::Enumeration && field.type.enumIdentity &&
        field.type.enumIdentity->anonymousContext && field.type.enumIdentity->name.empty() &&
        field.type.enumUnderlying && field.type.sizeBits && field.type.alignmentBits &&
        field.type.sizeBits == field.type.enumUnderlying->sizeBits &&
        field.type.alignmentBits == field.type.enumUnderlying->alignmentBits)
    {
        CppType underlying = *field.type.enumUnderlying;
        underlying.isConst = field.type.isConst;
        underlying.isVolatile = field.type.isVolatile;
        mapped = mapCppScalarType(underlying);
        if (mapped)
        {
            mapped->canonicalCppType = field.type.canonicalSpelling;
        }
    }
    if (!mapped && record.isCxx && lookup && field.type.kind == CppTypeKind::Record)
    {
        if (auto mirror = nativeStructMirrorFieldKey(field.type, lookup))
        {
            mapped = CppScalarTypeMapping{std::move(*mirror), field.type.canonicalSpelling, field.type.isConst,
                                          field.type.isVolatile};
        }
    }
    if (!mapped && (!record.isCxx || cppPlaceFields) && lookup && field.type.kind == CppTypeKind::Record)
    {
        const auto target = projectCppRecordTypeIdentity(field.type, moduleName);
        const auto* imported = fieldRecordType(*lookup, target, projectOrdinal);
        const auto targetOrdinal = target ? lookup->typeOrdinalForIdentity(target->key()) : std::nullopt;
        const auto* layout = imported && imported->objectLayout ? &*imported->objectLayout
                             : imported && field.isAnonymousCarrier && imported->memberAccessLayout
                                 ? &*imported->memberAccessLayout
                                 : nullptr;
        // T19-004: the carrier of a trivial unnamed record of a C++ record is a C carrier. / El portador de un
        //     record sin nombre trivial de un record C++ es un portador C.
        // L5: a record field of any imported record type with a layout is a place; copying its value is decided
        //     by that type where the value is used.
        if (target && imported && layout &&
            (!record.isCxx || field.isAnonymousCarrier ||
             (targetOrdinal && (lookup->cppTrivialValueEligible(*targetOrdinal) ||
                                imported->origin == frontend::CppImportedTypeOrigin::CppRecord))) &&
            (!field.type.recordIdentity || !field.type.recordIdentity->clangUsr || !imported->clangUsr ||
             field.type.recordIdentity->clangUsr == imported->clangUsr) &&
            !imported->isIncomplete && field.type.sizeBits && *field.type.sizeBits % 8 == 0 &&
            *field.type.sizeBits / 8 == layout->sizeBytes && field.type.alignmentBits &&
            *field.type.alignmentBits % 8 == 0 && *field.type.alignmentBits / 8 == layout->alignmentBytes)
        {
            mapped = CppScalarTypeMapping{"type:" + imported->identity.key(), field.type.canonicalSpelling,
                                          field.type.isConst, field.type.isVolatile};
        }
    }
    bool pointeeReadonly = false;
    bool pointeeVolatile = false;
    std::uint8_t pointerLevels = 0;
    // EN: T19-038. A C field `_Atomic T*` is mapped as its carrier, a pointer to T with the atomic mark.
    // ES: T19-038. Un campo C `_Atomic T*` se mapea como su portador, un puntero a T con la marca atomica.
    const auto atomicPointee = !record.isCxx ? cAtomicPointeeCarrier(field.type) : std::nullopt;
    const CppType& qualifiedPointerType = atomicPointee ? *atomicPointee : field.type;
    // EN: Item 2.3. `const` below the top of a pointer to pointer field (`const char** mime_types`,
    //     `char const* const* searchPaths`): the carrier keeps the levels and the base `const` becomes the field's
    //     readonly pointee mark (`T const**`), as for parameters.
    // ES: Item 2.3. `const` bajo el nivel superior de un campo puntero a puntero: el portador conserva los niveles y
    //     el `const` base pasa a ser la marca de solo lectura del campo (`T const**`), como en los parametros.
    // EN: C1-02/C1-03. A field whose pointer chain is qualified below its top (`volatile int** pp`,
    //     `int* volatile* q`, `char const* const* searchPaths`): the carrier has no qualifier below the top, the
    //     base becomes the pointee marks and the intermediate levels the field's level mask. C++ fields keep the
    //     previous rule for volatile (no volatile pointee).
    // ES: C1-02/C1-03. Un campo cuya cadena de punteros esta calificada bajo su nivel superior: el portador no tiene
    //     calificadores bajo el nivel superior, la base pasa a ser las marcas del apuntado y los niveles intermedios
    //     la mascara de niveles del campo. Los campos C++ siguen la regla previa para volatile.
    const auto chain = cppPointerChainQualifiers(qualifiedPointerType);
    const bool chainUsable = chain && (!record.isCxx || !cppPointerChainHasVolatile(qualifiedPointerType));
    const CppType& pointerType = chainUsable ? chain->carrier : qualifiedPointerType;
    // A C pointee may be `volatile`: the field keeps that qualification (C++ fields keep the previous rule).
    // Un apuntado C puede ser `volatile`: el campo conserva esa calificación (los campos C++ siguen la regla previa).
    if (pointerType.kind == CppTypeKind::Pointer && pointerType.sizeBits == 64 && pointerType.element &&
        (!pointerType.element->isVolatile || !record.isCxx))
    {
        auto pointee = *pointerType.element;
        pointee.isVolatile = false;
        auto element = mapCppScalarType(pointee);
        if (!element && !record.isCxx)
        {
            element = projectCppSemanticEnumType(*pointerType.element, projectOrdinal, moduleName, lookup);
        }
        // EN: Item 4.2. A pointer to a fixed array (`unsigned short (*image)[4]`) keeps the dimensions, so `p[i][j]`
        //     strides by the whole row, as parameters already do.
        // ES: Item 4.2. Un puntero a un arreglo fijo (`unsigned short (*image)[4]`) conserva las dimensiones, asi que
        //     `p[i][j]` avanza por la fila completa, como ya ocurre en los parametros.
        bool arrayPointeeReadonly = false;
        if (!element && pointerType.element->kind == CppTypeKind::Array)
        {
            if (auto array = projectCArrayField(*pointerType.element, projectOrdinal, moduleName, lookup);
                array && !array->isVolatile)
            {
                arrayPointeeReadonly = array->isConst;
                element = CppScalarTypeMapping{array->nativeSharpTypeKey, pointerType.element->canonicalSpelling, false,
                                               false};
            }
        }
        // EN: `Record **` (and deeper) with unqualified intermediate pointers keeps the record pointee; each
        //     intermediate level only adds `*` to the type key.
        // ES: `Record **` (y mas niveles) con punteros intermedios sin calificar conserva el record apuntado;
        //     cada nivel intermedio solo agrega `*` a la clave del tipo.
        const CppType* recordPointee = pointerType.element.get();
        std::string extraLevels;
        while (recordPointee->kind == CppTypeKind::Pointer && recordPointee->element && !recordPointee->isConst &&
               !recordPointee->isVolatile && extraLevels.size() < 8)
        {
            recordPointee = recordPointee->element.get();
            extraLevels += '*';
        }
        if (!extraLevels.empty() && (recordPointee->isConst || recordPointee->isVolatile))
        {
            recordPointee = nullptr;
        }
        // EN: `T **` over an unqualified scalar base keeps the scalar type key, as parameters already do.
        // ES: `T **` sobre una base escalar sin calificar conserva la clave escalar, como ya ocurre en parametros.
        if (!element && !extraLevels.empty() && recordPointee && recordPointee->kind != CppTypeKind::Record)
        {
            if (auto scalar = mapCppScalarType(*recordPointee))
            {
                element = CppScalarTypeMapping{scalar->nativeSharpTypeKey + extraLevels,
                                               pointerType.element->canonicalSpelling, false, false};
            }
        }
        // L-112: the innermost pointer to a NativeSharp class mirror is the class reference. / El puntero mas
        //     interno al espejo de una clase NativeSharp es la referencia de la clase.
        bool classMirrorPointee = false;
        if (!element && record.isCxx && lookup && recordPointee && recordPointee->kind == CppTypeKind::Record)
        {
            if (auto mirror = nativeStructMirrorFieldKey(*recordPointee, lookup))
            {
                if (const auto ordinal = lookup->typeOrdinalForIdentity(std::string_view(*mirror).substr(5));
                    ordinal && *ordinal < lookup->namedTypes().size() && !recordPointee->isConst &&
                    lookup->namedTypes()[*ordinal].kind == frontend::NamedTypeDeclarationKind::Class)
                {
                    classMirrorPointee = true;
                }
                element = CppScalarTypeMapping{std::move(*mirror) + extraLevels, pointerType.element->canonicalSpelling,
                                               false, false};
            }
        }
        if (!element && lookup && recordPointee && recordPointee->kind == CppTypeKind::Record)
        {
            const auto target = projectCppRecordTypeIdentity(*recordPointee, moduleName);
            const auto* imported = fieldRecordType(*lookup, target, projectOrdinal);
            if (target && imported &&
                (!recordPointee->recordIdentity || !recordPointee->recordIdentity->clangUsr || !imported->clangUsr ||
                 recordPointee->recordIdentity->clangUsr == imported->clangUsr))
            {
                element = CppScalarTypeMapping{"type:" + imported->identity.key() + extraLevels,
                                               pointerType.element->canonicalSpelling, false, false};
            }
        }
        if (element)
        {
            mapped = CppScalarTypeMapping{element->nativeSharpTypeKey + (classMirrorPointee ? "" : "*"),
                                          pointerType.canonicalSpelling, pointerType.isConst, pointerType.isVolatile};
            pointeeReadonly = arrayPointeeReadonly || (chainUsable ? chain->baseConst : pointerType.element->isConst);
            pointeeVolatile = chainUsable ? chain->baseVolatile : pointerType.element->isVolatile;
            pointerLevels = chainUsable ? chain->levels : 0U;
        }
    }
    // EN: T08-D23: an array of pointers to `const` and/or `volatile` data, or of `const` pointers, as a C record
    //     field: the carrier is the array of unqualified pointers; the pointee qualifiers become the field's
    //     pointee flags (each element keeps them when indexed), and a `const` element makes the field readonly,
    //     as for C globals. Only one pointer level and scalar, enum or record pointees.
    // ES: T08-D23: un arreglo de punteros a datos `const` y/o `volatile`, o de punteros `const`, como campo de
    //     record C: el portador es el arreglo de punteros sin calificar; los calificadores del dato apuntado son
    //     marcas del campo (cada elemento las conserva al indexarse) y un elemento `const` hace el campo de solo
    //     lectura, como en las globales C. Un solo nivel de puntero y datos escalares, enum o record.
    if (!mapped && !record.isCxx && qualifiedPointerArray)
    {
        const CppType* element = &field.type;
        std::vector<std::uint64_t> dimensions;
        bool readonly = false;
        bool isVolatile = false;
        while (element && element->kind == CppTypeKind::Array && dimensions.size() < 64)
        {
            if (!element->arrayCount || *element->arrayCount == 0)
            {
                element = nullptr;
                break;
            }
            readonly |= element->isConst;
            isVolatile |= element->isVolatile;
            dimensions.push_back(*element->arrayCount);
            element = element->element.get();
        }
        const CppType* pointee = element && element->kind == CppTypeKind::Pointer && element->sizeBits == 64
                                     ? element->element.get()
                                     : nullptr;
        std::optional<CppScalarTypeMapping> target;
        if (pointee && pointee->kind != CppTypeKind::Pointer && pointee->kind != CppTypeKind::Array &&
            pointee->kind != CppTypeKind::Function && pointee->kind != CppTypeKind::Void)
        {
            CppType unqualified = *pointee;
            unqualified.isConst = false;
            unqualified.isVolatile = false;
            target = mapCppScalarType(unqualified);
            if (!target && unqualified.kind == CppTypeKind::Enumeration)
            {
                target = projectCppSemanticEnumType(unqualified, projectOrdinal, moduleName, lookup);
            }
            if (!target && lookup && unqualified.kind == CppTypeKind::Record)
            {
                const auto pointeeIdentity = projectCppRecordTypeIdentity(unqualified, moduleName);
                const auto* imported = fieldRecordType(*lookup, pointeeIdentity, projectOrdinal);
                if (pointeeIdentity && imported &&
                    (!unqualified.recordIdentity || !unqualified.recordIdentity->clangUsr || !imported->clangUsr ||
                     unqualified.recordIdentity->clangUsr == imported->clangUsr))
                {
                    target = CppScalarTypeMapping{"type:" + imported->identity.key(), unqualified.canonicalSpelling,
                                                  false, false};
                }
            }
        }
        if (target && !target->isConst && !target->isVolatile)
        {
            std::string key = target->nativeSharpTypeKey + "*";
            for (auto dimension = dimensions.rbegin(); dimension != dimensions.rend(); ++dimension)
            {
                key += "[" + std::to_string(*dimension) + "]";
            }
            mapped = CppScalarTypeMapping{std::move(key), field.type.canonicalSpelling, readonly || element->isConst,
                                          isVolatile || element->isVolatile};
            pointeeReadonly = pointee->isConst;
            pointeeVolatile = pointee->isVolatile;
        }
    }
    if (!mapped || field.type.kind == CppTypeKind::Void)
    {
        return std::nullopt;
    }
    CppSemanticInstanceField result{projectOrdinal,           identity->key(),       field.name,
                                    std::move(*mapped),       *field.offsetBits / 8, pointeeReadonly,
                                    *field.type.sizeBits / 8, effectiveAlignment,    field.clangUsr};
    result.pointeeVolatile = pointeeVolatile;
    result.pointerLevelQualifiers = pointerLevels;
    result.atomicStorage = atomicStorage;
    result.pointeeAtomic = atomicPointee.has_value() && result.type.nativeSharpTypeKey.ends_with('*');
    result.access = field.access;
    if (vectorArrayView)
    {
        const CppType* component = &field.type;
        while (component && (component->kind == CppTypeKind::Array || component->kind == CppTypeKind::FixedVector))
        {
            if (!component->sizeBits || !component->alignmentBits || !*component->sizeBits ||
                !*component->alignmentBits || *component->sizeBits % 8 || *component->alignmentBits % 8)
            {
                return std::nullopt;
            }
            const auto size = *component->sizeBits / 8;
            const auto alignment = *component->alignmentBits / 8;
            if (!alignment || (alignment & (alignment - 1)) != 0)
            {
                return std::nullopt;
            }
            result.cppArrayPhysicalLayouts.emplace_back(size, alignment);
            component = component->element.get();
        }
        if (result.cppArrayPhysicalLayouts.empty() ||
            (!arrayElementStrides.empty() && result.cppArrayPhysicalLayouts.size() != arrayElementStrides.size()) ||
            result.cppArrayPhysicalLayouts.front().first != result.byteSize)
        {
            return std::nullopt;
        }
    }
    result.cppArrayElementStrides = std::move(arrayElementStrides);
    return result;
}

frontend::CppImportedInstanceField toCppImportedInstanceField(const CppSemanticInstanceField& field)
{
    frontend::CppImportedInstanceField result{field.projectOrdinal,
                                              field.ownerIdentityKey,
                                              field.name,
                                              field.type.nativeSharpTypeKey,
                                              field.byteOffset,
                                              field.type.isConst,
                                              field.type.isVolatile,
                                              field.pointeeReadonly,
                                              field.byteSize,
                                              field.byteAlignment,
                                              std::nullopt,
                                              field.clangUsr,
                                              field.bitOffset,
                                              field.bitWidth};
    result.pointeeVolatile = field.pointeeVolatile;
    result.pointerLevelQualifiers = field.pointerLevelQualifiers;
    result.atomicStorage = field.atomicStorage;
    result.volatileUnitByteOffset = field.volatileUnitByteOffset;
    result.volatileUnitBitOffset = field.volatileUnitBitOffset;
    result.volatileUnitBytes = field.volatileUnitBytes;
    result.pointeeAtomic = field.pointeeAtomic;
    result.cppArrayElementStrides = field.cppArrayElementStrides;
    result.cppArrayPhysicalLayouts = field.cppArrayPhysicalLayouts;
    result.accessibility = field.access == CppAccess::Private     ? frontend::ClassMemberAccessibility::Private
                           : field.access == CppAccess::Protected ? frontend::ClassMemberAccessibility::Protected
                                                                  : frontend::ClassMemberAccessibility::Public;
    return result;
}

std::optional<CppSemanticStaticField> projectCppSemanticStaticField(const CppRecordDeclaration& record,
                                                                    std::size_t fieldIndex, std::size_t projectOrdinal,
                                                                    std::string_view moduleName,
                                                                    std::string_view targetTriple,
                                                                    const frontend::ProjectNameLookup* lookup)
{
    if (targetTriple != "x86_64-pc-windows-msvc" || !record.complete || fieldIndex >= record.staticFields.size())
    {
        return std::nullopt;
    }
    const auto identity = projectCppRecordIdentity(record, moduleName);
    const auto& field = record.staticFields[fieldIndex];
    // EN: T19-005. A reference static member (`static int& r;`) is stored as the address of its referent; it is
    //     projected as a field of the referenced type reached through one load of that address.
    // ES: T19-005. Un miembro static referencia (`static int& r;`) se guarda como la direccion de su referente; se
    //     proyecta como un campo del tipo referido al que se llega con una carga de esa direccion.
    if (field.type.kind == CppTypeKind::LValueReference || field.type.kind == CppTypeKind::RValueReference)
    {
        if (!field.type.element || field.type.element->kind == CppTypeKind::Function ||
            field.type.element->kind == CppTypeKind::LValueReference ||
            field.type.element->kind == CppTypeKind::RValueReference || field.type.element->kind == CppTypeKind::Void)
        {
            return std::nullopt;
        }
        auto referent = record;
        referent.staticFields[fieldIndex].type = *field.type.element;
        auto projected =
            projectCppSemanticStaticField(referent, fieldIndex, projectOrdinal, moduleName, targetTriple, lookup);
        if (projected)
        {
            projected->referenceStorage = true;
        }
        return projected;
    }
    // EN: T19-036. A thread_local static field is projected as Windows TLS, as a C++ global (T10-004); without
    //     constant initialization, its accesses carry Clang's on-demand TLS guard. A dllimport one is not allowed by
    //     the ABI.
    // ES: T19-036. Un campo estatico thread_local se proyecta como TLS de Windows, como una global C++ (T10-004);
    //     sin inicializacion constante, sus accesos llevan la guarda TLS bajo demanda de Clang. Uno dllimport no lo
    //     permite el ABI.
    if (!identity || field.name.empty() || (field.threadLocal && field.dllImport) ||
        (field.cppTlsOnDemand && !field.threadLocal) ||
        (field.access != CppAccess::Public && field.access != CppAccess::Protected &&
         field.access != CppAccess::Private) ||
        !field.externalSymbol || field.externalSymbol->empty())
    {
        return std::nullopt;
    }
    auto mapped = mapCppScalarType(field.type);
    bool pointeeReadonly = false;
    if (field.type.kind == CppTypeKind::Pointer && field.type.sizeBits == 64 && field.type.element &&
        !field.type.element->isVolatile)
    {
        auto element = mapCppScalarType(*field.type.element);
        if (!element && lookup && field.type.element->kind == CppTypeKind::Record)
        {
            const auto target = projectCppRecordTypeIdentity(*field.type.element, moduleName);
            const auto ordinal = target ? lookup->typeOrdinalForIdentity(target->key()) : std::nullopt;
            const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
            if (target && imported && imported->projectOrdinal == projectOrdinal &&
                (!field.type.element->recordIdentity || !field.type.element->recordIdentity->clangUsr ||
                 !imported->clangUsr || field.type.element->recordIdentity->clangUsr == imported->clangUsr))
            {
                element =
                    CppScalarTypeMapping{"type:" + target->key(), field.type.element->canonicalSpelling, false, false};
            }
        }
        if (element)
        {
            mapped = CppScalarTypeMapping{element->nativeSharpTypeKey + "*", field.type.canonicalSpelling,
                                          field.type.isConst, field.type.isVolatile};
            pointeeReadonly = field.type.element->isConst;
        }
    }
    // EN: T10-006. A static field of enum or trivial C++ record type, or a fixed array of scalars, enums or such
    //     records, maps as the same type would in a C++ global.
    // ES: T10-006. Un campo estatico de tipo enum o record C++ trivial, o un arreglo fijo de escalares, enums o
    //     esos records, se mapea como el mismo tipo en una global C++.
    if (!mapped && lookup)
    {
        const auto valueType = [&](const CppType& type,
                                   bool allowNonTrivialRecord) -> std::optional<CppScalarTypeMapping>
        {
            if (type.isVolatile)
            {
                return std::nullopt;
            }
            CppType unqualified = type;
            unqualified.isConst = false;
            if (auto scalar = mapCppScalarType(unqualified))
            {
                return scalar;
            }
            if (unqualified.kind == CppTypeKind::Enumeration)
            {
                return projectCppSemanticEnumType(unqualified, projectOrdinal, moduleName, lookup);
            }
            if (unqualified.kind != CppTypeKind::Record)
            {
                return std::nullopt;
            }
            const auto target = projectCppRecordTypeIdentity(unqualified, moduleName);
            const auto ordinal = target ? lookup->typeOrdinalForIdentity(target->key()) : std::nullopt;
            const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
            if (!imported || imported->projectOrdinal != projectOrdinal ||
                imported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                (!allowNonTrivialRecord && !lookup->cppTrivialValueEligible(*ordinal)) || !imported->objectLayout ||
                imported->isIncomplete || !imported->deferredImportError.empty() ||
                (unqualified.recordIdentity && unqualified.recordIdentity->clangUsr && imported->clangUsr &&
                 unqualified.recordIdentity->clangUsr != imported->clangUsr) ||
                !unqualified.sizeBits || *unqualified.sizeBits != imported->objectLayout->sizeBytes * 8 ||
                !unqualified.alignmentBits || *unqualified.alignmentBits != imported->objectLayout->alignmentBytes * 8)
            {
                return std::nullopt;
            }
            return CppScalarTypeMapping{"type:" + imported->identity.key(), unqualified.canonicalSpelling, false,
                                        false};
        };
        const CppType* element = &field.type;
        std::vector<std::uint64_t> dimensions;
        bool readonly = field.type.isConst;
        while (element && element->kind == CppTypeKind::Array && dimensions.size() < 64)
        {
            if (!element->arrayCount || !*element->arrayCount || element->isVolatile || !element->element)
            {
                element = nullptr;
                break;
            }
            readonly |= element->isConst;
            dimensions.push_back(*element->arrayCount);
            element = element->element.get();
        }
        if (element && element->kind != CppTypeKind::Pointer && element->kind != CppTypeKind::Array &&
            (!dimensions.empty() || element->kind == CppTypeKind::Enumeration || element->kind == CppTypeKind::Record))
        {
            if (auto value = valueType(*element, dimensions.empty() && !field.threadLocal))
            {
                std::string key = value->nativeSharpTypeKey;
                for (auto dimension = dimensions.rbegin(); dimension != dimensions.rend(); ++dimension)
                {
                    key += "[" + std::to_string(*dimension) + "]";
                }
                mapped = CppScalarTypeMapping{std::move(key), field.type.canonicalSpelling,
                                              readonly || element->isConst, false};
            }
        }
    }
    if (!mapped || field.type.kind == CppTypeKind::Void)
    {
        return std::nullopt;
    }
    CppSemanticStaticField projected{projectOrdinal,     identity->key(), field.name,      *field.externalSymbol,
                                     std::move(*mapped), field.dllImport, pointeeReadonly, field.access};
    projected.threadLocal = field.threadLocal;
    projected.tlsOnDemand = field.threadLocal && field.cppTlsOnDemand;
    projected.constantValue = field.constantValue;
    return projected;
}

frontend::CppImportedStaticField toCppImportedStaticField(const CppSemanticStaticField& field)
{
    // T10-007: a protected or private C++ field is a member NativeSharp code cannot reach, with its diagnostic.
    const auto accessibility = field.access == CppAccess::Private     ? frontend::ClassMemberAccessibility::Private
                               : field.access == CppAccess::Protected ? frontend::ClassMemberAccessibility::Protected
                                                                      : frontend::ClassMemberAccessibility::Public;
    frontend::CppImportedStaticField imported{field.projectOrdinal,
                                              field.ownerIdentityKey,
                                              field.name,
                                              field.externalSymbol,
                                              field.type.nativeSharpTypeKey,
                                              field.type.isConst,
                                              field.type.isVolatile,
                                              field.dllImport,
                                              field.pointeeReadonly,
                                              accessibility};
    imported.threadLocal = field.threadLocal;
    imported.tlsOnDemand = field.tlsOnDemand;
    imported.referenceStorage = field.referenceStorage;
    if (field.constantValue && !field.referenceStorage && !field.threadLocal && !field.dllImport)
    {
        imported.hasConstantValue = true;
        imported.constantKind = static_cast<std::uint8_t>(field.constantValue->kind);
        imported.constantIntegerBits = field.constantValue->integerBits;
        imported.constantFloating = field.constantValue->floating;
        imported.constantBoolean = field.constantValue->boolean;
    }
    return imported;
}

namespace
{
std::vector<std::size_t> filterRecordGroupsByMemberProjectionScope(const CppRecordInventoryCache& cache,
                                                                   std::span<const std::size_t> selectedGroups)
{
    const auto* scope = frontend::ProjectCompilation::activeCppMemberProjectionScope();
    if (!scope || (!scope->includedSessions && !scope->ownerToSession && !scope->sharedRecordPeers))
    {
        return std::vector<std::size_t>(selectedGroups.begin(), selectedGroups.end());
    }
    std::vector<std::size_t> filtered;
    filtered.reserve(selectedGroups.size());
    const auto& entries = cache.inventory;
    const auto& groups = cache.groups.groups;
    for (const std::size_t groupIndex : selectedGroups)
    {
        const auto& group = groups[groupIndex];
        std::optional<std::size_t> firstRef;
        std::optional<std::size_t> completeRef;
        for (const auto idx : group.inventoryIndices)
        {
            if (idx >= entries.size())
            {
                continue;
            }
            if (!firstRef)
            {
                firstRef = entries[idx].referenceIndex;
            }
            if (!completeRef && entries[idx].declaration.complete)
            {
                completeRef = entries[idx].referenceIndex;
            }
        }
        const auto ownerRef = completeRef ? completeRef : firstRef;
        if (!ownerRef)
        {
            continue;
        }
        const std::pair<std::size_t, std::size_t> ownerSession{group.projectOrdinal, *ownerRef};
        if (scope->ownerToSession)
        {
            scope->ownerToSession->insert_or_assign(group.identity.key(), ownerSession);
        }
        if (scope->sharedRecordPeers)
        {
            for (const auto idx : group.inventoryIndices)
            {
                if (idx >= entries.size())
                {
                    continue;
                }
                const auto& peer = entries[idx];
                if (peer.projectOrdinal == ownerSession.first && peer.referenceIndex == ownerSession.second)
                {
                    continue;
                }
                scope->sharedRecordPeers->push_back(frontend::ProjectCompilation::CppSharedRecordPeerObservation{
                    group.identity.key(), peer.projectOrdinal, peer.referenceIndex, peer.declaration.qualifiedName,
                    frontend::CppMemberProjectionCache::computeRecordPeerDigest(peer.declaration,
                                                                                peer.microsoftVolatileSemantics)});
            }
        }
        if (!scope->includedSessions || scope->includedSessions->contains(ownerSession))
        {
            filtered.push_back(groupIndex);
        }
    }
    return filtered;
}
} // namespace

bool provideExperimentalCppStaticFields(const compilation::ProjectGraph& graph,
                                        std::span<const CppProjectSessions> projects,
                                        const frontend::ProjectNameLookup& lookup,
                                        std::vector<frontend::CppImportedStaticField>& output, std::string& error)
{
    auto cached = getOrBuildCppRecordInventoryCache(graph, projects, nullptr, true);
    if (const auto* failure = std::get_if<std::string>(&cached))
    {
        error = *failure;
        return false;
    }
    const auto& cache = *std::get<std::shared_ptr<const CppRecordInventoryCache>>(cached);
    std::vector<std::size_t> selectedGroups;
    const auto importedTypes = lookup.cppImportedTypes();
    selectedGroups.reserve(importedTypes.size());
    for (const auto& imported : importedTypes)
    {
        if (imported.kind == frontend::NamedTypeDeclarationKind::Enum)
        {
            continue;
        }
        const auto found = cache.groupIndexByIdentityKey.find(imported.identity.key());
        if (found != cache.groupIndexByIdentityKey.end() && found->second < cache.groups.groups.size() &&
            cache.groups.groups[found->second].projectOrdinal == imported.projectOrdinal)
        {
            selectedGroups.push_back(found->second);
        }
    }
    std::sort(selectedGroups.begin(), selectedGroups.end());
    selectedGroups.erase(std::unique(selectedGroups.begin(), selectedGroups.end()), selectedGroups.end());
    selectedGroups = filterRecordGroupsByMemberProjectionScope(cache, selectedGroups);
    if (!ensureCppRecordGroupsRefined(cache, projects, selectedGroups, error))
    {
        return false;
    }
    const auto& entries = cache.inventory;
    const auto& groups = cache.groups;
    std::vector<frontend::CppImportedStaticField> result;
    for (const std::size_t groupIndex : selectedGroups)
    {
        const auto& group = groups.groups[groupIndex];
        const auto selected = selectCppRecordMemberDefinition(entries, group);
        if (!selected || group.projectOrdinal >= graph.projects().size())
        {
            continue;
        }
        for (const auto index : {*selected})
        {
            const auto& entry = entries[index];
            if (!entry.declaration.complete)
            {
                continue;
            }
            for (std::size_t i = 0; i < entry.declaration.staticFields.size(); ++i)
            {
                if (auto field = projectCppSemanticStaticField(entry.declaration, i, group.projectOrdinal,
                                                               graph.projects()[group.projectOrdinal].moduleName(),
                                                               entry.targetTriple, &lookup))
                {
                    result.push_back(toCppImportedStaticField(*field));
                }
            }
        }
    }
    output = std::move(result);
    error.clear();
    return true;
}

bool provideExperimentalCppInstanceFields(const compilation::ProjectGraph& graph,
                                          std::span<const CppProjectSessions> projects,
                                          const frontend::ProjectNameLookup& lookup,
                                          std::vector<frontend::CppImportedInstanceField>& output, std::string& error)
{
    auto cached = getOrBuildCppRecordInventoryCache(graph, projects, nullptr, true);
    if (const auto* failure = std::get_if<std::string>(&cached))
    {
        error = *failure;
        return false;
    }
    const auto& cache = *std::get<std::shared_ptr<const CppRecordInventoryCache>>(cached);
    std::vector<std::size_t> selectedGroups;
    const auto importedTypes = lookup.cppImportedTypes();
    selectedGroups.reserve(importedTypes.size());
    for (const auto& imported : importedTypes)
    {
        if (imported.kind == frontend::NamedTypeDeclarationKind::Enum ||
            (!imported.objectLayout && !imported.memberAccessLayout))
        {
            continue;
        }
        const auto found = cache.groupIndexByIdentityKey.find(imported.identity.key());
        if (found != cache.groupIndexByIdentityKey.end() && found->second < cache.groups.groups.size() &&
            cache.groups.groups[found->second].projectOrdinal == imported.projectOrdinal)
        {
            selectedGroups.push_back(found->second);
        }
    }
    std::sort(selectedGroups.begin(), selectedGroups.end());
    selectedGroups.erase(std::unique(selectedGroups.begin(), selectedGroups.end()), selectedGroups.end());
    selectedGroups = filterRecordGroupsByMemberProjectionScope(cache, selectedGroups);
    if (!ensureCppRecordGroupsRefined(cache, projects, selectedGroups, error))
    {
        return false;
    }
    const auto& entries = cache.inventory;
    const auto& groups = cache.groups;
    std::vector<frontend::CppImportedInstanceField> result;
    for (const std::size_t groupIndex : selectedGroups)
    {
        const auto& group = groups.groups[groupIndex];
        const auto selected = selectCppRecordMemberDefinition(entries, group);
        if (!selected || group.projectOrdinal >= graph.projects().size())
        {
            continue;
        }
        auto volatileMode = entries[*selected].microsoftVolatileSemantics;
        for (const auto observed : group.inventoryIndices)
        {
            if (entries[observed].microsoftVolatileSemantics != volatileMode)
            {
                volatileMode = std::nullopt;
            }
        }
        for (const auto index : {*selected})
        {
            const auto& entry = entries[index];
            if (!entry.declaration.complete)
            {
                continue;
            }
            for (std::size_t fieldIndex = 0; fieldIndex < entry.declaration.fields.size(); ++fieldIndex)
            {
                if (auto field = projectCppSemanticInstanceField(entry.declaration, fieldIndex, group.projectOrdinal,
                                                                 graph.projects()[group.projectOrdinal].moduleName(),
                                                                 entry.targetTriple, &lookup))
                {
                    auto imported = toCppImportedInstanceField(*field);
                    imported.isAnonymousCarrier = entry.declaration.fields[fieldIndex].isAnonymousCarrier;
                    if (!imported.clangUsr || imported.clangUsr->empty())
                    {
                        for (const auto observed : group.inventoryIndices)
                        {
                            const auto& declaration = entries[observed].declaration;
                            if (!declaration.complete || fieldIndex >= declaration.fields.size())
                            {
                                continue;
                            }
                            const auto& usr = declaration.fields[fieldIndex].clangUsr;
                            if (usr && !usr->empty())
                            {
                                imported.clangUsr = usr;
                                break;
                            }
                        }
                    }
                    imported.microsoftVolatileSemantics = volatileMode;
                    result.push_back(std::move(imported));
                }
                else if (const auto& source = entry.declaration.fields[fieldIndex];
                         !source.name.empty() && !source.isAnonymousCarrier)
                {
                    frontend::CppImportedInstanceField omitted{
                        group.projectOrdinal, group.identity.key(), source.name, std::string{}, 0, false, false};
                    omitted.notImportedReason = "C/C++ field '" + source.name + "' of type '" + source.type.spelling +
                                                "' was not imported: NativeSharp has no mapping for that field type";
                    result.push_back(std::move(omitted));
                }
            }
        }
    }
    output = std::move(result);
    error.clear();
    return true;
}

std::optional<compilation::TypeIdentity> projectCppRecordIdentity(const CppRecordDeclaration& record,
                                                                  std::string_view moduleName)
{
    if (record.anonymousContext || record.specializationContext || record.name.empty() || moduleName.empty())
    {
        return std::nullopt;
    }
    std::vector<compilation::TypeNameSegment> enclosing;
    enclosing.reserve(record.containingRecords.size());
    for (const auto& name : record.containingRecords)
    {
        enclosing.push_back({name, 0});
    }
    compilation::TypeIdentity identity(std::string(moduleName), record.namespaceSegments, std::move(enclosing),
                                       record.name);
    if (!identity.isValid())
    {
        return std::nullopt;
    }
    return identity;
}

std::variant<std::vector<CppRecordDeclaration>, std::string>
materializeCppAnonymousCRecords(const CppRecordDeclaration& owner)
{
    // T19-004: a C++ owner too (its unnamed records are trivial). / Tambien un propietario C++.
    if (!owner.complete || owner.name.empty() || owner.anonymousContext)
    {
        return std::string("anonymous C record owner is not a named complete C record");
    }
    std::vector<CppRecordDeclaration> result{owner};
    result.front().anonymousCRecords.clear();
    std::map<std::vector<std::size_t>, std::size_t> ordinalByPath{{{}, 0}};
    std::vector<const CppAnonymousCRecord*> ordered;
    for (const auto& record : owner.anonymousCRecords)
    {
        ordered.push_back(&record);
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const auto* a, const auto* b)
              {
                  return a->carrierPath.size() == b->carrierPath.size() ? a->carrierPath < b->carrierPath
                                                                        : a->carrierPath.size() < b->carrierPath.size();
              });
    for (const auto* nested : ordered)
    {
        if (nested->carrierPath.empty())
        {
            return std::string("anonymous C record has an empty carrier path");
        }
        auto parentPath = nested->carrierPath;
        const auto index = parentPath.back();
        parentPath.pop_back();
        const auto parent = ordinalByPath.find(parentPath);
        if (parent == ordinalByPath.end() || ordinalByPath.contains(nested->carrierPath))
        {
            return std::string("anonymous C record path is missing a parent or duplicated");
        }
        auto& containing = result[parent->second];
        // EN: T08-D14: a named member of unnamed record type keeps its name; its type gets a synthesized identity
        //     nested in the owner, and its members are not promoted (it is not a carrier).
        // ES: T08-D14: un miembro con nombre de tipo record sin nombre conserva su nombre; su tipo recibe una
        //     identidad sintetizada anidada en el propietario y sus miembros no se promueven (no es portador).
        const bool namedMember = !nested->memberName.empty();
        // EN: for a named member the unnamed record may be the element of arrays and pointers; the chain is
        //     copied before it is changed because CppType shares its elements.
        // ES: para un miembro con nombre el record sin nombre puede ser el elemento de arreglos y punteros; la
        //     cadena se copia antes de cambiarla porque CppType comparte sus elementos.
        const auto innermostRecord = [](CppType& type) -> CppType*
        {
            CppType* current = &type;
            for (unsigned depth = 0; depth < 64 && current; ++depth)
            {
                if (current->kind == CppTypeKind::Record)
                {
                    return current;
                }
                if ((current->kind != CppTypeKind::Array && current->kind != CppTypeKind::Pointer) || !current->element)
                {
                    return nullptr;
                }
                auto copy = std::make_shared<CppType>(*current->element);
                CppType* next = copy.get();
                current->element = std::move(copy);
                current = next;
            }
            return nullptr;
        };
        if (index >= containing.fields.size() ||
            (namedMember ? innermostRecord(containing.fields[index].type) == nullptr
                         : containing.fields[index].type.kind != CppTypeKind::Record) ||
            (namedMember
                 ? containing.fields[index].isAnonymousCarrier || containing.fields[index].name != nested->memberName
                 : !containing.fields[index].isAnonymousCarrier || !nested->siblingMemberIndices.empty()) ||
            !nested->sizeBits || !nested->alignmentBits)
        {
            return std::string("anonymous C record carrier or dimensions are invalid in '") + containing.name +
                   "' (field " + std::to_string(index) + (namedMember ? ", member '" + nested->memberName + "'" : "") +
                   ")";
        }
        const auto name =
            namedMember ? "__nsc_c_member_" + nested->memberName : "__nsc_c_anonymous_" + std::to_string(index);
        if (std::any_of(containing.fields.begin(), containing.fields.end(),
                        [&](const auto& field)
                        {
                            return field.name == name;
                        }))
        {
            return std::string("anonymous C carrier name conflicts with a source field");
        }
        CppRecordDeclaration child;
        child.name = name;
        child.qualifiedName = containing.qualifiedName + "::" + name;
        child.namespaceSegments = containing.namespaceSegments;
        child.containingRecords = containing.containingRecords;
        child.containingRecords.push_back(containing.name);
        child.kind = nested->kind;
        child.access = CppAccess::Public;
        child.location = containing.location;
        child.sourceProvenance = containing.sourceProvenance;
        child.complete = true;
        child.sizeBits = nested->sizeBits;
        child.alignmentBits = nested->alignmentBits;
        child.fields = nested->fields;
        child.isCxx = false;
        child.isAnonymousCInternal = true;
        auto& carrier = containing.fields[index];
        auto* carrierRecord = innermostRecord(carrier.type);
        child.clangUsr = carrierRecord->recordIdentity ? carrierRecord->recordIdentity->clangUsr : std::nullopt;
        if (!namedMember)
        {
            carrier.name = name;
        }
        carrierRecord->recordIdentity =
            CppRecordTypeIdentity{name, child.namespaceSegments, child.containingRecords, false, false, child.clangUsr};
        for (const auto sibling : nested->siblingMemberIndices)
        {
            auto* siblingRecord =
                sibling < containing.fields.size() && sibling != index && !containing.fields[sibling].isAnonymousCarrier
                    ? innermostRecord(containing.fields[sibling].type)
                    : nullptr;
            if (!siblingRecord || !siblingRecord->recordIdentity ||
                siblingRecord->recordIdentity->clangUsr != child.clangUsr)
            {
                return std::string("C member sharing an unnamed record type is invalid");
            }
            siblingRecord->recordIdentity = carrierRecord->recordIdentity;
        }
        ordinalByPath.emplace(nested->carrierPath, result.size());
        result.push_back(std::move(child));
    }
    for (const auto& declaration : result)
    {
        for (const auto& field : declaration.fields)
        {
            if (field.isAnonymousCarrier && field.name.empty())
            {
                return std::string("anonymous C carrier has no captured aggregate");
            }
        }
    }
    return result;
}

std::optional<compilation::TypeIdentity> projectCppRecordTypeIdentity(const CppType& type, std::string_view moduleName)
{
    if (type.kind != CppTypeKind::Record || !type.recordIdentity || moduleName.empty())
    {
        return std::nullopt;
    }
    const auto& record = *type.recordIdentity;
    if (record.anonymousContext || record.specializationContext || record.name.empty())
    {
        return std::nullopt;
    }
    // EN: T13-007. The C++ mirror of a NativeSharp struct (`__nsc::<module>::<namespace>::<name>`) is that struct.
    // ES: T13-007. El espejo C++ de un struct NativeSharp (`__nsc::<modulo>::<namespace>::<nombre>`) es ese struct.
    if (record.namespaceSegments.size() >= 2 && record.namespaceSegments.front() == cppNativeStructNamespace &&
        record.containingRecords.empty())
    {
        compilation::TypeIdentity identity(
            record.namespaceSegments[1],
            std::vector<std::string>(record.namespaceSegments.begin() + 2, record.namespaceSegments.end()), {},
            record.name);
        if (!identity.isValid())
        {
            return std::nullopt;
        }
        return identity;
    }
    std::vector<compilation::TypeNameSegment> enclosing;
    enclosing.reserve(record.containingRecords.size());
    for (const auto& name : record.containingRecords)
    {
        enclosing.push_back({name, 0});
    }
    compilation::TypeIdentity identity(std::string(moduleName), record.namespaceSegments, std::move(enclosing),
                                       record.name);
    if (!identity.isValid())
    {
        return std::nullopt;
    }
    return identity;
}

std::optional<compilation::TypeIdentity> nativeStructMirrorIdentity(const CppType& type,
                                                                    const frontend::ProjectNameLookup& lookup)
{
    if (type.kind != CppTypeKind::Record || type.isVolatile || !type.recordIdentity)
    {
        return std::nullopt;
    }
    const auto& record = *type.recordIdentity;
    if (record.namespaceSegments.size() < 2 || record.namespaceSegments.front() != cppNativeStructNamespace ||
        !record.containingRecords.empty() || record.anonymousContext || record.specializationContext ||
        record.name.empty())
    {
        return std::nullopt;
    }
    // NT1: the mirror of a nested struct spells its containing types as the last namespaces; the split that names
    //     a mirrored type is the struct. / El espejo de un struct anidado escribe sus tipos contenedores como los
    //     ultimos namespaces; la division que nombra un tipo espejado es el struct.
    const std::size_t first = 2;
    for (std::size_t split = record.namespaceSegments.size(); split >= first; --split)
    {
        // L-104: each containing-type namespace is `<Type>__nsc_t`. / Cada namespace de tipo contenedor.
        std::vector<compilation::TypeNameSegment> containing;
        bool containingSpelling = true;
        for (std::size_t at = split; at < record.namespaceSegments.size(); ++at)
        {
            const std::string& segment = record.namespaceSegments[at];
            if (!segment.ends_with(cppNativeContainingTypeSuffix) ||
                segment.size() == cppNativeContainingTypeSuffix.size())
            {
                containingSpelling = false;
                break;
            }
            containing.push_back({segment.substr(0, segment.size() - cppNativeContainingTypeSuffix.size()), 0});
        }
        if (!containingSpelling)
        {
            continue;
        }
        compilation::TypeIdentity identity(
            record.namespaceSegments[1],
            std::vector<std::string>(record.namespaceSegments.begin() + first,
                                     record.namespaceSegments.begin() + static_cast<std::ptrdiff_t>(split)),
            std::move(containing), record.name);
        if (identity.isValid() && lookup.typeOrdinalForIdentity(identity.key()) &&
            lookup.isCppNativeMirrorType(identity.key()))
        {
            return identity;
        }
    }
    return std::nullopt;
}

CppSemanticRecordsResult collectCppSemanticRecords(const compilation::ProjectGraph& graph,
                                                   std::span<const CppProjectSessions> projects)
{
    std::vector<CppSemanticRecordEntry> result;
    CanonicalPathCache pathCache;
    for (const auto& group : projects)
    {
        std::optional<std::size_t> owner;
        for (std::size_t index = 0; index < graph.projects().size(); ++index)
        {
            if (!pathCache.equivalent(group.projectFile, graph.projects()[index].projectFile()))
            {
                continue;
            }
            if (owner)
            {
                return CppSemanticRecordFailure{group.projectFile, 0, "ambiguous project owner"};
            }
            owner = index;
        }
        if (!owner)
        {
            return CppSemanticRecordFailure{group.projectFile, 0, "project owner not found in graph"};
        }
        for (std::size_t index = 0; index < group.sessions.size(); ++index)
        {
            const auto& session = group.sessions[index];
            if (!session)
            {
                return CppSemanticRecordFailure{group.projectFile, index, "null C/C++ session"};
            }
            const auto declarations = session->recordsSnapshotShared();
            if (!declarations)
            {
                return CppSemanticRecordFailure{group.projectFile, index, "C/C++ session is not available"};
            }
            const auto target = session->optionsSnapshot().targetTriple;
            const auto microsoftVolatileSemantics = session->microsoftVolatileSemantics();
            for (const auto& declaration : *declarations)
            {
                // T19-004: also a C++ record, whose unnamed records are then trivial. / Tambien un record C++,
                //     cuyos records sin nombre son entonces triviales.
                if (!declaration.anonymousCRecords.empty())
                {
                    auto expanded = materializeCppAnonymousCRecords(declaration);
                    if (const auto* failure = std::get_if<std::string>(&expanded))
                    {
                        return CppSemanticRecordFailure{group.projectFile, index, *failure};
                    }
                    for (auto& item : std::get<std::vector<CppRecordDeclaration>>(expanded))
                    {
                        auto identity = projectCppRecordIdentity(item, graph.projects()[*owner].moduleName());
                        result.push_back({group.projectFile, index, *owner, target, std::move(item),
                                          std::move(identity), microsoftVolatileSemantics});
                    }
                }
                else
                {
                    auto identity = projectCppRecordIdentity(declaration, graph.projects()[*owner].moduleName());
                    result.push_back({group.projectFile, index, *owner, target, declaration, std::move(identity),
                                      microsoftVolatileSemantics});
                }
            }
        }
    }
    return result;
}

std::optional<CppRecordValueObservation> observeCppRecordValueForEntry(const CppSemanticRecordEntry& entry,
                                                                       std::span<const CppProjectSessions> projects)
{
    const auto& record = entry.declaration;
    if (!entry.identity || !entry.identity->isValid() || entry.targetTriple.empty() || !record.isCxx ||
        !record.complete || record.qualifiedName.empty() || !record.clangUsr || record.clangUsr->empty() ||
        !record.valueTraits)
    {
        return std::nullopt;
    }
    const CppInteropSession* source = nullptr;
    CanonicalPathCache pathCache;
    for (const auto& project : projects)
    {
        if (!pathCache.equivalent(project.projectFile, entry.projectFile))
        {
            continue;
        }
        if (source || entry.referenceIndex >= project.sessions.size() || !project.sessions[entry.referenceIndex])
        {
            return std::nullopt;
        }
        source = project.sessions[entry.referenceIndex].get();
    }
    if (!source || source->state() != CppSessionState::Ready ||
        source->optionsSnapshot().targetTriple != entry.targetTriple)
    {
        return std::nullopt;
    }
    const auto operations = source->recordValueOperations(record.qualifiedName);
    if (!operations || !operations->clangUsr || operations->clangUsr != record.clangUsr)
    {
        return std::nullopt;
    }
    return CppRecordValueObservation{*record.valueTraits, *operations};
}

CppRecordGroups groupCppSemanticRecords(std::span<const CppSemanticRecordEntry> inventory)
{
    CppRecordGroups result;
    std::map<std::pair<std::size_t, std::string>, std::size_t> indexByIdentity;
    for (std::size_t index = 0; index < inventory.size(); ++index)
    {
        const auto& entry = inventory[index];
        if (!entry.identity)
        {
            result.unprojectedIndices.push_back(index);
            continue;
        }
        const auto key = std::make_pair(entry.projectOrdinal, entry.identity->key());
        const auto [where, inserted] = indexByIdentity.emplace(key, result.groups.size());
        if (inserted)
        {
            result.groups.push_back({entry.projectOrdinal, *entry.identity, {}, CppRecordGroupStatus::ForwardOnly});
        }
        result.groups[where->second].inventoryIndices.push_back(index);
    }
    for (auto& group : result.groups)
    {
        const CppSemanticRecordEntry* firstDefinition = nullptr;
        const auto& firstEntry = inventory[group.inventoryIndices.front()];
        std::size_t definitions = 0;
        bool conflict = false;
        std::optional<std::string> knownUsr;
        for (const auto index : group.inventoryIndices)
        {
            const auto& entry = inventory[index];
            conflict |= entry.targetTriple != firstEntry.targetTriple;
            if (entry.declaration.clangUsr && !entry.declaration.clangUsr->empty())
            {
                if (knownUsr && knownUsr != entry.declaration.clangUsr)
                {
                    conflict = true;
                }
                else
                {
                    knownUsr = entry.declaration.clangUsr;
                }
            }
            if (!entry.declaration.complete)
            {
                continue;
            }
            ++definitions;
            if (!firstDefinition)
            {
                firstDefinition = &entry;
                continue;
            }
            const auto& a = firstDefinition->declaration;
            const auto& b = entry.declaration;
            conflict |=
                (a.sizeBits && b.sizeBits && a.sizeBits != b.sizeBits) ||
                (a.alignmentBits && b.alignmentBits && a.alignmentBits != b.alignmentBits) ||
                // MC2: Clang's ODR hash depends on the language, so only definitions of the same language compare
                //     it; a C and a C++ reading of one C header are checked by their provenance (refinement MC2).
                (a.odrHash && b.odrHash && a.isCxx == b.isCxx && a.odrHash != b.odrHash);
        }
        group.status = conflict           ? CppRecordGroupStatus::Conflict
                       : definitions == 0 ? CppRecordGroupStatus::ForwardOnly
                       : definitions == 1 ? CppRecordGroupStatus::OneDefinition
                                          : CppRecordGroupStatus::MultipleDefinitionsUnverified;
        if (!conflict)
        {
            group.clangUsr = std::move(knownUsr);
        }
    }
    return result;
}

// QN1: a record entry as a diagnostic names it: its qualified name, language, reference, location and USR.
static std::string describeCppRecordEntry(const CppSemanticRecordEntry& entry)
{
    std::string text = "'" + entry.declaration.qualifiedName + "' (" + (entry.declaration.isCxx ? "C++" : "C") +
                       ", reference " + std::to_string(entry.referenceIndex);
    if (entry.declaration.location)
    {
        text += ", " + entry.declaration.location->file.generic_string() + ":" +
                std::to_string(entry.declaration.location->line) + ":" +
                std::to_string(entry.declaration.location->column);
    }
    if (entry.declaration.clangUsr)
    {
        text += ", USR " + *entry.declaration.clangUsr;
    }
    return text + ")";
}

CppRecordStructuralComparisonResult compareCppRecordDefinitions(std::span<const CppSemanticRecordEntry> inventory,
                                                                const CppRecordGroups& groups,
                                                                std::span<const CppProjectSessions> projects,
                                                                std::span<const std::size_t> groupFilter)
{
    CanonicalPathCache pathCache;

    struct SessionMeta
    {
        CppSessionState state = CppSessionState::Closed;
        std::string targetTriple;
        CppLanguageMode language = CppLanguageMode::C;
        std::string languageStandard;
    };

    std::unordered_map<std::string, const CppProjectSessions*> ownerByCanonicalPath;
    std::unordered_set<std::string> ambiguousProjectPaths;
    std::unordered_map<const CppInteropSession*, SessionMeta> sessionMetaCache;
    for (const auto& candidate : projects)
    {
        const auto& resolved = pathCache.resolve(candidate.projectFile);
        if (resolved.exists)
        {
            if (!ownerByCanonicalPath.emplace(resolved.normalized, &candidate).second)
            {
                ambiguousProjectPaths.insert(resolved.normalized);
            }
        }
        for (const auto& session : candidate.sessions)
        {
            if (!session || sessionMetaCache.contains(session.get()))
            {
                continue;
            }
            const auto opts = session->optionsSnapshot();
            sessionMetaCache.emplace(
                session.get(), SessionMeta{session->state(), opts.targetTriple, opts.language, opts.languageStandard});
        }
    }

    struct DefinitionRef
    {
        const CppInteropSession* session = nullptr;
        const CppSemanticRecordEntry* entry = nullptr;
    };

    std::vector<CppRecordStructuralComparison> result;
    std::vector<bool> claimed(inventory.size());
    std::set<std::pair<std::size_t, std::string>> identities;
    std::vector<std::size_t> targetIndices;
    if (groupFilter.empty())
    {
        targetIndices.resize(groups.groups.size());
        std::iota(targetIndices.begin(), targetIndices.end(), std::size_t{0});
    }
    else
    {
        targetIndices.assign(groupFilter.begin(), groupFilter.end());
        std::sort(targetIndices.begin(), targetIndices.end());
        targetIndices.erase(std::unique(targetIndices.begin(), targetIndices.end()), targetIndices.end());
    }
    for (const std::size_t groupIndex : targetIndices)
    {
        if (groupIndex >= groups.groups.size())
        {
            continue;
        }
        const auto& group = groups.groups[groupIndex];
        if (!group.identity.isValid() || group.inventoryIndices.empty() ||
            !identities.emplace(group.projectOrdinal, group.identity.key()).second)
        {
            return CppRecordStructuralComparisonFailure{"invalid or duplicate record group"};
        }
        std::vector<DefinitionRef> definitions;
        std::string qualifiedName;
        const CppSemanticRecordEntry* firstEntry = nullptr;
        for (const auto index : group.inventoryIndices)
        {
            if (index >= inventory.size() || claimed[index])
            {
                return CppRecordStructuralComparisonFailure{"invalid or duplicate record inventory index"};
            }
            claimed[index] = true;
            const auto& entry = inventory[index];
            if (!entry.identity || entry.identity->key() != group.identity.key() ||
                entry.projectOrdinal != group.projectOrdinal || entry.declaration.qualifiedName.empty())
            {
                return CppRecordStructuralComparisonFailure{"record inventory does not match group identity"};
            }
            if (qualifiedName.empty())
            {
                qualifiedName = entry.declaration.qualifiedName;
                firstEntry = &entry;
            }
            else if (qualifiedName != entry.declaration.qualifiedName)
            {
                // QN1: both declarations and where they come from, so a real conflict can be found.
                return CppRecordStructuralComparisonFailure{
                    "record group '" + group.identity.key() + "' has inconsistent qualified names: " +
                    describeCppRecordEntry(*firstEntry) + " and " + describeCppRecordEntry(entry)};
            }
            const CppProjectSessions* owner = nullptr;
            const auto& entryPath = pathCache.resolve(entry.projectFile);
            if (entryPath.exists)
            {
                if (ambiguousProjectPaths.contains(entryPath.normalized))
                {
                    return CppRecordStructuralComparisonFailure{"ambiguous session owner"};
                }
                if (const auto found = ownerByCanonicalPath.find(entryPath.normalized);
                    found != ownerByCanonicalPath.end())
                {
                    owner = found->second;
                }
            }
            if (!owner || entry.referenceIndex >= owner->sessions.size() || !owner->sessions[entry.referenceIndex])
            {
                return CppRecordStructuralComparisonFailure{"record session is missing"};
            }
            const auto* sessionPtr = owner->sessions[entry.referenceIndex].get();
            const auto metaIt = sessionMetaCache.find(sessionPtr);
            if (metaIt == sessionMetaCache.end() || metaIt->second.targetTriple != entry.targetTriple)
            {
                return CppRecordStructuralComparisonFailure{"record target does not match its session"};
            }
            if (entry.declaration.complete)
            {
                definitions.push_back({sessionPtr, &entry});
            }
        }
        if (definitions.size() < 2)
        {
            continue;
        }
        CppRecordStructuralVerdict verdict = CppRecordStructuralVerdict::Equivalent;
        const auto& firstDecl = definitions.front().entry->declaration;
        const auto& firstMeta = sessionMetaCache.at(definitions.front().session);
        for (std::size_t i = 1; i < definitions.size(); ++i)
        {
            const auto& otherDecl = definitions[i].entry->declaration;
            const auto& otherMeta = sessionMetaCache.at(definitions[i].session);
            const bool sameSessionConfig =
                firstMeta.state == CppSessionState::Ready && otherMeta.state == CppSessionState::Ready &&
                firstMeta.targetTriple == otherMeta.targetTriple && firstMeta.language == otherMeta.language &&
                firstMeta.languageStandard == otherMeta.languageStandard;
            const bool fastEquivalent =
                sameSessionConfig && firstDecl.complete && otherDecl.complete && firstDecl.isCxx == otherDecl.isCxx &&
                firstDecl.clangUsr && otherDecl.clangUsr && !firstDecl.clangUsr->empty() &&
                *firstDecl.clangUsr == *otherDecl.clangUsr && firstDecl.odrHash && otherDecl.odrHash &&
                *firstDecl.odrHash == *otherDecl.odrHash && firstDecl.sizeBits && otherDecl.sizeBits &&
                *firstDecl.sizeBits == *otherDecl.sizeBits && firstDecl.alignmentBits && otherDecl.alignmentBits &&
                *firstDecl.alignmentBits == *otherDecl.alignmentBits && firstDecl.sourceProvenance &&
                otherDecl.sourceProvenance && !firstDecl.sourceProvenance->bufferSha256.empty() &&
                firstDecl.sourceProvenance->bufferSha256 == otherDecl.sourceProvenance->bufferSha256 &&
                firstDecl.sourceProvenance->byteOffset == otherDecl.sourceProvenance->byteOffset &&
                pathCache.equivalent(firstDecl.sourceProvenance->sourcePath, otherDecl.sourceProvenance->sourcePath);
            if (fastEquivalent)
            {
                continue;
            }
            // AB0 T193: the index of either side first, the comparison that materializes Clang last.
            // ODR hashes are language-dependent. Compare mixed-language definitions through
            // Clang rather than treating the index hashes as a structural verdict.
            const auto comparison =
                firstMeta.language != otherMeta.language
                    ? definitions.front().session->structurallyEquivalentRecord(*definitions[i].session, qualifiedName)
                    : structurallyEquivalentRecordIndexFirst(*definitions.front().session, *definitions[i].session,
                                                             qualifiedName);
            if (comparison && !*comparison)
            {
                verdict = CppRecordStructuralVerdict::Different;
            }
            else if (!comparison && verdict != CppRecordStructuralVerdict::Different)
            {
                verdict = CppRecordStructuralVerdict::Unavailable;
            }
        }
        result.push_back({groupIndex, definitions.size(), verdict});
    }
    return result;
}

namespace
{
bool compatibleKnownUsr(const std::optional<std::string>& a, const std::optional<std::string>& b)
{
    return !a || a->empty() || !b || b->empty() || a == b;
}

bool sameMemberType(const CppType& a, const CppType& b, unsigned depth = 0)
{
    if (depth > 64 || a.kind != b.kind || a.canonicalSpelling != b.canonicalSpelling ||
        a.unqualifiedCanonicalSpelling != b.unqualifiedCanonicalSpelling || a.ieeeBinary64 != b.ieeeBinary64 ||
        a.isConst != b.isConst || a.isVolatile != b.isVolatile || a.isRestrict != b.isRestrict ||
        a.sizeBits != b.sizeBits || a.alignmentBits != b.alignmentBits || a.arrayCount != b.arrayCount ||
        a.isIncompleteArray != b.isIncompleteArray || static_cast<bool>(a.element) != static_cast<bool>(b.element) ||
        static_cast<bool>(a.enumUnderlying) != static_cast<bool>(b.enumUnderlying) ||
        a.enumIdentity.has_value() != b.enumIdentity.has_value() ||
        a.recordIdentity.has_value() != b.recordIdentity.has_value() ||
        static_cast<bool>(a.function) != static_cast<bool>(b.function))
    {
        return false;
    }
    if (a.enumIdentity && (a.enumIdentity->name != b.enumIdentity->name ||
                           a.enumIdentity->qualifiedName != b.enumIdentity->qualifiedName ||
                           a.enumIdentity->anonymousContext != b.enumIdentity->anonymousContext ||
                           !compatibleKnownUsr(a.enumIdentity->clangUsr, b.enumIdentity->clangUsr)))
    {
        return false;
    }
    if (a.recordIdentity && (a.recordIdentity->name != b.recordIdentity->name ||
                             a.recordIdentity->namespaceSegments != b.recordIdentity->namespaceSegments ||
                             a.recordIdentity->containingRecords != b.recordIdentity->containingRecords ||
                             a.recordIdentity->anonymousContext != b.recordIdentity->anonymousContext ||
                             a.recordIdentity->specializationContext != b.recordIdentity->specializationContext ||
                             !compatibleKnownUsr(a.recordIdentity->clangUsr, b.recordIdentity->clangUsr)))
    {
        return false;
    }
    if (a.element && !sameMemberType(*a.element, *b.element, depth + 1))
    {
        return false;
    }
    if (a.enumUnderlying && !sameMemberType(*a.enumUnderlying, *b.enumUnderlying, depth + 1))
    {
        return false;
    }
    if (a.function)
    {
        const auto& x = *a.function;
        const auto& y = *b.function;
        if (x.callingConvention != y.callingConvention || x.hasPrototype != y.hasPrototype ||
            x.variadic != y.variadic || x.parameterTypes.size() != y.parameterTypes.size() ||
            !sameMemberType(x.returnType, y.returnType, depth + 1))
        {
            return false;
        }
        for (std::size_t i = 0; i < x.parameterTypes.size(); ++i)
        {
            if (!sameMemberType(x.parameterTypes[i], y.parameterTypes[i], depth + 1))
            {
                return false;
            }
        }
    }
    return true;
}

bool sameCapturedMembers(const CppRecordDeclaration& a, const CppRecordDeclaration& b)
{
    // MC3: the implicit lifetime members are C++ information; the C observation of the same struct has none. / Los
    //     miembros de vida implicitos son informacion C++; la observacion C del mismo struct no los tiene.
    const bool cOnlySide =
        a.isCxx != b.isCxx && ((!a.isCxx && !a.implicitLifetimeMembers) || (!b.isCxx && !b.implicitLifetimeMembers));
    if (a.kind != b.kind || a.access != b.access ||
        (a.implicitLifetimeMembers != b.implicitLifetimeMembers && !cOnlySide) || a.bases.size() != b.bases.size() ||
        a.fields.size() != b.fields.size() || a.anonymousCRecords.size() != b.anonymousCRecords.size() ||
        a.staticFields.size() != b.staticFields.size() || a.methods.size() != b.methods.size())
    {
        return false;
    }
    for (std::size_t i = 0; i < a.bases.size(); ++i)
    {
        if (a.bases[i].access != b.bases[i].access || a.bases[i].isVirtual != b.bases[i].isVirtual ||
            a.bases[i].offsetBits != b.bases[i].offsetBits || !sameMemberType(a.bases[i].type, b.bases[i].type))
        {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.fields.size(); ++i)
    {
        if (a.fields[i].name != b.fields[i].name || a.fields[i].access != b.fields[i].access ||
            (a.fields[i].clangUsr && !a.fields[i].clangUsr->empty() && b.fields[i].clangUsr &&
             !b.fields[i].clangUsr->empty() && a.fields[i].clangUsr != b.fields[i].clangUsr) ||
            a.fields[i].offsetBits != b.fields[i].offsetBits || a.fields[i].bitWidth != b.fields[i].bitWidth ||
            a.fields[i].isAnonymousCarrier != b.fields[i].isAnonymousCarrier ||
            !sameMemberType(a.fields[i].type, b.fields[i].type))
        {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.anonymousCRecords.size(); ++i)
    {
        const auto& x = a.anonymousCRecords[i];
        const auto& y = b.anonymousCRecords[i];
        if (x.carrierPath != y.carrierPath || x.kind != y.kind || x.sizeBits != y.sizeBits ||
            x.alignmentBits != y.alignmentBits || x.fields.size() != y.fields.size() || x.memberName != y.memberName ||
            x.siblingMemberIndices != y.siblingMemberIndices)
        {
            return false;
        }
        for (std::size_t j = 0; j < x.fields.size(); ++j)
        {
            const auto& left = x.fields[j];
            const auto& right = y.fields[j];
            if (left.name != right.name || left.access != right.access || left.offsetBits != right.offsetBits ||
                left.bitWidth != right.bitWidth || left.isAnonymousCarrier != right.isAnonymousCarrier ||
                !compatibleKnownUsr(left.clangUsr, right.clangUsr) || !sameMemberType(left.type, right.type))
            {
                return false;
            }
        }
    }
    for (std::size_t i = 0; i < a.staticFields.size(); ++i)
    {
        if (a.staticFields[i].name != b.staticFields[i].name || a.staticFields[i].access != b.staticFields[i].access ||
            a.staticFields[i].threadLocal != b.staticFields[i].threadLocal ||
            a.staticFields[i].cppTlsOnDemand != b.staticFields[i].cppTlsOnDemand ||
            a.staticFields[i].dllImport != b.staticFields[i].dllImport ||
            a.staticFields[i].externalSymbol != b.staticFields[i].externalSymbol ||
            !sameMemberType(a.staticFields[i].type, b.staticFields[i].type))
        {
            return false;
        }
    }
    const auto sameCanonicalFunctionType = [&](const CppMethodDeclaration& x, const CppMethodDeclaration& y) -> bool
    {
        if (x.canonicalFunctionType == y.canonicalFunctionType)
        {
            return true;
        }
        if (!(a.isCxx && b.isCxx) || x.isNonThrowing != y.isNonThrowing)
        {
            return false;
        }
        const auto stripNoexcept = [](std::string_view s) -> std::string_view
        {
            constexpr std::string_view suffix = " noexcept";
            return s.ends_with(suffix) ? s.substr(0, s.size() - suffix.size()) : s;
        };
        return stripNoexcept(x.canonicalFunctionType) == stripNoexcept(y.canonicalFunctionType);
    };
    for (std::size_t i = 0; i < a.methods.size(); ++i)
    {
        const auto& x = a.methods[i];
        const auto& y = b.methods[i];
        if (x.kind != y.kind || x.name != y.name || x.qualifiedName != y.qualifiedName ||
            !sameCanonicalFunctionType(x, y) || x.callingConvention != y.callingConvention ||
            x.refQualifier != y.refQualifier || x.access != y.access || x.isStatic != y.isStatic ||
            x.isConst != y.isConst || x.isVolatile != y.isVolatile || x.isNonThrowing != y.isNonThrowing ||
            x.dllImport != y.dllImport || x.isVirtual != y.isVirtual || x.isPureVirtual != y.isPureVirtual ||
            x.isDeleted != y.isDeleted || x.variadic != y.variadic || x.externalSymbol != y.externalSymbol ||
            x.parameters.size() != y.parameters.size() || !sameMemberType(x.returnType, y.returnType))
        {
            return false;
        }
        // EN: L-018. A C++ parameter name is not part of the function: GLM declares `vec(T x, T y)` in type_vec2.hpp
        //     and defines `vec(T _x, T _y)` in type_vec2.inl, and each session keeps the redeclaration its
        //     instantiations reached. C++ records compare parameters without their names; C keeps the rule.
        // ES: L-018. El nombre de un parametro C++ no es parte de la funcion: GLM declara `vec(T x, T y)` en
        //     type_vec2.hpp y define `vec(T _x, T _y)` en type_vec2.inl, y cada sesion conserva la redeclaracion que
        //     alcanzaron sus instanciaciones. Los records C++ comparan parametros sin sus nombres; C conserva la regla.
        for (std::size_t p = 0; p < x.parameters.size(); ++p)
        {
            if ((!(a.isCxx && b.isCxx) && x.parameters[p].name != y.parameters[p].name) ||
                x.parameters[p].hasDefaultArgument != y.parameters[p].hasDefaultArgument ||
                x.parameters[p].defaultArgumentKind != y.parameters[p].defaultArgumentKind ||
                x.parameters[p].defaultArgumentBits != y.parameters[p].defaultArgumentBits ||
                x.parameters[p].objectSizeMode != y.parameters[p].objectSizeMode ||
                x.parameters[p].objectSizeDynamic != y.parameters[p].objectSizeDynamic ||
                !sameMemberType(x.parameters[p].type, y.parameters[p].type))
            {
                return false;
            }
        }
    }
    return true;
}

// Both trees were checked by sameCapturedMembers before this merge. Clone
// shared children so reconciling identity never changes an input observation.
void mergeMemberTypeIdentity(CppType& destination, const CppType& source)
{
    const auto mergeUsr = [](std::optional<std::string>& into, const std::optional<std::string>& from)
    {
        if ((!into || into->empty()) && from && !from->empty())
        {
            into = from;
        }
    };
    if (destination.recordIdentity && source.recordIdentity)
    {
        mergeUsr(destination.recordIdentity->clangUsr, source.recordIdentity->clangUsr);
    }
    if (destination.enumIdentity && source.enumIdentity)
    {
        mergeUsr(destination.enumIdentity->clangUsr, source.enumIdentity->clangUsr);
    }
    if (destination.element && source.element)
    {
        auto child = std::make_shared<CppType>(*destination.element);
        mergeMemberTypeIdentity(*child, *source.element);
        destination.element = std::move(child);
    }
    if (destination.enumUnderlying && source.enumUnderlying)
    {
        auto child = std::make_shared<CppType>(*destination.enumUnderlying);
        mergeMemberTypeIdentity(*child, *source.enumUnderlying);
        destination.enumUnderlying = std::move(child);
    }
    if (destination.function && source.function)
    {
        auto function = std::make_shared<CppFunctionType>(*destination.function);
        mergeMemberTypeIdentity(function->returnType, source.function->returnType);
        for (std::size_t i = 0; i < function->parameterTypes.size(); ++i)
        {
            mergeMemberTypeIdentity(function->parameterTypes[i], source.function->parameterTypes[i]);
        }
        destination.function = std::move(function);
    }
}
} // namespace

std::optional<std::size_t> selectCppRecordMemberDefinition(std::span<const CppSemanticRecordEntry> inventory,
                                                           const CppRecordGroup& group)
{
    if (group.status != CppRecordGroupStatus::OneDefinition &&
        group.status != CppRecordGroupStatus::MultipleDefinitionsPointerCompatible)
    {
        return std::nullopt;
    }
    std::optional<std::size_t> first;
    std::vector<std::optional<std::string>> knownFieldUsrs;
    std::vector<std::size_t> previousDefinitions;
    for (const auto i : group.inventoryIndices)
    {
        if (i >= inventory.size())
        {
            return std::nullopt;
        }
        const auto& item = inventory[i].declaration;
        if (!item.complete)
        {
            continue;
        }
        if (!first)
        {
            knownFieldUsrs.resize(item.fields.size());
        }
        if (knownFieldUsrs.size() != item.fields.size())
        {
            return std::nullopt;
        }
        for (std::size_t field = 0; field < item.fields.size(); ++field)
        {
            const auto& usr = item.fields[field].clangUsr;
            if (!usr || usr->empty())
            {
                continue;
            }
            if (knownFieldUsrs[field] && knownFieldUsrs[field] != usr)
            {
                return std::nullopt;
            }
            knownFieldUsrs[field] = usr;
        }
        for (const auto previous : previousDefinitions)
        {
            if (!sameCapturedMembers(inventory[previous].declaration, item))
            {
                return std::nullopt;
            }
        }
        previousDefinitions.push_back(i);
        if (!first)
        {
            first = i;
            continue;
        }
        const auto& prior = inventory[*first].declaration;
        // Equivalent C definitions in separate translation units may originate
        // from different headers. The group and member checks above must have
        // established compatibility, and both declarations must name the same
        // Clang identity; C++ retains its stricter source-location rule.
        if (group.status == CppRecordGroupStatus::MultipleDefinitionsPointerCompatible && !prior.isCxx && !item.isCxx &&
            prior.clangUsr && !prior.clangUsr->empty() && item.clangUsr && prior.clangUsr == item.clangUsr)
        {
            continue;
        }
        if (!prior.location || !item.location || prior.location->line != item.location->line ||
            prior.location->column != item.location->column)
        {
            return std::nullopt;
        }
        std::error_code ec;
        if (!std::filesystem::equivalent(prior.location->file, item.location->file, ec) || ec)
        {
            return std::nullopt;
        }
    }
    return first;
}

namespace
{
// EN: T08-D09. A C struct or union defined in several headers (identical text, or one header with guards reached
//     through two references) is one compatible type across translation units (C11 6.2.7). When the group was
//     verified (MultipleDefinitionsPointerCompatible: equivalent structure, same ODR hash and dimensions) and its
//     members were reconciled (selectCppRecordMemberDefinition), every complete observation must also be C with
//     the chosen definition's byte dimensions; then the record has a value layout, as with one definition.
// ES: T08-D09. Un struct o union C definido en varios encabezados (texto identico, o un encabezado con guardas
//     al que llegan dos referencias) es un solo tipo compatible entre unidades de traduccion (C11 6.2.7). Si el
//     grupo se verifico (MultipleDefinitionsPointerCompatible: estructura equivalente, mismo hash ODR y mismas
//     dimensiones) y sus miembros se reconciliaron (selectCppRecordMemberDefinition), toda observacion completa
//     debe ser C con las dimensiones en bytes de la definicion elegida; entonces tiene layout de valor.
bool equivalentCRecordsHaveValueLayout(std::span<const CppSemanticRecordEntry> inventory, const CppRecordGroup& group,
                                       std::size_t chosen)
{
    if (group.status != CppRecordGroupStatus::MultipleDefinitionsPointerCompatible || chosen >= inventory.size())
    {
        return false;
    }
    const auto& selected = inventory[chosen].declaration;
    if (selected.isCxx || !selected.complete || !selected.sizeBits || !selected.alignmentBits ||
        *selected.sizeBits == 0 || *selected.alignmentBits == 0 || *selected.sizeBits % 8 != 0 ||
        *selected.alignmentBits % 8 != 0)
    {
        return false;
    }
    const auto size = *selected.sizeBits / 8;
    const auto alignment = *selected.alignmentBits / 8;
    if ((alignment & (alignment - 1)) != 0 || size % alignment != 0)
    {
        return false;
    }
    std::size_t complete = 0;
    for (const auto index : group.inventoryIndices)
    {
        if (index >= inventory.size())
        {
            return false;
        }
        const auto& record = inventory[index].declaration;
        // CO3: a forward declaration, also one seen by a C++ session, adds no definition to compare.
        if (!record.complete)
        {
            continue;
        }
        if (record.isCxx || (record.kind != CppRecordKind::Struct && record.kind != CppRecordKind::Union) ||
            record.kind != selected.kind)
        {
            return false;
        }
        if (record.sizeBits != selected.sizeBits || record.alignmentBits != selected.alignmentBits)
        {
            return false;
        }
        ++complete;
    }
    return complete >= 2;
}
} // namespace

// EN: T19-005. The enumerators of the unnamed enums declared in the C++ record `qualified` (`T::R`) of a project.
// ES: T19-005. Los enumeradores de los enums sin nombre declarados en el record C++ `qualified` de un proyecto.
static std::vector<CppRecordUnnamedEnumConstant>
cppRecordUnnamedEnumConstants(std::span<const CppSemanticEnumEntry> entries, std::size_t projectOrdinal,
                              std::string_view qualified)
{
    std::vector<CppRecordUnnamedEnumConstant> result;
    for (const auto& entry : entries)
    {
        if (entry.projectOrdinal != projectOrdinal || entry.declaration.containingRecords.empty())
        {
            continue;
        }
        const auto scope = cppUnnamedEnumScope(entry.declaration);
        if (!scope || *scope != qualified)
        {
            continue;
        }
        const auto access =
            entry.declaration.access == CppAccess::Private || entry.declaration.access == CppAccess::Protected
                ? entry.declaration.access
                : CppAccess::Public;
        for (std::size_t index = 0; index < entry.declaration.enumerators.size(); ++index)
        {
            const auto projected = projectCppUnnamedEnumConstant(entry, index);
            const auto* value = std::get_if<CppSemanticEnumConstant>(&projected);
            if (!value)
            {
                continue;
            }
            const auto known = std::find_if(result.begin(), result.end(),
                                            [&](const auto& item)
                                            {
                                                return item.name == value->name;
                                            });
            if (known == result.end())
            {
                result.push_back({value->name, value->typeKey, value->bits, access});
            }
        }
    }
    return result;
}

// T19-005: the C++ qualified name of an identity (`T::R`). / El nombre calificado C++ de una identidad.
static std::string cppQualifiedRecordName(const std::vector<std::string>& namespaces,
                                          const std::vector<std::string>& containers, std::string_view name)
{
    std::string qualified;
    for (const auto& segment : namespaces)
    {
        qualified += segment + "::";
    }
    for (const auto& container : containers)
    {
        qualified += container + "::";
    }
    qualified += name;
    return qualified;
}

constexpr const char* cppRecordNotCatalogueValue = "C++ record has no eligible value observation";

static CppCRecordSnapshotResult captureRecordSnapshot(std::span<const CppSemanticRecordEntry> inventory,
                                                      const CppRecordGroup& group,
                                                      std::span<const CppProjectSessions> cppValueSessions)
{
    const auto fail = [](std::string message) -> CppCRecordSnapshotResult
    {
        return CppCRecordSnapshotFailure{std::move(message)};
    };
    if (!group.identity.isValid() || group.inventoryIndices.empty() ||
        (group.status != CppRecordGroupStatus::ForwardOnly && group.status != CppRecordGroupStatus::OneDefinition &&
         group.status != CppRecordGroupStatus::MultipleDefinitionsPointerCompatible))
    {
        return fail("C record group is incomplete or not reconciled");
    }
    std::optional<std::string> target;
    std::optional<std::string> knownUsr;
    std::optional<CppRecordKind> kind;
    std::optional<bool> isCpp;
    // CO3: the language that the forward declarations alone give.
    std::optional<bool> declaredIsCpp;
    std::optional<bool> volatileMode;
    bool firstVolatileMode = true;
    bool volatileModeAgrees = true;
    std::size_t completeCount = 0;
    std::optional<CppAccess> nestedAccess;
    for (const auto index : group.inventoryIndices)
    {
        if (index >= inventory.size())
        {
            return fail("C record observation is out of range");
        }
        const auto& entry = inventory[index];
        // EN: T19-005. A private or protected C++ record nested in another one keeps that access in the catalogue.
        // ES: T19-005. Un record C++ privado o protegido anidado en otro conserva ese acceso en el catalogo.
        const auto access =
            entry.declaration.isCxx && !entry.declaration.containingRecords.empty() &&
                    (entry.declaration.access == CppAccess::Private || entry.declaration.access == CppAccess::Protected)
                ? entry.declaration.access
                : CppAccess::Public;
        if (nestedAccess && *nestedAccess != access)
        {
            return fail("C++ record observations disagree on access");
        }
        nestedAccess = access;
        if (!entry.identity || entry.projectOrdinal != group.projectOrdinal ||
            entry.identity->key() != group.identity.key() || (entry.declaration.isCxx && cppValueSessions.empty()) ||
            // EN: T19-036. A C++ `class` has the layout and value ABI of a `struct` with the same members; its keyword
            //     travels so the consumer reports the record as declared.
            // ES: T19-036. Una `class` C++ tiene el layout y el ABI de valor de un `struct` con los mismos miembros;
            //     su palabra clave viaja para que el consumidor muestre el record como se declaro.
            (entry.declaration.kind != CppRecordKind::Struct && entry.declaration.kind != CppRecordKind::Union &&
             !(entry.declaration.isCxx && entry.declaration.kind == CppRecordKind::Class)) ||
            entry.targetTriple.empty())
        {
            return fail("record is not a consistent C declaration");
        }
        // EN: CO3. The definitions decide the language of the record; a forward declaration seen by a session of
        //     the other language does not make the observations disagree.
        auto& seenLanguage = entry.declaration.complete ? isCpp : declaredIsCpp;
        if ((target && *target != entry.targetTriple) || (kind && *kind != entry.declaration.kind) ||
            (seenLanguage && *seenLanguage != entry.declaration.isCxx))
        {
            return fail("C record observations disagree on target or kind");
        }
        const auto& usr = entry.declaration.clangUsr;
        if (usr && !usr->empty())
        {
            if (knownUsr && knownUsr != usr)
            {
                return fail("C record observations disagree on identity");
            }
            knownUsr = usr;
        }
        if (entry.declaration.complete)
        {
            ++completeCount;
        }
        if (firstVolatileMode)
        {
            volatileMode = entry.microsoftVolatileSemantics;
            firstVolatileMode = false;
        }
        else if (volatileMode != entry.microsoftVolatileSemantics)
        {
            volatileModeAgrees = false;
        }
        target = entry.targetTriple;
        kind = entry.declaration.kind;
        seenLanguage = entry.declaration.isCxx;
    }
    // CO3: a group with no definition takes the language of its forward declarations.
    if (!isCpp)
    {
        isCpp = declaredIsCpp;
    }
    if ((group.status == CppRecordGroupStatus::ForwardOnly && completeCount != 0) ||
        (group.status == CppRecordGroupStatus::OneDefinition && completeCount != 1) ||
        (group.status == CppRecordGroupStatus::MultipleDefinitionsPointerCompatible && completeCount < 2) ||
        (knownUsr && group.clangUsr && !group.clangUsr->empty() && knownUsr != group.clangUsr))
    {
        return fail("C record group does not match its observations");
    }
    // EN: X1 in lib. A C++ record only declared (`struct Fwd;`, defined in a source) is an opaque type, as a C one:
    //     its pointer travels by its identity.
    // ES: X1 en lib. Un record C++ solo declarado es un tipo opaco, como uno de C: su puntero viaja por su identidad.
    // EN: The same C++ header reached by several references (glm/glm.hpp and glm/gtc/matrix_transform.hpp, two
    //     Clang sessions) defines the record once per session; observations that agree on the Clang identity (checked
    //     above) are one definition by the C++ one-definition rule.
    // ES: El mismo encabezado C++ alcanzado por varias referencias (dos sesiones de Clang) define el record una vez
    //     por sesion; observaciones que coinciden en la identidad de Clang son una definicion por la regla ODR de C++.
    const bool sameCppDefinition = isCpp == true && knownUsr && !knownUsr->empty() && completeCount >= 1 &&
                                   (group.status == CppRecordGroupStatus::MultipleDefinitionsUnverified ||
                                    group.status == CppRecordGroupStatus::MultipleDefinitionsPointerCompatible);
    if (isCpp == true && !sameCppDefinition &&
        ((group.status != CppRecordGroupStatus::OneDefinition && group.status != CppRecordGroupStatus::ForwardOnly) ||
         !knownUsr || knownUsr->empty()))
    {
        return fail("C++ record '" + group.identity.fullyQualifiedName() +
                    "' requires one definition and a known "
                    "identity (" +
                    std::to_string(completeCount) + " definition(s), " +
                    (knownUsr && !knownUsr->empty() ? "known" : "no") + " Clang identity)");
    }
    CppCRecordSnapshot snapshot;
    snapshot.identityKey = group.identity.key();
    if (group.identity.arity() != 0)
    {
        return fail("C record identity has generic arity");
    }
    snapshot.moduleName = group.identity.moduleName();
    snapshot.namespaceSegments = group.identity.namespaceSegments();
    for (const auto& container : group.identity.containingTypes())
    {
        if (container.arity != 0)
        {
            return fail("C record container has generic arity");
        }
        snapshot.containingRecords.push_back(container.name);
    }
    snapshot.name = group.identity.name();
    snapshot.targetTriple = *target;
    snapshot.clangUsr = knownUsr;
    snapshot.microsoftVolatileSemantics = volatileModeAgrees ? volatileMode : std::nullopt;
    snapshot.kind = *kind;
    snapshot.nestedAccess = nestedAccess.value_or(CppAccess::Public);
    if (group.status == CppRecordGroupStatus::ForwardOnly)
    {
        snapshot.sourceProvenance = inventory[group.inventoryIndices.front()].declaration.sourceProvenance;
        for (const auto index : group.inventoryIndices)
        {
            if (inventory[index].declaration.sourceProvenance != snapshot.sourceProvenance)
            {
                snapshot.sourceProvenance.reset();
                break;
            }
        }
        return snapshot;
    }
    const auto selected = selectCppRecordMemberDefinition(inventory, group);
    if (!selected)
    {
        return fail("C record definition or member identity is not reconciled");
    }
    const auto& record = inventory[*selected].declaration;
    if (!record.complete || !record.sizeBits || !record.alignmentBits || !*record.sizeBits || !*record.alignmentBits)
    {
        return fail("complete C record has no usable dimensions");
    }
    snapshot.complete = true;
    if (isCpp == true)
    {
        const auto observed = observeCppRecordValueForEntry(inventory[*selected], cppValueSessions);
        if (!observed || observed->operations.clangUsr != knownUsr ||
            !cppRecordValueOperationsEligible(observed->traits, observed->operations))
        {
            return fail(cppRecordNotCatalogueValue);
        }
        // EN: NSMeta X4-06. A record with user-declared constructors is constructed through them, which the value
        //     catalogue does not carry: it travels as a source session too.
        // ES: NSMeta X4-06. Un record con constructores declarados se construye con ellos, que el catalogo de valores
        //     no lleva: tambien viaja como sesion de fuente.
        if (std::any_of(record.methods.begin(), record.methods.end(),
                        [](const auto& method)
                        {
                            return method.kind == CppMethodKind::Constructor;
                        }))
        {
            return fail(cppRecordNotCatalogueValue);
        }
        // EN: NSMeta X4-06 (X3 in lib). A derived record calls its bases' methods and converts to them, which the
        //     value catalogue does not carry: it travels as a source session too.
        // ES: NSMeta X4-06. Un record derivado llama a los metodos de sus bases y se convierte a ellas, lo que el
        //     catalogo de valores no lleva: tambien viaja como sesion de fuente.
        if (!record.bases.empty())
        {
            return fail(cppRecordNotCatalogueValue);
        }
        // EN: NSMeta X4-06. Member operators (an indexer, `operator*`) and overloads of one name (by reference
        //     kind, `const T&`/`T&&`, or by receiver qualifier, `&`/`const&`/`&&`) are chosen as C++ does over the
        //     declarations, which the value catalogue does not keep apart: the record travels as a source session.
        // ES: NSMeta X4-06. Los operadores miembro y las sobrecargas de un nombre (por tipo de referencia o por
        //     calificador de receptor) se eligen como en C++ sobre las declaraciones, que el catalogo de valores no
        //     separa: el record viaja como sesion de fuente.
        {
            std::map<std::string, std::size_t> overloads;
            for (const auto& method : record.methods)
            {
                if (method.kind == CppMethodKind::Method && !method.isDeleted)
                {
                    ++overloads[method.name];
                }
            }
            if (std::any_of(overloads.begin(), overloads.end(),
                            [](const auto& item)
                            {
                                return item.second > 1 || item.first.starts_with("operator");
                            }))
            {
                return fail(cppRecordNotCatalogueValue);
            }
            // X1-05 in lib: an `&&` method runs on a temporary (`(new T()).take()`), whose lifetime the value catalogue
            //     does not carry. / Un metodo `&&` se ejecuta sobre un temporal, cuya vida el catalogo no lleva.
            if (std::any_of(record.methods.begin(), record.methods.end(),
                            [](const auto& method)
                            {
                                return method.kind == CppMethodKind::Method && !method.isDeleted &&
                                       method.refQualifier == CppMethodRefQualifier::RValue;
                            }))
            {
                return fail(cppRecordNotCatalogueValue);
            }
        }
        snapshot.cppValueObservation = std::move(observed);
        // EN: T19-036. The consumer of a precompiled catalog returns this record as Clang does (T12-001).
        // ES: T19-036. El consumidor de un catalogo precompilado devuelve este record como Clang (T12-001).
        snapshot.cppIndirectReturn = record.indirectReturn.value_or(false);
    }
    snapshot.valueLayoutUsable = group.status == CppRecordGroupStatus::OneDefinition ||
                                 equivalentCRecordsHaveValueLayout(inventory, group, *selected);
    snapshot.sizeBits = record.sizeBits;
    snapshot.alignmentBits = record.alignmentBits;
    snapshot.sourceProvenance = record.sourceProvenance;
    for (const auto index : group.inventoryIndices)
    {
        const auto& observed = inventory[index].declaration;
        if (observed.complete && observed.sourceProvenance != snapshot.sourceProvenance)
        {
            snapshot.sourceProvenance.reset();
            break;
        }
    }
    snapshot.fields = record.fields;
    for (std::size_t field = 0; field < snapshot.fields.size(); ++field)
    {
        for (const auto index : group.inventoryIndices)
        {
            const auto& observed = inventory[index].declaration;
            if (!observed.complete || field >= observed.fields.size() || index == *selected)
            {
                continue;
            }
            if (!snapshot.fields[field].clangUsr || snapshot.fields[field].clangUsr->empty())
            {
                const auto& usr = observed.fields[field].clangUsr;
                if (usr && !usr->empty())
                {
                    snapshot.fields[field].clangUsr = usr;
                }
            }
            mergeMemberTypeIdentity(snapshot.fields[field].type, observed.fields[field].type);
        }
    }
    return snapshot;
}

CppCRecordSnapshotResult captureCppCRecordSnapshot(std::span<const CppSemanticRecordEntry> inventory,
                                                   const CppRecordGroup& group)
{
    return captureRecordSnapshot(inventory, group, {});
}

CppCRecordCatalogResult captureCppCRecordCatalog(std::span<const CppSemanticRecordEntry> inventory,
                                                 std::span<const CppRecordGroup> groups)
{
    std::vector<CppCRecordSnapshot> result;
    result.reserve(groups.size());
    for (const auto& group : groups)
    {
        auto captured = captureCppCRecordSnapshot(inventory, group);
        if (const auto* failure = std::get_if<CppCRecordSnapshotFailure>(&captured))
        {
            return *failure;
        }
        result.push_back(std::move(std::get<CppCRecordSnapshot>(captured)));
    }
    std::sort(result.begin(), result.end(),
              [](const auto& left, const auto& right)
              {
                  return left.identityKey < right.identityKey;
              });
    for (std::size_t i = 1; i < result.size(); ++i)
    {
        if (result[i - 1].identityKey == result[i].identityKey)
        {
            return CppCRecordSnapshotFailure{"duplicate C record identity in catalog"};
        }
    }
    return result;
}

using CRecordIdentityIndex = std::map<std::string, std::size_t>;

static CppCRecordClosureResult collectIndexedCRecordClosure(std::span<const CppSemanticRecordEntry> inventory,
                                                            std::span<const CppRecordGroup> groups,
                                                            const CRecordIdentityIndex& byIdentity,
                                                            std::span<const std::string> seedIdentityKeys,
                                                            std::span<const CppProjectSessions> cppValueSessions,
                                                            std::span<const std::size_t> forcedSourceReferences)
{
    std::set<std::size_t> selected;
    std::vector<std::size_t> pending;
    const auto addRecord = [&](const std::string& key, const std::optional<std::string>& usr) -> bool
    {
        const auto found = byIdentity.find(key);
        if (found == byIdentity.end())
        {
            return false;
        }
        const auto& group = groups[found->second];
        if (usr && !usr->empty() && group.clangUsr && !group.clangUsr->empty() && usr != group.clangUsr)
        {
            return false;
        }
        if (selected.insert(found->second).second)
        {
            pending.push_back(found->second);
        }
        return true;
    };
    for (const auto& seed : seedIdentityKeys)
    {
        if (!addRecord(seed, std::nullopt))
        {
            return CppCRecordSnapshotFailure{"C record seed is unavailable: " + seed};
        }
    }
    std::set<std::string> enums;
    std::set<std::size_t> excluded;
    std::string failure;
    while (!pending.empty())
    {
        const auto index = pending.back();
        pending.pop_back();
        auto captured = captureRecordSnapshot(inventory, groups[index], cppValueSessions);
        if (const auto* why = std::get_if<CppCRecordSnapshotFailure>(&captured))
        {
            // EN: NSMeta X4-06. A C++ record that is not a byte value (non-trivial or polymorphic) is not a catalogue
            //     value: it is described to a consumer without the header by the producer's source session instead.
            // ES: NSMeta X4-06. Un record C++ que no es un valor de bytes (no trivial o polimorfico) no es un valor del
            //     catalogo: lo describe la sesion de fuente del productor a un consumidor sin encabezado.
            if (why->message == cppRecordNotCatalogueValue)
            {
                excluded.insert(index);
                continue;
            }
            return *why;
        }
        const auto& record = std::get<CppCRecordSnapshot>(captured);
        const std::string module = groups[index].identity.moduleName();
        std::function<bool(const CppType&, unsigned)> visit = [&](const CppType& type, unsigned depth)
        {
            if (depth > 64)
            {
                failure = "C record dependency exceeds type depth";
                return false;
            }
            if (type.kind == CppTypeKind::Record)
            {
                const auto identity = projectCppRecordTypeIdentity(type, module);
                if (!identity ||
                    !addRecord(identity->key(), type.recordIdentity ? type.recordIdentity->clangUsr : std::nullopt))
                {
                    failure = "C record field dependency is unavailable or incompatible";
                    return false;
                }
            }
            if (type.kind == CppTypeKind::Enumeration)
            {
                if (!type.enumIdentity)
                {
                    failure = "C enum field dependency has no importable identity";
                    return false;
                }
                if (type.enumIdentity->anonymousContext || type.enumIdentity->name.empty())
                {
                    if (!type.enumIdentity->clangUsr || type.enumIdentity->clangUsr->empty() || !type.enumUnderlying ||
                        !type.sizeBits || !type.alignmentBits || type.sizeBits != type.enumUnderlying->sizeBits ||
                        type.alignmentBits != type.enumUnderlying->alignmentBits)
                    {
                        failure = "C anonymous enum field has incomplete identity or layout";
                        return false;
                    }
                }
                else
                {
                    // Item 9.11: the identity of a qualified enum (`const Flags*`) is the enum's. / La identidad de un
                    //     enum calificado es la del enum.
                    CppType unqualified = type;
                    unqualified.isConst = false;
                    unqualified.isVolatile = false;
                    const auto identity = record.cppValueObservation
                                              ? projectCppEnumTypeIdentity(unqualified, module)
                                              : std::optional<compilation::TypeIdentity>{
                                                    compilation::TypeIdentity(module, {}, {}, type.enumIdentity->name)};
                    if (!identity || !identity->isValid())
                    {
                        failure = "C enum field identity is invalid";
                        return false;
                    }
                    enums.insert(identity->key());
                }
            }
            if (type.element && !visit(*type.element, depth + 1))
            {
                return false;
            }
            if (type.enumUnderlying && !visit(*type.enumUnderlying, depth + 1))
            {
                return false;
            }
            if (type.function)
            {
                if (!visit(type.function->returnType, depth + 1))
                {
                    return false;
                }
                for (const auto& parameter : type.function->parameterTypes)
                {
                    if (!visit(parameter, depth + 1))
                    {
                        return false;
                    }
                }
            }
            return true;
        };
        for (const auto& field : record.fields)
        {
            if (!visit(field.type, 0))
            {
                return CppCRecordSnapshotFailure{failure};
            }
        }
    }
    // EN: NSMeta X4-06. A reference that travels as a source session is described by it alone: its other records
    //     leave the catalogue too, so a consumer never sees the same record from the catalogue and from the session.
    // ES: NSMeta X4-06. Una referencia que viaja como sesion de fuente la describe solo ella: sus demas records
    //     tambien salen del catalogo, para que un consumidor nunca vea el mismo record por ambas vias.
    {
        const auto referenceOf = [&](std::size_t index) -> std::optional<std::size_t>
        {
            const auto& indices = groups[index].inventoryIndices;
            if (indices.empty() || indices.front() >= inventory.size())
            {
                return std::nullopt;
            }
            return inventory[indices.front()].referenceIndex;
        };
        std::set<std::size_t> sourceReferences(forcedSourceReferences.begin(), forcedSourceReferences.end());
        for (const auto index : excluded)
        {
            if (const auto reference = referenceOf(index))
            {
                sourceReferences.insert(*reference);
            }
        }
        for (const auto index : selected)
        {
            if (const auto reference = referenceOf(index); reference && sourceReferences.contains(*reference))
            {
                excluded.insert(index);
            }
        }
    }
    CppCRecordClosure result;
    for (const auto index : excluded)
    {
        const auto& indices = groups[index].inventoryIndices;
        if (indices.empty() || indices.front() >= inventory.size())
        {
            continue;
        }
        result.sourceSessionRecords.emplace_back(inventory[indices.front()].referenceIndex,
                                                 groups[index].identity.key());
    }
    for (const auto index : selected)
    {
        if (excluded.contains(index))
        {
            continue;
        }
        auto captured = captureRecordSnapshot(inventory, groups[index], cppValueSessions);
        if (const auto* why = std::get_if<CppCRecordSnapshotFailure>(&captured))
        {
            return *why;
        }
        result.records.push_back(std::move(std::get<CppCRecordSnapshot>(captured)));
    }
    std::sort(result.records.begin(), result.records.end(),
              [](const auto& left, const auto& right)
              {
                  return left.identityKey < right.identityKey;
              });
    result.enumIdentityKeys.assign(enums.begin(), enums.end());
    return result;
}

CppCRecordClosureResult collectCppCRecordClosure(std::span<const CppSemanticRecordEntry> inventory,
                                                 std::span<const CppRecordGroup> groups, std::size_t projectOrdinal,
                                                 std::span<const std::string> seedIdentityKeys,
                                                 std::span<const CppProjectSessions> cppValueSessions,
                                                 std::span<const std::size_t> forcedSourceReferences)
{
    CRecordIdentityIndex byIdentity;
    for (std::size_t i = 0; i < groups.size(); ++i)
    {
        if (groups[i].projectOrdinal == projectOrdinal && !byIdentity.emplace(groups[i].identity.key(), i).second)
        {
            return CppCRecordSnapshotFailure{"ambiguous C record identity in project"};
        }
    }
    return collectIndexedCRecordClosure(inventory, groups, byIdentity, seedIdentityKeys, cppValueSessions,
                                        forcedSourceReferences);
}

bool metadata_detail::selectResolvedTemplateInstanceMethods(const frontend::ProjectCompilation& compilation,
                                                            const LibraryMetadata& metadata,
                                                            std::vector<TemplateInstanceMethodCandidate>& output,
                                                            std::string& error)
{
    const auto* graph = compilation.projectGraph();
    const auto* lookup = compilation.nameLookup();
    const auto* model = compilation.genericModel();
    const auto* functions = compilation.namespaceFunctionModel();
    if (!graph || !lookup || !model || !functions)
    {
        error = "template instance selection requires compiled project models";
        return false;
    }
    auto collected = collectCppSemanticFunctions(*graph, compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&collected))
    {
        error = failure->message;
        return false;
    }
    const auto& inventory = std::get<std::vector<CppSemanticInventoryEntry>>(collected);
    std::set<std::string> published;
    for (const auto& item : metadata.genericTemplates)
    {
        published.insert(item.canonicalKey);
    }
    std::set<std::pair<std::string, std::string>> selected;
    for (const auto& record : model->templates())
    {
        if (!published.contains(record.canonicalKey))
        {
            continue;
        }
        std::vector<TemplateFactoryObservation> observations;
        for (const auto& request : compilation.cppTemplateDemands())
        {
            const auto& demand = request.demand;
            if (request.templateKey != record.canonicalKey || !demand.directCall || !demand.syntax ||
                demand.syntax->kind() != ast::AstNodeKind::CallExpression)
            {
                continue;
            }
            const auto* binding = functions->referenceBinding(demand.syntax);
            if (!binding || binding->candidateFunctionOrdinals.empty())
            {
                TemplateFactoryObservation unknown;
                unknown.initializer = demand.syntax;
                observations.push_back(std::move(unknown));
                continue;
            }
            for (const auto functionOrdinal : binding->candidateFunctionOrdinals)
            {
                TemplateFactoryObservation observation;
                observation.initializer = demand.syntax;
                if (functionOrdinal >= functions->functions().size())
                {
                    observations.push_back(std::move(observation));
                    continue;
                }
                const auto& function = functions->functions()[functionOrdinal];
                if (function.cppClangUsr && !function.cppClangUsr->empty() && !function.mangledName.empty() &&
                    function.cppReturnType && function.cppReturnType->kind == CppTypeKind::Pointer &&
                    function.cppReturnType->element && function.cppReturnType->element->kind == CppTypeKind::Record &&
                    function.cppReturnType->element->recordIdentity &&
                    function.cppReturnType->element->recordIdentity->clangUsr)
                {
                    const auto identity =
                        projectCppRecordTypeIdentity(*function.cppReturnType->element, function.moduleName);
                    const auto ordinal = identity ? lookup->typeOrdinalForIdentity(identity->key()) : std::nullopt;
                    const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
                    const CppSemanticInventoryEntry* match = nullptr;
                    bool multiple = false;
                    for (const auto& entry : inventory)
                    {
                        if (entry.projectOrdinal == function.projectOrdinal &&
                            entry.declaration.languageLinkage == CppLanguageLinkage::Cpp &&
                            entry.declaration.clangUsr == function.cppClangUsr &&
                            entry.declaration.externalSymbol == function.mangledName)
                        {
                            if (match)
                            {
                                multiple = true;
                            }
                            else
                            {
                                match = &entry;
                            }
                        }
                    }
                    if (identity && imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                        imported->projectOrdinal == function.projectOrdinal && imported->clangUsr &&
                        imported->clangUsr == function.cppReturnType->element->recordIdentity->clangUsr && match &&
                        !multiple && match->projectOrdinal < graph->projects().size() &&
                        match->referenceIndex < graph->projects()[match->projectOrdinal].cppLibraryReferences().size())
                    {
                        observation.ownerIdentityKey = identity->key();
                        observation.ownerClangUsr = *imported->clangUsr;
                        observation.clangUsr = *function.cppClangUsr;
                        observation.externalSymbol = function.mangledName;
                        observation.referenceIdentity = "cpp-reference:" + std::to_string(match->referenceIndex);
                        observation.projectable = true;
                    }
                }
                observations.push_back(std::move(observation));
            }
        }
        const auto initializers = resolveTemplateFactoryObservations(observations);
        for (const auto& item : selectTemplateInstanceMethods(record.syntax, initializers))
        {
            selected.emplace(item.ownerIdentityKey, item.methodName);
        }
    }
    std::vector<TemplateInstanceMethodCandidate> result;
    for (const auto& [owner, method] : selected)
    {
        result.push_back({owner, method});
    }
    output = std::move(result);
    error.clear();
    return true;
}

// EN: NSMeta X4-06. Marks (or adds) the macro-source entry of a reference as a full source session.
// ES: NSMeta X4-06. Marca (o agrega) la entrada de fuente de macros de una referencia como sesion de fuente completa.
static bool addCppSourceSession(const frontend::ProjectCompilation& compilation, const compilation::ProjectGraph& graph,
                                std::size_t project, std::size_t reference, const std::string& typeKey,
                                metadata_detail::CDependencyCatalog& dependencies, std::string& error)
{
    const CppInteropSession* session = nullptr;
    for (const auto& group : compilation.cppProjectSessions())
    {
        std::error_code ec;
        if (!std::filesystem::equivalent(group.projectFile, graph.projects()[project].projectFile(), ec) || ec)
        {
            continue;
        }
        if (reference < group.sessions.size())
        {
            session = group.sessions[reference].get();
        }
        break;
    }
    if (!session)
    {
        error = "the C++ session of a source-session reference is unavailable";
        return false;
    }
    const auto options = session->optionsSnapshot();
    // The entry names each record it describes (`type:<identity>`), so the public template surface parses, and the
    // reference's code-generation options. / La entrada nombra cada record que describe, para que la superficie de
    // plantillas publicadas se analice, y las opciones de generacion de codigo de la referencia.
    std::vector<std::string> names{metadata_detail::cppSourceSessionMarker};
    if (!typeKey.empty())
    {
        names.push_back("type:" + typeKey);
    }
    if (!options.rtti)
    {
        names.push_back("option:rtti=0");
    }
    if (!options.exceptions)
    {
        names.push_back("option:exceptions=0");
    }
    const std::string moduleName = graph.projects()[project].moduleName();
    const std::string identity = "cpp-reference:" + std::to_string(reference);
    auto entry = std::find_if(dependencies.macroSources.begin(), dependencies.macroSources.end(),
                              [&](const auto& item)
                              {
                                  return item.moduleName == moduleName && item.referenceIdentity == identity;
                              });
    if (entry == dependencies.macroSources.end())
    {
        auto source = session->preprocessedSourceWithMacros();
        if (!source || source->empty())
        {
            error = "the preprocessed C++ source of a source-session reference is unavailable";
            return false;
        }
        metadata_detail::CDependencyCatalog::MacroSource value;
        value.moduleName = moduleName;
        value.referenceIdentity = identity;
        value.languageStandard = options.languageStandard;
        value.volatileMode = static_cast<std::uint8_t>(options.volatileMode);
        value.source = std::move(*source);
        dependencies.macroSources.push_back(std::move(value));
        entry = std::prev(dependencies.macroSources.end());
    }
    entry->macros.insert(entry->macros.end(), names.begin(), names.end());
    std::sort(entry->macros.begin(), entry->macros.end());
    entry->macros.erase(std::unique(entry->macros.begin(), entry->macros.end()), entry->macros.end());
    return true;
}

bool provideCppCRecordMetadataCatalog(const frontend::ProjectCompilation& compilation, const LibraryMetadata& metadata,
                                      std::vector<std::uint8_t>& output, std::string& error)
{
    const auto* lookup = compilation.nameLookup();
    const auto* graph = compilation.projectGraph();
    if (!lookup || !graph)
    {
        error = "C record metadata requires a compiled project lookup";
        return false;
    }
    metadata_detail::CDependencyCatalog dependencies;
    std::vector<frontend::NamespaceFunctionSymbol> projectedFunctions;
    {
        auto aliasesResult = collectCppSemanticTypeAliases(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&aliasesResult))
        {
            error = failure->message;
            return false;
        }
        const auto& aliases = std::get<std::vector<CppSemanticTypeAliasEntry>>(aliasesResult);
        auto candidates = selectCppPublishedTemplateAliases(compilation, metadata, aliases);
        if (const auto* members = compilation.memberModel())
        {
            const auto types = lookup->namedTypes();
            const auto addAlias = [&](const ast::TypeSyntax* syntax)
            {
                if (!syntax)
                {
                    return;
                }
                for (const auto& binding : lookup->bindings())
                {
                    if (binding.syntax == syntax && binding.expandedCppAlias)
                    {
                        CppPublishedTemplateAliasCandidates candidate{};
                        candidate.resolvedAlias = binding.expandedCppAlias;
                        candidate.hasNameBinding = true;
                        candidates.push_back(std::move(candidate));
                        break;
                    }
                }
            };
            for (const auto& member : members->members())
            {
                if (member.isPrecompiled || member.isCppExternal || member.declaringTypeOrdinal >= types.size())
                {
                    continue;
                }
                const auto owner = "type:" + types[member.declaringTypeOrdinal].identity.key();
                const bool published = std::any_of(metadata.members.begin(), metadata.members.end(),
                                                   [&](const auto& item)
                                                   {
                                                       return item.declaringTypeKey == owner &&
                                                              item.name == member.name &&
                                                              item.signatureKey == member.signatureKey &&
                                                              item.kind == static_cast<std::uint8_t>(member.kind);
                                                   });
                if (!published)
                {
                    continue;
                }
                addAlias(member.declaredTypeSyntax);
                addAlias(member.declaredErrorTypeSyntax);
                for (const auto& parameter : member.parameters)
                {
                    addAlias(parameter.typeSyntax);
                }
            }
        }
        if (!captureCppTemplateAliasCandidates(*graph, candidates, aliases, dependencies.aliases, error))
        {
            return false;
        }
    }
    if (!metadata.genericTemplates.empty())
    {
        auto functionsResult = collectCppSemanticFunctions(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&functionsResult))
        {
            error = failure->message;
            return false;
        }
        auto& functions = std::get<std::vector<CppSemanticInventoryEntry>>(functionsResult);
        std::vector<frontend::CppFunctionDemand> functionDemands;
        for (const auto& item : compilation.cppTemplateDemands())
        {
            functionDemands.push_back(item.demand);
        }
        std::vector<CppDeferredFunctionCandidate> deferredFunctions;
        if (!provideExperimentalCppFunctionsWithRecords(*graph, compilation.cppProjectSessions(), *lookup,
                                                        functionDemands, projectedFunctions, deferredFunctions, error))
        {
            return false;
        }
        for (auto& entry : functions)
        {
            if (std::holds_alternative<CppSemanticFunctionFailure>(entry.projection))
            {
                for (const auto& projected : projectedFunctions)
                {
                    if (entry.projectOrdinal == projected.projectOrdinal &&
                        entry.declaration.externalSymbol == projected.mangledName &&
                        entry.declaration.clangUsr == projected.cppClangUsr)
                    {
                        entry.projection = projected;
                        break;
                    }
                }
            }
        }
        const auto functionCandidates = selectCppPublishedTemplateFunctions(compilation, metadata, functions);
        if (!captureCppTemplateFunctionCandidates(*graph, functionCandidates, functions, dependencies.functions, error))
        {
            return false;
        }
        // EN: X2-05. Every `=` of a template body demands `operator=`; the assignment adapter of a C++ record that is
        //     not a transport value is not a dependency, since a precompiled template cannot carry that record (R2).
        // ES: X2-05. Cada `=` de un cuerpo de plantilla demanda `operator=`; el adaptador de asignacion de un record
        // C++
        //     que no es un valor transportable no es una dependencia: una plantilla precompilada no lleva ese record.
        std::erase_if(
            dependencies.functions,
            [&](const auto& dependency)
            {
                return std::any_of(
                    projectedFunctions.begin(), projectedFunctions.end(),
                    [&](const auto& function)
                    {
                        if (function.moduleName != dependency.moduleName ||
                            function.mangledName != dependency.linkSymbol ||
                            function.cppClangUsr != dependency.declaration.clangUsr ||
                            !function.name.starts_with("__nsc_cpp_assign_") || function.parameters.empty())
                        {
                            return false;
                        }
                        const auto self = metadata_detail::metadataBaseTypeKey(function.parameters.front().typeKey);
                        const auto ordinal = self.starts_with("type:")
                                                 ? lookup->typeOrdinalForIdentity(std::string_view(self).substr(5))
                                                 : std::nullopt;
                        const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
                        return imported != nullptr && imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                               !lookup->cppTrivialValueEligible(*ordinal);
                    });
            });
        for (auto& dependency : dependencies.functions)
        {
            const auto& declaration = dependency.declaration;
            if (!declaration.variadic || !declaration.externalLinkage || !declaration.hasPrototype ||
                declaration.callingConvention != "sysv_abi" || !declaration.clangUsr)
            {
                continue;
            }
            const CppSemanticInventoryEntry* match = nullptr;
            for (const auto& entry : functions)
            {
                if (entry.projectOrdinal >= graph->projects().size() ||
                    graph->projects()[entry.projectOrdinal].moduleName() != dependency.moduleName ||
                    entry.declaration.clangUsr != declaration.clangUsr ||
                    entry.declaration.externalSymbol != declaration.externalSymbol ||
                    entry.declaration.canonicalFunctionType != declaration.canonicalFunctionType)
                {
                    continue;
                }
                const auto reference = "cpp-reference:" + std::to_string(entry.referenceIndex);
                if (dependency.referenceIdentity != reference &&
                    !dependency.referenceIdentity.starts_with(reference + "#"))
                {
                    continue;
                }
                if (match)
                {
                    match = nullptr;
                    break;
                }
                match = &entry;
            }
            if (!match)
            {
                continue;
            }
            const CppInteropSession* session = nullptr;
            for (const auto& source : compilation.cppProjectSessions())
            {
                if (source.projectFile == match->projectFile && match->referenceIndex < source.sessions.size())
                {
                    if (session)
                    {
                        session = nullptr;
                        break;
                    }
                    session = source.sessions[match->referenceIndex].get();
                }
            }
            if (!session)
            {
                continue;
            }
            auto base = session->cVariadicCallAbiPlan(declaration.name, declaration.canonicalFunctionType, {});
            if (base && base->symbol == dependency.linkSymbol &&
                base->arguments.size() == declaration.parameters.size())
            {
                dependency.variadicBasePlan = std::make_shared<const abi_plan::VariadicCallPlan>(std::move(*base));
            }
        }
        auto globalsResult = collectCppSemanticGlobals(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&globalsResult))
        {
            error = failure->message;
            return false;
        }
        const auto& globals = std::get<std::vector<CppSemanticGlobalEntry>>(globalsResult);
        if (!captureCppTemplateGlobalCandidates(compilation, metadata, globals, dependencies.globals, error))
        {
            return false;
        }
    }
    std::map<std::size_t, std::set<std::string>> seeds;
    std::map<std::size_t, std::set<std::string>> enumSeeds;
    std::set<std::pair<std::string, std::string>> staticMethodSeeds;
    std::set<std::pair<std::string, std::string>> staticFieldSeeds;
    std::set<std::pair<std::string, std::string>> instanceMethodSeeds;
    if (!metadata.genericTemplates.empty())
    {
        std::set<std::string> published;
        for (const auto& item : metadata.genericTemplates)
        {
            published.insert(item.canonicalKey);
        }
        auto inventory = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&inventory))
        {
            error = failure->message;
            return false;
        }
        std::vector<frontend::CppFunctionDemand> demands;
        for (const auto& item : compilation.cppTemplateDemands())
        {
            if (published.contains(item.templateKey))
            {
                demands.push_back(item.demand);
            }
        }
        std::vector<frontend::NamespaceStateSymbol> constants;
        if (!provideCppSemanticEnumConstants(*graph, compilation.cppProjectSessions(), demands, constants, error))
        {
            return false;
        }
        std::set<std::pair<std::size_t, std::string>> capturedEnumerators;
        std::set<std::tuple<std::size_t, std::string, std::string>> capturedCppEnumerators;
        for (const auto& item : compilation.cppTemplateDemands())
        {
            const auto& demand = item.demand;
            if (!published.contains(item.templateKey))
            {
                continue;
            }
            // EN: T19-005. An enumerator of an unnamed C++ enum of a namespace travels with that namespace.
            // ES: T19-005. Un enumerador de un enum C++ sin nombre de un namespace viaja con ese namespace.
            for (const auto& entry : std::get<std::vector<CppSemanticEnumEntry>>(inventory))
            {
                const auto scope =
                    entry.declaration.containingRecords.empty() ? cppUnnamedEnumScope(entry.declaration) : std::nullopt;
                if (!scope || entry.projectOrdinal >= graph->projects().size() ||
                    std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(), entry.projectOrdinal) ==
                        demand.visibleProjects.end())
                {
                    continue;
                }
                std::string ns = *scope;
                for (std::size_t at = 0; (at = ns.find("::", at)) != std::string::npos;)
                {
                    ns.replace(at, 2, ".");
                }
                if (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), ns) ==
                    demand.lookupNamespaces.end())
                {
                    continue;
                }
                const auto selected = std::find_if(constants.begin(), constants.end(),
                                                   [&](const auto& value)
                                                   {
                                                       return value.projectOrdinal == entry.projectOrdinal &&
                                                              value.name == demand.lookupName &&
                                                              value.namespaceName == ns && value.isCppEnumConstant &&
                                                              value.cppImportError.empty() && value.cppClangUsr &&
                                                              !value.cppClangUsr->empty();
                                                   });
                if (selected == constants.end())
                {
                    continue;
                }
                const auto declaration =
                    std::find_if(entry.declaration.enumerators.begin(), entry.declaration.enumerators.end(),
                                 [&](const auto& value)
                                 {
                                     return value.name == selected->name && value.clangUsr == selected->cppClangUsr;
                                 });
                if (declaration == entry.declaration.enumerators.end() ||
                    !capturedCppEnumerators.emplace(entry.projectOrdinal, ns, selected->name).second)
                {
                    continue;
                }
                auto reference = "cpp-reference:" + std::to_string(entry.referenceIndex);
                dependencies.enumerators.push_back({selected->moduleName, std::move(reference), selected->name,
                                                    *selected->cppClangUsr, selected->declaredTypeKey,
                                                    selected->integerValue, ns});
            }
            if (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), "") ==
                demand.lookupNamespaces.end())
            {
                continue;
            }
            for (const auto& entry : std::get<std::vector<CppSemanticEnumEntry>>(inventory))
            {
                if (entry.declaration.isCxx || entry.projectOrdinal >= graph->projects().size() ||
                    std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(), entry.projectOrdinal) ==
                        demand.visibleProjects.end())
                {
                    continue;
                }
                if (std::none_of(entry.declaration.enumerators.begin(), entry.declaration.enumerators.end(),
                                 [&](const auto& value)
                                 {
                                     return value.name == demand.lookupName;
                                 }))
                {
                    continue;
                }
                if (entry.declaration.name.empty())
                {
                    const auto selected = std::find_if(constants.begin(), constants.end(),
                                                       [&](const auto& value)
                                                       {
                                                           return value.projectOrdinal == entry.projectOrdinal &&
                                                                  value.name == demand.lookupName &&
                                                                  value.isCppEnumConstant &&
                                                                  value.cppImportError.empty() && value.cppClangUsr &&
                                                                  !value.cppClangUsr->empty();
                                                       });
                    if (selected == constants.end() ||
                        !capturedEnumerators.emplace(entry.projectOrdinal, selected->name).second)
                    {
                        continue;
                    }
                    const auto declaration =
                        std::find_if(entry.declaration.enumerators.begin(), entry.declaration.enumerators.end(),
                                     [&](const auto& value)
                                     {
                                         return value.name == selected->name && value.clangUsr == selected->cppClangUsr;
                                     });
                    const auto digest = declaration == entry.declaration.enumerators.end()
                                            ? std::string{}
                                            : cEnumeratorSourceDigest(declaration->location);
                    auto reference = "cpp-reference:" + std::to_string(entry.referenceIndex);
                    if (!digest.empty() && declaration->location)
                    {
                        reference += "#sha256:" + digest + "#path:" + utf8SourcePath(declaration->location->file);
                    }
                    dependencies.enumerators.push_back({selected->moduleName, std::move(reference), selected->name,
                                                        *selected->cppClangUsr, selected->declaredTypeKey,
                                                        selected->integerValue});
                    continue;
                }
                compilation::TypeIdentity identity(graph->projects()[entry.projectOrdinal].moduleName(), {}, {},
                                                   entry.declaration.name);
                if (identity.isValid())
                {
                    enumSeeds[entry.projectOrdinal].insert(identity.key());
                }
            }
        }
    }
    std::function<bool(const std::string&, unsigned)> visit = [&](const std::string& key, unsigned depth)
    {
        if (depth > 64)
        {
            error = "metadata function type exceeds depth limit";
            return false;
        }
        if (key.starts_with("fn:"))
        {
            const auto function = language::parseFunctionTypeIdentity(key);
            if (!function)
            {
                error = "metadata contains an invalid function type";
                return false;
            }
            if (!visit(function->result, depth + 1) || !visit(function->errorType, depth + 1))
            {
                return false;
            }
            for (const auto& parameter : function->parameters)
            {
                if (!visit(parameter, depth + 1))
                {
                    return false;
                }
            }
            return true;
        }
        const auto base = metadata_detail::metadataBaseTypeKey(key);
        if (!base.starts_with("type:"))
        {
            return true;
        }
        const auto ordinal = lookup->typeOrdinalForIdentity(std::string_view(base).substr(5));
        const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
        if (!imported)
        {
            return true;
        }
        if (imported->origin == frontend::CppImportedTypeOrigin::CEnum ||
            imported->origin == frontend::CppImportedTypeOrigin::CppEnum)
        {
            enumSeeds[imported->projectOrdinal].insert(imported->identity.key());
            return true;
        }
        // NSMeta X4-06: a non-value C++ record is seeded too; the closure sends it to the source session.
        //     Un record C++ no valor tambien se siembra; el cierre lo envia a la sesion de fuente.
        if (imported->origin == frontend::CppImportedTypeOrigin::CppRecord && ordinal)
        {
            seeds[imported->projectOrdinal].insert(imported->identity.key());
            return true;
        }
        if (imported->origin != frontend::CppImportedTypeOrigin::CStruct &&
            imported->origin != frontend::CppImportedTypeOrigin::CUnion)
        {
            error = "imported record metadata origin is unsupported or unresolved: " + base;
            return false;
        }
        seeds[imported->projectOrdinal].insert(imported->identity.key());
        return true;
    };
    const auto visitCallable = [&](const auto& callable)
    {
        if (!visit(callable.declaredTypeKey, 0) || !visit(callable.declaredErrorTypeKey, 0))
        {
            return false;
        }
        for (const auto& parameter : callable.parameters)
        {
            if (!visit(parameter.typeKey, 0))
            {
                return false;
            }
        }
        return true;
    };
    for (const auto& type : metadata.types)
    {
        if (!visit(type.baseTypeKey, 0) || !visit(type.delegateReturnTypeKey, 0) ||
            !visit(type.delegateErrorTypeKey, 0))
        {
            return false;
        }
        for (const auto& key : type.interfaceTypeKeys)
        {
            if (!visit(key, 0))
            {
                return false;
            }
        }
        for (const auto& key : type.delegateParameterTypeKeys)
        {
            if (!visit(key, 0))
            {
                return false;
            }
        }
        for (const auto& field : type.fields)
        {
            if (!visit(field.typeKey, 0))
            {
                return false;
            }
        }
        for (const auto& item : type.associatedItems)
        {
            if (!visit(item.typeKey, 0))
            {
                return false;
            }
        }
        for (const auto& variant : type.variantCases)
        {
            if (!visit(variant.payloadTypeKey, 0))
            {
                return false;
            }
        }
    }
    for (const auto& member : metadata.members)
    {
        if (!visitCallable(member))
        {
            return false;
        }
    }
    for (const auto& function : metadata.namespaceFunctions)
    {
        if (!visitCallable(function))
        {
            return false;
        }
    }
    for (const auto& state : metadata.namespaceStates)
    {
        if (!visit(state.declaredTypeKey, 0))
        {
            return false;
        }
    }
    for (const auto& specialization : metadata.genericSpecializations)
    {
        for (const auto& key : specialization.typeArguments)
        {
            if (!visit(key, 0))
            {
                return false;
            }
        }
    }
    for (const auto& exported : metadata.exports)
    {
        if (!visit(exported.returnTypeKey, 0))
        {
            return false;
        }
        for (const auto& key : exported.parameterTypeKeys)
        {
            if (!visit(key, 0))
            {
                return false;
            }
        }
    }
    for (const auto& dependency : dependencies.functions)
    {
        for (const auto& function : projectedFunctions)
        {
            if (function.moduleName == dependency.moduleName && function.mangledName == dependency.linkSymbol &&
                function.cppClangUsr == dependency.declaration.clangUsr && !visitCallable(function))
            {
                return false;
            }
        }
    }
    // A template may name a C global whose record or enum type appears nowhere else in it: seed that type so
    // the consumer can project the global without the header. Una plantilla puede nombrar una global C cuyo
    // tipo record o enum no aparece en otra parte: se siembra para proyectarla sin el encabezado.
    for (const auto& dependency : dependencies.globals)
    {
        const auto owner = std::find_if(graph->projects().begin(), graph->projects().end(),
                                        [&](const auto& project)
                                        {
                                            return project.moduleName() == dependency.moduleName;
                                        });
        if (owner == graph->projects().end())
        {
            continue;
        }
        const auto projected =
            projectCppPrecompiledCGlobal(dependency, static_cast<std::size_t>(owner - graph->projects().begin()),
                                         dependency.moduleName, "x86_64-pc-windows-msvc", *lookup);
        if (const auto* value = std::get_if<CppSemanticGlobal>(&projected); value && !visit(value->typeKey, 0))
        {
            return false;
        }
    }
    // EN: Template bodies may use imported C tags or C++ record or enum names absent from their signatures.
    //     Seed visible C tags and the first matching qualified-name rung for C++ records and enums.
    // ES: Los cuerpos de plantilla pueden usar etiquetas C o registros o enums C++ ausentes en sus firmas.
    //     Se siembran etiquetas C visibles y el primer nivel de nombre calificado coincidente para C++.
    if (const auto* model = compilation.genericModel(); model && !metadata.genericTemplates.empty())
    {
        std::set<std::string> published;
        for (const auto& item : metadata.genericTemplates)
        {
            published.insert(item.canonicalKey);
        }
        const auto types = lookup->namedTypes();
        const auto enumInventory = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&enumInventory))
        {
            error = failure->message;
            return false;
        }
        for (const auto& record : model->templates())
        {
            if (!published.contains(record.canonicalKey))
            {
                continue;
            }
            for (const auto& candidate : record.foreignReferenceCandidates)
            {
                if (!candidate.typeSyntax || candidate.writtenTypeName.empty())
                {
                    continue;
                }
                const auto owner = candidate.typeSyntax->originProjectOrdinal().value_or(record.projectOrdinal);
                if (owner >= lookup->modules().size() || !lookup->modules()[owner])
                {
                    continue;
                }
                const auto visible = lookup->modules()[owner]->visibleProjectOrdinals();
                const auto& lexical = candidate.typeSyntax->originNamespace().value_or(candidate.lexicalNamespace);
                std::vector<std::string> segments;
                for (std::size_t start = 0; start < lexical.size();)
                {
                    const auto end = lexical.find('.', start);
                    segments.push_back(lexical.substr(start, end - start));
                    if (end == std::string::npos)
                    {
                        break;
                    }
                    start = end + 1;
                }
                frontend::QualifiedNameSite site;
                site.namespaceSegments = segments;
                site.importedNamespaces = candidate.importedNamespaces;
                site.aliases = &candidate.aliases;
                for (const auto& rung : frontend::qualifiedNameLadder(site, candidate.writtenTypeName))
                {
                    bool matched = false;
                    for (std::size_t ordinal = 0; ordinal < types.size(); ++ordinal)
                    {
                        const auto* imported = lookup->cppImportedType(ordinal);
                        if (!imported ||
                            (imported->origin != frontend::CppImportedTypeOrigin::CppRecord &&
                             imported->origin != frontend::CppImportedTypeOrigin::CppEnum) ||
                            (imported->projectOrdinal != owner &&
                             std::find(visible.begin(), visible.end(), imported->projectOrdinal) == visible.end()) ||
                            std::find(rung.spellings.begin(), rung.spellings.end(),
                                      imported->identity.fullyQualifiedName()) == rung.spellings.end())
                        {
                            continue;
                        }
                        if (imported->origin == frontend::CppImportedTypeOrigin::CppEnum)
                        {
                            enumSeeds[imported->projectOrdinal].insert(imported->identity.key());
                        }
                        else
                        {
                            seeds[imported->projectOrdinal].insert(imported->identity.key());
                        }
                        matched = true;
                    }
                    if (!matched)
                    {
                        for (const auto& entry : std::get<std::vector<CppSemanticEnumEntry>>(enumInventory))
                        {
                            if (!entry.declaration.isCxx || entry.projectOrdinal >= graph->projects().size() ||
                                (entry.projectOrdinal != owner &&
                                 std::find(visible.begin(), visible.end(), entry.projectOrdinal) == visible.end()))
                            {
                                continue;
                            }
                            auto qualified = entry.declaration.qualifiedName;
                            std::size_t position = 0;
                            while ((position = qualified.find("::", position)) != std::string::npos)
                            {
                                qualified.replace(position++, 2, ".");
                            }
                            if (std::find(rung.spellings.begin(), rung.spellings.end(), qualified) ==
                                rung.spellings.end())
                            {
                                continue;
                            }
                            const auto identity = projectCppEnumDeclarationIdentity(
                                entry.declaration, graph->projects()[entry.projectOrdinal].moduleName());
                            if (!identity)
                            {
                                continue;
                            }
                            enumSeeds[entry.projectOrdinal].insert(identity->key());
                            matched = true;
                        }
                    }
                    if (matched)
                    {
                        break;
                    }
                }
                for (std::size_t ordinal = 0; ordinal < types.size(); ++ordinal)
                {
                    const auto* imported = lookup->cppImportedType(ordinal);
                    if (!imported ||
                        (imported->projectOrdinal != owner &&
                         std::find(visible.begin(), visible.end(), imported->projectOrdinal) == visible.end()))
                    {
                        continue;
                    }
                    if (imported->origin == frontend::CppImportedTypeOrigin::CppRecord)
                    {
                        continue;
                    }
                    if (imported->identity.name() != candidate.writtenTypeName ||
                        !imported->identity.containingTypes().empty())
                    {
                        continue;
                    }
                    if (imported->origin == frontend::CppImportedTypeOrigin::CEnum)
                    {
                        enumSeeds[imported->projectOrdinal].insert(imported->identity.key());
                    }
                    else if (imported->origin == frontend::CppImportedTypeOrigin::CStruct ||
                             imported->origin == frontend::CppImportedTypeOrigin::CUnion)
                    {
                        seeds[imported->projectOrdinal].insert(imported->identity.key());
                    }
                }
            }
        }
    }
    // A generic body may mention a C++ owner only as a static method receiver,
    // so there is no TypeSyntax from which to seed the owner's record.
    if (const auto* members = compilation.memberModel(); members && !metadata.genericTemplates.empty())
    {
        std::set<std::string> published;
        for (const auto& item : metadata.genericTemplates)
        {
            published.insert(item.canonicalKey);
        }
        for (const auto& request : compilation.cppTemplateDemands())
        {
            const auto& demand = request.demand;
            // T19-036: a static field is named without a call. / Un campo estatico se nombra sin llamada.
            if (!published.contains(request.templateKey))
            {
                continue;
            }
            for (std::size_t ordinal = 0; ordinal < lookup->namedTypes().size(); ++ordinal)
            {
                const auto* imported = lookup->cppImportedType(ordinal);
                if (!imported)
                {
                    continue;
                }
                // T10-005: the receiver of a nested record is written with dots between containing types.
                std::string receiver;
                for (const auto& segment : imported->identity.namespaceSegments())
                {
                    receiver += segment + ".";
                }
                for (const auto& segment : imported->identity.containingTypes())
                {
                    receiver += segment.name + ".";
                }
                receiver += imported->identity.name();
                if (imported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                    !lookup->cppTrivialValueEligible(ordinal) ||
                    std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(), imported->projectOrdinal) ==
                        demand.visibleProjects.end() ||
                    std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), receiver) ==
                        demand.lookupNamespaces.end())
                {
                    continue;
                }
                const bool hasStaticMethod =
                    demand.directCall && std::any_of(members->members().begin(), members->members().end(),
                                                     [&](const auto& member)
                                                     {
                                                         return member.declaringTypeOrdinal == ordinal &&
                                                                member.isCppExternal && member.isStatic &&
                                                                member.kind == frontend::ClassMemberKind::Method &&
                                                                member.name == demand.lookupName;
                                                     });
                if (hasStaticMethod)
                {
                    seeds[imported->projectOrdinal].insert(imported->identity.key());
                    staticMethodSeeds.emplace(imported->identity.key(), demand.lookupName);
                }
                // EN: X2 in lib. A static member function template (`lib.M.twice(20)`) is no imported member: the
                // record
                //     is seeded so its source session travels, and the consumer deduces the call.
                // ES: X2 en lib. Una plantilla de funcion miembro estatica no es un miembro importado: se siembra el
                //     record para que viaje su sesion de fuente y el consumidor deduzca la llamada.
                else if (demand.directCall && imported->clangUsr &&
                         std::any_of(compilation.cppProjectSessions().begin(), compilation.cppProjectSessions().end(),
                                     [&](const auto& group)
                                     {
                                         return std::any_of(group.sessions.begin(), group.sessions.end(),
                                                            [&](const auto& session)
                                                            {
                                                                return session && session->recordHasMemberTemplates(
                                                                                      *imported->clangUsr);
                                                            });
                                     }))
                {
                    seeds[imported->projectOrdinal].insert(imported->identity.key());
                }
                const bool hasStaticField =
                    !demand.directCall && std::any_of(members->members().begin(), members->members().end(),
                                                      [&](const auto& member)
                                                      {
                                                          return member.declaringTypeOrdinal == ordinal &&
                                                                 member.isCppExternal && member.isStatic &&
                                                                 member.kind == frontend::ClassMemberKind::Field &&
                                                                 member.name == demand.lookupName;
                                                      });
                if (hasStaticField)
                {
                    seeds[imported->projectOrdinal].insert(imported->identity.key());
                    staticFieldSeeds.emplace(imported->identity.key(), demand.lookupName);
                }
            }
        }
    }
    if (!metadata.genericTemplates.empty() && !compilation.cppProjectSessions().empty())
    {
        std::vector<metadata_detail::TemplateInstanceMethodCandidate> candidates;
        if (!metadata_detail::selectResolvedTemplateInstanceMethods(compilation, metadata, candidates, error))
        {
            return false;
        }
        for (const auto& candidate : candidates)
        {
            const auto ordinal = lookup->typeOrdinalForIdentity(candidate.ownerIdentityKey);
            const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
            if (!imported || !lookup->cppTrivialValueEligible(*ordinal))
            {
                continue;
            }
            seeds[imported->projectOrdinal].insert(candidate.ownerIdentityKey);
            instanceMethodSeeds.emplace(candidate.ownerIdentityKey, candidate.methodName);
        }
    }
    // EN: T19-006. A published body may also call instance methods on a C++ record value it declares itself
    //     (`T.S s; s.f(3)`), with no factory call to resolve. Every instance method of a trivial C++ record in the
    //     catalogue whose name a published body calls through a member access is saved, with all its overloads:
    //     overload resolution stays with the consumer, as for the factory candidates, and only members the
    //     producer projected are saved.
    // ES: T19-006. Un cuerpo publicado tambien puede llamar metodos de instancia de un valor record C++ que el
    //     mismo declara (`T.S s; s.f(3)`), sin llamada de fabrica que resolver. Se guarda cada metodo de instancia
    //     de un record C++ trivial del catalogo cuyo nombre un cuerpo publicado llama por un acceso a miembro, con
    //     todas sus sobrecargas: la resolucion queda en el consumidor, como para los candidatos de fabrica, y solo
    //     se guardan miembros que el productor proyecto.
    if (const auto* model = compilation.genericModel();
        model && !metadata.genericTemplates.empty() && !compilation.cppProjectSessions().empty())
    {
        const auto* members = compilation.memberModel();
        std::set<std::string> published;
        for (const auto& item : metadata.genericTemplates)
        {
            published.insert(item.canonicalKey);
        }
        std::set<std::string> calledNames;
        for (const auto& record : model->templates())
        {
            if (!published.contains(record.canonicalKey) || !record.syntax)
            {
                continue;
            }
            std::vector<const ast::AstNode*> pending{record.syntax};
            std::unordered_set<const ast::AstNode*> visited;
            while (!pending.empty())
            {
                const auto* node = pending.back();
                pending.pop_back();
                if (!node || !visited.insert(node).second)
                {
                    continue;
                }
                if (node->kind() == ast::AstNodeKind::CallExpression && node->first() &&
                    node->first()->kind() == ast::AstNodeKind::MemberExpression && !node->first()->text().empty())
                {
                    calledNames.insert(node->first()->text());
                }
                pending.push_back(node->first());
                pending.push_back(node->second());
                pending.push_back(node->third());
                for (const auto* child : node->children())
                {
                    pending.push_back(child);
                }
            }
        }
        for (const auto& [projectOrdinal, keys] : seeds)
        {
            for (const auto& key : keys)
            {
                const auto ordinal = lookup->typeOrdinalForIdentity(key);
                const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
                if (!members || !imported || imported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                    !lookup->cppTrivialValueEligible(*ordinal))
                {
                    continue;
                }
                for (const auto& member : members->members())
                {
                    if (member.declaringTypeOrdinal == *ordinal && member.isCppExternal && !member.isStatic &&
                        member.kind == frontend::ClassMemberKind::Method && calledNames.contains(member.name))
                    {
                        instanceMethodSeeds.emplace(key, member.name);
                    }
                }
            }
        }
    }
    // EN: T08-D25. References declared with PublicTypes="Header" add their header's own C types to the catalog,
    //     even when no published signature uses them (CppPublicHeaderTypes.h states the surface rule).
    // ES: T08-D25. Las referencias declaradas con PublicTypes="Header" agregan al catalogo los tipos C propios de
    //     su encabezado, aunque ninguna firma publicada los use (la regla esta en CppPublicHeaderTypes.h).
    detail::PublicHeaderSelection publicTypes;
    if (!detail::selectPublicHeaderTypes(*graph, compilation.cppProjectSessions(), publicTypes, error))
    {
        return false;
    }
    for (const auto& [project, keys] : publicTypes.recordIdentities)
    {
        seeds[project].insert(keys.begin(), keys.end());
    }
    for (const auto& [project, keys] : publicTypes.enumIdentities)
    {
        enumSeeds[project].insert(keys.begin(), keys.end());
    }
    if (!publicTypes.aliasCandidates.empty())
    {
        std::vector<metadata_detail::CDependencyAliasSnapshot> captured;
        if (!captureCppTemplateAliasCandidates(*graph, publicTypes.aliasCandidates, publicTypes.aliasInventory,
                                               captured, error))
        {
            return false;
        }
        for (auto& snapshot : captured)
        {
            bool duplicate = false;
            for (const auto& existing : dependencies.aliases)
            {
                if (existing.moduleName == snapshot.moduleName &&
                    existing.declaration.qualifiedName == snapshot.declaration.qualifiedName)
                {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate)
            {
                dependencies.aliases.push_back(std::move(snapshot));
            }
        }
    }
    // EN: T19-003. A C/C++ function-like macro that a published template calls travels with the preprocessed source of
    //     its reference, so the consumer expands each call with the types of its instantiation.
    // ES: T19-003. Una macro de funcion C/C++ que llama una plantilla publicada viaja con la fuente preprocesada de su
    //     referencia, para que el consumidor expanda cada llamada con los tipos de su instanciacion.
    if (!metadata.genericTemplates.empty())
    {
        for (const auto& group : compilation.cppProjectSessions())
        {
            std::optional<std::size_t> owner;
            for (std::size_t ordinal = 0; ordinal < graph->projects().size(); ++ordinal)
            {
                std::error_code ec;
                if (std::filesystem::equivalent(group.projectFile, graph->projects()[ordinal].projectFile(), ec) && !ec)
                {
                    owner = ordinal;
                    break;
                }
            }
            if (!owner)
            {
                continue;
            }
            for (std::size_t index = 0; index < group.sessions.size(); ++index)
            {
                const auto& session = group.sessions[index];
                if (!session)
                {
                    continue;
                }
                const auto options = session->optionsSnapshot();
                if (options.macroExpansionOnly)
                {
                    continue;
                }
                std::set<std::string> functionLike;
                // EN: C2-02/C2-08. Imported object-like macros (constants, values, argument lists) travel too, so a
                //     consumer evaluates them for the published templates over the same macro source.
                // ES: C2-02/C2-08. Las macros de objeto importadas (constantes, valores, listas) tambien viajan, para
                //     que un consumidor las evalue para las plantillas publicadas sobre la misma fuente de macros.
                bool objectMacros = false;
                for (const auto& macro : session->macrosSnapshot())
                {
                    if (macro.functionLike)
                    {
                        functionLike.insert(macro.name);
                    }
                    objectMacros = objectMacros || (!macro.functionLike && macro.constant);
                }
                std::set<std::string> called;
                for (const auto& request : compilation.cppTemplateDemands())
                {
                    if (functionLike.contains(request.demand.lookupName) && request.demand.directCall &&
                        std::find(request.demand.visibleProjects.begin(), request.demand.visibleProjects.end(),
                                  *owner) != request.demand.visibleProjects.end() &&
                        std::find(request.demand.lookupNamespaces.begin(), request.demand.lookupNamespaces.end(), "") !=
                            request.demand.lookupNamespaces.end())
                    {
                        called.insert(request.demand.lookupName);
                    }
                }
                // EN: T19-039. A C reference with `_Complex` values travels too: the consumer's session over its
                //     source gives the C operators and conversions of the carriers to the published templates.
                // ES: T19-039. Tambien viaja una referencia C con valores `_Complex`: la sesion del consumidor sobre su
                //     fuente da a las plantillas publicadas los operadores y conversiones C de los portadores.
                bool complex = false;
                if (options.language == CppLanguageMode::C)
                {
                    if (const auto records = session->recordsSnapshotShared())
                    {
                        complex = std::any_of(records->begin(), records->end(),
                                              [](const auto& record)
                                              {
                                                  return record.name.starts_with("__complex_");
                                              });
                    }
                }
                if (called.empty() && !complex && !objectMacros)
                {
                    continue;
                }
                // T19-039: `_Complex` marks the reference in the list, which the consumer does not read. / `_Complex`
                //     marca la referencia en la lista, que el consumidor no lee.
                if (complex)
                {
                    called.insert("_Complex");
                }
                // C2-08: object-like macros mark the reference the same way. / Las macros de objeto marcan igual.
                if (objectMacros)
                {
                    called.insert("__nsc_object_macros");
                }
                auto source = session->preprocessedSourceWithMacros();
                if (!source || source->empty())
                {
                    error = "the preprocessed C source of a published macro is unavailable";
                    return false;
                }
                metadata_detail::CDependencyCatalog::MacroSource value;
                value.moduleName = graph->projects()[*owner].moduleName();
                value.referenceIdentity = "cpp-reference:" + std::to_string(index);
                value.languageStandard = options.languageStandard;
                value.volatileMode = static_cast<std::uint8_t>(options.volatileMode);
                value.macros.assign(called.begin(), called.end());
                value.source = std::move(*source);
                dependencies.macroSources.push_back(std::move(value));
            }
        }
    }
    // EN: NSMeta X4-06. A reference whose C++ class templates the project instantiates (a specialization written in
    //     a published template) travels as a source session that names its templates, so the consumer without the
    //     header instantiates each specialization as a consumer with the header does.
    // ES: NSMeta X4-06. Una referencia cuyas plantillas de clase C++ instancia el proyecto (una especializacion escrita
    //     en una plantilla publicada) viaja como sesion de fuente que nombra sus plantillas, para que el consumidor sin
    //     encabezado instancie cada especializacion como lo hace un consumidor con encabezado.
    if (!metadata.genericTemplates.empty())
    {
        for (const auto& [project, used] : compilation.cppClassTemplateSessions())
        {
            for (const auto& group : compilation.cppProjectSessions())
            {
                std::error_code ec;
                if (project >= graph->projects().size() ||
                    !std::filesystem::equivalent(group.projectFile, graph->projects()[project].projectFile(), ec) || ec)
                {
                    continue;
                }
                for (std::size_t reference = 0; reference < group.sessions.size(); ++reference)
                {
                    if (group.sessions[reference].get() != used)
                    {
                        continue;
                    }
                    if (!addCppSourceSession(compilation, *graph, project, reference, {}, dependencies, error))
                    {
                        return false;
                    }
                    for (auto& candidate : dependencies.macroSources)
                    {
                        if (candidate.moduleName == graph->projects()[project].moduleName() &&
                            candidate.referenceIdentity == "cpp-reference:" + std::to_string(reference))
                        {
                            for (const auto& name : used->templatesSnapshot())
                            {
                                if (!name.function)
                                {
                                    std::string dotted = name.qualifiedName;
                                    for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
                                    {
                                        dotted.replace(at, 2, ".");
                                    }
                                    const auto value = "template:" + dotted;
                                    if (std::find(candidate.macros.begin(), candidate.macros.end(), value) ==
                                        candidate.macros.end())
                                    {
                                        candidate.macros.push_back(value);
                                    }
                                }
                            }
                            std::sort(candidate.macros.begin(), candidate.macros.end());
                        }
                    }
                }
                break;
            }
        }
    }
    // EN: NSMeta X4-06. A reference whose records declare member function templates, or whose namespaces declare
    //     operator function templates (called implicitly, also rewritten), travels as a source session: the producer
    //     never deduces them in a generic body, the consumer deduces them as a consumer with the header does.
    // ES: NSMeta X4-06. Una referencia cuyos records declaran plantillas de funcion miembro, o cuyos namespaces
    //     declaran plantillas de funcion operador (llamadas implicitamente, tambien reescritas), viaja como sesion de
    //     fuente: el productor nunca las deduce en un cuerpo generico; el consumidor las deduce como con encabezado.
    if (!metadata.genericTemplates.empty())
    {
        for (std::size_t project = 0; project < graph->projects().size(); ++project)
        {
            for (const auto& group : compilation.cppProjectSessions())
            {
                std::error_code ec;
                if (!std::filesystem::equivalent(group.projectFile, graph->projects()[project].projectFile(), ec) || ec)
                {
                    continue;
                }
                const auto seeded = seeds.find(project);
                const std::set<std::string> none;
                const auto& identities = seeded == seeds.end() ? none : seeded->second;
                for (std::size_t reference = 0; reference < group.sessions.size(); ++reference)
                {
                    const auto* session = group.sessions[reference].get();
                    if (!session || session->optionsSnapshot().macroExpansionOnly)
                    {
                        continue;
                    }
                    bool needed = false;
                    for (const auto& key : identities)
                    {
                        const auto ordinal = lookup->typeOrdinalForIdentity(key);
                        const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
                        if (imported && imported->origin == frontend::CppImportedTypeOrigin::CppRecord &&
                            imported->clangUsr && session->recordHasMemberTemplates(*imported->clangUsr))
                        {
                            needed = true;
                            break;
                        }
                    }
                    // X4-04 values: a variable template is evaluated by the consumer's session. / La evalua la
                    //     sesion del consumidor.
                    if (!needed)
                    {
                        needed = session->hasVariableTemplates();
                    }
                    // X4: a published template calls one of its function templates (deduced in the consumer).
                    //     Una plantilla publicada llama una de sus plantillas de funcion.
                    if (!needed)
                    {
                        for (const auto& name : session->templatesSnapshot())
                        {
                            if (!name.function)
                            {
                                continue;
                            }
                            const auto simple =
                                name.qualifiedName.substr(name.qualifiedName.rfind("::") == std::string::npos
                                                              ? 0
                                                              : name.qualifiedName.rfind("::") + 2);
                            if (std::any_of(compilation.cppTemplateDemands().begin(),
                                            compilation.cppTemplateDemands().end(),
                                            [&](const auto& request)
                                            {
                                                return request.demand.lookupName == simple;
                                            }))
                            {
                                needed = true;
                                break;
                            }
                        }
                    }
                    if (!needed)
                    {
                        for (const auto& name : session->templatesSnapshot())
                        {
                            if (name.function && name.qualifiedName.find("operator") != std::string::npos)
                            {
                                needed = true;
                                break;
                            }
                        }
                    }
                    if (needed &&
                        !addCppSourceSession(compilation, *graph, project, reference, {}, dependencies, error))
                    {
                        return false;
                    }
                }
                break;
            }
        }
    }
    if (seeds.empty() && enumSeeds.empty() && dependencies.aliases.empty() && dependencies.functions.empty() &&
        dependencies.globals.empty() && dependencies.enumerators.empty() && dependencies.macroSources.empty())
    {
        output.clear();
        error.clear();
        return true;
    }
    auto cached = getOrBuildCppRecordInventoryCache(*graph, compilation.cppProjectSessions(), &compilation);
    if (const auto* failure = std::get_if<std::string>(&cached))
    {
        error = *failure;
        return false;
    }
    const auto& cache = *std::get<std::shared_ptr<const CppRecordInventoryCache>>(cached);
    const auto& inventory = cache.inventory;
    const auto& groups = cache.groups.groups;
    // EN: Kind 0: instance method; 1: static method; 2: static field (T19-036).
    // ES: Tipo 0: metodo de instancia; 1: metodo estatico; 2: campo estatico (T19-036).
    std::set<std::tuple<std::string, std::string, int>> methodSeeds;
    for (const auto& [owner, name] : staticMethodSeeds)
    {
        methodSeeds.emplace(owner, name, 1);
    }
    for (const auto& [owner, name] : instanceMethodSeeds)
    {
        methodSeeds.emplace(owner, name, 0);
    }
    for (const auto& [owner, name] : staticFieldSeeds)
    {
        methodSeeds.emplace(owner, name, 2);
    }
    for (const auto& [ownerKey, methodName, seedKind] : methodSeeds)
    {
        const bool isStatic = seedKind != 0;
        const auto group = std::find_if(groups.begin(), groups.end(),
                                        [&](const auto& value)
                                        {
                                            return value.identity.key() == ownerKey;
                                        });
        if (group == groups.end() || group->projectOrdinal >= graph->projects().size())
        {
            error = "C++ static method owner is unavailable";
            return false;
        }
        const auto selected = selectCppRecordMemberDefinition(inventory, *group);
        if (!selected || *selected >= inventory.size())
        {
            error = "C++ static method owner is not reconciled";
            return false;
        }
        const auto& entry = inventory[*selected];
        if (!entry.declaration.clangUsr || entry.declaration.clangUsr->empty())
        {
            error = "C++ static method owner identity is unavailable";
            return false;
        }
        const auto& project = graph->projects()[group->projectOrdinal];
        if (entry.referenceIndex >= project.cppLibraryReferences().size())
        {
            error = "C++ static method source reference is unavailable";
            return false;
        }
        auto reference = "cpp-reference:" + std::to_string(entry.referenceIndex);
        const auto& library = project.cppLibraryReferences()[entry.referenceIndex].libraryPath;
        if (!library.empty())
        {
            basic::Sha256Digest digest{};
            std::uintmax_t size = 0;
            if (!basic::sha256File(library, digest, size, error))
            {
                return false;
            }
            reference += "#lib:" + basic::sha256Hex(digest);
        }
        const auto& runtime = project.cppLibraryReferences()[entry.referenceIndex].runtimePath;
        if (!runtime.empty())
        {
            basic::Sha256Digest digest{};
            std::uintmax_t size = 0;
            if (!basic::sha256File(runtime, digest, size, error))
            {
                return false;
            }
            const auto name = runtime.filename().generic_u8string();
            reference += "#dll:" + std::string(reinterpret_cast<const char*>(name.data()), name.size()) + ":" +
                         basic::sha256Hex(digest);
        }
        const auto ordinal = lookup->typeOrdinalForIdentity(ownerKey);
        const auto* members = compilation.memberModel();
        if (seedKind == 2)
        {
            for (const auto& field : entry.declaration.staticFields)
            {
                if (field.name != methodName || !field.externalSymbol || field.externalSymbol->empty() || !ordinal ||
                    !members)
                {
                    continue;
                }
                const bool selectedField = std::any_of(members->members().begin(), members->members().end(),
                                                       [&](const auto& member)
                                                       {
                                                           return member.declaringTypeOrdinal == *ordinal &&
                                                                  member.isCppExternal && member.isStatic &&
                                                                  member.kind == frontend::ClassMemberKind::Field &&
                                                                  member.name == field.name &&
                                                                  member.cppExternalSymbol == *field.externalSymbol;
                                                       });
                if (!selectedField)
                {
                    continue;
                }
                metadata_detail::CDependencyCatalog::StaticField snapshot;
                snapshot.moduleName = project.moduleName();
                snapshot.referenceIdentity = reference;
                snapshot.ownerIdentityKey = ownerKey;
                snapshot.ownerClangUsr = *entry.declaration.clangUsr;
                snapshot.ownerName = entry.declaration.name;
                snapshot.ownerNamespaces = entry.declaration.namespaceSegments;
                snapshot.ownerContainingRecords = entry.declaration.containingRecords;
                snapshot.field = field;
                // The record or enum type of the field joins the catalogue. / Su tipo record o enum entra al catalogo.
                const auto seedFieldType = [&](const auto& self, const CppType& type, unsigned depth) -> bool
                {
                    if (depth > 64)
                    {
                        error = "C++ static field type exceeds dependency depth";
                        return false;
                    }
                    if (type.kind == CppTypeKind::Record)
                    {
                        const auto identity = projectCppRecordTypeIdentity(type, snapshot.moduleName);
                        if (!identity)
                        {
                            error = "C++ static field record identity is unavailable";
                            return false;
                        }
                        seeds[group->projectOrdinal].insert(identity->key());
                    }
                    if (type.kind == CppTypeKind::Enumeration)
                    {
                        const auto identity = projectCppEnumTypeIdentity(type, snapshot.moduleName);
                        if (!identity)
                        {
                            error = "C++ static field enum identity is unavailable";
                            return false;
                        }
                        enumSeeds[group->projectOrdinal].insert(identity->key());
                    }
                    return !type.element || self(self, *type.element, depth + 1);
                };
                if (!seedFieldType(seedFieldType, field.type, 0))
                {
                    return false;
                }
                dependencies.staticFields.push_back(std::move(snapshot));
            }
            continue;
        }
        for (const auto& method : entry.declaration.methods)
        {
            // EN: A deleted overload (`parse(int) && = delete`) is never called: the consumer's diagnostic for it
            //     comes from the producer's own member model, so the catalogue does not carry it (V-05, t12).
            // ES: Una sobrecarga eliminada nunca se llama: el catalogo no la lleva (V-05, t12).
            if (method.name != methodName || method.isStatic != isStatic || !method.externalSymbol ||
                !method.clangUsr || method.clangUsr->empty() || !ordinal || !members || method.isDeleted)
            {
                continue;
            }
            // EN: T19-006. An instance method called through a Clang adapter (a default-argument adapter, T12-004/005)
            //     is selected, saved and linked by the adapter's symbol, which the consumer calls instead.
            // ES: T19-006. Un metodo de instancia llamado por un adaptador de Clang (de argumentos predeterminados,
            //     T12-004/005) se elige, guarda y enlaza por el simbolo del adaptador, que el consumidor llama.
            const std::string& linkSymbol = !isStatic && method.dispatchSymbol && !method.dispatchSymbol->empty()
                                                ? *method.dispatchSymbol
                                                : *method.externalSymbol;
            const bool selectedMethod = std::any_of(members->members().begin(), members->members().end(),
                                                    [&](const auto& member)
                                                    {
                                                        return member.declaringTypeOrdinal == *ordinal &&
                                                               member.isCppExternal && member.isStatic == isStatic &&
                                                               member.name == method.name &&
                                                               member.cppExternalSymbol == linkSymbol;
                                                    });
            if (!selectedMethod)
            {
                continue;
            }
            metadata_detail::CDependencyCatalog::StaticMethod snapshot;
            snapshot.ownerIdentityKey = ownerKey;
            snapshot.ownerClangUsr = *entry.declaration.clangUsr;
            auto& dependency = snapshot.function;
            dependency.moduleName = project.moduleName();
            dependency.referenceIdentity = reference;
            dependency.linkSymbol = linkSymbol;
            auto& declaration = dependency.declaration;
            declaration.name = method.name;
            declaration.qualifiedName = method.qualifiedName;
            declaration.canonicalFunctionType = method.canonicalFunctionType;
            declaration.callingConvention = method.callingConvention;
            declaration.languageLinkage = CppLanguageLinkage::Cpp;
            declaration.returnType = method.returnType;
            declaration.returnTypeSpelling = method.returnType.spelling;
            declaration.canonicalReturnTypeSpelling = method.returnType.canonicalSpelling;
            declaration.parameters = method.parameters;
            declaration.externalLinkage = true;
            declaration.isNonThrowing = method.isNonThrowing;
            declaration.dllImport = method.dllImport;
            declaration.externalSymbol = linkSymbol;
            declaration.clangUsr = method.clangUsr;
            const auto seedType = [&](const auto& self, const CppType& type, unsigned depth) -> bool
            {
                if (depth > 64)
                {
                    error = "C++ static method type exceeds dependency depth";
                    return false;
                }
                if (type.kind == CppTypeKind::Record)
                {
                    const auto identity = projectCppRecordTypeIdentity(type, dependency.moduleName);
                    if (!identity)
                    {
                        error = "C++ static method record identity is unavailable";
                        return false;
                    }
                    const auto matching =
                        std::find_if(inventory.begin(), inventory.end(),
                                     [&](const auto& item)
                                     {
                                         return item.projectOrdinal == group->projectOrdinal && item.identity &&
                                                item.identity->key() == identity->key() &&
                                                (!type.recordIdentity || !type.recordIdentity->clangUsr ||
                                                 item.declaration.clangUsr == type.recordIdentity->clangUsr);
                                     });
                    if (matching == inventory.end())
                    {
                        error = "C++ static method record dependency is unavailable";
                        return false;
                    }
                    seeds[group->projectOrdinal].insert(identity->key());
                }
                if (type.kind == CppTypeKind::Enumeration)
                {
                    const auto identity = projectCppEnumTypeIdentity(type, dependency.moduleName);
                    if (!identity)
                    {
                        error = "C++ static method enum identity is unavailable";
                        return false;
                    }
                    enumSeeds[group->projectOrdinal].insert(identity->key());
                }
                if (type.element && !self(self, *type.element, depth + 1))
                {
                    return false;
                }
                if (type.enumUnderlying && !self(self, *type.enumUnderlying, depth + 1))
                {
                    return false;
                }
                if (type.function)
                {
                    if (!self(self, type.function->returnType, depth + 1))
                    {
                        return false;
                    }
                    for (const auto& parameter : type.function->parameterTypes)
                    {
                        if (!self(self, parameter, depth + 1))
                        {
                            return false;
                        }
                    }
                }
                return true;
            };
            if (!seedType(seedType, declaration.returnType, 0))
            {
                return false;
            }
            for (const auto& parameter : declaration.parameters)
            {
                if (!seedType(seedType, parameter.type, 0))
                {
                    return false;
                }
            }
            if (isStatic)
            {
                dependencies.staticMethods.push_back(std::move(snapshot));
            }
            else
            {
                dependencies.instanceMethods.push_back({std::move(snapshot), method.isConst});
            }
        }
    }
    std::vector<CppSemanticEnumEntry> aliasEnums;
    if (!dependencies.aliases.empty())
    {
        auto observed = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&observed))
        {
            error = failure->message;
            return false;
        }
        aliasEnums = std::move(std::get<std::vector<CppSemanticEnumEntry>>(observed));
    }
    // A public generic body may mention only a typedef whose function signature
    // contains a record. The callable metadata above does not see that type:
    // seed its C record closure from the captured alias before publication.
    for (const auto& alias : dependencies.aliases)
    {
        const auto owner = std::find_if(graph->projects().begin(), graph->projects().end(),
                                        [&](const auto& project)
                                        {
                                            return project.moduleName() == alias.moduleName;
                                        });
        if (owner == graph->projects().end())
        {
            continue;
        }
        const auto project = static_cast<std::size_t>(owner - graph->projects().begin());
        const auto visitAliasType = [&](const auto& self, const CppType& type, unsigned depth) -> bool
        {
            if (depth > 64)
            {
                error = "C alias dependency exceeds type depth";
                return false;
            }
            if (type.kind == CppTypeKind::Record && type.recordIdentity && type.recordIdentity->clangUsr &&
                !type.recordIdentity->clangUsr->empty())
            {
                for (const auto& entry : inventory)
                {
                    if (entry.projectOrdinal == project && entry.identity &&
                        entry.declaration.clangUsr == type.recordIdentity->clangUsr)
                    {
                        const auto ordinal = lookup->typeOrdinalForIdentity(entry.identity->key());
                        if (!entry.declaration.isCxx || (ordinal && lookup->cppTrivialValueEligible(*ordinal)))
                        {
                            seeds[project].insert(entry.identity->key());
                        }
                    }
                }
            }
            if (type.kind == CppTypeKind::Enumeration && type.enumIdentity && type.enumIdentity->clangUsr &&
                !type.enumIdentity->clangUsr->empty())
            {
                for (const auto& entry : aliasEnums)
                {
                    if (entry.projectOrdinal == project && !entry.declaration.name.empty() &&
                        entry.declaration.clangUsr == type.enumIdentity->clangUsr)
                    {
                        if (!entry.declaration.isCxx)
                        {
                            compilation::TypeIdentity identity(owner->moduleName(), {}, {}, entry.declaration.name);
                            if (identity.isValid())
                            {
                                enumSeeds[project].insert(identity.key());
                            }
                            continue;
                        }
                        // T09-003: a C++ enum in an alias signature keeps its namespaces in the catalogue identity.
                        const auto identity = projectCppEnumDeclarationIdentity(entry.declaration, owner->moduleName());
                        if (identity)
                        {
                            enumSeeds[project].insert(identity->key());
                        }
                    }
                }
            }
            if (type.element && !self(self, *type.element, depth + 1))
            {
                return false;
            }
            if (type.function)
            {
                if (!self(self, type.function->returnType, depth + 1))
                {
                    return false;
                }
                for (const auto& parameter : type.function->parameterTypes)
                {
                    if (!self(self, parameter, depth + 1))
                    {
                        return false;
                    }
                }
            }
            return true;
        };
        if (!visitAliasType(visitAliasType, alias.declaration.underlyingType, 0))
        {
            return false;
        }
    }
    // EN: T10-005. A nested C++ type is named through every record that encloses it, so the catalogue carries them.
    // ES: T10-005. Un tipo C++ anidado se nombra a traves de cada record que lo encierra; el catalogo los lleva.
    const auto addEnclosing = [&](std::size_t project, const std::string& key)
    {
        const auto ordinal = lookup->typeOrdinalForIdentity(key);
        const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
        if (!imported)
        {
            return;
        }
        auto containing = imported->identity.containingTypes();
        while (!containing.empty())
        {
            const auto name = containing.back().name;
            containing.pop_back();
            const compilation::TypeIdentity enclosing(imported->identity.moduleName(),
                                                      imported->identity.namespaceSegments(), containing, name);
            if (enclosing.isValid())
            {
                seeds[project].insert(enclosing.key());
            }
        }
    };
    for (const auto& [project, identities] : enumSeeds)
    {
        for (const auto& key : std::vector<std::string>(identities.begin(), identities.end()))
        {
            addEnclosing(project, key);
        }
    }
    for (auto& [project, identities] : seeds)
    {
        for (const auto& key : std::vector<std::string>(identities.begin(), identities.end()))
        {
            addEnclosing(project, key);
        }
    }
    // EN: NSMeta X4-06. A function that takes or returns a sysv_abi function pointer travels with its reference as a
    //     source session: a consumer without the header converts a NativeSharp callback with the Clang plan of the
    //     reference's typedef of that pointer type, also when the published template does not name the typedef.
    // ES: NSMeta X4-06. Una funcion que recibe o devuelve un puntero a funcion sysv_abi viaja con su referencia como
    //     sesion de fuente: un consumidor sin encabezado convierte un callback NativeSharp con el plan de Clang del
    //     typedef de ese puntero de la referencia, tambien si la plantilla publicada no nombra el typedef.
    {
        const auto sysvPointer = [](const CppType& type)
        {
            // A variadic sysv_abi pointer keeps the catalogue: its plans are verified per shape (V-05, T09).
            //     Un puntero sysv_abi variadico conserva el catalogo: sus planes se verifican por forma.
            return type.kind == CppTypeKind::Pointer && type.element && type.element->function &&
                   type.element->function->callingConvention == "sysv_abi" && !type.element->function->variadic;
        };
        std::vector<std::pair<std::size_t, std::size_t>> sysvReferences;
        for (const auto& function : dependencies.functions)
        {
            const auto& declaration = function.declaration;
            if (!sysvPointer(declaration.returnType) &&
                std::none_of(declaration.parameters.begin(), declaration.parameters.end(),
                             [&](const auto& parameter)
                             {
                                 return sysvPointer(parameter.type);
                             }))
            {
                continue;
            }
            if (!function.referenceIdentity.starts_with("cpp-reference:"))
            {
                continue;
            }
            const auto digits = function.referenceIdentity.substr(14);
            const auto end = digits.find_first_not_of("0123456789");
            if (end == 0)
            {
                continue;
            }
            const auto reference = static_cast<std::size_t>(std::stoull(digits.substr(0, end)));
            for (std::size_t project = 0; project < graph->projects().size(); ++project)
            {
                if (graph->projects()[project].moduleName() == function.moduleName)
                {
                    sysvReferences.emplace_back(project, reference);
                }
            }
        }
        for (const auto& [project, reference] : sysvReferences)
        {
            if (!addCppSourceSession(compilation, *graph, project, reference, {}, dependencies, error))
            {
                return false;
            }
        }
    }
    std::vector<CppCRecordSnapshot> records;
    for (const auto& [project, identities] : seeds)
    {
        const std::vector<std::string> requested(identities.begin(), identities.end());
        std::vector<std::size_t> sourceReferences;
        for (const auto& source : dependencies.macroSources)
        {
            if (source.moduleName == graph->projects()[project].moduleName() &&
                std::find(source.macros.begin(), source.macros.end(), metadata_detail::cppSourceSessionMarker) !=
                    source.macros.end() &&
                source.referenceIdentity.starts_with("cpp-reference:"))
            {
                sourceReferences.push_back(std::stoull(source.referenceIdentity.substr(14)));
            }
        }
        auto closure = collectCppCRecordClosure(inventory, groups, project, requested, compilation.cppProjectSessions(),
                                                sourceReferences);
        if (const auto* failure = std::get_if<CppCRecordSnapshotFailure>(&closure))
        {
            error = failure->message;
            return false;
        }
        auto& selected = std::get<CppCRecordClosure>(closure);
        // EN: NSMeta X4-06. A reference whose C++ records are not byte values travels as a source session: the
        //     consumer without the header opens a full Clang session over the producer's preprocessed source, owned
        //     by the precompiled project, and imports those records (lifetime, bases, virtual members) from it as a
        //     consumer with the header does. The marker extends the existing macro-source entry.
        // ES: NSMeta X4-06. Una referencia cuyos records C++ no son valores de bytes viaja como sesion de fuente: el
        //     consumidor sin encabezado abre una sesion Clang completa sobre la fuente preprocesada del productor,
        //     propia del proyecto precompilado, e importa de ella esos records (vida, bases, miembros virtuales) como
        //     lo hace un consumidor con encabezado. La marca amplia la entrada de fuente de macros existente.
        for (const auto& [reference, key] : selected.sourceSessionRecords)
        {
            if (!addCppSourceSession(compilation, *graph, project, reference, key, dependencies, error))
            {
                return false;
            }
        }
        for (auto& record : selected.records)
        {
            if (!record.clangUsr || record.clangUsr->empty() || !makeSimpleCRecordAbiReplay(record))
            {
                continue;
            }
            const auto group =
                std::find_if(groups.begin(), groups.end(),
                             [&](const auto& item)
                             {
                                 return item.projectOrdinal == project && item.identity.key() == record.identityKey;
                             });
            if (group == groups.end())
            {
                continue;
            }
            bool sawDefinition = false;
            bool plain = true;
            bool packed = true;
            for (const auto index : group->inventoryIndices)
            {
                if (index >= inventory.size())
                {
                    plain = packed = false;
                    break;
                }
                const auto& entry = inventory[index];
                if (!entry.declaration.complete)
                {
                    continue;
                }
                sawDefinition = true;
                const CppInteropSession* session = nullptr;
                for (const auto& source : compilation.cppProjectSessions())
                {
                    if (source.projectFile == entry.projectFile && entry.referenceIndex < source.sessions.size())
                    {
                        if (session)
                        {
                            plain = packed = false;
                            break;
                        }
                        session = source.sessions[entry.referenceIndex].get();
                    }
                }
                if (!session || entry.declaration.clangUsr != record.clangUsr)
                {
                    plain = packed = false;
                    break;
                }
                if (record.cppValueObservation)
                {
                    plain = plain && session->cppRecordHasPlainReplaySyntax(entry.declaration.qualifiedName) == true;
                    packed = false;
                }
                else
                {
                    plain = plain && session->cRecordHasPlainReplaySyntax(entry.declaration.qualifiedName) == true;
                    packed = packed && session->cRecordHasPackedReplaySyntax(entry.declaration.qualifiedName) == true;
                }
                if (!plain && !packed)
                {
                    break;
                }
            }
            record.plainReplaySyntax = sawDefinition && plain;
            record.packedReplaySyntax = sawDefinition && packed && record.alignmentBits == 8;
        }
        if (!selected.enumIdentityKeys.empty())
        {
            enumSeeds[project].insert(selected.enumIdentityKeys.begin(), selected.enumIdentityKeys.end());
        }
        // EN: T19-005. The enumerators of the unnamed enums of a C++ record travel with it.
        // ES: T19-005. Los enumeradores de los enums sin nombre de un record C++ viajan con el.
        if (std::any_of(selected.records.begin(), selected.records.end(),
                        [](const auto& record)
                        {
                            return record.cppValueObservation.has_value();
                        }))
        {
            auto unnamedInventory = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
            if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&unnamedInventory))
            {
                error = failure->message;
                return false;
            }
            const auto& unnamedEntries = std::get<std::vector<CppSemanticEnumEntry>>(unnamedInventory);
            for (auto& record : selected.records)
            {
                if (record.cppValueObservation)
                {
                    record.unnamedEnumConstants = cppRecordUnnamedEnumConstants(
                        unnamedEntries, project,
                        cppQualifiedRecordName(record.namespaceSegments, record.containingRecords, record.name));
                }
            }
        }
        records.insert(records.end(), std::make_move_iterator(selected.records.begin()),
                       std::make_move_iterator(selected.records.end()));
    }
    std::sort(records.begin(), records.end(),
              [](const auto& a, const auto& b)
              {
                  return a.identityKey < b.identityKey;
              });
    std::set<std::pair<std::string, std::string>> anonymousEnumFields;
    for (const auto& record : records)
    {
        // EN: T19-005. The unnamed enum of a C++ record field belongs to the record: its enumerators travel as the
        //     record's unnamed enum constants, not as namespace constants.
        // ES: T19-005. El enum sin nombre de un campo de un record C++ pertenece al record: sus enumeradores viajan
        //     como constantes de enum sin nombre del record, no como constantes de namespace.
        if (record.cppValueObservation)
        {
            continue;
        }
        std::function<void(const CppType&)> collect = [&](const CppType& type)
        {
            if (type.kind == CppTypeKind::Enumeration && type.enumIdentity &&
                (type.enumIdentity->anonymousContext || type.enumIdentity->name.empty()) && type.enumIdentity->clangUsr)
            {
                anonymousEnumFields.emplace(record.moduleName, *type.enumIdentity->clangUsr);
            }
            if (type.element)
            {
                collect(*type.element);
            }
        };
        for (const auto& field : record.fields)
        {
            collect(field.type);
        }
    }
    if (!anonymousEnumFields.empty())
    {
        auto observed = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&observed))
        {
            error = failure->message;
            return false;
        }
        std::map<std::tuple<std::string, std::string, std::string>, std::pair<std::string, std::uint64_t>> captured;
        for (const auto& value : dependencies.enumerators)
        {
            captured.emplace(std::make_tuple(value.moduleName, value.name, value.clangUsr),
                             std::make_pair(value.typeKey, value.bits));
        }
        std::set<std::pair<std::string, std::string>> matched;
        for (const auto& entry : std::get<std::vector<CppSemanticEnumEntry>>(observed))
        {
            if (entry.projectOrdinal >= graph->projects().size() || entry.declaration.isCxx ||
                !entry.declaration.clangUsr || !entry.declaration.name.empty())
            {
                continue;
            }
            const auto& module = graph->projects()[entry.projectOrdinal].moduleName();
            const auto identity = std::make_pair(module, *entry.declaration.clangUsr);
            if (!anonymousEnumFields.contains(identity))
            {
                continue;
            }
            matched.insert(identity);
            for (std::size_t i = 0; i < entry.declaration.enumerators.size(); ++i)
            {
                auto projected = projectCppEnumConstant(entry, i);
                const auto* value = std::get_if<CppSemanticEnumConstant>(&projected);
                if (!value || !value->clangUsr || value->clangUsr->empty())
                {
                    error = "C anonymous enum field enumerator is unavailable";
                    return false;
                }
                const auto [prior, inserted] = captured.emplace(std::make_tuple(module, value->name, *value->clangUsr),
                                                                std::make_pair(value->typeKey, value->bits));
                if (!inserted)
                {
                    if (prior->second != std::make_pair(value->typeKey, value->bits))
                    {
                        error = "conflicting C anonymous enum field enumerator";
                        return false;
                    }
                    continue;
                }
                auto reference = "cpp-reference:" + std::to_string(entry.referenceIndex);
                const auto& declaration = entry.declaration.enumerators[i];
                const auto digest = cEnumeratorSourceDigest(declaration.location);
                if (!digest.empty() && declaration.location)
                {
                    reference += "#sha256:" + digest + "#path:" + utf8SourcePath(declaration.location->file);
                }
                dependencies.enumerators.push_back(
                    {module, std::move(reference), value->name, *value->clangUsr, value->typeKey, value->bits});
            }
        }
        if (matched != anonymousEnumFields)
        {
            error = "C anonymous enum field definition is unavailable";
            return false;
        }
    }
    std::vector<CppCEnumSnapshot> enums;
    if (!enumSeeds.empty())
    {
        auto enumInventory = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&enumInventory))
        {
            error = failure->message;
            return false;
        }
        const auto& entries = std::get<std::vector<CppSemanticEnumEntry>>(enumInventory);
        for (const auto& [project, identities] : enumSeeds)
        {
            if (identities.empty())
            {
                continue;
            }
            if (project >= graph->projects().size())
            {
                error = "C enum project is unavailable";
                return false;
            }
            const std::vector<std::string> requested(identities.begin(), identities.end());
            auto captured =
                captureCppCEnumCatalog(entries, project, graph->projects()[project].moduleName(), requested);
            if (const auto* failure = std::get_if<CppCEnumSnapshotFailure>(&captured))
            {
                error = failure->message;
                return false;
            }
            auto& selected = std::get<std::vector<CppCEnumSnapshot>>(captured);
            enums.insert(enums.end(), std::make_move_iterator(selected.begin()),
                         std::make_move_iterator(selected.end()));
        }
    }
    std::sort(enums.begin(), enums.end(),
              [](const auto& a, const auto& b)
              {
                  return a.identityKey < b.identityKey;
              });
    for (const auto& record : records)
    {
        std::function<bool(const CppType&, unsigned)> checkEnum = [&](const CppType& type, unsigned depth)
        {
            if (depth > 64)
            {
                error = "C enum field dependency exceeds type depth";
                return false;
            }
            if (type.kind == CppTypeKind::Enumeration)
            {
                if (!type.enumIdentity)
                {
                    error = "C enum field identity is unavailable";
                    return false;
                }
                if (type.enumIdentity->anonymousContext || type.enumIdentity->name.empty())
                {
                    if (!type.enumIdentity->clangUsr || type.enumIdentity->clangUsr->empty() || !type.enumUnderlying ||
                        type.sizeBits != type.enumUnderlying->sizeBits ||
                        type.alignmentBits != type.enumUnderlying->alignmentBits)
                    {
                        error = "C anonymous enum field has incompatible layout";
                        return false;
                    }
                    return true;
                }
                CppType unqualified = type;
                unqualified.isConst = false;
                unqualified.isVolatile = false;
                const auto identity = record.cppValueObservation
                                          ? projectCppEnumTypeIdentity(unqualified, record.moduleName)
                                          : std::optional<compilation::TypeIdentity>{compilation::TypeIdentity(
                                                record.moduleName, {}, {}, type.enumIdentity->name)};
                const auto found = std::find_if(enums.begin(), enums.end(),
                                                [&](const auto& value)
                                                {
                                                    return identity && value.identityKey == identity->key();
                                                });
                if (!identity || !identity->isValid() || found == enums.end() ||
                    found->targetTriple != record.targetTriple ||
                    (type.enumIdentity->clangUsr && found->declaration.clangUsr &&
                     type.enumIdentity->clangUsr != found->declaration.clangUsr) ||
                    (type.sizeBits && type.sizeBits != found->declaration.sizeBits) ||
                    (type.alignmentBits && type.alignmentBits != found->declaration.alignmentBits))
                {
                    error = "C enum field dependency conflicts with its definition: " +
                            (identity ? identity->key() : std::string{});
                    return false;
                }
            }
            if (type.element && !checkEnum(*type.element, depth + 1))
            {
                return false;
            }
            if (type.enumUnderlying && !checkEnum(*type.enumUnderlying, depth + 1))
            {
                return false;
            }
            if (type.function)
            {
                if (!checkEnum(type.function->returnType, depth + 1))
                {
                    return false;
                }
                for (const auto& parameter : type.function->parameterTypes)
                {
                    if (!checkEnum(parameter, depth + 1))
                    {
                        return false;
                    }
                }
            }
            return true;
        };
        for (const auto& field : record.fields)
        {
            if (!checkEnum(field.type, 0))
            {
                return false;
            }
        }
    }
    // EN: R1-05. The boundary contracts of each reference for the functions the catalogue carries travel with
    //     them (also for a reference that travels as a source session, whose functions come from that session).
    // ES: R1-05. Los contratos de frontera de cada referencia para las funciones que lleva el catalogo viajan con
    //     ellas (tambien para una referencia que viaja como sesion de fuente, cuyas funciones vienen de esa sesion).
    for (const auto& function : dependencies.functions)
    {
        if (!function.referenceIdentity.starts_with("cpp-reference:"))
        {
            continue;
        }
        const auto digits = function.referenceIdentity.substr(14, function.referenceIdentity.find('#') - 14);
        if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos)
        {
            continue;
        }
        const auto reference = static_cast<std::size_t>(std::stoull(digits));
        for (const auto& project : graph->projects())
        {
            if (project.moduleName() != function.moduleName || reference >= project.cppLibraryReferences().size())
            {
                continue;
            }
            for (const auto& contract : project.cppLibraryReferences()[reference].contracts)
            {
                if (contract.function != function.declaration.qualifiedName &&
                    contract.function != function.declaration.name)
                {
                    continue;
                }
                metadata_detail::CDependencyCatalog::Contract value{function.moduleName, "cpp-reference:" + digits,
                                                                    contract};
                const bool known = std::any_of(dependencies.contracts.begin(), dependencies.contracts.end(),
                                               [&](const auto& item)
                                               {
                                                   return item.moduleName == value.moduleName &&
                                                          item.referenceIdentity == value.referenceIdentity &&
                                                          item.contract.function == contract.function &&
                                                          item.contract.parameter == contract.parameter &&
                                                          item.contract.kind == contract.kind;
                                               });
                if (!known)
                {
                    dependencies.contracts.push_back(std::move(value));
                }
            }
        }
    }
    // EN: NSMeta X4-06. Members of a C++ record left out of the catalogue (not a byte value) are described by the
    //     producer's source session, not by the catalogue. / ES: Los miembros de un record C++ que no entra al
    //     catalogo (no es un valor de bytes) los describe la sesion de fuente del productor, no el catalogo.
    {
        std::set<std::string> catalogued;
        for (const auto& record : records)
        {
            catalogued.insert(record.identityKey);
        }
        const auto absent = [&](const std::string& owner)
        {
            return !catalogued.contains(owner);
        };
        std::erase_if(dependencies.staticMethods,
                      [&](const auto& item)
                      {
                          return absent(item.ownerIdentityKey);
                      });
        std::erase_if(dependencies.instanceMethods,
                      [&](const auto& item)
                      {
                          return absent(item.method.ownerIdentityKey);
                      });
        std::erase_if(dependencies.staticFields,
                      [&](const auto& item)
                      {
                          return absent(item.ownerIdentityKey);
                      });
        // The functions, globals and aliases of a source-session reference come from that session as well.
        // Las funciones, globales y alias de una referencia de sesion de fuente tambien vienen de esa sesion.
        std::set<std::pair<std::string, std::string>> sourceReferences;
        for (const auto& source : dependencies.macroSources)
        {
            if (std::find(source.macros.begin(), source.macros.end(), metadata_detail::cppSourceSessionMarker) !=
                source.macros.end())
            {
                sourceReferences.emplace(source.moduleName, source.referenceIdentity);
            }
        }
        const auto fromSource = [&](const std::string& module, const std::string& reference)
        {
            const auto end = reference.find('#');
            return sourceReferences.contains({module, reference.substr(0, end)});
        };
        // The enums a source session declares leave the catalogue too, named in its entry (V-05, T09 sysv enums).
        // Los enums que declara una sesion de fuente tambien salen del catalogo, nombrados en su entrada.
        for (auto& source : dependencies.macroSources)
        {
            if (std::find(source.macros.begin(), source.macros.end(), metadata_detail::cppSourceSessionMarker) ==
                    source.macros.end() ||
                !source.referenceIdentity.starts_with("cpp-reference:"))
            {
                continue;
            }
            const auto reference = static_cast<std::size_t>(std::stoull(source.referenceIdentity.substr(14)));
            std::set<std::string> usrs;
            for (std::size_t project = 0; project < graph->projects().size(); ++project)
            {
                if (graph->projects()[project].moduleName() != source.moduleName)
                {
                    continue;
                }
                for (const auto& group : compilation.cppProjectSessions())
                {
                    std::error_code ec;
                    if (!std::filesystem::equivalent(group.projectFile, graph->projects()[project].projectFile(), ec) ||
                        ec || reference >= group.sessions.size() || !group.sessions[reference])
                    {
                        continue;
                    }
                    if (const auto declared = group.sessions[reference]->enumsSnapshotShared())
                    {
                        for (const auto& value : *declared)
                        {
                            if (value.clangUsr)
                            {
                                usrs.insert(*value.clangUsr);
                            }
                        }
                    }
                }
            }
            for (const auto& value : enums)
            {
                if (value.declaration.clangUsr && usrs.contains(*value.declaration.clangUsr))
                {
                    source.macros.push_back("type:" + value.identityKey);
                }
            }
            std::sort(source.macros.begin(), source.macros.end());
            source.macros.erase(std::unique(source.macros.begin(), source.macros.end()), source.macros.end());
            std::erase_if(enums,
                          [&](const auto& value)
                          {
                              return value.declaration.clangUsr && usrs.contains(*value.declaration.clangUsr);
                          });
        }
        std::erase_if(dependencies.functions,
                      [&](const auto& item)
                      {
                          return fromSource(item.moduleName, item.referenceIdentity);
                      });
        std::erase_if(dependencies.globals,
                      [&](const auto& item)
                      {
                          return fromSource(item.moduleName, item.referenceIdentity);
                      });
        // An alias leaves the catalogue but keeps its name in the entry, for the published template surface.
        // Un alias sale del catalogo pero conserva su nombre en la entrada, para la superficie publicada.
        for (const auto& alias : dependencies.aliases)
        {
            if (!fromSource(alias.moduleName, alias.referenceIdentity))
            {
                continue;
            }
            const auto end = alias.referenceIdentity.find('#');
            for (auto& source : dependencies.macroSources)
            {
                if (source.moduleName != alias.moduleName ||
                    source.referenceIdentity != alias.referenceIdentity.substr(0, end))
                {
                    continue;
                }
                std::string dotted = alias.declaration.qualifiedName;
                for (std::size_t at = 0; (at = dotted.find("::", at)) != std::string::npos;)
                {
                    dotted.replace(at, 2, ".");
                }
                for (const auto& name : {alias.declaration.name, dotted})
                {
                    if (!name.empty())
                    {
                        source.macros.push_back("name:" + name);
                    }
                }
                std::sort(source.macros.begin(), source.macros.end());
                source.macros.erase(std::unique(source.macros.begin(), source.macros.end()), source.macros.end());
            }
        }
        std::erase_if(dependencies.aliases,
                      [&](const auto& item)
                      {
                          return fromSource(item.moduleName, item.referenceIdentity);
                      });
    }
    const bool hasEnumProvenance = std::any_of(enums.begin(), enums.end(),
                                               [](const auto& value)
                                               {
                                                   return value.declaration.sourceProvenance.has_value();
                                               });
    if (hasEnumProvenance)
    {
        return metadata_detail::encodeCTypeCatalogWithEnumProvenance(records, enums, dependencies, output, error);
    }
    const bool hasAnonymousCarriers = std::any_of(records.begin(), records.end(),
                                                  [](const auto& record)
                                                  {
                                                      return std::any_of(record.fields.begin(), record.fields.end(),
                                                                         [](const auto& field)
                                                                         {
                                                                             return field.isAnonymousCarrier;
                                                                         });
                                                  });
    if (hasAnonymousCarriers)
    {
        return metadata_detail::encodeCTypeCatalogWithAnonymousCarriers(records, enums, dependencies, output, error);
    }
    if (!dependencies.aliases.empty() || !dependencies.functions.empty() || !dependencies.globals.empty() ||
        !dependencies.enumerators.empty() || !dependencies.staticMethods.empty() ||
        !dependencies.instanceMethods.empty() || !dependencies.staticFields.empty() ||
        !dependencies.macroSources.empty() || !dependencies.contracts.empty())
    {
        return metadata_detail::encodeCTypeCatalogWithDependencies(records, enums, dependencies, output, error);
    }
    return metadata_detail::encodeCTypeCatalogWithProvenance(records, enums, output, error);
}

bool providePrecompiledCParserTypes(const frontend::ProjectCompilation& compilation,
                                    std::vector<frontend::CppImportedTypeDeclaration>& output, std::string& error)
{
    const auto* graph = compilation.projectGraph();
    if (!graph)
    {
        error = "C parser type selection requires a project graph";
        return false;
    }
    std::vector<frontend::CppImportedTypeDeclaration> restored;
    if (!metadata_detail::reconstructPrecompiledCImportedTypes(compilation.precompiledModules(), *graph,
                                                               "x86_64-pc-windows-msvc", restored, error))
    {
        return false;
    }
    output.insert(output.end(), std::make_move_iterator(restored.begin()), std::make_move_iterator(restored.end()));
    // EN: NSMeta X4-06. The records a source session describes are named for the parser by the live selection over
    //     that session (the precompiled project owns it).
    // ES: NSMeta X4-06. Los records que describe una sesion de fuente se nombran para el analizador con la seleccion
    //     en vivo sobre esa sesion (propia del proyecto precompilado).
    std::set<std::string> described;
    for (const auto& module : compilation.precompiledModules())
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums, dependencies,
                                                                error))
        {
            return false;
        }
        for (const auto& source : dependencies.macroSources)
        {
            if (std::find(source.macros.begin(), source.macros.end(), metadata_detail::cppSourceSessionMarker) !=
                source.macros.end())
            {
                for (const auto& name : source.macros)
                {
                    if (name.starts_with("type:"))
                    {
                        described.insert(name.substr(5));
                    }
                }
            }
        }
    }
    if (described.empty() || compilation.cppProjectSessions().empty())
    {
        return true;
    }
    // The parser needs the names only; the selection after parsing gives these records their full import.
    // El analizador solo necesita los nombres; la seleccion posterior da a estos records su importacion completa.
    auto inventory = collectCppSemanticRecords(*graph, compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<CppSemanticRecordFailure>(&inventory))
    {
        error = failure->message;
        return false;
    }
    for (const auto& entry : std::get<std::vector<CppSemanticRecordEntry>>(inventory))
    {
        if (!entry.identity || !described.contains(entry.identity->key()) ||
            std::any_of(output.begin(), output.end(),
                        [&](const auto& item)
                        {
                            return item.identity == *entry.identity;
                        }))
        {
            continue;
        }
        frontend::CppImportedTypeDeclaration type{*entry.identity, frontend::NamedTypeDeclarationKind::Struct,
                                                  frontend::NamedTypeAccessibility::Public, entry.projectOrdinal,
                                                  entry.projectFile.string()};
        type.clangUsr = entry.declaration.clangUsr;
        type.origin = frontend::CppImportedTypeOrigin::CppRecord;
        output.push_back(std::move(type));
    }
    return true;
}

bool selectCppTypesWithPrecompiledCatalogs(const frontend::ProjectCompilation& compilation,
                                           std::vector<frontend::CppImportedTypeDeclaration>& output,
                                           std::string& error)
{
    const auto* graph = compilation.projectGraph();
    if (!graph)
    {
        error = "C type selection requires a project graph";
        return false;
    }
    std::vector<frontend::CppImportedTypeDeclaration> selected = output;
    if (!compilation.cppProjectSessions().empty() &&
        !selectExperimentalCppRecordTypesForCompilation(compilation, selected, error))
    {
        return false;
    }
    std::vector<frontend::CppImportedTypeDeclaration> precompiled;
    if (!metadata_detail::reconstructPrecompiledCImportedTypes(compilation.precompiledModules(), *graph,
                                                               "x86_64-pc-windows-msvc", precompiled, error))
    {
        return false;
    }
    std::set<std::string> identities;
    for (const auto& type : selected)
    {
        if (!identities.insert(type.identity.key()).second)
        {
            error = "duplicate selected C/C++ type: " + type.identity.key();
            return false;
        }
    }
    for (auto& type : precompiled)
    {
        if (!identities.insert(type.identity.key()).second)
        {
            error = "live and precompiled C/C++ type identity requires reconciliation: " + type.identity.key();
            return false;
        }
        selected.push_back(std::move(type));
    }
    output = std::move(selected);
    error.clear();
    return true;
}

bool reconstructCImportedFields(std::span<const CppCRecordSnapshot> records, std::size_t projectOrdinal,
                                std::string_view moduleName, std::string_view targetTriple,
                                const frontend::ProjectNameLookup& lookup,
                                std::vector<frontend::CppImportedInstanceField>& output, std::string& error)
{
    std::vector<frontend::CppImportedInstanceField> result;
    for (const auto& snapshot : records)
    {
        const auto ordinal = lookup.typeOrdinalForIdentity(snapshot.identityKey);
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        const auto expectedOrigin = snapshot.cppValueObservation            ? frontend::CppImportedTypeOrigin::CppRecord
                                    : snapshot.kind == CppRecordKind::Union ? frontend::CppImportedTypeOrigin::CUnion
                                                                            : frontend::CppImportedTypeOrigin::CStruct;
        if ((snapshot.kind != CppRecordKind::Struct && snapshot.kind != CppRecordKind::Union &&
             !(snapshot.kind == CppRecordKind::Class && snapshot.cppValueObservation)) ||
            snapshot.moduleName != moduleName || snapshot.targetTriple != targetTriple || !imported ||
            imported->projectOrdinal != projectOrdinal || imported->origin != expectedOrigin ||
            imported->targetTriple != snapshot.targetTriple || imported->clangUsr != snapshot.clangUsr ||
            imported->isIncomplete != !snapshot.complete ||
            (snapshot.cppValueObservation && (!ordinal || !lookup.cppTrivialValueEligible(*ordinal))))
        {
            error = "C record is not installed with matching identity";
            return false;
        }
        if (!snapshot.complete)
        {
            continue;
        }
        const auto& layout = snapshot.valueLayoutUsable ? imported->objectLayout : imported->memberAccessLayout;
        if (!snapshot.sizeBits || !snapshot.alignmentBits || !layout || *snapshot.sizeBits % 8 ||
            *snapshot.alignmentBits % 8 || layout->sizeBytes != *snapshot.sizeBits / 8 ||
            layout->alignmentBytes != *snapshot.alignmentBits / 8)
        {
            error = "C record is not installed with matching layout";
            return false;
        }
        CppRecordDeclaration record;
        record.name = snapshot.name;
        record.namespaceSegments = snapshot.namespaceSegments;
        record.containingRecords = snapshot.containingRecords;
        record.kind = snapshot.kind;
        record.complete = true;
        record.isCxx = snapshot.cppValueObservation.has_value();
        // T19-004: Clang's triviality, which decides a C++ union's members. / La trivialidad de Clang, que decide
        //     los miembros de una union C++.
        if (snapshot.cppValueObservation)
        {
            record.valueTraits = snapshot.cppValueObservation->traits;
        }
        record.sizeBits = snapshot.sizeBits;
        record.alignmentBits = snapshot.alignmentBits;
        record.fields = snapshot.fields;
        for (std::size_t i = 0; i < record.fields.size(); ++i)
        {
            if (record.fields[i].name.empty() && record.fields[i].bitWidth)
            {
                continue;
            }
            const auto field =
                projectCppSemanticInstanceField(record, i, projectOrdinal, moduleName, targetTriple, &lookup);
            // Live C++ import leaves unsupported fields inaccessible while retaining the
            // verified complete layout for value copies; reconstruction must do the same.
            if (!field && record.isCxx &&
                (record.fields[i].type.kind == CppTypeKind::Unsupported ||
                 record.fields[i].type.kind == CppTypeKind::FixedVector))
            {
                continue;
            }
            // EN: Item 1.4 (CS 13). A C field without a NativeSharp mapping is left out, as the live import does; a
            //     use of it reports why. The layout of the record stays the verified one.
            // ES: Item 1.4 (CS 13). Un campo C sin proyeccion NativeSharp se omite, como en la importacion en vivo;
            //     su uso informa el motivo. El layout del record sigue siendo el verificado.
            if (!field && !record.fields[i].name.empty() && !record.fields[i].isAnonymousCarrier)
            {
                frontend::CppImportedInstanceField omitted{
                    projectOrdinal, snapshot.identityKey, record.fields[i].name, std::string{}, 0, false, false};
                omitted.notImportedReason = "C/C++ field '" + record.fields[i].name + "' of type '" +
                                            record.fields[i].type.spelling +
                                            "' was not imported: NativeSharp has no mapping for that field type";
                result.push_back(std::move(omitted));
                continue;
            }
            if (!field || field->ownerIdentityKey != snapshot.identityKey)
            {
                error = "C record field cannot be reconstructed: " + snapshot.identityKey + "." + record.fields[i].name;
                return false;
            }
            auto projected = toCppImportedInstanceField(*field);
            projected.isAnonymousCarrier = record.fields[i].isAnonymousCarrier;
            projected.microsoftVolatileSemantics = snapshot.microsoftVolatileSemantics;
            result.push_back(std::move(projected));
        }
    }
    output = std::move(result);
    error.clear();
    return true;
}

bool reconstructCEnumConstants(std::span<const CppCEnumSnapshot> enums, std::size_t projectOrdinal,
                               std::string_view moduleName, std::string_view targetTriple,
                               const frontend::ProjectNameLookup& lookup,
                               std::vector<frontend::NamespaceStateSymbol>& output, std::string& error)
{
    std::vector<frontend::NamespaceStateSymbol> result;
    std::set<std::pair<std::string, std::string>> names;
    for (const auto& snapshot : enums)
    {
        const auto ordinal = lookup.typeOrdinalForIdentity(snapshot.identityKey);
        const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
        if (snapshot.targetTriple != targetTriple || !imported || imported->projectOrdinal != projectOrdinal ||
            imported->origin != (snapshot.declaration.isCxx ? frontend::CppImportedTypeOrigin::CppEnum
                                                            : frontend::CppImportedTypeOrigin::CEnum) ||
            imported->targetTriple != snapshot.targetTriple || imported->clangUsr != snapshot.declaration.clangUsr)
        {
            error = "C enum is not installed with matching identity";
            return false;
        }
        if (snapshot.declaration.isCxx && snapshot.declaration.scoped)
        {
            continue;
        }
        CppSemanticEnumEntry entry{{}, 0, projectOrdinal, snapshot.targetTriple, snapshot.declaration};
        std::string enumNamespace;
        for (const auto& segment : imported->identity.namespaceSegments())
        {
            if (!enumNamespace.empty())
            {
                enumNamespace += '.';
            }
            enumNamespace += segment;
        }
        for (std::size_t i = 0; i < entry.declaration.enumerators.size(); ++i)
        {
            auto projected = snapshot.declaration.isCxx ? projectCppCxxEnumConstant(entry, i, moduleName)
                                                        : projectCppEnumConstant(entry, i);
            if (const auto* failure = std::get_if<CppSemanticEnumConstantFailure>(&projected))
            {
                error = failure->message;
                return false;
            }
            const auto& value = std::get<CppSemanticEnumConstant>(projected);
            if (!names.emplace(enumNamespace, value.name).second)
            {
                error = "conflicting C enumerator name: " + value.name;
                return false;
            }
            frontend::NamespaceStateSymbol state;
            state.projectOrdinal = projectOrdinal;
            state.moduleName = std::string(moduleName);
            state.namespaceName = enumNamespace;
            state.name = value.name;
            state.accessibility = frontend::NamespaceFunctionAccessibility::Public;
            state.isConst = true;
            state.isCppEnumConstant = true;
            state.cppClangUsr = value.clangUsr;
            state.declaredTypeKey = value.typeKey;
            state.initializerKind = frontend::NamespaceStateInitializerKind::Integer;
            state.integerValue = value.bits;
            state.identityKey = "state:" + state.moduleName + "::" + enumNamespace + "." + state.name;
            state.storageName = "__nsc_cenum_" + std::to_string(state.moduleName.size()) + "_" + state.moduleName +
                                "_" + std::to_string(state.name.size()) + "_" + state.name;
            if (!enumNamespace.empty())
            {
                state.storageName += "_ns_" + compilation::symbolFragmentForIdentityKey(enumNamespace);
            }
            result.push_back(std::move(state));
        }
    }
    output = std::move(result);
    error.clear();
    return true;
}

bool reconstructPrecompiledCMembers(std::span<const frontend::PrecompiledSyntaxModule> modules,
                                    const compilation::ProjectGraph& graph, std::string_view targetTriple,
                                    const frontend::ProjectNameLookup& lookup,
                                    std::vector<frontend::CppImportedInstanceField>& fields,
                                    std::vector<frontend::NamespaceStateSymbol>& constants, std::string& error)
{
    std::vector<frontend::CppImportedTypeDeclaration> checkedTypes;
    if (!metadata_detail::reconstructPrecompiledCImportedTypes(modules, graph, targetTriple, checkedTypes, error))
    {
        return false;
    }
    std::vector<frontend::CppImportedInstanceField> resultFields;
    std::vector<frontend::NamespaceStateSymbol> resultConstants;
    std::set<std::string> seenTypes;
    std::set<std::tuple<std::size_t, std::string, std::string>> seenConstants;
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
        if (!metadata_detail::decodeCTypeCatalogByContent(module.cppCTypeCatalog, records, enums, error))
        {
            return false;
        }
        for (const auto& record : records)
        {
            // EN: T08-D26: the fields and enumerators of a reconciled producer type are those of its canonical type.
            // ES: T08-D26: los campos y enumeradores de un tipo conciliado son los de su tipo canonico.
            if (lookup.isReconciledCppTypeIdentity(record.identityKey))
            {
                continue;
            }
            if (!seenTypes.insert(record.identityKey).second)
            {
                continue;
            }
            const auto ordinal = lookup.typeOrdinalForIdentity(record.identityKey);
            const auto* owner = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            if (!owner)
            {
                error = "precompiled C record is missing from name lookup";
                return false;
            }
            std::vector<frontend::CppImportedInstanceField> one;
            if (!reconstructCImportedFields(std::span(&record, 1), owner->projectOrdinal, owner->identity.moduleName(),
                                            targetTriple, lookup, one, error))
            {
                return false;
            }
            resultFields.insert(resultFields.end(), std::make_move_iterator(one.begin()),
                                std::make_move_iterator(one.end()));
        }
        for (const auto& enumeration : enums)
        {
            if (lookup.isReconciledCppTypeIdentity(enumeration.identityKey))
            {
                continue;
            }
            if (!seenTypes.insert(enumeration.identityKey).second)
            {
                continue;
            }
            const auto ordinal = lookup.typeOrdinalForIdentity(enumeration.identityKey);
            const auto* owner = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            // EN: C3-03. An enum over a 128-bit integer has no NativeSharp type; its enumerators belong to the project
            //     named by the module of its identity.
            // ES: C3-03. Un enum sobre un entero de 128 bits no tiene tipo NativeSharp; sus enumeradores pertenecen al
            //     proyecto que nombra el modulo de su identidad.
            //     They come as macro values (`#define E E`) evaluated by the consumer's macro session.
            //     / Llegan como valores de macro evaluados por la sesion de macros del consumidor.
            if (!owner && enumeration.declaration.sizeBits && *enumeration.declaration.sizeBits > 64U)
            {
                continue;
            }
            if (!owner)
            {
                error = "precompiled C enum is missing from name lookup";
                return false;
            }
            std::vector<frontend::NamespaceStateSymbol> one;
            if (!reconstructCEnumConstants(std::span(&enumeration, 1), owner->projectOrdinal,
                                           owner->identity.moduleName(), targetTriple, lookup, one, error))
            {
                return false;
            }
            for (auto& constant : one)
            {
                if (!seenConstants.emplace(constant.projectOrdinal, constant.namespaceName, constant.name).second)
                {
                    error = "precompiled C enumerators have conflicting names: " + constant.name;
                    return false;
                }
                resultConstants.push_back(std::move(constant));
            }
        }
    }
    fields = std::move(resultFields);
    constants = std::move(resultConstants);
    error.clear();
    return true;
}

bool provideCppFieldsWithPrecompiledCatalogs(const compilation::ProjectGraph& graph,
                                             std::span<const CppProjectSessions> projects,
                                             std::span<const frontend::PrecompiledSyntaxModule> modules,
                                             const frontend::ProjectNameLookup& lookup,
                                             std::vector<frontend::CppImportedInstanceField>& output,
                                             std::string& error)
{
    std::vector<frontend::CppImportedInstanceField> live, restored;
    std::vector<frontend::NamespaceStateSymbol> constants;
    if (!provideExperimentalCppInstanceFields(graph, projects, lookup, live, error) ||
        !reconstructPrecompiledCMembers(modules, graph, "x86_64-pc-windows-msvc", lookup, restored, constants, error))
    {
        return false;
    }
    std::set<std::pair<std::string, std::string>> names;
    std::erase_if(live,
                  [](const auto& field)
                  {
                      return field.notImportedReason.has_value();
                  });
    for (const auto& field : live)
    {
        if (!names.emplace(field.ownerIdentityKey, field.name).second)
        {
            error = "duplicate live C/C++ field: " + field.ownerIdentityKey + "." + field.name;
            return false;
        }
    }
    for (auto& field : restored)
    {
        if (!names.emplace(field.ownerIdentityKey, field.name).second)
        {
            error = "live and precompiled C field require reconciliation: " + field.ownerIdentityKey + "." + field.name;
            return false;
        }
        live.push_back(std::move(field));
    }
    output = std::move(live);
    error.clear();
    return true;
}

bool provideCppStaticFieldsWithPrecompiledCatalogs(const compilation::ProjectGraph& graph,
                                                   std::span<const CppProjectSessions> projects,
                                                   std::span<const frontend::PrecompiledSyntaxModule> modules,
                                                   const frontend::ProjectNameLookup& lookup,
                                                   std::vector<frontend::CppImportedStaticField>& output,
                                                   std::string& error)
{
    std::vector<frontend::CppImportedStaticField> live;
    if (!projects.empty() && !provideExperimentalCppStaticFields(graph, projects, lookup, live, error))
    {
        return false;
    }
    std::map<std::string, std::size_t> owners;
    std::set<std::string> ambiguous;
    for (std::size_t i = 0; i < graph.projects().size(); ++i)
    {
        if (!owners.emplace(graph.projects()[i].moduleName(), i).second)
        {
            ambiguous.insert(graph.projects()[i].moduleName());
        }
    }
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums, dependencies,
                                                                error))
        {
            return false;
        }
        for (const auto& dependency : dependencies.staticFields)
        {
            const auto owner = owners.find(dependency.moduleName);
            if (owner == owners.end() || ambiguous.contains(dependency.moduleName))
            {
                error = "precompiled C++ static field owner is missing or ambiguous: " + dependency.moduleName;
                return false;
            }
            // EN: The owner as the producer's Clang declared it, with only this field; the projection is the live one.
            // ES: El propietario como lo declaro el Clang del productor, solo con este campo; la proyeccion es la viva.
            CppRecordDeclaration declaration;
            declaration.name = dependency.ownerName;
            declaration.namespaceSegments = dependency.ownerNamespaces;
            declaration.containingRecords = dependency.ownerContainingRecords;
            declaration.clangUsr = dependency.ownerClangUsr;
            declaration.isCxx = true;
            declaration.complete = true;
            declaration.staticFields.push_back(dependency.field);
            const auto identity = projectCppRecordIdentity(declaration, dependency.moduleName);
            const auto ordinal = identity ? lookup.typeOrdinalForIdentity(identity->key()) : std::nullopt;
            const auto* imported = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
            if (!identity || identity->key() != dependency.ownerIdentityKey || !imported ||
                imported->origin != frontend::CppImportedTypeOrigin::CppRecord ||
                imported->projectOrdinal != owner->second || imported->clangUsr != dependency.ownerClangUsr)
            {
                error = "precompiled C++ static field owner is not installed: " + dependency.ownerIdentityKey;
                return false;
            }
            auto projected = projectCppSemanticStaticField(declaration, 0, owner->second, dependency.moduleName,
                                                           "x86_64-pc-windows-msvc", &lookup);
            if (!projected)
            {
                error = "precompiled C++ static field cannot be projected: " + dependency.field.name;
                return false;
            }
            auto field = toCppImportedStaticField(*projected);
            const auto existing =
                std::find_if(live.begin(), live.end(),
                             [&](const auto& other)
                             {
                                 return other.ownerIdentityKey == field.ownerIdentityKey && other.name == field.name;
                             });
            if (existing != live.end())
            {
                if (existing->externalSymbol != field.externalSymbol || existing->typeKey != field.typeKey ||
                    existing->dllImport != field.dllImport || existing->threadLocal != field.threadLocal)
                {
                    error = "conflicting precompiled C++ static field: " + field.name;
                    return false;
                }
                continue;
            }
            // EN: The consumer's own header may import the same record under its module: the storage is shared
            //     only when both owners carry the same Clang USR.
            // ES: El encabezado del consumidor puede importar el mismo record en su modulo: el almacenamiento se
            //     comparte solo si ambos propietarios tienen el mismo USR de Clang.
            for (auto& other : live)
            {
                if (other.externalSymbol != field.externalSymbol)
                {
                    continue;
                }
                const auto otherOrdinal = lookup.typeOrdinalForIdentity(other.ownerIdentityKey);
                const auto* otherOwner = otherOrdinal ? lookup.cppImportedType(*otherOrdinal) : nullptr;
                if (!otherOwner || otherOwner->clangUsr != dependency.ownerClangUsr)
                {
                    error = "precompiled C++ static field symbol belongs to another record: " + field.name;
                    return false;
                }
                other.sharedExternalSymbolVerified = true;
                field.sharedExternalSymbolVerified = true;
            }
            live.push_back(std::move(field));
        }
    }
    output = std::move(live);
    error.clear();
    return true;
}

bool provideCppValuesWithPrecompiledCatalogs(const compilation::ProjectGraph& graph,
                                             std::span<const CppProjectSessions> projects,
                                             std::span<const frontend::PrecompiledSyntaxModule> modules,
                                             const frontend::ProjectNameLookup& lookup,
                                             std::span<const frontend::CppFunctionDemand> demands,
                                             std::vector<frontend::NamespaceStateSymbol>& output, std::string& error)
{
    std::vector<frontend::NamespaceStateSymbol> live, constants;
    std::vector<frontend::CppImportedInstanceField> fields;
    if (!provideCppSemanticValuesWithLookup(graph, projects, lookup, demands, live, error) ||
        !reconstructPrecompiledCMembers(modules, graph, "x86_64-pc-windows-msvc", lookup, fields, constants, error))
    {
        return false;
    }
    const auto liveCount = live.size();
    using Key = std::tuple<std::size_t, std::string, std::string>;
    std::map<Key, std::size_t> names;
    for (std::size_t i = 0; i < live.size(); ++i)
    {
        if (!names.emplace(Key{live[i].projectOrdinal, live[i].namespaceName, live[i].name}, i).second)
        {
            error = "duplicate live C/C++ value: " + live[i].name;
            return false;
        }
    }
    std::map<std::string, std::size_t> owners;
    std::map<std::tuple<std::size_t, std::string, std::string>, std::pair<std::string, std::string>> enumeratorSources;
    std::set<std::string> ambiguous;
    for (std::size_t i = 0; i < graph.projects().size(); ++i)
    {
        if (!owners.emplace(graph.projects()[i].moduleName(), i).second)
        {
            ambiguous.insert(graph.projects()[i].moduleName());
        }
    }
    for (const auto& module : modules)
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
        metadata_detail::CDependencyCatalog dependencies;
        if (!metadata_detail::decodeCTypeCatalogAndDependencies(module.cppCTypeCatalog, records, enums, dependencies,
                                                                error))
        {
            return false;
        }
        for (const auto& global : dependencies.globals)
        {
            const auto owner = owners.find(global.moduleName);
            if (owner == owners.end() || ambiguous.contains(global.moduleName))
            {
                error = "precompiled C global owner is missing or ambiguous: " + global.moduleName;
                return false;
            }
            // EN: T19-036. A C++ global is demanded in the NativeSharp namespace of its qualified name.
            // ES: T19-036. Una global C++ se demanda en el namespace NativeSharp de su nombre calificado.
            std::string globalNamespace;
            if (global.cppLanguage)
            {
                const auto& qualified = global.declaration.qualifiedName;
                const std::string suffix = "::" + global.declaration.name;
                if (qualified != global.declaration.name &&
                    (qualified.size() <= suffix.size() || !qualified.ends_with(suffix)))
                {
                    error = "precompiled C++ global has an invalid qualified name: " + qualified;
                    return false;
                }
                const std::string prefix = qualified == global.declaration.name
                                               ? std::string()
                                               : qualified.substr(0, qualified.size() - suffix.size());
                for (std::size_t i = 0; i < prefix.size(); ++i)
                {
                    if (prefix[i] == ':' && i + 1 < prefix.size() && prefix[i + 1] == ':')
                    {
                        globalNamespace.push_back('.');
                        ++i;
                    }
                    else
                    {
                        globalNamespace.push_back(prefix[i]);
                    }
                }
            }
            else if (global.declaration.qualifiedName != global.declaration.name)
            {
                continue;
            }
            const bool demanded =
                std::any_of(demands.begin(), demands.end(),
                            [&](const auto& demand)
                            {
                                return demand.lookupName == global.declaration.name &&
                                       std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(),
                                                 owner->second) != demand.visibleProjects.end() &&
                                       std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(),
                                                 globalNamespace) != demand.lookupNamespaces.end();
                            });
            if (!demanded)
            {
                continue;
            }
            auto projected = projectCppPrecompiledCGlobal(global, owner->second, global.moduleName,
                                                          "x86_64-pc-windows-msvc", lookup);
            if (const auto* failure = std::get_if<CppSemanticGlobalFailure>(&projected))
            {
                // Keep the producer's unimportable declaration as a state that body analysis reports when it is
                // used, exactly like a live one: it can no longer be joined in silence with another declaration.
                // Se conserva la declaración no importable del productor como un estado que el análisis del cuerpo
                // informa al usarse, igual que uno vivo: ya no puede unirse en silencio con otra declaración.
                frontend::NamespaceStateSymbol state;
                state.projectOrdinal = owner->second;
                state.moduleName = global.moduleName;
                state.namespaceName = globalNamespace;
                state.name = global.declaration.name;
                state.accessibility = frontend::NamespaceFunctionAccessibility::Public;
                state.isCppExternal = true;
                state.declaredTypeKey = "builtin:int"; // Never emitted; body analysis reports the reason.
                state.cppClangUsr = global.declaration.clangUsr;
                state.cppImportError = failure->message;
                const Key key{state.projectOrdinal, state.namespaceName, state.name};
                if (names.contains(key))
                {
                    continue;
                }
                names.emplace(key, live.size());
                live.push_back(std::move(state));
                continue;
            }
            const auto& value = std::get<CppSemanticGlobal>(projected);
            frontend::NamespaceStateSymbol state;
            state.projectOrdinal = owner->second;
            state.moduleName = value.moduleName;
            state.namespaceName = value.namespaceName;
            state.name = value.name;
            state.accessibility = global.declaration.externalLinkage
                                      ? frontend::NamespaceFunctionAccessibility::Public
                                      : frontend::NamespaceFunctionAccessibility::Internal;
            state.isCppExternal = true;
            state.cppCGlobal = !global.cppLanguage;
            state.declaredTypeKey = value.typeKey;
            state.storageName = value.externalSymbol;
            state.isVolatile = value.isVolatile;
            state.isCppReadonly = value.isConst;
            state.cppPointerPointeeReadonly = value.pointerPointeeReadonly;
            state.cppPointerPointeeVolatile = value.pointerPointeeVolatile;
            state.cppPointerLevelQualifiers = value.pointerLevelQualifiers;
            state.cppMicrosoftVolatileSemantics = value.microsoftVolatileSemantics;
            state.cppStorageSizeBits = value.storageSizeBits;
            state.cppDeclarationAlignmentBits = value.declarationAlignmentBits;
            state.cppClangUsr = value.clangUsr;
            state.cppDllImport = value.dllImport;
            state.cppThreadLocal = value.threadLocal;
            state.cppTlsOnDemand = value.tlsOnDemand;
            state.cppReferenceStorage = value.referenceStorage;
            state.cppAtomicStorage = value.atomicStorage;
            state.cppPointerPointeeAtomic = value.pointerPointeeAtomic;
            state.cppMacroAccessor = value.macroAccessor;
            state.cppMacroValue = value.macroValue;
            state.cppCInternalLinkage = !global.declaration.externalLinkage;
            state.cppCanonicalCType = value.canonicalCppType;
            const auto tlsDllMarker = global.referenceIdentity.rfind("#tls-dll:");
            if (tlsDllMarker != std::string::npos)
            {
                state.cppTlsRuntimeIdentity = global.referenceIdentity.substr(tlsDllMarker + 9);
            }
            const Key key{state.projectOrdinal, state.namespaceName, state.name};
            const auto existing = names.find(key);
            if (existing != names.end())
            {
                const auto& other = live[existing->second];
                if (other.cppCGlobal != state.cppCGlobal || other.storageName != state.storageName ||
                    other.declaredTypeKey != state.declaredTypeKey || other.cppClangUsr != state.cppClangUsr ||
                    other.isVolatile != state.isVolatile || other.cppThreadLocal != state.cppThreadLocal ||
                    other.cppTlsOnDemand != state.cppTlsOnDemand ||
                    other.cppReferenceStorage != state.cppReferenceStorage ||
                    other.cppAtomicStorage != state.cppAtomicStorage || other.cppDllImport != state.cppDllImport ||
                    other.cppPointerPointeeAtomic != state.cppPointerPointeeAtomic)
                {
                    error = "conflicting precompiled C global: " + state.name;
                    return false;
                }
                continue;
            }
            names.emplace(key, live.size());
            live.push_back(std::move(state));
        }
        for (const auto& enumerator : dependencies.enumerators)
        {
            const auto owner = owners.find(enumerator.moduleName);
            if (owner == owners.end() || ambiguous.contains(enumerator.moduleName))
            {
                error = "precompiled C enumerator owner is missing or ambiguous: " + enumerator.moduleName;
                return false;
            }
            const auto marker = enumerator.referenceIdentity.rfind("#sha256:");
            const auto pathMarker = marker == std::string::npos ? std::string::npos : marker + 8 + 64;
            if (pathMarker != std::string::npos && pathMarker + 6 < enumerator.referenceIdentity.size() &&
                enumerator.referenceIdentity.compare(pathMarker, 6, "#path:") == 0)
            {
                enumeratorSources[{owner->second, enumerator.name, enumerator.clangUsr}] = {
                    enumerator.referenceIdentity.substr(marker + 8, 64),
                    enumerator.referenceIdentity.substr(pathMarker + 6)};
            }
            frontend::NamespaceStateSymbol state;
            state.projectOrdinal = owner->second;
            state.moduleName = enumerator.moduleName;
            state.name = enumerator.name;
            // T19-005: a C++ enumerator keeps its namespace. / Un enumerador C++ conserva su namespace.
            state.namespaceName = enumerator.cppNamespace;
            state.accessibility = frontend::NamespaceFunctionAccessibility::Public;
            state.isConst = true;
            state.isCppEnumConstant = true;
            state.cppClangUsr = enumerator.clangUsr;
            state.declaredTypeKey = enumerator.typeKey;
            state.initializerKind = frontend::NamespaceStateInitializerKind::Integer;
            state.integerValue = enumerator.bits;
            state.identityKey = "state:" + state.moduleName + "::" + state.namespaceName + "." + state.name;
            state.storageName = "__nsc_cenum_" + std::to_string(state.moduleName.size()) + "_" + state.moduleName +
                                "_" + std::to_string(state.name.size()) + "_" + state.name;
            if (!state.namespaceName.empty())
            {
                state.storageName += "_ns_" + compilation::symbolFragmentForIdentityKey(state.namespaceName);
            }
            constants.push_back(std::move(state));
        }
    }
    for (std::size_t index = liveCount; index < live.size(); ++index)
    {
        live[index].cppFromPrecompiledCatalog = true;
    }
    for (auto& constant : constants)
    {
        constant.cppFromPrecompiledCatalog = true;
        const bool demanded =
            std::any_of(demands.begin(), demands.end(),
                        [&](const auto& demand)
                        {
                            return demand.lookupName == constant.name &&
                                   std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(),
                                             constant.projectOrdinal) != demand.visibleProjects.end() &&
                                   std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(),
                                             constant.namespaceName) != demand.lookupNamespaces.end();
                        });
        if (!demanded)
        {
            continue;
        }
        const Key key{constant.projectOrdinal, constant.namespaceName, constant.name};
        const auto found = names.find(key);
        if (found == names.end())
        {
            names.emplace(key, live.size());
            live.push_back(std::move(constant));
        }
        else
        {
            auto& candidate = live[found->second];
            candidate.isCppExternal = true;
            candidate.isCppEnumConstant = false;
            candidate.isConst = false;
            candidate.storageName.clear();
            candidate.cppImportError = "precompiled C enumerator conflicts with another imported value";
        }
    }
    if (liveCount && live.size() > liveCount)
    {
        auto observed = collectCppSemanticEnums(graph, projects);
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&observed))
        {
            error = failure->message;
            return false;
        }
        const auto& enums = std::get<std::vector<CppSemanticEnumEntry>>(observed);
        for (std::size_t index = 0; index < liveCount; ++index)
        {
            auto& item = live[index];
            if (!item.isCppEnumConstant || !item.cppClangUsr || item.cppClangUsr->empty() ||
                item.projectOrdinal >= graph.projects().size())
            {
                continue;
            }
            std::set<std::string> candidates;
            for (const auto& enumeration : enums)
            {
                if (enumeration.projectOrdinal != item.projectOrdinal || enumeration.declaration.isCxx)
                {
                    continue;
                }
                if (enumeration.declaration.name.empty())
                {
                    for (const auto& value : enumeration.declaration.enumerators)
                    {
                        if (value.name != item.name || value.clangUsr != item.cppClangUsr)
                        {
                            continue;
                        }
                        const auto digest = cEnumeratorSourceDigest(value.location);
                        if (digest.empty())
                        {
                            continue;
                        }
                        for (std::size_t target = liveCount; target < live.size(); ++target)
                        {
                            const auto& other = live[target];
                            const auto source =
                                enumeratorSources.find({other.projectOrdinal, other.name, *item.cppClangUsr});
                            std::error_code sourceError;
                            const bool sameFile =
                                source != enumeratorSources.end() && value.location &&
                                std::filesystem::equivalent(value.location->file, source->second.second, sourceError) &&
                                !sourceError;
                            if (sameFile && source->second.first == digest && other.isCppEnumConstant &&
                                other.cppClangUsr == item.cppClangUsr && other.name == item.name &&
                                other.declaredTypeKey == item.declaredTypeKey &&
                                other.integerValue == item.integerValue && other.cppImportError.empty() &&
                                item.cppImportError.empty())
                            {
                                candidates.insert(other.identityKey);
                            }
                        }
                    }
                    continue;
                }
                const bool hasValue =
                    std::any_of(enumeration.declaration.enumerators.begin(), enumeration.declaration.enumerators.end(),
                                [&](const auto& value)
                                {
                                    return value.name == item.name && value.clangUsr == item.cppClangUsr;
                                });
                if (!hasValue)
                {
                    continue;
                }
                const compilation::TypeIdentity enumIdentity(graph.projects()[item.projectOrdinal].moduleName(), {}, {},
                                                             enumeration.declaration.name);
                if (!lookup.isReconciledCppTypeIdentity(enumIdentity.key()))
                {
                    continue;
                }
                const auto ordinal = lookup.typeOrdinalForIdentity(enumIdentity.key());
                const auto* canonical = ordinal ? lookup.cppImportedType(*ordinal) : nullptr;
                if (!canonical || canonical->origin != frontend::CppImportedTypeOrigin::CEnum)
                {
                    continue;
                }
                for (std::size_t target = liveCount; target < live.size(); ++target)
                {
                    const auto& other = live[target];
                    if (other.projectOrdinal == canonical->projectOrdinal && other.isCppEnumConstant &&
                        other.cppClangUsr == item.cppClangUsr && other.name == item.name &&
                        other.namespaceName == item.namespaceName && other.declaredTypeKey == item.declaredTypeKey &&
                        other.initializerKind == item.initializerKind && other.integerValue == item.integerValue &&
                        other.cppImportError.empty() && item.cppImportError.empty())
                    {
                        candidates.insert(other.identityKey);
                    }
                }
            }
            if (candidates.size() == 1)
            {
                item.cppReconciledStateKey = *candidates.begin();
            }
        }
    }
    output = std::move(live);
    error.clear();
    return true;
}

CppRecordRefinementResult refineCppRecordGroupsForPointerTransport(std::span<const CppSemanticRecordEntry> inventory,
                                                                   const CppRecordGroups& groups,
                                                                   std::span<const CppProjectSessions> projects,
                                                                   std::span<const std::size_t> groupFilter)
{
    auto compared = compareCppRecordDefinitions(inventory, groups, projects, groupFilter);
    if (const auto* failure = std::get_if<CppRecordStructuralComparisonFailure>(&compared))
    {
        return *failure;
    }
    auto result = groups;
    CanonicalPathCache pathCache;
    std::vector<std::size_t> targetIndices;
    if (groupFilter.empty())
    {
        targetIndices.resize(result.groups.size());
        std::iota(targetIndices.begin(), targetIndices.end(), std::size_t{0});
    }
    else
    {
        targetIndices.assign(groupFilter.begin(), groupFilter.end());
        std::sort(targetIndices.begin(), targetIndices.end());
        targetIndices.erase(std::unique(targetIndices.begin(), targetIndices.end()), targetIndices.end());
    }
    for (const auto& item : std::get<std::vector<CppRecordStructuralComparison>>(compared))
    {
        auto& group = result.groups[item.groupIndex];
        if (group.status != CppRecordGroupStatus::MultipleDefinitionsUnverified ||
            item.verdict != CppRecordStructuralVerdict::Equivalent)
        {
            continue;
        }
        const CppRecordDeclaration* first = nullptr;
        const CppRecordDeclaration* firstC = nullptr;
        const CppRecordDeclaration* firstCxx = nullptr;
        bool consistent = true;
        for (const auto index : group.inventoryIndices)
        {
            const auto& record = inventory[index].declaration;
            if (!record.complete)
            {
                continue;
            }
            if (!record.odrHash || !record.sizeBits || !record.alignmentBits)
            {
                consistent = false;
                break;
            }
            auto& sameLanguage = record.isCxx ? firstCxx : firstC;
            if ((first && (record.sizeBits != first->sizeBits || record.alignmentBits != first->alignmentBits)) ||
                (sameLanguage && record.odrHash != sameLanguage->odrHash))
            {
                consistent = false;
                break;
            }
            if (!first)
            {
                first = &record;
            }
            if (!sameLanguage)
            {
                sameLanguage = &record;
            }
        }
        if (consistent && first)
        {
            group.status = CppRecordGroupStatus::MultipleDefinitionsPointerCompatible;
        }
    }
    // Some instantiated C++ records have no Clang ODR hash or lookupable
    // specialization name. A plain data-only record can still be reconciled
    // when its complete captured layout and provenance agree in every session.
    for (const std::size_t groupIndex : targetIndices)
    {
        if (groupIndex >= result.groups.size())
        {
            continue;
        }
        auto& group = result.groups[groupIndex];
        if (group.status != CppRecordGroupStatus::MultipleDefinitionsUnverified)
        {
            continue;
        }
        const CppSemanticRecordEntry* first = nullptr;
        bool matching = true;
        for (const auto index : group.inventoryIndices)
        {
            const auto& entry = inventory[index];
            const auto& record = entry.declaration;
            if (!record.complete)
            {
                continue;
            }
            if (!record.isCxx || !record.clangUsr || record.clangUsr->empty() || !record.sourceProvenance ||
                record.sourceProvenance->bufferSha256.empty() || !record.sizeBits || !record.alignmentBits ||
                !record.valueTraits || !record.bases.empty() || record.hasVirtualBases || !record.upcasts.empty() ||
                !record.methods.empty() || !record.staticFields.empty() || !record.anonymousCRecords.empty())
            {
                matching = false;
                break;
            }
            if (!first)
            {
                first = &entry;
                continue;
            }
            const auto& previous = first->declaration;
            const bool sameFile =
                pathCache.equivalent(previous.sourceProvenance->sourcePath, record.sourceProvenance->sourcePath);
            if (!sameFile || first->targetTriple != entry.targetTriple || previous.clangUsr != record.clangUsr ||
                previous.sourceProvenance->bufferSha256 != record.sourceProvenance->bufferSha256 ||
                previous.sourceProvenance->byteOffset != record.sourceProvenance->byteOffset ||
                previous.sizeBits != record.sizeBits || previous.alignmentBits != record.alignmentBits ||
                previous.valueTraits != record.valueTraits || previous.indirectReturn != record.indirectReturn ||
                !sameCapturedMembers(previous, record))
            {
                matching = false;
                break;
            }
        }
        if (matching && first)
        {
            group.status = CppRecordGroupStatus::MultipleDefinitionsPointerCompatible;
        }
    }
    // EN: MC2. A named C struct of a header that C sessions and C++ sessions of the project both read (`struct _iobuf`
    //     of the UCRT <stdio.h>, reached by the GL and stb C libraries and by Bullet) is one definition when every
    //     observation has the same Clang identity, comes from the same bytes at the same offset of the same file and
    //     captures the same size, alignment and members, with no bases, methods or static fields (a C-compatible
    //     layout). The C++ triviality traits a C session does not compute are not compared.
    // ES: MC2. Un struct C con nombre de un encabezado que leen sesiones C y C++ del proyecto es una sola definicion
    //     si toda observacion tiene la misma identidad de Clang, viene de los mismos bytes en el mismo offset del
    //     mismo archivo y captura el mismo tamano, alineacion y miembros, sin bases, metodos ni campos estaticos.
    for (const std::size_t groupIndex : targetIndices)
    {
        if (groupIndex >= result.groups.size())
        {
            continue;
        }
        auto& group = result.groups[groupIndex];
        if (group.status != CppRecordGroupStatus::MultipleDefinitionsUnverified)
        {
            continue;
        }
        const CppSemanticRecordEntry* first = nullptr;
        bool matching = true;
        bool sawC = false;
        for (const auto index : group.inventoryIndices)
        {
            const auto& entry = inventory[index];
            const auto& record = entry.declaration;
            if (!record.complete)
            {
                continue;
            }
            if (!record.clangUsr || record.clangUsr->empty() || !record.sourceProvenance ||
                record.sourceProvenance->bufferSha256.empty() || !record.sizeBits || !record.alignmentBits ||
                !record.bases.empty() || record.hasVirtualBases || !record.upcasts.empty() || !record.methods.empty() ||
                !record.staticFields.empty() || record.isAnonymousCInternal)
            {
                matching = false;
                break;
            }
            sawC = sawC || !record.isCxx;
            if (!first)
            {
                first = &entry;
                continue;
            }
            const auto& previous = first->declaration;
            const bool sameFile =
                pathCache.equivalent(previous.sourceProvenance->sourcePath, record.sourceProvenance->sourcePath);
            if (!sameFile || first->targetTriple != entry.targetTriple || previous.clangUsr != record.clangUsr ||
                previous.sourceProvenance->bufferSha256 != record.sourceProvenance->bufferSha256 ||
                previous.sourceProvenance->byteOffset != record.sourceProvenance->byteOffset ||
                previous.sizeBits != record.sizeBits || previous.alignmentBits != record.alignmentBits ||
                !sameCapturedMembers(previous, record))
            {
                matching = false;
                break;
            }
        }
        if (matching && first && sawC)
        {
            group.status = CppRecordGroupStatus::MultipleDefinitionsPointerCompatible;
        }
    }
    // Clang cannot look up the internal names we synthesize for C anonymous
    // aggregates. Compare the captured contract only when every observation
    // has the same known Clang identity and comes from the same parsed file.
    for (const std::size_t groupIndex : targetIndices)
    {
        if (groupIndex >= result.groups.size())
        {
            continue;
        }
        auto& group = result.groups[groupIndex];
        if (group.status != CppRecordGroupStatus::MultipleDefinitionsUnverified)
        {
            continue;
        }
        const CppRecordDeclaration* first = nullptr;
        bool matching = true;
        for (const auto index : group.inventoryIndices)
        {
            const auto& record = inventory[index].declaration;
            if (!record.complete)
            {
                continue;
            }
            if (record.isCxx || !record.isAnonymousCInternal || !record.clangUsr || record.clangUsr->empty() ||
                !record.sourceProvenance || !record.sizeBits || !record.alignmentBits)
            {
                matching = false;
                break;
            }
            if (!first)
            {
                first = &record;
                continue;
            }
            const bool sameFile =
                pathCache.equivalent(first->sourceProvenance->sourcePath, record.sourceProvenance->sourcePath);
            if (!sameFile || first->clangUsr != record.clangUsr ||
                first->sourceProvenance->bufferSha256 != record.sourceProvenance->bufferSha256 ||
                first->sourceProvenance->byteOffset != record.sourceProvenance->byteOffset ||
                first->sizeBits != record.sizeBits || first->alignmentBits != record.alignmentBits ||
                !sameCapturedMembers(*first, record))
            {
                matching = false;
                break;
            }
        }
        if (matching && first)
        {
            group.status = CppRecordGroupStatus::MultipleDefinitionsPointerCompatible;
        }
    }
    // EN: L-047. A C struct of a header that both a C reference and a C++ reference reach (UCRT's `struct _iobuf`, the
    //     `FILE` of stdio.h, which a C++ reference reaches through <cwchar> -> <cstdio>) has two ODR hashes, since
    //     Clang hashes a C record and a C++ record differently; so `FILE*` was not mapped and `fprintf` was not
    //     imported. It is one record when every observation is the same definition: the same Clang USR, size and
    //     alignment at the same offset of the same file (same contents), one ODR hash per language, and the same
    //     fields, with no C++-only members in the C++ observations.
    // ES: L-047. Un struct C de un encabezado que alcanzan una referencia C y una C++ (el `struct _iobuf` de UCRT, el
    //     `FILE` de stdio.h, que una referencia C++ alcanza por <cwchar> -> <cstdio>) tiene dos hashes ODR, pues
    //     Clang calcula distinto el de un record C y el de uno C++; asi `FILE*` no se mapeaba y `fprintf` no se
    //     importaba. Es un solo record cuando cada observacion es la misma definicion: mismo USR de Clang, tamano y
    //     alineacion en el mismo desplazamiento del mismo archivo (mismo contenido), un hash ODR por lenguaje y los
    //     mismos campos, sin miembros exclusivos de C++ en las observaciones C++.
    for (const std::size_t groupIndex : targetIndices)
    {
        if (groupIndex >= result.groups.size())
        {
            continue;
        }
        auto& group = result.groups[groupIndex];
        if (group.status != CppRecordGroupStatus::MultipleDefinitionsUnverified)
        {
            continue;
        }
        const CppRecordDeclaration* firstC = nullptr;
        const CppRecordDeclaration* firstCxx = nullptr;
        bool matching = true;
        for (const auto index : group.inventoryIndices)
        {
            const auto& record = inventory[index].declaration;
            if (!record.complete)
            {
                continue;
            }
            if (!record.clangUsr || record.clangUsr->empty() || !record.sourceProvenance || !record.odrHash ||
                !record.sizeBits || !record.alignmentBits || !record.anonymousCRecords.empty() ||
                (record.isCxx && (!record.bases.empty() || !record.methods.empty() || !record.staticFields.empty() ||
                                  record.hasVirtualBases)))
            {
                matching = false;
                break;
            }
            auto& sameLanguage = record.isCxx ? firstCxx : firstC;
            const auto* reference = firstC ? firstC : firstCxx;
            if (reference)
            {
                const bool sameFile =
                    pathCache.equivalent(reference->sourceProvenance->sourcePath, record.sourceProvenance->sourcePath);
                bool sameFields = reference->kind == record.kind && reference->fields.size() == record.fields.size();
                for (std::size_t i = 0; sameFields && i < record.fields.size(); ++i)
                {
                    const auto& a = reference->fields[i];
                    const auto& b = record.fields[i];
                    sameFields = a.name == b.name && a.offsetBits == b.offsetBits && a.bitWidth == b.bitWidth &&
                                 !a.isAnonymousCarrier && !b.isAnonymousCarrier && sameMemberType(a.type, b.type);
                }
                if (!sameFile || !sameFields || reference->clangUsr != record.clangUsr ||
                    reference->sourceProvenance->bufferSha256 != record.sourceProvenance->bufferSha256 ||
                    reference->sourceProvenance->byteOffset != record.sourceProvenance->byteOffset ||
                    reference->sizeBits != record.sizeBits || reference->alignmentBits != record.alignmentBits ||
                    (sameLanguage && sameLanguage->odrHash != record.odrHash))
                {
                    matching = false;
                    break;
                }
            }
            if (!sameLanguage)
            {
                sameLanguage = &record;
            }
        }
        if (matching && firstC && firstCxx)
        {
            group.status = CppRecordGroupStatus::MultipleDefinitionsPointerCompatible;
        }
    }
    return result;
}

bool ensureCppRecordGroupsRefined(const CppRecordInventoryCache& cache, std::span<const CppProjectSessions> projects,
                                  std::span<const std::size_t> groupIndices, std::string& error)
{
    if (cache.allGroupsRefined)
    {
        error.clear();
        return true;
    }
    if (cache.groupRefined.size() != cache.groups.groups.size())
    {
        cache.groupRefined.assign(cache.groups.groups.size(), 0);
    }

    std::vector<std::size_t> pending;
    if (groupIndices.empty())
    {
        for (std::size_t g = 0; g < cache.groups.groups.size(); ++g)
        {
            if (!cache.groupRefined[g])
            {
                pending.push_back(g);
            }
        }
        if (pending.empty())
        {
            cache.allGroupsRefined = true;
            error.clear();
            return true;
        }
    }
    else
    {
        for (const std::size_t g : groupIndices)
        {
            if (g < cache.groupRefined.size() && !cache.groupRefined[g])
            {
                pending.push_back(g);
            }
        }
        if (pending.empty())
        {
            error.clear();
            return true;
        }
        std::sort(pending.begin(), pending.end());
        pending.erase(std::unique(pending.begin(), pending.end()), pending.end());
    }

    auto refined = refineCppRecordGroupsForPointerTransport(cache.inventory, cache.groups, projects, pending);
    if (const auto* failure = std::get_if<CppRecordStructuralComparisonFailure>(&refined))
    {
        error = failure->message;
        return false;
    }
    const auto& updated = std::get<CppRecordGroups>(refined);
    for (const std::size_t g : pending)
    {
        if (g < updated.groups.size() && g < cache.groups.groups.size())
        {
            cache.groups.groups[g].status = updated.groups[g].status;
            cache.groupRefined[g] = 1;
        }
    }
    if (groupIndices.empty())
    {
        cache.allGroupsRefined = true;
    }
    error.clear();
    return true;
}

CppRecordInventoryCacheResult getOrBuildCppRecordInventoryCache(const compilation::ProjectGraph& graph,
                                                                std::span<const CppProjectSessions> projects,
                                                                const frontend::ProjectCompilation* compilation,
                                                                bool deferRefinement)
{
    std::vector<std::size_t> sessionCounts;
    sessionCounts.reserve(projects.size());
    std::vector<CppRecordInventoryCache::SessionKey> generations;
    for (const auto& group : projects)
    {
        sessionCounts.push_back(group.sessions.size());
        for (const auto& session : group.sessions)
        {
            if (session)
            {
                generations.push_back({session.get(), session->astGeneration(), session->state()});
            }
            else
            {
                generations.push_back({nullptr, 0, CppSessionState::Closed});
            }
        }
    }

    std::shared_ptr<void>* cacheSlot = nullptr;
    std::shared_ptr<void> existingOpaque;
    if (compilation)
    {
        existingOpaque = compilation->cppRecordInventoryCache();
    }
    else
    {
        cacheSlot = frontend::ProjectCompilation::activeCppRecordInventoryCacheSlot();
        if (cacheSlot)
        {
            existingOpaque = *cacheSlot;
        }
    }

    if (existingOpaque)
    {
        auto existing = std::static_pointer_cast<const CppRecordInventoryCache>(existingOpaque);
        if (existing && existing->graph == &graph && existing->projectGroupCount == projects.size() &&
            existing->sessionCountsByGroup == sessionCounts && existing->sessionGenerations == generations)
        {
            if (!deferRefinement && !existing->allGroupsRefined)
            {
                std::string refineError;
                if (!ensureCppRecordGroupsRefined(*existing, projects, {}, refineError))
                {
                    return refineError;
                }
            }
            return existing;
        }
    }

    auto cache = std::make_shared<CppRecordInventoryCache>();
    cache->graph = &graph;
    cache->projectGroupCount = projects.size();
    cache->sessionCountsByGroup = std::move(sessionCounts);
    cache->sessionGenerations = std::move(generations);

    CppSemanticRecordsResult collected = [&]
    {
        if (compilation)
        {
            const basic::ScopedSubPhaseTimer collectTimer(compilation->phaseTimingSink(), "names.cpp-records-collect");
            return collectCppSemanticRecords(graph, projects);
        }
        return collectCppSemanticRecords(graph, projects);
    }();
    if (const auto* failure = std::get_if<CppSemanticRecordFailure>(&collected))
    {
        return failure->message;
    }
    cache->inventory = std::move(std::get<std::vector<CppSemanticRecordEntry>>(collected));
    cache->groups = groupCppSemanticRecords(cache->inventory);
    cache->groupRefined.assign(cache->groups.groups.size(), 0);
    cache->allGroupsRefined = false;
    if (!deferRefinement)
    {
        std::string refineError;
        bool ok = false;
        if (compilation)
        {
            const basic::ScopedSubPhaseTimer refineTimer(compilation->phaseTimingSink(), "names.cpp-records-refine");
            ok = ensureCppRecordGroupsRefined(*cache, projects, {}, refineError);
        }
        else
        {
            ok = ensureCppRecordGroupsRefined(*cache, projects, {}, refineError);
        }
        if (!ok)
        {
            return refineError;
        }
    }
    cache->groupIndexByIdentityKey.reserve(cache->groups.groups.size());
    for (std::size_t groupIndex = 0; groupIndex < cache->groups.groups.size(); ++groupIndex)
    {
        const auto& group = cache->groups.groups[groupIndex];
        cache->groupIndexByIdentityKey.emplace(group.identity.key(), groupIndex);
        if (!group.inventoryIndices.empty() && group.inventoryIndices.front() < cache->inventory.size())
        {
            const auto& qualified = cache->inventory[group.inventoryIndices.front()].declaration.qualifiedName;
            if (!qualified.empty())
            {
                cache->groupIndicesByQualifiedName[qualified].push_back(groupIndex);
            }
        }
    }
    if (compilation)
    {
        compilation->setCppRecordInventoryCache(cache);
    }
    else if (cacheSlot)
    {
        *cacheSlot = cache;
    }
    return std::shared_ptr<const CppRecordInventoryCache>(std::move(cache));
}

CppSignatureRecordResult collectCppSignatureRecordDependencies(const compilation::ProjectGraph& graph,
                                                               std::span<const CppSemanticInventoryEntry> functions,
                                                               const CppRecordGroups& groups)
{
    std::map<std::pair<std::size_t, std::string>, std::size_t> byIdentity;
    for (std::size_t index = 0; index < groups.groups.size(); ++index)
    {
        const auto& group = groups.groups[index];
        if (group.projectOrdinal >= graph.projects().size() || !group.identity.isValid() ||
            group.identity.moduleName() != graph.projects()[group.projectOrdinal].moduleName() ||
            !byIdentity.emplace(std::make_pair(group.projectOrdinal, group.identity.key()), index).second)
        {
            return CppSignatureRecordFailure{"invalid or duplicate record group identity"};
        }
    }
    std::vector<CppSignatureRecordDependency> result;
    for (std::size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex)
    {
        const auto& function = functions[functionIndex];
        if (function.projectOrdinal >= graph.projects().size())
        {
            return CppSignatureRecordFailure{"function project is not in graph"};
        }
        const auto module = graph.projects()[function.projectOrdinal].moduleName();
        auto collect = [&](const CppType& initial, std::optional<std::size_t> parameter)
        {
            const CppType* type = &initial;
            std::size_t depth = 0;
            while (type && depth <= 64)
            {
                if (type->kind == CppTypeKind::Record)
                {
                    const auto identity = projectCppRecordTypeIdentity(*type, module);
                    if (!identity)
                    {
                        result.push_back(
                            {functionIndex, parameter, depth, CppSignatureRecordStatus::Unprojectable, std::nullopt});
                    }
                    else
                    {
                        const auto found = byIdentity.find({function.projectOrdinal, identity->key()});
                        if (found == byIdentity.end())
                        {
                            result.push_back(
                                {functionIndex, parameter, depth, CppSignatureRecordStatus::Missing, std::nullopt});
                        }
                        else if (type->recordIdentity && type->recordIdentity->clangUsr &&
                                 groups.groups[found->second].clangUsr &&
                                 type->recordIdentity->clangUsr != groups.groups[found->second].clangUsr)
                        {
                            result.push_back({functionIndex, parameter, depth, CppSignatureRecordStatus::Unprojectable,
                                              std::nullopt});
                        }
                        else
                        {
                            result.push_back(
                                {functionIndex, parameter, depth, CppSignatureRecordStatus::Matched, found->second});
                        }
                    }
                    return true;
                }
                if (type->kind != CppTypeKind::Pointer && type->kind != CppTypeKind::LValueReference &&
                    type->kind != CppTypeKind::RValueReference && type->kind != CppTypeKind::Array)
                {
                    return true;
                }
                type = type->element.get();
                ++depth;
            }
            return false;
        };
        if (!collect(function.declaration.returnType, std::nullopt))
        {
            return CppSignatureRecordFailure{"signature type nesting is incomplete or exceeds limit"};
        }
        for (std::size_t index = 0; index < function.declaration.parameters.size(); ++index)
        {
            if (!collect(function.declaration.parameters[index].type, index))
            {
                return CppSignatureRecordFailure{"signature type nesting is incomplete or exceeds limit"};
            }
        }
    }
    return result;
}

CppRecordObservationResult prepareCppRecordObservation(std::span<const CppSemanticRecordEntry> inventory,
                                                       const CppRecordGroups& groups)
{
    CppRecordObservationInputs result;
    std::vector<bool> claimed(inventory.size());
    for (std::size_t groupIndex = 0; groupIndex < groups.groups.size(); ++groupIndex)
    {
        const auto& group = groups.groups[groupIndex];
        if (group.inventoryIndices.empty() || !group.identity.isValid())
        {
            return CppRecordObservationFailure{"empty or invalid record group"};
        }
        std::string sourcePath;
        std::optional<std::string> knownUsr;
        std::optional<frontend::CppImportedTypeOrigin> knownOrigin;
        std::optional<std::string> knownTarget;
        bool originConflict = false;
        // CO3: the origin that the forward declarations alone give.
        std::optional<frontend::CppImportedTypeOrigin> declaredOrigin;
        bool declaredOriginConflict = false;
        bool targetConflict = false;
        std::optional<frontend::CppImportedObjectLayout> objectLayout;
        bool usrConflict = false;
        bool deferred = !group.identity.containingTypes().empty();
        auto nestedAccessibility = frontend::NamedTypeAccessibility::Public;
        bool allAnonymousCInternal = true;
        for (const auto entryIndex : group.inventoryIndices)
        {
            if (entryIndex >= inventory.size() || claimed[entryIndex])
            {
                return CppRecordObservationFailure{"invalid or repeated record inventory index"};
            }
            claimed[entryIndex] = true;
            const auto& entry = inventory[entryIndex];
            allAnonymousCInternal &= !entry.declaration.isCxx && entry.declaration.isAnonymousCInternal;
            if (!entry.identity || entry.projectOrdinal != group.projectOrdinal ||
                entry.identity->key() != group.identity.key())
            {
                return CppRecordObservationFailure{"record inventory does not match group identity"};
            }
            const auto origin = entry.declaration.isCxx ? frontend::CppImportedTypeOrigin::CppRecord
                                : entry.declaration.kind == CppRecordKind::Union
                                    ? frontend::CppImportedTypeOrigin::CUnion
                                    : frontend::CppImportedTypeOrigin::CStruct;
            // EN: CO3. A definition decides the origin. A forward declaration seen by a session of the other
            //     language (`struct S;` in a C++ reference, with the definition in a C reference) gives no C or
            //     C++ semantics of its own, so it does not make the origin unknown.
            auto& seenOrigin = entry.declaration.complete ? knownOrigin : declaredOrigin;
            bool& seenConflict = entry.declaration.complete ? originConflict : declaredOriginConflict;
            if (seenOrigin && *seenOrigin != origin)
            {
                seenConflict = true;
            }
            else
            {
                seenOrigin = origin;
            }
            if (!entry.targetTriple.empty())
            {
                if (knownTarget && *knownTarget != entry.targetTriple)
                {
                    targetConflict = true;
                }
                else
                {
                    knownTarget = entry.targetTriple;
                }
            }
            else
            {
                targetConflict = true;
            }
            if (entry.declaration.location && sourcePath.empty())
            {
                sourcePath = utf8SourcePath(entry.declaration.location->file);
            }
            if (entry.declaration.clangUsr && !entry.declaration.clangUsr->empty())
            {
                if (knownUsr && knownUsr != entry.declaration.clangUsr)
                {
                    usrConflict = true;
                }
                else if (!knownUsr)
                {
                    knownUsr = entry.declaration.clangUsr;
                }
            }
            if (group.status == CppRecordGroupStatus::OneDefinition && entry.declaration.complete &&
                entry.declaration.sizeBits && entry.declaration.alignmentBits)
            {
                const auto sizeBits = *entry.declaration.sizeBits;
                const auto alignmentBits = *entry.declaration.alignmentBits;
                if (sizeBits == 0 || alignmentBits == 0 || sizeBits % 8 != 0 || alignmentBits % 8 != 0)
                {
                    return CppRecordObservationFailure{"record dimensions are not representable in bytes"};
                }
                const auto size = sizeBits / 8;
                const auto alignment = alignmentBits / 8;
                if ((alignment & (alignment - 1)) != 0 || size % alignment != 0 || objectLayout)
                {
                    return CppRecordObservationFailure{"record dimensions or definition count are invalid"};
                }
                objectLayout = frontend::CppImportedObjectLayout{size, alignment};
            }
        }
        // CO3: a group with no definition takes the origin of its forward declarations.
        if (!knownOrigin && !originConflict)
        {
            knownOrigin = declaredOrigin;
            originConflict = declaredOriginConflict;
        }
        if (allAnonymousCInternal)
        {
            deferred = false;
        }
        // EN: T10-005. A public C++ record nested in another imported C++ record becomes a nested NativeSharp
        //     type of that record, as a nested class in NativeSharp source does; its enclosing group must exist.
        //     A private or protected nested record stays hidden.
        // ES: T10-005. Un record C++ publico anidado en otro record C++ importado pasa a ser un tipo anidado
        //     NativeSharp de ese record, como una clase anidada en codigo NativeSharp; su grupo contenedor
        //     debe existir. Un record anidado privado o protegido sigue oculto.
        //     (T19-005: now it is imported with its access. / T19-005: ahora se importa con su acceso.)
        if (deferred && knownOrigin == frontend::CppImportedTypeOrigin::CppRecord && !originConflict)
        {
            // Every enclosing record, up to the namespace, must be an imported group and every level public.
            const auto publicGroup = [&](const CppRecordGroup& candidate)
            {
                return std::all_of(candidate.inventoryIndices.begin(), candidate.inventoryIndices.end(),
                                   [&](const auto index)
                                   {
                                       return index < inventory.size() && inventory[index].declaration.isCxx &&
                                              inventory[index].declaration.access != CppAccess::Private &&
                                              inventory[index].declaration.access != CppAccess::Protected;
                                   });
            };
            // EN: T19-005. A private or protected nested record is imported with that access, so that naming it
            //     outside its record reports the access as C++ does; every enclosing level must still be public.
            // ES: T19-005. Un record anidado privado o protegido se importa con ese acceso, para que nombrarlo
            //     fuera de su record informe el acceso como C++; cada nivel contenedor debe seguir siendo publico.
            const auto groupAccess = [&]() -> std::optional<frontend::NamedTypeAccessibility>
            {
                std::optional<CppAccess> access;
                for (const auto index : group.inventoryIndices)
                {
                    if (index >= inventory.size() || !inventory[index].declaration.isCxx)
                    {
                        return std::nullopt;
                    }
                    const auto value = inventory[index].declaration.access;
                    if (access && *access != value)
                    {
                        return std::nullopt;
                    }
                    access = value;
                }
                if (access == CppAccess::Private)
                {
                    return frontend::NamedTypeAccessibility::Private;
                }
                if (access == CppAccess::Protected)
                {
                    return frontend::NamedTypeAccessibility::Protected;
                }
                return frontend::NamedTypeAccessibility::Public;
            }();
            if (groupAccess && *groupAccess != frontend::NamedTypeAccessibility::Public)
            {
                nestedAccessibility = *groupAccess;
            }
            bool visible = groupAccess.has_value() && !group.identity.containingTypes().empty();
            auto containing = group.identity.containingTypes();
            while (visible && !containing.empty())
            {
                const auto name = containing.back().name;
                containing.pop_back();
                const compilation::TypeIdentity enclosing(group.identity.moduleName(),
                                                          group.identity.namespaceSegments(), containing, name);
                const auto found = std::find_if(groups.groups.begin(), groups.groups.end(),
                                                [&](const auto& candidate)
                                                {
                                                    return candidate.projectOrdinal == group.projectOrdinal &&
                                                           candidate.identity.key() == enclosing.key();
                                                });
                visible = enclosing.isValid() && found != groups.groups.end() && publicGroup(*found);
            }
            deferred = !visible;
        }
        if (deferred || sourcePath.empty())
        {
            result.deferredGroups.push_back(groupIndex);
            continue;
        }
        // This struct is only a name-lookup placeholder; it does not describe the C++ ABI.
        std::optional<frontend::CppImportedObjectLayout> memberAccessLayout;
        if (group.status == CppRecordGroupStatus::MultipleDefinitionsPointerCompatible)
        {
            if (const auto chosen = selectCppRecordMemberDefinition(inventory, group))
            {
                const auto& record = inventory[*chosen].declaration;
                if (record.sizeBits && record.alignmentBits && *record.sizeBits % 8 == 0 &&
                    *record.alignmentBits % 8 == 0)
                {
                    memberAccessLayout =
                        frontend::CppImportedObjectLayout{*record.sizeBits / 8, *record.alignmentBits / 8};
                }
                const bool hasCarrier = !record.isCxx && std::any_of(record.fields.begin(), record.fields.end(),
                                                                     [](const auto& field)
                                                                     {
                                                                         return field.isAnonymousCarrier;
                                                                     });
                bool sameSource = hasCarrier && record.clangUsr && !record.clangUsr->empty() && record.sourceProvenance;
                for (const auto entryIndex : group.inventoryIndices)
                {
                    const auto& other = inventory[entryIndex].declaration;
                    if (!other.complete)
                    {
                        continue;
                    }
                    if (!sameSource || other.isCxx || other.clangUsr != record.clangUsr || !other.sourceProvenance ||
                        other.sourceProvenance->bufferSha256 != record.sourceProvenance->bufferSha256 ||
                        other.sourceProvenance->byteOffset != record.sourceProvenance->byteOffset ||
                        other.sizeBits != record.sizeBits || other.alignmentBits != record.alignmentBits ||
                        !sameCapturedMembers(record, other))
                    {
                        sameSource = false;
                        break;
                    }
                    std::error_code ec;
                    if (!std::filesystem::equivalent(record.sourceProvenance->sourcePath,
                                                     other.sourceProvenance->sourcePath, ec) ||
                        ec)
                    {
                        sameSource = false;
                        break;
                    }
                }
                if (sameSource && memberAccessLayout)
                {
                    objectLayout = memberAccessLayout;
                }
                if (!objectLayout && memberAccessLayout && equivalentCRecordsHaveValueLayout(inventory, group, *chosen))
                {
                    objectLayout = memberAccessLayout;
                }
                // EN: L-018. One C++ definition reached by several sessions of a project (each reference includes the
                //     same header, as GLM's `mat<4, 4, float>` through glm.hpp, matrix_transform.hpp and type_ptr.hpp)
                //     is the same record by the ODR: same Clang USR, ODR hash, size and alignment, at the same offset
                //     of the same file. It keeps the value layout a single observation has.
                // ES: L-018. Una definicion C++ que alcanzan varias sesiones de un proyecto (cada referencia incluye el
                //     mismo encabezado, como `mat<4, 4, float>` de GLM por glm.hpp, matrix_transform.hpp y
                //     type_ptr.hpp) es el mismo record por la ODR: mismo USR de Clang, hash ODR, tamano y alineacion,
                //     en el mismo desplazamiento del mismo archivo. Conserva el layout de valor que tiene una sola
                //     observacion.
                if (!objectLayout && memberAccessLayout && record.isCxx && record.clangUsr &&
                    !record.clangUsr->empty() && record.odrHash && record.sourceProvenance)
                {
                    bool sameDefinition = true;
                    for (const auto entryIndex : group.inventoryIndices)
                    {
                        const auto& other = inventory[entryIndex].declaration;
                        if (!other.complete)
                        {
                            continue;
                        }
                        std::error_code ec;
                        if (!other.isCxx || other.clangUsr != record.clangUsr || other.odrHash != record.odrHash ||
                            other.sizeBits != record.sizeBits || other.alignmentBits != record.alignmentBits ||
                            !other.sourceProvenance ||
                            other.sourceProvenance->byteOffset != record.sourceProvenance->byteOffset ||
                            !std::filesystem::equivalent(record.sourceProvenance->sourcePath,
                                                         other.sourceProvenance->sourcePath, ec) ||
                            ec)
                        {
                            sameDefinition = false;
                            break;
                        }
                    }
                    if (sameDefinition)
                    {
                        objectLayout = memberAccessLayout;
                    }
                }
                // EN: MC3. One C struct definition reached by C and C++ sessions of a project (`struct _iobuf`, the
                //     FILE of <stdio.h>, which a C session and a C++ header both include) is the same record: same
                //     Clang USR, size and alignment, at the same offset of the same file, and a C session sees it, so
                //     it has no C++-only part. It keeps the value layout (MC2 already accepts the pair by provenance).
                // ES: MC3. Una definicion de struct C que alcanzan sesiones C y C++ de un proyecto (`struct _iobuf`,
                //     el FILE de <stdio.h>) es el mismo record: mismo USR, tamano y alineacion, en el mismo
                //     desplazamiento del mismo archivo, y una sesion C lo ve, asi que no tiene parte solo de C++.
                //     Conserva el layout de valor.
                if (!objectLayout && memberAccessLayout && record.clangUsr && !record.clangUsr->empty() &&
                    record.sourceProvenance)
                {
                    bool sameDefinition = true;
                    bool seenByC = false;
                    for (const auto entryIndex : group.inventoryIndices)
                    {
                        const auto& other = inventory[entryIndex].declaration;
                        if (!other.complete)
                        {
                            continue;
                        }
                        seenByC = seenByC || !other.isCxx;
                        std::error_code ec;
                        if (other.clangUsr != record.clangUsr || other.sizeBits != record.sizeBits ||
                            other.alignmentBits != record.alignmentBits || !other.sourceProvenance ||
                            other.sourceProvenance->byteOffset != record.sourceProvenance->byteOffset ||
                            !std::filesystem::equivalent(record.sourceProvenance->sourcePath,
                                                         other.sourceProvenance->sourcePath, ec) ||
                            ec)
                        {
                            sameDefinition = false;
                            break;
                        }
                    }
                    if (sameDefinition && seenByC)
                    {
                        objectLayout = memberAccessLayout;
                    }
                }
            }
        }
        result.types.push_back({group.identity, frontend::NamedTypeDeclarationKind::Struct, nestedAccessibility,
                                group.projectOrdinal, std::move(sourcePath), objectLayout, memberAccessLayout});
        result.types.back().isIncomplete = group.status == CppRecordGroupStatus::ForwardOnly;
        if (group.status == CppRecordGroupStatus::OneDefinition ||
            (group.status == CppRecordGroupStatus::MultipleDefinitionsPointerCompatible && objectLayout))
        {
            for (const auto entryIndex : group.inventoryIndices)
            {
                const auto& record = inventory[entryIndex].declaration;
                if (!record.isCxx && record.kind == CppRecordKind::Struct && record.complete &&
                    !record.fields.empty() && record.fields.back().type.kind == CppTypeKind::Array &&
                    record.fields.back().type.isIncompleteArray)
                {
                    result.types.back().hasCFlexibleArrayMember = true;
                }
            }
        }
        if (group.status != CppRecordGroupStatus::Conflict && !originConflict && knownOrigin)
        {
            result.types.back().origin = *knownOrigin;
        }
        if (group.status != CppRecordGroupStatus::Conflict && !targetConflict)
        {
            result.types.back().targetTriple = knownTarget;
        }
        if (group.status != CppRecordGroupStatus::Conflict && !usrConflict)
        {
            result.types.back().clangUsr = knownUsr;
        }
        result.groupByImportedType.push_back(groupIndex);
    }
    return result;
}

bool provideExperimentalCppRecordTypes(const compilation::ProjectGraph& graph,
                                       std::span<const CppProjectSessions> projects,
                                       std::vector<frontend::CppImportedTypeDeclaration>& output, std::string& error)
{
    auto collected = collectCppSemanticRecords(graph, projects);
    if (const auto* failure = std::get_if<CppSemanticRecordFailure>(&collected))
    {
        error = "C/C++ record collection failed for project '" + failure->projectFile.generic_string() +
                "', reference " + std::to_string(failure->referenceIndex) + ": " + failure->message;
        return false;
    }
    const auto& inventory = std::get<std::vector<CppSemanticRecordEntry>>(collected);
    const auto groups = groupCppSemanticRecords(inventory);
    auto prepared = prepareCppRecordObservation(inventory, groups);
    if (const auto* failure = std::get_if<CppRecordObservationFailure>(&prepared))
    {
        error = "C/C++ record preparation failed: " + failure->message;
        return false;
    }
    auto& inputs = std::get<CppRecordObservationInputs>(prepared);
    for (const auto index : inputs.groupByImportedType)
    {
        if (groups.groups[index].status != CppRecordGroupStatus::ForwardOnly &&
            groups.groups[index].status != CppRecordGroupStatus::OneDefinition)
        {
            error = "C/C++ record has conflicting or unverified definitions: " + groups.groups[index].identity.key();
            return false;
        }
    }
    output = std::move(inputs.types);
    error.clear();
    return true;
}

bool provideExperimentalCppRecordCandidates(const compilation::ProjectGraph& graph,
                                            std::span<const CppProjectSessions> projects,
                                            std::vector<frontend::CppImportedTypeDeclaration>& output,
                                            std::string& error)
{
    auto collected = collectCppSemanticRecords(graph, projects);
    if (const auto* failure = std::get_if<CppSemanticRecordFailure>(&collected))
    {
        error = failure->message;
        return false;
    }
    const auto& inventory = std::get<std::vector<CppSemanticRecordEntry>>(collected);
    const auto groups = groupCppSemanticRecords(inventory);
    auto prepared = prepareCppRecordObservation(inventory, groups);
    if (const auto* failure = std::get_if<CppRecordObservationFailure>(&prepared))
    {
        error = failure->message;
        return false;
    }
    output = std::move(std::get<CppRecordObservationInputs>(prepared).types);
    error.clear();
    return true;
}

static CppRecordBindingResult
selectCppRecordBindingsWithCatalogs(const frontend::ProjectNameLookup& lookup, const CppRecordGroups& groups,
                                    std::span<const std::size_t> groupByImportedType,
                                    std::span<const frontend::CppImportedTypeDeclaration> catalogs)
{
    std::vector<std::optional<std::size_t>> groupByOrdinal(lookup.namedTypes().size());
    std::vector<bool> seen(groupByImportedType.size());
    std::unordered_set<std::size_t> seenGroups;
    for (std::size_t ordinal = 0; ordinal < groupByOrdinal.size(); ++ordinal)
    {
        const auto imported = lookup.cppImportedTypeIndex(ordinal);
        if (!imported)
        {
            continue;
        }
        if (*imported >= groupByImportedType.size())
        {
            const auto* type = lookup.cppImportedType(ordinal);
            const auto offset = *imported - groupByImportedType.size();
            if (offset < catalogs.size())
            {
                if (!type || type->identity.key() != catalogs[offset].identity.key() ||
                    type->projectOrdinal != catalogs[offset].projectOrdinal)
                {
                    return CppRecordBindingFailure{"invalid precompiled C type mapping"};
                }
                continue;
            }
            if (type && type->kind == frontend::NamedTypeDeclarationKind::Enum)
            {
                continue;
            }
        }
        if (*imported >= groupByImportedType.size() || seen[*imported])
        {
            return CppRecordBindingFailure{"invalid imported type mapping"};
        }
        const auto groupIndex = groupByImportedType[*imported];
        if (groupIndex >= groups.groups.size() || !seenGroups.insert(groupIndex).second)
        {
            return CppRecordBindingFailure{"invalid or duplicate record group"};
        }
        const auto& declaration = lookup.namedTypes()[ordinal];
        const auto& group = groups.groups[groupIndex];
        if (declaration.projectOrdinal != group.projectOrdinal || declaration.identity.key() != group.identity.key())
        {
            return CppRecordBindingFailure{"record group does not match installed type"};
        }
        seen[*imported] = true;
        groupByOrdinal[ordinal] = groupIndex;
    }
    if (std::find(seen.begin(), seen.end(), false) != seen.end())
    {
        return CppRecordBindingFailure{"imported type mapping was not installed"};
    }
    for (const auto groupIndex : groupByImportedType)
    {
        const auto canonical = lookup.typeOrdinalForIdentity(groups.groups[groupIndex].identity.key());
        if (!canonical || *canonical >= groupByOrdinal.size())
        {
            return CppRecordBindingFailure{"canonical record group is not installed"};
        }
        if (groupByOrdinal[*canonical] && *groupByOrdinal[*canonical] != groupIndex)
        {
            return CppRecordBindingFailure{"canonical record maps to multiple live groups"};
        }
        groupByOrdinal[*canonical] = groupIndex;
    }
    CppRecordBindingSelection result;
    auto append = [&](std::vector<std::size_t>& destination, std::size_t ordinal)
    {
        if (ordinal >= groupByOrdinal.size() || !groupByOrdinal[ordinal])
        {
            return;
        }
        destination.push_back(*groupByOrdinal[ordinal]);
    };
    for (const auto& binding : lookup.bindings())
    {
        if (binding.kind == frontend::TypeNameBindingKind::Resolved && binding.targetTypeOrdinal)
        {
            append(result.referencedGroups, *binding.targetTypeOrdinal);
        }
    }
    for (const auto& binding : lookup.expressionTypeBindings())
    {
        for (const auto ordinal : binding.candidateTypeOrdinals)
        {
            append(result.expressionCandidateGroups, ordinal);
        }
    }
    auto unique = [](std::vector<std::size_t>& values)
    {
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
    };
    unique(result.referencedGroups);
    unique(result.expressionCandidateGroups);
    return result;
}

CppRecordBindingResult selectCppRecordBindings(const frontend::ProjectNameLookup& lookup, const CppRecordGroups& groups,
                                               std::span<const std::size_t> groupByImportedType)
{
    return selectCppRecordBindingsWithCatalogs(lookup, groups, groupByImportedType, {});
}

CppRecordObservationResult selectExperimentalCppRecordTypes(const CppRecordObservation& observation)
{
    auto prepared = prepareCppRecordObservation(observation.inventory, observation.groups);
    if (const auto* failure = std::get_if<CppRecordObservationFailure>(&prepared))
    {
        return *failure;
    }
    auto inputs = std::move(std::get<CppRecordObservationInputs>(prepared));
    const auto count = observation.groups.groups.size();
    std::vector<bool> collision(count), demanded(count);
    std::set<std::pair<std::size_t, std::string>> identities;
    for (const auto& group : observation.groups.groups)
    {
        if (!identities.emplace(group.projectOrdinal, group.identity.key()).second)
        {
            return CppRecordObservationFailure{"duplicate record group identity"};
        }
    }
    auto mark = [count](const std::vector<std::size_t>& indices, std::vector<bool>& destination)
    {
        for (const auto index : indices)
        {
            if (index >= count || destination[index])
            {
                return false;
            }
            destination[index] = true;
        }
        return true;
    };
    if (!mark(observation.collidingGroups, collision))
    {
        return CppRecordObservationFailure{"invalid or duplicate colliding record group"};
    }
    std::vector<bool> referencedCollision(count), expressionCollision(count);
    if (!mark(observation.referencedCollidingGroups, referencedCollision) ||
        !mark(observation.expressionCollidingGroups, expressionCollision))
    {
        return CppRecordObservationFailure{"invalid or duplicate observed native collision"};
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        if ((referencedCollision[i] || expressionCollision[i]) && !collision[i])
        {
            return CppRecordObservationFailure{"observed native collision is not a colliding group"};
        }
    }
    std::vector<bool> referenced(count), expression(count);
    if (!mark(observation.selection.referencedGroups, referenced) ||
        !mark(observation.selection.expressionCandidateGroups, expression))
    {
        return CppRecordObservationFailure{"invalid or duplicate observed record group"};
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        demanded[i] = referenced[i] || expression[i];
    }

    CppRecordObservationInputs selected;
    selected.deferredGroups = std::move(inputs.deferredGroups);
    for (const auto groupIndex : selected.deferredGroups)
    {
        if (groupIndex >= count || demanded[groupIndex])
        {
            return CppRecordObservationFailure{"referenced C/C++ record is not representable for name lookup"};
        }
    }
    for (std::size_t i = 0; i < inputs.types.size(); ++i)
    {
        const auto groupIndex = inputs.groupByImportedType[i];
        if (collision[groupIndex])
        {
            if (demanded[groupIndex])
            {
                return CppRecordObservationFailure{"colliding record cannot be selected as an imported type"};
            }
            continue;
        }
        const auto status = observation.groups.groups[groupIndex].status;
        if (status != CppRecordGroupStatus::ForwardOnly && status != CppRecordGroupStatus::OneDefinition &&
            status != CppRecordGroupStatus::MultipleDefinitionsPointerCompatible)
        {
            if (demanded[groupIndex])
            {
                return CppRecordObservationFailure{
                    "referenced C/C++ record has conflicting or unverified definitions: " +
                    observation.groups.groups[groupIndex].identity.key()};
            }
            selected.deferredGroups.push_back(groupIndex);
            continue;
        }
        selected.types.push_back(std::move(inputs.types[i]));
        selected.groupByImportedType.push_back(groupIndex);
    }
    return selected;
}

namespace
{
struct VisibleCProject
{
    CRecordIdentityIndex records;
    bool ambiguous = false;
    std::unordered_set<std::size_t> visible;
    std::unordered_map<std::string, std::vector<CppSemanticEnumEntry>> observations;
    std::unordered_map<std::string, CppCEnumCatalogResult> captures;

    // A conflicting declaration affects only requests containing that identity.
    // Keep forward declarations in their original order within each bucket.
    const CppCEnumSnapshot* capture(std::size_t ordinal, std::string_view module, const std::string& key)
    {
        const auto bucket = observations.find(key);
        if (bucket == observations.end())
        {
            return nullptr;
        }
        auto [it, inserted] = captures.try_emplace(key);
        if (inserted)
        {
            it->second = captureCppCEnumCatalog(bucket->second, ordinal, module, std::span(&key, 1));
        }
        const auto* values = std::get_if<std::vector<CppCEnumSnapshot>>(&it->second);
        return values && values->size() == 1 ? &values->front() : nullptr;
    }
};
} // namespace

static bool collectVisibleCRecordReconciliations(const frontend::ProjectCompilation& compilation,
                                                 const std::vector<std::vector<std::size_t>>& visibleProjectsByProject,
                                                 const CppRecordObservation& observation,
                                                 std::vector<CppRecordObservation::Reconciliation>& output,
                                                 std::string& error)
{
    const auto* graph = compilation.projectGraph();
    if (!graph)
    {
        error = "C record reconciliation requires a project graph";
        return false;
    }

    struct Catalog
    {
        std::vector<CppCRecordSnapshot> records;
        std::vector<CppCEnumSnapshot> enums;
    };

    std::vector<Catalog> catalogs;
    for (const auto& module : compilation.precompiledModules())
    {
        if (module.cppCTypeCatalog.empty())
        {
            continue;
        }
        Catalog catalog;
        if (!metadata_detail::decodeCTypeCatalogByContent(module.cppCTypeCatalog, catalog.records, catalog.enums,
                                                          error))
        {
            return false;
        }
        catalogs.push_back(std::move(catalog));
    }
    if (catalogs.empty())
    {
        output.clear();
        error.clear();
        return true;
    }
    // EN: T08-D26: equivalent declarations of several producers are one type; the live one names the canonical.
    // ES: T08-D26: las declaraciones equivalentes de varios productores son un tipo; la viva nombra la canonica.
    std::map<std::string, std::string> producerTypes;
    if (!metadata_detail::reconcilePrecompiledCTypes(compilation.precompiledModules(), *graph, producerTypes, error))
    {
        return false;
    }
    const auto canonicalMatches = [&](const std::set<std::string>& matches)
    {
        std::set<std::string> canonical;
        for (const auto& match : matches)
        {
            const auto found = producerTypes.find(match);
            canonical.insert(found == producerTypes.end() ? match : found->second);
        }
        return canonical;
    };
    auto enumInventory = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&enumInventory))
    {
        error = failure->message;
        return false;
    }
    std::vector<VisibleCProject> projects(graph->projects().size());
    std::unordered_map<std::string, std::size_t> owners;
    for (std::size_t i = 0; i < projects.size(); ++i)
    {
        owners.try_emplace(graph->projects()[i].moduleName(), i);
        if (i < visibleProjectsByProject.size())
        {
            projects[i].visible.insert(visibleProjectsByProject[i].begin(), visibleProjectsByProject[i].end());
        }
    }
    for (std::size_t i = 0; i < observation.groups.groups.size(); ++i)
    {
        const auto& group = observation.groups.groups[i];
        if (group.projectOrdinal >= projects.size())
        {
            continue;
        }
        auto& project = projects[group.projectOrdinal];
        if (!project.records.emplace(group.identity.key(), i).second)
        {
            project.ambiguous = true;
        }
    }

    struct RecordCandidate
    {
        const Catalog* catalog;
        const CppCRecordSnapshot* record;
        std::size_t owner;
    };

    struct EnumCandidate
    {
        const CppCEnumSnapshot* value;
        std::size_t owner;
    };

    std::unordered_map<std::string, std::vector<RecordCandidate>> recordsByName;
    std::unordered_map<std::string, std::vector<EnumCandidate>> enumsByName;
    for (const auto& catalog : catalogs)
    {
        for (const auto& record : catalog.records)
        {
            const auto owner = owners.find(record.moduleName);
            if (owner != owners.end())
            {
                recordsByName[record.name].push_back({&catalog, &record, owner->second});
            }
        }
        for (const auto& value : catalog.enums)
        {
            const auto separator = value.identityKey.find("::");
            if (separator == std::string::npos)
            {
                continue;
            }
            const auto owner = owners.find(value.identityKey.substr(0, separator));
            if (owner != owners.end())
            {
                enumsByName[value.declaration.name].push_back({&value, owner->second});
            }
        }
    }
    std::vector<std::pair<std::size_t, std::string>> enumNames;
    for (auto& entry : std::get<std::vector<CppSemanticEnumEntry>>(enumInventory))
    {
        if (entry.projectOrdinal >= projects.size() || entry.declaration.name.empty())
        {
            continue;
        }
        if (!entry.declaration.isCxx)
        {
            enumNames.emplace_back(entry.projectOrdinal, entry.declaration.name);
        }
        const auto identity =
            projectCppEnumDeclarationIdentity(entry.declaration, graph->projects()[entry.projectOrdinal].moduleName());
        if (identity)
        {
            projects[entry.projectOrdinal].observations[identity->key()].push_back(std::move(entry));
        }
    }
    std::vector<CppRecordObservation::Reconciliation> reconciliations;
    std::map<std::pair<std::size_t, std::string>, std::set<std::string>> enumMatches;
    for (const auto& group : observation.groups.groups)
    {
        if (group.projectOrdinal >= visibleProjectsByProject.size() || group.inventoryIndices.empty() ||
            group.projectOrdinal >= graph->projects().size())
        {
            continue;
        }
        const auto first = group.inventoryIndices.front();
        if (first >= observation.inventory.size() || observation.inventory[first].declaration.isCxx)
        {
            continue;
        }
        auto& project = projects[group.projectOrdinal];
        const auto candidates = recordsByName.find(group.identity.name());
        if (project.ambiguous || candidates == recordsByName.end())
        {
            continue;
        }
        const auto eligible = [&](const RecordCandidate& item)
        {
            return project.visible.contains(item.owner) && item.record->identityKey != group.identity.key();
        };
        if (std::none_of(candidates->second.begin(), candidates->second.end(), eligible))
        {
            continue;
        }
        const std::vector<std::string> seeds{group.identity.key()};
        auto captured = collectIndexedCRecordClosure(observation.inventory, observation.groups.groups, project.records,
                                                     seeds, {}, {});
        const auto* closure = std::get_if<CppCRecordClosure>(&captured);
        if (!closure)
        {
            continue;
        }
        std::vector<CppCEnumSnapshot> liveEnums;
        liveEnums.reserve(closure->enumIdentityKeys.size());
        for (const auto& key : closure->enumIdentityKeys)
        {
            const auto* value =
                project.capture(group.projectOrdinal, graph->projects()[group.projectOrdinal].moduleName(), key);
            if (!value)
            {
                break;
            }
            liveEnums.push_back(*value);
        }
        if (liveEnums.size() != closure->enumIdentityKeys.size())
        {
            continue;
        }
        std::set<std::string> matches;
        const auto live = std::find_if(closure->records.begin(), closure->records.end(),
                                       [&](const auto& record)
                                       {
                                           return record.identityKey == group.identity.key();
                                       });
        for (const auto& item : candidates->second)
        {
            if (!eligible(item))
            {
                continue;
            }
            const auto& candidate = *item.record;
            const auto& catalog = *item.catalog;
            // EN: T08-D16: the consumer's own forward declaration (`struct Opaque;`) names the record that the
            //     producer published, complete or not: C makes an incomplete type compatible with the record of
            //     the same tag in another translation unit.
            // ES: T08-D16: la declaracion adelantada propia del consumidor (`struct Opaque;`) nombra el record que
            //     publico el productor, completo o no: C hace compatible un tipo incompleto con el record de la
            //     misma etiqueta en otra unidad de traduccion.
            if (live != closure->records.end() && !live->complete && candidate.complete &&
                live->kind == candidate.kind && live->targetTriple == candidate.targetTriple &&
                live->namespaceSegments == candidate.namespaceSegments &&
                live->containingRecords == candidate.containingRecords && live->clangUsr && !live->clangUsr->empty() &&
                live->clangUsr == candidate.clangUsr)
            {
                matches.insert(candidate.identityKey);
                continue;
            }
            metadata_detail::CRecordContractComparison verdict{};
            if (!metadata_detail::compareCRecordClosureEvidence(closure->records, liveEnums, group.identity.key(),
                                                                catalog.records, catalog.enums, candidate.identityKey,
                                                                verdict, error))
            {
                return false;
            }
            if (verdict == metadata_detail::CRecordContractComparison::Matching)
            {
                matches.insert(candidate.identityKey);
            }
        }
        matches = canonicalMatches(matches);
        if (matches.size() == 1)
        {
            const auto& matchedRecord = *matches.begin();
            reconciliations.push_back({group.projectOrdinal, group.identity.key(), matchedRecord});
            const auto separator = matchedRecord.find("::");
            const std::string prefix = group.identity.moduleName() + "::";
            if (separator != std::string::npos)
            {
                for (const auto& enumIdentity : closure->enumIdentityKeys)
                {
                    if (enumIdentity.starts_with(prefix))
                    {
                        enumMatches[{group.projectOrdinal, enumIdentity}].insert(
                            matchedRecord.substr(0, separator) + enumIdentity.substr(prefix.size() - 2));
                    }
                }
            }
        }
    }
    std::set<std::pair<std::size_t, std::string>> observedEnums;
    for (const auto& [ordinal, name] : enumNames)
    {
        if (ordinal >= visibleProjectsByProject.size() || !observedEnums.emplace(ordinal, name).second)
        {
            continue;
        }
        const auto candidates = enumsByName.find(name);
        if (candidates == enumsByName.end())
        {
            continue;
        }
        const auto& project = graph->projects()[ordinal];
        const compilation::TypeIdentity identity(project.moduleName(), {}, {}, name);
        if (!identity.isValid())
        {
            continue;
        }
        const auto* live = projects[ordinal].capture(ordinal, project.moduleName(), identity.key());
        if (!live || !live->declaration.clangUsr || live->declaration.clangUsr->empty())
        {
            continue;
        }
        for (const auto& item : candidates->second)
        {
            const auto& candidate = *item.value;
            if (!projects[ordinal].visible.contains(item.owner) || candidate.identityKey == identity.key() ||
                candidate.declaration.clangUsr != live->declaration.clangUsr)
            {
                continue;
            }
            metadata_detail::CRecordContractComparison verdict{};
            if (!metadata_detail::compareCEnumSourceEvidence(*live, candidate, verdict, error, true))
            {
                return false;
            }
            if (verdict == metadata_detail::CRecordContractComparison::Matching)
            {
                enumMatches[{ordinal, identity.key()}].insert(candidate.identityKey);
            }
        }
    }
    for (const auto& [source, candidates] : enumMatches)
    {
        const auto matches = canonicalMatches(candidates);
        if (matches.size() == 1 && source.second != *matches.begin())
        {
            reconciliations.push_back({source.first, source.second, *matches.begin()});
        }
    }
    output = std::move(reconciliations);
    error.clear();
    return true;
}

namespace
{
struct ProjectKeyHash
{
    std::size_t operator()(const std::pair<std::size_t, std::string>& key) const noexcept
    {
        std::size_t h = std::hash<std::size_t>{}(key.first);
        h ^= std::hash<std::string>{}(key.second) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};

struct LazyDemandClosureResult
{
    std::vector<std::size_t> demandedGroups;
    std::vector<std::size_t> strictlyReferencedGroups;
    std::vector<std::size_t> referencedCollidingGroups;
    std::vector<std::size_t> expressionCollidingGroups;
    std::vector<frontend::CppImportedTypeDeclaration> demandedEnums;
    std::vector<std::string> collidingEnumIdentities;
};

// T10-02: lazy selection with transitive closure over CppRecordInventoryCache, driven by
// CppReferenceDemandScanner (zero AST cloning and zero shadow frontend builds).
bool selectDemandedCppRecordTypes(const frontend::ProjectCompilation& compilation,
                                  const compilation::ProjectGraph& graph, const CppRecordInventoryCache& cache,
                                  const CppRecordObservationInputs& preparedInputs,
                                  const frontend::CppGraphReferenceDemands& demands,
                                  const std::unordered_set<std::string>& precompiledTypeKeys,
                                  const std::unordered_set<std::size_t>& collidingGroupSet,
                                  const std::vector<CppRecordObservation::Reconciliation>& reconciliations,
                                  LazyDemandClosureResult& out, std::string& error)
{
    (void)preparedInputs;
    const auto& groups = cache.groups.groups;
    const auto& inventory = cache.inventory;
    const std::size_t projectCount = graph.projects().size();

    // 1. Collect live enum declarations and enum inventory for enumerator name seeding.
    std::vector<frontend::CppImportedTypeDeclaration> liveEnums;
    if (!provideCppEnumTypes(graph, compilation.cppProjectSessions(), liveEnums, error))
    {
        return false;
    }
    auto enumInvResult = collectCppSemanticEnums(graph, compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&enumInvResult))
    {
        error = failure->message;
        return false;
    }
    const auto& enumEntries = std::get<std::vector<CppSemanticEnumEntry>>(enumInvResult);

    // Build set of live non-colliding record keys to detect enum/record collisions.
    std::unordered_set<std::string> liveRecordKeys;
    liveRecordKeys.reserve(groups.size() + precompiledTypeKeys.size());
    for (std::size_t gi = 0; gi < groups.size(); ++gi)
    {
        if (!collidingGroupSet.contains(gi))
        {
            liveRecordKeys.insert(groups[gi].identity.key());
        }
    }
    for (const auto& key : precompiledTypeKeys)
    {
        liveRecordKeys.insert(key);
    }

    // Check enum collisions with native types, precompiled types, and records.
    std::set<std::string> collidingEnumSet;
    for (const auto& enumeration : liveEnums)
    {
        if (precompiledTypeKeys.contains(enumeration.identity.key()))
        {
            error = "live and precompiled C/C++ type identity requires reconciliation: " + enumeration.identity.key();
            return false;
        }
        const bool nativeCollision =
            enumeration.projectOrdinal < demands.projects.size() &&
            demands.projects[enumeration.projectOrdinal].declaredNativeTypeKeys.contains(enumeration.identity.key());
        if (nativeCollision || liveRecordKeys.contains(enumeration.identity.key()))
        {
            collidingEnumSet.insert(enumeration.identity.key());
        }
    }
    out.collidingEnumIdentities.assign(collidingEnumSet.begin(), collidingEnumSet.end());

    // 2. Build O(1) indexes over record groups, enums, aliases, free functions, and globals.
    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        groupsByProjectAndName;
    std::unordered_map<std::pair<std::size_t, std::string>, std::size_t, ProjectKeyHash> groupByProjectAndKey;
    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        groupsByProjectAndUsr;
    groupsByProjectAndName.reserve(groups.size());
    groupByProjectAndKey.reserve(groups.size());
    for (std::size_t gi = 0; gi < groups.size(); ++gi)
    {
        const auto& group = groups[gi];
        groupByProjectAndKey.try_emplace({group.projectOrdinal, group.identity.key()}, gi);
        const auto& simpleName = group.identity.name();
        if (group.identity.containingTypes().empty())
        {
            groupsByProjectAndName[{group.projectOrdinal, simpleName}].push_back(gi);
            if (const auto sep = simpleName.find("__"); sep != std::string::npos && sep > 0)
            {
                groupsByProjectAndName[{group.projectOrdinal, simpleName.substr(0, sep)}].push_back(gi);
            }
        }
        else
        {
            // Nested C++ records (e.g. b3AlignedObjectArray<T>::less) are only directly addressable
            // through their enclosing record path, never by bare unqualified name.
            std::string dottedPath;
            std::string dottedBasePath;
            for (const auto& owner : group.identity.containingTypes())
            {
                if (!dottedPath.empty())
                {
                    dottedPath.push_back('.');
                }
                dottedPath.append(owner.name);
                if (!dottedBasePath.empty())
                {
                    dottedBasePath.push_back('.');
                }
                if (const auto sep = owner.name.find("__"); sep != std::string::npos && sep > 0)
                {
                    dottedBasePath.append(owner.name.substr(0, sep));
                }
                else
                {
                    dottedBasePath.append(owner.name);
                }
            }
            dottedPath.push_back('.');
            dottedPath.append(simpleName);
            dottedBasePath.push_back('.');
            dottedBasePath.append(simpleName);
            groupsByProjectAndName[{group.projectOrdinal, dottedPath}].push_back(gi);
            if (dottedBasePath != dottedPath)
            {
                groupsByProjectAndName[{group.projectOrdinal, dottedBasePath}].push_back(gi);
            }
            if (!group.identity.namespaceSegments().empty())
            {
                std::string nsPrefix;
                for (const auto& ns : group.identity.namespaceSegments())
                {
                    nsPrefix.append(ns);
                    nsPrefix.push_back('.');
                }
                groupsByProjectAndName[{group.projectOrdinal, nsPrefix + dottedPath}].push_back(gi);
                if (dottedBasePath != dottedPath)
                {
                    groupsByProjectAndName[{group.projectOrdinal, nsPrefix + dottedBasePath}].push_back(gi);
                }
            }
        }
        if (group.clangUsr && !group.clangUsr->empty())
        {
            groupsByProjectAndUsr[{group.projectOrdinal, *group.clangUsr}].push_back(gi);
        }
        for (const std::size_t invIdx : group.inventoryIndices)
        {
            if (invIdx >= inventory.size())
            {
                continue;
            }
            const auto& usr = inventory[invIdx].declaration.clangUsr;
            if (usr && !usr->empty())
            {
                groupsByProjectAndUsr[{group.projectOrdinal, *usr}].push_back(gi);
            }
        }
    }

    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        enumsByProjectAndName;
    std::unordered_map<std::pair<std::size_t, std::string>, std::size_t, ProjectKeyHash> enumByProjectAndKey;
    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        enumsByProjectAndEnumerator;
    enumByProjectAndKey.reserve(liveEnums.size());
    for (std::size_t ei = 0; ei < liveEnums.size(); ++ei)
    {
        const auto& e = liveEnums[ei];
        enumByProjectAndKey.try_emplace({e.projectOrdinal, e.identity.key()}, ei);
        enumsByProjectAndName[{e.projectOrdinal, e.identity.name()}].push_back(ei);
    }
    for (const auto& entry : enumEntries)
    {
        if (entry.projectOrdinal >= projectCount || entry.declaration.name.empty())
        {
            continue;
        }
        std::optional<compilation::TypeIdentity> enumId;
        if (entry.declaration.isCxx)
        {
            enumId = projectCppEnumDeclarationIdentity(entry.declaration,
                                                       graph.projects()[entry.projectOrdinal].moduleName());
        }
        else
        {
            enumId = compilation::TypeIdentity(graph.projects()[entry.projectOrdinal].moduleName(), {}, {},
                                               entry.declaration.name);
        }
        if (!enumId || !enumId->isValid())
        {
            continue;
        }
        const auto eiIt = enumByProjectAndKey.find({entry.projectOrdinal, enumId->key()});
        if (eiIt == enumByProjectAndKey.end())
        {
            continue;
        }
        for (const auto& enumerator : entry.declaration.enumerators)
        {
            if (!enumerator.name.empty())
            {
                enumsByProjectAndEnumerator[{entry.projectOrdinal, enumerator.name}].push_back(eiIt->second);
            }
        }
    }

    // Selection state and BFS worklist.
    std::vector<std::uint8_t> selectedGroup(groups.size(), 0);
    std::vector<std::uint8_t> strictlyReferencedGroup(groups.size(), 0);
    std::deque<std::size_t> worklist;
    std::vector<std::uint8_t> selectedEnum(liveEnums.size(), 0);

    const auto enqueueGroup = [&](std::size_t gi)
    {
        if (gi >= groups.size() || collidingGroupSet.contains(gi) || selectedGroup[gi])
        {
            return;
        }
        selectedGroup[gi] = 1;
        worklist.push_back(gi);
    };
    const auto selectEnumIndex = [&](std::size_t ei)
    {
        if (ei >= liveEnums.size())
        {
            return;
        }
        const auto& candidate = liveEnums[ei];
        if (collidingEnumSet.contains(candidate.identity.key()))
        {
            return;
        }
        selectedEnum[ei] = 1;
    };

    const auto seedFromCppType = [&](auto&& self, const CppType& root, std::size_t projectOrdinal,
                                     unsigned depth) -> void
    {
        if (depth > 32 || projectOrdinal >= projectCount)
        {
            return;
        }
        const CppType* type = &root;
        unsigned unwrap = 0;
        while (type != nullptr && unwrap < 64 &&
               (type->kind == CppTypeKind::Pointer || type->kind == CppTypeKind::Array ||
                type->kind == CppTypeKind::LValueReference || type->kind == CppTypeKind::RValueReference ||
                type->kind == CppTypeKind::Atomic || type->kind == CppTypeKind::FixedVector))
        {
            type = type->element.get();
            ++unwrap;
        }
        if (type == nullptr)
        {
            return;
        }
        const auto moduleName = graph.projects()[projectOrdinal].moduleName();
        if (type->kind == CppTypeKind::Record)
        {
            if (type->recordIdentity && type->recordIdentity->clangUsr && !type->recordIdentity->clangUsr->empty())
            {
                if (const auto it = groupsByProjectAndUsr.find({projectOrdinal, *type->recordIdentity->clangUsr});
                    it != groupsByProjectAndUsr.end())
                {
                    for (const std::size_t gi : it->second)
                    {
                        enqueueGroup(gi);
                    }
                }
            }
            if (const auto id = projectCppRecordTypeIdentity(*type, moduleName))
            {
                if (const auto it = groupByProjectAndKey.find({projectOrdinal, id->key()});
                    it != groupByProjectAndKey.end())
                {
                    enqueueGroup(it->second);
                }
            }
            if (type->transparentUnionMembers)
            {
                for (const auto& member : *type->transparentUnionMembers)
                {
                    self(self, member, projectOrdinal, depth + 1);
                }
            }
            return;
        }
        if (type->kind == CppTypeKind::Enumeration && type->enumIdentity && !type->enumIdentity->anonymousContext &&
            !type->enumIdentity->name.empty())
        {
            CppType unqualified = *type;
            unqualified.isConst = false;
            unqualified.isVolatile = false;
            const bool globalNsEnum = type->enumIdentity->qualifiedName == type->enumIdentity->name;
            const auto id = globalNsEnum ? std::optional<compilation::TypeIdentity>(
                                               compilation::TypeIdentity(moduleName, {}, {}, type->enumIdentity->name))
                                         : projectCppEnumTypeIdentity(unqualified, moduleName);
            if (id && id->isValid())
            {
                if (const auto it = enumByProjectAndKey.find({projectOrdinal, id->key()});
                    it != enumByProjectAndKey.end())
                {
                    selectEnumIndex(it->second);
                }
            }
            return;
        }
        if (type->kind == CppTypeKind::Function && type->function)
        {
            self(self, type->function->returnType, projectOrdinal, depth + 1);
            for (const auto& param : type->function->parameterTypes)
            {
                self(self, param, projectOrdinal, depth + 1);
            }
        }
    };

    // Index C++ type aliases by (project, name) and (project, dotted qualified name).
    const auto allAliases = compilation.cppImportedTypeAliases();
    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        aliasesByProjectAndName;
    aliasesByProjectAndName.reserve(allAliases.size() * 2);
    for (std::size_t ai = 0; ai < allAliases.size(); ++ai)
    {
        const auto& alias = allAliases[ai];
        if (!alias.declaration.name.empty())
        {
            aliasesByProjectAndName[{alias.projectOrdinal, alias.declaration.name}].push_back(ai);
        }
        if (!alias.declaration.qualifiedName.empty() && alias.declaration.qualifiedName != alias.declaration.name)
        {
            std::string dottedQualified;
            dottedQualified.reserve(alias.declaration.qualifiedName.size());
            const auto& qn = alias.declaration.qualifiedName;
            for (std::size_t pos = 0; pos < qn.size();)
            {
                if (pos + 1 < qn.size() && qn[pos] == ':' && qn[pos + 1] == ':')
                {
                    dottedQualified.push_back('.');
                    pos += 2;
                }
                else
                {
                    dottedQualified.push_back(qn[pos]);
                    ++pos;
                }
            }
            if (dottedQualified != alias.declaration.name)
            {
                aliasesByProjectAndName[{alias.projectOrdinal, std::move(dottedQualified)}].push_back(ai);
            }
        }
    }

    // Index free functions and globals by (project, name) for signature seeding.
    auto funcInvResult = collectCppSemanticFunctions(graph, compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&funcInvResult))
    {
        error = failure->message;
        return false;
    }
    const auto& functions = std::get<std::vector<CppSemanticInventoryEntry>>(funcInvResult);
    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        functionsByProjectAndName;
    functionsByProjectAndName.reserve(functions.size());
    for (std::size_t fi = 0; fi < functions.size(); ++fi)
    {
        if (!functions[fi].declaration.name.empty())
        {
            functionsByProjectAndName[{functions[fi].projectOrdinal, functions[fi].declaration.name}].push_back(fi);
        }
    }

    auto globalInvResult = collectCppSemanticGlobals(graph, compilation.cppProjectSessions());
    if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&globalInvResult))
    {
        error = failure->message;
        return false;
    }
    const auto& globals = std::get<std::vector<CppSemanticGlobalEntry>>(globalInvResult);
    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        globalsByProjectAndName;
    globalsByProjectAndName.reserve(globals.size());
    for (std::size_t gi = 0; gi < globals.size(); ++gi)
    {
        if (!globals[gi].declaration.name.empty())
        {
            globalsByProjectAndName[{globals[gi].projectOrdinal, globals[gi].declaration.name}].push_back(gi);
        }
    }

    // 3. Seed directly demanded records, enums, aliases, functions, and globals per project.
    for (std::size_t p = 0; p < demands.projects.size() && p < demands.visibleProjectsByProject.size(); ++p)
    {
        const auto& projDemands = demands.projects[p];
        const auto& visibleProjects = demands.visibleProjectsByProject[p];

        const auto seedName = [&](std::size_t visibleProj, const std::string& name, bool isTypePos)
        {
            if (const auto git = groupsByProjectAndName.find({visibleProj, name}); git != groupsByProjectAndName.end())
            {
                for (const std::size_t gi : git->second)
                {
                    if (collidingGroupSet.contains(gi))
                    {
                        if (isTypePos)
                        {
                            out.referencedCollidingGroups.push_back(gi);
                        }
                        else
                        {
                            out.expressionCollidingGroups.push_back(gi);
                        }
                    }
                    else
                    {
                        enqueueGroup(gi);
                        if (isTypePos)
                        {
                            strictlyReferencedGroup[gi] = 1;
                        }
                    }
                }
            }
            if (const auto eit = enumsByProjectAndName.find({visibleProj, name}); eit != enumsByProjectAndName.end())
            {
                for (const std::size_t ei : eit->second)
                {
                    selectEnumIndex(ei);
                }
            }
            if (const auto ait = aliasesByProjectAndName.find({visibleProj, name});
                ait != aliasesByProjectAndName.end())
            {
                for (const std::size_t ai : ait->second)
                {
                    seedFromCppType(seedFromCppType, allAliases[ai].declaration.underlyingType,
                                    allAliases[ai].projectOrdinal, 0);
                }
            }
        };

        for (const std::size_t v : visibleProjects)
        {
            for (const auto& name : projDemands.demandedTypeNames)
            {
                seedName(v, name, true);
            }
            for (const auto& name : projDemands.demandedMemberReceivers)
            {
                seedName(v, name, false);
            }
            for (const auto& name : projDemands.demandedUnqualifiedIds)
            {
                seedName(v, name, false);
                if (const auto enIt = enumsByProjectAndEnumerator.find({v, name});
                    enIt != enumsByProjectAndEnumerator.end())
                {
                    for (const std::size_t ei : enIt->second)
                    {
                        selectEnumIndex(ei);
                    }
                }
                if (const auto fIt = functionsByProjectAndName.find({v, name}); fIt != functionsByProjectAndName.end())
                {
                    for (const std::size_t fi : fIt->second)
                    {
                        const auto& decl = functions[fi].declaration;
                        seedFromCppType(seedFromCppType, decl.returnType, functions[fi].projectOrdinal, 0);
                        for (const auto& param : decl.parameters)
                        {
                            seedFromCppType(seedFromCppType, param.type, functions[fi].projectOrdinal, 0);
                        }
                    }
                }
                if (const auto gIt = globalsByProjectAndName.find({v, name}); gIt != globalsByProjectAndName.end())
                {
                    for (const std::size_t gi : gIt->second)
                    {
                        seedFromCppType(seedFromCppType, globals[gi].declaration.type, globals[gi].projectOrdinal, 0);
                    }
                }
            }
            for (const auto& opName : projDemands.demandedOperators)
            {
                if (const auto fIt = functionsByProjectAndName.find({v, opName});
                    fIt != functionsByProjectAndName.end())
                {
                    for (const std::size_t fi : fIt->second)
                    {
                        const auto& decl = functions[fi].declaration;
                        seedFromCppType(seedFromCppType, decl.returnType, functions[fi].projectOrdinal, 0);
                        for (const auto& param : decl.parameters)
                        {
                            seedFromCppType(seedFromCppType, param.type, functions[fi].projectOrdinal, 0);
                        }
                    }
                }
            }
        }
    }

    // Seed reconciled live records/enums so precompiled catalog boundaries always stay consistent.
    for (const auto& rec : reconciliations)
    {
        if (const auto it = groupByProjectAndKey.find({rec.projectOrdinal, rec.liveIdentityKey});
            it != groupByProjectAndKey.end())
        {
            enqueueGroup(it->second);
        }
        if (const auto it = enumByProjectAndKey.find({rec.projectOrdinal, rec.liveIdentityKey});
            it != enumByProjectAndKey.end())
        {
            selectEnumIndex(it->second);
        }
    }

    // 4. Transitive closure BFS: enclosing records, base classes, fields, methods, anonymous C records.
    while (!worklist.empty())
    {
        const std::size_t gi = worklist.front();
        worklist.pop_front();
        const auto& group = groups[gi];
        if (group.projectOrdinal >= projectCount)
        {
            continue;
        }

        if (!group.identity.containingTypes().empty())
        {
            auto containing = group.identity.containingTypes();
            while (!containing.empty())
            {
                const auto ownerName = containing.back().name;
                containing.pop_back();
                const compilation::TypeIdentity enclosing(group.identity.moduleName(),
                                                          group.identity.namespaceSegments(), containing, ownerName);
                if (enclosing.isValid())
                {
                    if (const auto it = groupByProjectAndKey.find({group.projectOrdinal, enclosing.key()});
                        it != groupByProjectAndKey.end())
                    {
                        enqueueGroup(it->second);
                    }
                }
            }
        }

        for (const std::size_t invIdx : group.inventoryIndices)
        {
            if (invIdx >= inventory.size())
            {
                continue;
            }
            const auto& decl = inventory[invIdx].declaration;
            for (const auto& base : decl.bases)
            {
                seedFromCppType(seedFromCppType, base.type, group.projectOrdinal, 0);
            }
            for (const auto& upcast : decl.upcasts)
            {
                if (const auto it = groupsByProjectAndUsr.find({group.projectOrdinal, upcast.baseClangUsr});
                    it != groupsByProjectAndUsr.end())
                {
                    for (const std::size_t baseGi : it->second)
                    {
                        enqueueGroup(baseGi);
                    }
                }
            }
            for (const auto& field : decl.fields)
            {
                seedFromCppType(seedFromCppType, field.type, group.projectOrdinal, 0);
            }
            for (const auto& field : decl.staticFields)
            {
                seedFromCppType(seedFromCppType, field.type, group.projectOrdinal, 0);
            }
            for (const auto& method : decl.methods)
            {
                seedFromCppType(seedFromCppType, method.returnType, group.projectOrdinal, 0);
                for (const auto& param : method.parameters)
                {
                    seedFromCppType(seedFromCppType, param.type, group.projectOrdinal, 0);
                }
            }
            for (const auto& ctor : decl.deducedConstructors)
            {
                seedFromCppType(seedFromCppType, ctor.returnType, group.projectOrdinal, 0);
                for (const auto& param : ctor.parameters)
                {
                    seedFromCppType(seedFromCppType, param.type, group.projectOrdinal, 0);
                }
            }
            for (const auto& anon : decl.anonymousCRecords)
            {
                for (const auto& field : anon.fields)
                {
                    seedFromCppType(seedFromCppType, field.type, group.projectOrdinal, 0);
                }
            }
        }
    }

    for (std::size_t gi = 0; gi < groups.size(); ++gi)
    {
        if (selectedGroup[gi])
        {
            out.demandedGroups.push_back(gi);
        }
        if (strictlyReferencedGroup[gi])
        {
            out.strictlyReferencedGroups.push_back(gi);
        }
    }
    for (std::size_t ei = 0; ei < liveEnums.size(); ++ei)
    {
        if (selectedEnum[ei])
        {
            out.demandedEnums.push_back(liveEnums[ei]);
        }
    }

    const auto dedup = [](std::vector<std::size_t>& v)
    {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
    };
    dedup(out.referencedCollidingGroups);
    dedup(out.expressionCollidingGroups);
    error.clear();
    return true;
}
} // namespace

CppRecordObservationRunResult observeCppRecords(const frontend::ProjectCompilation& compilation)
{
    const auto* graph = compilation.projectGraph();
    if (!graph)
    {
        return CppRecordObservationFailure{"project syntax has not been prepared"};
    }
    const auto& timingSink = compilation.phaseTimingSink();
    // T10-06: defer pointer-transport refinement until after demand scanning selects the used groups.
    auto cached = getOrBuildCppRecordInventoryCache(*graph, compilation.cppProjectSessions(), &compilation, true);
    if (const auto* failure = std::get_if<std::string>(&cached))
    {
        return CppRecordObservationFailure{*failure};
    }
    const auto& cache = *std::get<std::shared_ptr<const CppRecordInventoryCache>>(cached);
    CppRecordObservation result;
    result.inventory = cache.inventory;
    result.groups = cache.groups;
    auto prepared = prepareCppRecordObservation(result.inventory, result.groups);
    if (const auto* failure = std::get_if<CppRecordObservationFailure>(&prepared))
    {
        return *failure;
    }
    auto inputs = std::move(std::get<CppRecordObservationInputs>(prepared));
    result.deferredGroups = inputs.deferredGroups;

    // T10-01/T10-03: parallel read-only AST demand scan replaces both cloneSyntaxForObservation calls
    // and all 4 shadow frontend model builds (nativeLookup, lookup, members, demands).
    frontend::CppGraphReferenceDemands demands;
    {
        const basic::ScopedSubPhaseTimer scanTimer(timingSink, "names.cpp-observe-demand-scan");
        demands = frontend::scanCppReferenceDemands(*graph, compilation.units(),
                                                    compilation.lifetime().workerPoolIfCreated());
    }

    std::string error;
    std::vector<frontend::CppImportedTypeDeclaration> precompiledTypes;
    if (!metadata_detail::reconstructPrecompiledCImportedTypes(compilation.precompiledModules(), *graph,
                                                               "x86_64-pc-windows-msvc", precompiledTypes, error))
    {
        return CppRecordObservationFailure{std::move(error)};
    }
    if (!collectVisibleCRecordReconciliations(compilation, demands.visibleProjectsByProject, result,
                                              result.reconciliations, error))
    {
        return CppRecordObservationFailure{std::move(error)};
    }

    std::unordered_set<std::string> precompiledTypeKeys;
    precompiledTypeKeys.reserve(precompiledTypes.size());
    for (const auto& precompiled : precompiledTypes)
    {
        precompiledTypeKeys.insert(precompiled.identity.key());
    }

    std::unordered_set<std::size_t> collidingGroupSet;
    for (std::size_t index = 0; index < inputs.types.size(); ++index)
    {
        const auto& imported = inputs.types[index];
        if (precompiledTypeKeys.contains(imported.identity.key()))
        {
            return CppRecordObservationFailure{"live and precompiled C/C++ type identity requires reconciliation: " +
                                               imported.identity.key()};
        }
        if (imported.projectOrdinal < demands.projects.size() &&
            demands.projects[imported.projectOrdinal].declaredNativeTypeKeys.contains(imported.identity.key()))
        {
            const std::size_t gi = inputs.groupByImportedType[index];
            result.collidingGroups.push_back(gi);
            collidingGroupSet.insert(gi);
        }
    }

    LazyDemandClosureResult closure;
    {
        const basic::ScopedSubPhaseTimer closureTimer(timingSink, "names.cpp-observe-members-demands");
        if (!selectDemandedCppRecordTypes(compilation, *graph, cache, inputs, demands, precompiledTypeKeys,
                                          collidingGroupSet, result.reconciliations, closure, error))
        {
            return CppRecordObservationFailure{std::move(error)};
        }
    }

    // T10-06: refine ONLY the demanded + transitively-closed record groups.
    if (!closure.demandedGroups.empty())
    {
        const basic::ScopedSubPhaseTimer refineTimer(timingSink, "names.cpp-records-refine");
        if (!ensureCppRecordGroupsRefined(cache, compilation.cppProjectSessions(), closure.demandedGroups, error))
        {
            return CppRecordObservationFailure{std::move(error)};
        }
        for (const std::size_t gi : closure.demandedGroups)
        {
            if (gi < cache.groups.groups.size() && gi < result.groups.groups.size())
            {
                result.groups.groups[gi].status = cache.groups.groups[gi].status;
            }
        }
    }

    result.selection.referencedGroups = std::move(closure.strictlyReferencedGroups);
    result.retainedGroups = std::move(closure.demandedGroups);
    result.referencedCollidingGroups = std::move(closure.referencedCollidingGroups);
    result.expressionCollidingGroups = std::move(closure.expressionCollidingGroups);
    result.referencedEnumTypes = std::move(closure.demandedEnums);
    result.collidingEnumIdentities = std::move(closure.collidingEnumIdentities);
    return result;
}

bool selectExperimentalCppRecordTypesForCompilation(const frontend::ProjectCompilation& compilation,
                                                    std::vector<frontend::CppImportedTypeDeclaration>& output,
                                                    std::string& error)
{
    auto observed = observeCppRecords(compilation);
    if (const auto* failure = std::get_if<CppRecordObservationFailure>(&observed))
    {
        error = failure->message;
        return false;
    }
    const auto& observation = std::get<CppRecordObservation>(observed);
    auto selected = selectExperimentalCppRecordTypes(observation);
    if (const auto* failure = std::get_if<CppRecordObservationFailure>(&selected))
    {
        error = failure->message;
        return false;
    }
    auto& selectedInputs = std::get<CppRecordObservationInputs>(selected);
    // T10-02: retain ONLY the demanded + transitively-closed record groups so observeCppRecordValueForEntry
    // and all downstream frontend phases operate only on used C++ records instead of entire headers.
    std::unordered_set<std::size_t> demandedGroupSet;
    demandedGroupSet.reserve(observation.retainedGroups.size() + observation.selection.referencedGroups.size() +
                             observation.selection.expressionCandidateGroups.size());
    for (const std::size_t gi : observation.retainedGroups)
    {
        demandedGroupSet.insert(gi);
    }
    for (const std::size_t gi : observation.selection.referencedGroups)
    {
        demandedGroupSet.insert(gi);
    }
    for (const std::size_t gi : observation.selection.expressionCandidateGroups)
    {
        demandedGroupSet.insert(gi);
    }
    output.clear();
    output.reserve(demandedGroupSet.size());
    for (std::size_t i = 0; i < selectedInputs.types.size(); ++i)
    {
        if (i < selectedInputs.groupByImportedType.size() &&
            demandedGroupSet.contains(selectedInputs.groupByImportedType[i]))
        {
            output.push_back(std::move(selectedInputs.types[i]));
        }
    }
    std::unordered_map<std::pair<std::size_t, std::string>, std::string, ProjectKeyHash> reconciledByProjectAndLiveKey;
    reconciledByProjectAndLiveKey.reserve(observation.reconciliations.size());
    for (const auto& item : observation.reconciliations)
    {
        reconciledByProjectAndLiveKey.try_emplace({item.projectOrdinal, item.liveIdentityKey},
                                                  item.precompiledIdentityKey);
    }
    std::unordered_map<std::pair<std::size_t, std::string>, std::size_t, ProjectKeyHash> groupIndexByProjectAndKey;
    groupIndexByProjectAndKey.reserve(observation.groups.groups.size());
    for (std::size_t gi = 0; gi < observation.groups.groups.size(); ++gi)
    {
        const auto& item = observation.groups.groups[gi];
        groupIndexByProjectAndKey.try_emplace({item.projectOrdinal, item.identity.key()}, gi);
    }
    {
        const basic::ScopedSubPhaseTimer valueOpsTimer(compilation.phaseTimingSink(), "names.cpp-value-ops");
        for (auto& type : output)
        {
            if (const auto reconciled = reconciledByProjectAndLiveKey.find({type.projectOrdinal, type.identity.key()});
                reconciled != reconciledByProjectAndLiveKey.end())
            {
                type.reconciledIdentityKey = reconciled->second;
            }
            if (type.origin != frontend::CppImportedTypeOrigin::CppRecord || !type.objectLayout ||
                !type.deferredImportError.empty() || type.fromPrecompiledCatalog)
            {
                continue;
            }
            const auto groupIt = groupIndexByProjectAndKey.find({type.projectOrdinal, type.identity.key()});
            // L-018: one C++ definition seen by several sessions has a value layout only when it is the same definition
            //     (see the observation above). / Una definicion C++ vista por varias sesiones solo tiene layout de
            //     valor si es la misma definicion.
            if (groupIt == groupIndexByProjectAndKey.end())
            {
                continue;
            }
            const auto* group = &observation.groups.groups[groupIt->second];
            if (group->status != CppRecordGroupStatus::OneDefinition &&
                group->status != CppRecordGroupStatus::MultipleDefinitionsPointerCompatible)
            {
                continue;
            }
            const auto selected = selectCppRecordMemberDefinition(observation.inventory, *group);
            if (!selected || *selected >= observation.inventory.size())
            {
                continue;
            }
            for (const auto& upcast : observation.inventory[*selected].declaration.upcasts)
            {
                type.cppPointerUpcasts.push_back({upcast.baseClangUsr, upcast.offsetBytes});
            }
            type.cppIndirectReturn = observation.inventory[*selected].declaration.indirectReturn.value_or(false);
            type.cppHasConstructorTemplates =
                observation.inventory[*selected].declaration.hasConstructorTemplates; // T6
            // X3-04: an abstract interface NativeSharp can implement. / Una interfaz abstracta que NativeSharp puede
            //     implementar.
            {
                const auto& declaration = observation.inventory[*selected].declaration;
                std::vector<std::string> names;
                std::vector<std::string> pure;
                std::vector<std::string> pureOverloads;
                // X3-01: a record with data too, constructed by default in the object and destroyed with it. / Tambien
                // un
                //     record con datos, construido por defecto en el objeto y destruido con el.
                bool destructor = false;
                // EN: NSC-CPP-BASE-ALIGN16. A record aligned to 16 bytes (Bullet's btCollisionWorld::RayResultCallback
                //     family, btRigidBody: btVector3 members under SSE) is eligible too: the hidden storage of the
                //     class is aligned to the record (ProjectMemberModel::collectTypeMembers) and a class object is
                //     allocated with HeapAlloc, whose blocks are 16-byte aligned on Win64. A larger alignment stays
                //     out.
                // ES: NSC-CPP-BASE-ALIGN16. Un record alineado a 16 bytes (la familia RayResultCallback de Bullet,
                //     btRigidBody: miembros btVector3 con SSE) tambien es elegible: el almacenamiento oculto de la
                //     clase se alinea al record y un objeto de clase se reserva con HeapAlloc, cuyos bloques estan
                //     alineados a 16 en Win64. Una alineacion mayor queda fuera.
                bool eligible = declaration.isCxx && declaration.complete && !declaration.hasVirtualBases &&
                                declaration.sizeBits && *declaration.sizeBits >= 64 && declaration.alignmentBits &&
                                *declaration.alignmentBits <= 128 && declaration.kind != CppRecordKind::Union;
                for (const auto& method : declaration.methods)
                {
                    if (!eligible)
                    {
                        break;
                    }
                    if (method.kind == CppMethodKind::Destructor && (method.isVirtual || !method.isTrivial))
                    {
                        if (method.isDeleted || method.access != CppAccess::Public)
                        {
                            eligible = false;
                            break;
                        }
                        destructor = true;
                    }
                    if (!method.isVirtual)
                    {
                        continue;
                    }
                    // A virtual destructor stays the adapter's own (C++ must not delete a NativeSharp object). / Un
                    //     destructor virtual queda como el del adaptador.
                    if (method.kind == CppMethodKind::Destructor)
                    {
                        continue;
                    }
                    if (method.kind != CppMethodKind::Method || method.variadic)
                    {
                        eligible = false;
                        break;
                    }
                    // X3-04: overloads of one name are told apart by their C++ parameter spellings. / Las sobrecargas
                    //     de un nombre se distinguen por las escrituras C++ de sus parametros.
                    if (std::find(names.begin(), names.end(), method.name) == names.end())
                    {
                        names.push_back(method.name);
                    }
                    if (method.isPureVirtual)
                    {
                        if (std::find(pure.begin(), pure.end(), method.name) == pure.end())
                        {
                            pure.push_back(method.name);
                        }
                        std::string key = method.name + "(";
                        for (std::size_t index = 0; index < method.parameters.size(); ++index)
                        {
                            key += (index ? "," : "") + method.parameters[index].type.unqualifiedCanonicalSpelling;
                        }
                        pureOverloads.push_back(key + ")");
                    }
                }
                if (eligible && !names.empty())
                {
                    type.cppInterfaceMethods = std::move(names);
                    type.cppInterfacePureMethods = std::move(pure);
                    type.cppInterfacePureOverloads = std::move(pureOverloads);
                    type.cppInterfaceDestructor = destructor;
                    bool userConstructors = false;
                    bool defaultConstructor = false;
                    for (const auto& method : declaration.methods)
                    {
                        if (method.kind == CppMethodKind::Constructor && !method.inherited)
                        {
                            userConstructors = true;
                            const bool noArguments = std::all_of(method.parameters.begin(), method.parameters.end(),
                                                                 [](const auto& parameter)
                                                                 {
                                                                     return parameter.hasDefaultArgument;
                                                                 });
                            if (noArguments && !method.isDeleted && method.access == CppAccess::Public)
                            {
                                defaultConstructor = true;
                            }
                        }
                    }
                    type.cppInterfaceDefaultConstructible =
                        defaultConstructor || (!userConstructors && declaration.implicitLifetimeMembers &&
                                               declaration.implicitLifetimeMembers->defaultConstructor);
                }
            }
            const auto value =
                observeCppRecordValueForEntry(observation.inventory[*selected], compilation.cppProjectSessions());
            if (!value)
            {
                continue;
            }
            type.cppValueTraits = std::make_shared<const CppRecordValueTraits>(value->traits);
            type.cppValueOperations = std::make_shared<const CppRecordValueOperations>(value->operations);
            // X3-01: a C++ base with no user-declared destructor but an implicit non-trivial destructor
            // (e.g. inherited virtual destructor or non-trivial members like btCollisionDispatcherMt) still
            // needs its C++ subobject destroyed when the derived NativeSharp object is destroyed.
            if (!type.cppInterfaceMethods.empty() && !type.cppInterfaceDestructor && !value->traits.trivialDestructor)
            {
                const auto& declaration = observation.inventory[*selected].declaration;
                if (declaration.implicitLifetimeMembers && declaration.implicitLifetimeMembers->destructor)
                {
                    type.cppInterfaceDestructor = true;
                }
            }
        }
    }
    std::vector<frontend::CppImportedTypeDeclaration> enumCandidates;
    const auto* graph = compilation.projectGraph();
    if (!graph)
    {
        error = "project graph is unavailable for C enum dependencies";
        return false;
    }
    if (!provideCppEnumTypes(*graph, compilation.cppProjectSessions(), enumCandidates, error))
    {
        return false;
    }
    // EN: T19-005. The enumerators of an unnamed enum of a selected C++ record are constants of the record, with the
    //     enum's integer type and access, as C++ declares them in the record's scope.
    // ES: T19-005. Los enumeradores de un enum sin nombre de un record C++ elegido son constantes del record, con el
    //     tipo entero y el acceso del enum, como C++ los declara en el ambito del record.
    {
        auto unnamedInventory = collectCppSemanticEnums(*graph, compilation.cppProjectSessions());
        if (const auto* failure = std::get_if<CppSemanticInventoryFailure>(&unnamedInventory))
        {
            error = failure->message;
            return false;
        }
        const auto& unnamedEntries = std::get<std::vector<CppSemanticEnumEntry>>(unnamedInventory);
        std::unordered_map<std::pair<std::size_t, std::string>, std::vector<CppRecordUnnamedEnumConstant>,
                           ProjectKeyHash>
            unnamedByOwner;
        std::unordered_map<std::pair<std::size_t, std::string>, std::unordered_set<std::string>, ProjectKeyHash>
            unnamedSeenNames;
        for (const auto& entry : unnamedEntries)
        {
            if (entry.declaration.containingRecords.empty())
            {
                continue;
            }
            const auto scope = cppUnnamedEnumScope(entry.declaration);
            if (!scope)
            {
                continue;
            }
            const auto access =
                entry.declaration.access == CppAccess::Private || entry.declaration.access == CppAccess::Protected
                    ? entry.declaration.access
                    : CppAccess::Public;
            const std::pair<std::size_t, std::string> ownerKey{entry.projectOrdinal, *scope};
            auto& bucket = unnamedByOwner[ownerKey];
            auto& seen = unnamedSeenNames[ownerKey];
            for (std::size_t index = 0; index < entry.declaration.enumerators.size(); ++index)
            {
                const auto projected = projectCppUnnamedEnumConstant(entry, index);
                const auto* value = std::get_if<CppSemanticEnumConstant>(&projected);
                if (!value)
                {
                    continue;
                }
                if (seen.insert(value->name).second)
                {
                    bucket.push_back({value->name, value->typeKey, value->bits, access});
                }
            }
        }
        for (auto& type : output)
        {
            if (type.origin != frontend::CppImportedTypeOrigin::CppRecord || !type.deferredImportError.empty())
            {
                continue;
            }
            std::vector<std::string> containers;
            for (const auto& container : type.identity.containingTypes())
            {
                containers.push_back(container.name);
            }
            const auto found =
                unnamedByOwner.find({type.projectOrdinal, cppQualifiedRecordName(type.identity.namespaceSegments(),
                                                                                 containers, type.identity.name())});
            if (found == unnamedByOwner.end())
            {
                continue;
            }
            for (const auto& constant : found->second)
            {
                type.cppUnnamedEnumConstants.push_back(
                    {constant.name, constant.typeKey, constant.bits,
                     constant.access == CppAccess::Private     ? frontend::NamedTypeAccessibility::Private
                     : constant.access == CppAccess::Protected ? frontend::NamedTypeAccessibility::Protected
                                                               : frontend::NamedTypeAccessibility::Public});
            }
        }
    }
    std::set<std::string> selectedIdentities;
    std::unordered_map<std::pair<std::size_t, std::string>, std::size_t, ProjectKeyHash> outputIndexByProjectAndKey;
    outputIndexByProjectAndKey.reserve(output.size());
    for (std::size_t i = 0; i < output.size(); ++i)
    {
        selectedIdentities.insert(output[i].identity.key());
        outputIndexByProjectAndKey.try_emplace({output[i].projectOrdinal, output[i].identity.key()}, i);
    }
    auto allPrepared = prepareCppRecordObservation(observation.inventory, observation.groups);
    if (const auto* failure = std::get_if<CppRecordObservationFailure>(&allPrepared))
    {
        error = failure->message;
        return false;
    }
    const auto& candidates = std::get<CppRecordObservationInputs>(allPrepared);
    std::unordered_map<std::pair<std::size_t, std::string>, std::size_t, ProjectKeyHash> candidateIndexByProjectAndKey;
    candidateIndexByProjectAndKey.reserve(candidates.types.size());
    for (std::size_t i = 0; i < candidates.types.size(); ++i)
    {
        candidateIndexByProjectAndKey.try_emplace(
            {candidates.types[i].projectOrdinal, candidates.types[i].identity.key()}, i);
    }
    const std::unordered_set<std::size_t> collidingGroupSet(observation.collidingGroups.begin(),
                                                            observation.collidingGroups.end());
    std::unordered_set<std::size_t> processedCFieldGroups;
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (std::size_t gIdx = 0; gIdx < observation.groups.groups.size(); ++gIdx)
        {
            const auto& group = observation.groups.groups[gIdx];
            if (!selectedIdentities.contains(group.identity.key()) || processedCFieldGroups.contains(gIdx))
            {
                continue;
            }
            processedCFieldGroups.insert(gIdx);
            const auto definition = selectCppRecordMemberDefinition(observation.inventory, group);
            if (!definition || *definition >= observation.inventory.size())
            {
                continue;
            }
            const auto& record = observation.inventory[*definition].declaration;
            if (record.isCxx)
            {
                continue;
            }
            // DR1: the selected type of this group, which a field dependency that cannot be imported defers. An
            //     index, because the dependencies found below are appended to the same vector.
            std::optional<std::size_t> dependent;
            if (const auto depIt = outputIndexByProjectAndKey.find({group.projectOrdinal, group.identity.key()});
                depIt != outputIndexByProjectAndKey.end())
            {
                dependent = depIt->second;
            }
            if (dependent && !output[*dependent].deferredImportError.empty())
            {
                continue;
            }
            for (const auto& field : record.fields)
            {
                const CppType* element = &field.type;
                for (std::size_t depth = 0;
                     element && depth < 64 &&
                     (element->kind == CppTypeKind::Pointer || element->kind == CppTypeKind::Array);
                     ++depth)
                {
                    element = element->element.get();
                }
                if (!element || element->kind != CppTypeKind::Record)
                {
                    continue;
                }
                const auto identity = projectCppRecordTypeIdentity(*element, group.identity.moduleName());
                if (!identity)
                {
                    continue;
                }
                if (selectedIdentities.contains(identity->key()))
                {
                    const auto selIt = outputIndexByProjectAndKey.find({group.projectOrdinal, identity->key()});
                    if (selIt != outputIndexByProjectAndKey.end() && element->recordIdentity &&
                        element->recordIdentity->clangUsr && output[selIt->second].clangUsr &&
                        element->recordIdentity->clangUsr != output[selIt->second].clangUsr)
                    {
                        error = "C field record dependency has a different Clang USR: " + identity->key();
                        return false;
                    }
                    continue;
                }
                const auto targetIt = candidateIndexByProjectAndKey.find({group.projectOrdinal, identity->key()});
                // EN: DR1. A field whose record type is not imported (a record hidden by the access of an enclosing
                //     record, as a private record nested in a private record of a C++ class, reached through the
                //     anonymous union of that class) defers the record that declares the field: the record keeps
                //     its name and fails only where a program uses it, as any record whose import is deferred. It
                //     no longer fails the whole compilation.
                if (targetIt == candidateIndexByProjectAndKey.end())
                {
                    if (!dependent)
                    {
                        error = "C field record dependency is unavailable: " + identity->key();
                        return false;
                    }
                    output[*dependent].deferredImportError =
                        "C field record dependency is unavailable: " + identity->key();
                    break;
                }
                const auto index = targetIt->second;
                const auto& target = candidates.types[index];
                if (element->recordIdentity && element->recordIdentity->clangUsr && target.clangUsr &&
                    element->recordIdentity->clangUsr != target.clangUsr)
                {
                    error = "C field record dependency has a different Clang USR: " + identity->key();
                    return false;
                }
                const auto groupIndex = candidates.groupByImportedType[index];
                auto status = observation.groups.groups[groupIndex].status;
                // Field dependencies can be discovered after the original demand closure.
                // Refine their definitions before deciding whether pointer transport is safe.
                if (status == CppRecordGroupStatus::MultipleDefinitionsUnverified)
                {
                    auto refined = refineCppRecordGroupsForPointerTransport(
                        observation.inventory, observation.groups, compilation.cppProjectSessions(),
                        std::span<const std::size_t>(&groupIndex, 1));
                    if (const auto* failure = std::get_if<CppRecordStructuralComparisonFailure>(&refined))
                    {
                        error = failure->message;
                        return false;
                    }
                    status = std::get<CppRecordGroups>(refined).groups[groupIndex].status;
                }
                const bool colliding = collidingGroupSet.contains(groupIndex);
                if (colliding ||
                    (status != CppRecordGroupStatus::ForwardOnly && status != CppRecordGroupStatus::OneDefinition &&
                     status != CppRecordGroupStatus::MultipleDefinitionsPointerCompatible))
                {
                    const char* reason = colliding ? "identity collides with another declaration"
                                         : status == CppRecordGroupStatus::Conflict
                                             ? "record definitions conflict"
                                             : "multiple record definitions have not been verified";
                    error = "C field record dependency " + identity->key() + ": " + reason;
                    for (const auto recordIndex : observation.groups.groups[groupIndex].inventoryIndices)
                    {
                        const auto& declaration = observation.inventory[recordIndex].declaration;
                        if (!declaration.complete)
                        {
                            continue;
                        }
                        error +=
                            "\n  " + std::string(declaration.isCxx ? "C++" : "C") +
                            " usr=" + declaration.clangUsr.value_or("<unknown>") +
                            " size=" + (declaration.sizeBits ? std::to_string(*declaration.sizeBits) : "?") +
                            " align=" + (declaration.alignmentBits ? std::to_string(*declaration.alignmentBits) : "?") +
                            " odr=" + (declaration.odrHash ? std::to_string(*declaration.odrHash) : "?") +
                            " fields=" + std::to_string(declaration.fields.size());
                        if (declaration.sourceProvenance)
                        {
                            error += " source=" + declaration.sourceProvenance->sourcePath.string() + ":" +
                                     std::to_string(declaration.sourceProvenance->byteOffset);
                        }
                    }
                    return false;
                }
                selectedIdentities.insert(identity->key());
                outputIndexByProjectAndKey.try_emplace({target.projectOrdinal, target.identity.key()}, output.size());
                output.push_back(target);
                changed = true;
            }
        }
    }
    const auto selectedRecordIdentities = selectedIdentities;
    const auto addEnum = [&](const frontend::CppImportedTypeDeclaration& type)
    {
        if (selectedIdentities.insert(type.identity.key()).second)
        {
            outputIndexByProjectAndKey.try_emplace({type.projectOrdinal, type.identity.key()}, output.size());
            output.push_back(type);
        }
    };
    const std::unordered_set<std::string> collidingEnumSet(observation.collidingEnumIdentities.begin(),
                                                           observation.collidingEnumIdentities.end());
    std::unordered_map<std::pair<std::size_t, std::string>, std::size_t, ProjectKeyHash> enumCandidateByProjectAndKey;
    std::unordered_map<std::pair<std::size_t, std::string>, std::vector<std::size_t>, ProjectKeyHash>
        unscopedNestedEnumsByProjectAndOwnerKey;
    enumCandidateByProjectAndKey.reserve(enumCandidates.size());
    for (std::size_t i = 0; i < enumCandidates.size(); ++i)
    {
        const auto& candidate = enumCandidates[i];
        enumCandidateByProjectAndKey.try_emplace({candidate.projectOrdinal, candidate.identity.key()}, i);
        if (candidate.origin == frontend::CppImportedTypeOrigin::CppEnum &&
            candidate.cppEnumScoped == std::optional<bool>{false} && candidate.deferredImportError.empty() &&
            !candidate.identity.containingTypes().empty() &&
            !selectedRecordIdentities.contains(candidate.identity.key()) &&
            !collidingEnumSet.contains(candidate.identity.key()))
        {
            auto containing = candidate.identity.containingTypes();
            const auto ownerName = containing.back().name;
            containing.pop_back();
            const compilation::TypeIdentity owner(candidate.identity.moduleName(),
                                                  candidate.identity.namespaceSegments(), containing, ownerName);
            if (owner.isValid())
            {
                unscopedNestedEnumsByProjectAndOwnerKey[{candidate.projectOrdinal, owner.key()}].push_back(i);
            }
        }
    }
    for (const auto& enumeration : observation.referencedEnumTypes)
    {
        addEnum(enumeration);
    }
    for (const auto& reconciliation : observation.reconciliations)
    {
        const auto found =
            enumCandidateByProjectAndKey.find({reconciliation.projectOrdinal, reconciliation.liveIdentityKey});
        if (found == enumCandidateByProjectAndKey.end())
        {
            continue;
        }
        const auto& candidate = enumCandidates[found->second];
        if (!candidate.deferredImportError.empty())
        {
            error = candidate.deferredImportError;
            return false;
        }
        if (collidingEnumSet.contains(candidate.identity.key()))
        {
            error = "reconciled C enum conflicts with another type: " + candidate.identity.name();
            return false;
        }
        if (selectedRecordIdentities.contains(candidate.identity.key()))
        {
            error = "reconciled C enum conflicts with a selected record: " + candidate.identity.name();
            return false;
        }
        addEnum(candidate);
    }
    for (const auto& group : observation.groups.groups)
    {
        if (!selectedIdentities.contains(group.identity.key()))
        {
            continue;
        }
        const auto definition = selectCppRecordMemberDefinition(observation.inventory, group);
        if (!definition || *definition >= observation.inventory.size())
        {
            continue;
        }
        const auto& record = observation.inventory[*definition].declaration;
        // EN: T10-006. The enum of a C++ static field, or of a static method parameter or result, is imported with
        //     the record, as the enum of an instance field, even when the program does not name it.
        // ES: T10-006. El enum de un campo estatico C++, o de un parametro o resultado de metodo estatico, se importa
        //     con el record, como el de un campo de instancia, aunque el programa no lo nombre.
        // EN: T19-005. A C++ enum without `class` nested in a selected record is imported with it: its enumerators
        //     are members of the record too (`R::Green`), which the program may name without naming the enum.
        // ES: T19-005. Un enum C++ sin `class` anidado en un record elegido se importa con el: sus enumeradores
        //     tambien son miembros del record (`R::Green`), que el programa puede nombrar sin nombrar el enum.
        if (record.isCxx)
        {
            if (const auto found =
                    unscopedNestedEnumsByProjectAndOwnerKey.find({group.projectOrdinal, group.identity.key()});
                found != unscopedNestedEnumsByProjectAndOwnerKey.end())
            {
                for (const std::size_t idx : found->second)
                {
                    addEnum(enumCandidates[idx]);
                }
            }
        }
        if (record.isCxx)
        {
            std::vector<const CppType*> memberTypes;
            for (const auto& field : record.staticFields)
            {
                memberTypes.push_back(&field.type);
            }
            for (const auto& method : record.methods)
            {
                if (!method.isStatic)
                {
                    continue;
                }
                memberTypes.push_back(&method.returnType);
                for (const auto& parameter : method.parameters)
                {
                    memberTypes.push_back(&parameter.type);
                }
            }
            for (const CppType* type : memberTypes)
            {
                for (std::size_t depth = 0;
                     type && depth < 64 && (type->kind == CppTypeKind::Pointer || type->kind == CppTypeKind::Array);
                     ++depth)
                {
                    type = type->element.get();
                }
                if (!type || type->kind != CppTypeKind::Enumeration || type->isVolatile || !type->enumIdentity ||
                    type->enumIdentity->anonymousContext || !type->enumIdentity->clangUsr)
                {
                    continue;
                }
                const auto identity = projectCppEnumTypeIdentity(*type, group.identity.moduleName());
                if (!identity)
                {
                    continue;
                }
                const auto found = enumCandidateByProjectAndKey.find({group.projectOrdinal, identity->key()});
                if (found == enumCandidateByProjectAndKey.end())
                {
                    continue;
                }
                const auto& candidate = enumCandidates[found->second];
                if (candidate.origin != frontend::CppImportedTypeOrigin::CppEnum ||
                    type->enumIdentity->clangUsr != candidate.clangUsr || !candidate.deferredImportError.empty() ||
                    selectedRecordIdentities.contains(candidate.identity.key()) ||
                    collidingEnumSet.contains(candidate.identity.key()))
                {
                    continue;
                }
                // A nested enum also needs every enclosing record among the selected types.
                bool enclosed = true;
                auto containing = candidate.identity.containingTypes();
                while (enclosed && !containing.empty())
                {
                    const auto name = containing.back().name;
                    containing.pop_back();
                    const compilation::TypeIdentity enclosing(candidate.identity.moduleName(),
                                                              candidate.identity.namespaceSegments(), containing, name);
                    enclosed = enclosing.isValid() && selectedRecordIdentities.contains(enclosing.key());
                }
                if (enclosed)
                {
                    addEnum(candidate);
                }
            }
        }
        if (record.isCxx)
        {
            const auto ownerIt = outputIndexByProjectAndKey.find({group.projectOrdinal, group.identity.key()});
            if (ownerIt == outputIndexByProjectAndKey.end())
            {
                continue;
            }
            const auto& owner = output[ownerIt->second];
            if (owner.origin != frontend::CppImportedTypeOrigin::CppRecord || !owner.cppValueTraits ||
                !owner.cppValueOperations ||
                !cppRecordValueOperationsEligible(*owner.cppValueTraits, *owner.cppValueOperations))
            {
                continue;
            }
        }
        for (const auto& field : record.fields)
        {
            const CppType* type = &field.type;
            if (record.isCxx && (type->kind != CppTypeKind::Enumeration || type->isVolatile))
            {
                continue;
            }
            for (std::size_t depth = 0;
                 type && depth < 64 && (type->kind == CppTypeKind::Pointer || type->kind == CppTypeKind::Array);
                 ++depth)
            {
                type = type->element.get();
            }
            if (!type || type->kind != CppTypeKind::Enumeration || !type->enumIdentity ||
                type->enumIdentity->anonymousContext)
            {
                continue;
            }
            const auto identity = record.isCxx ? projectCppEnumTypeIdentity(*type, group.identity.moduleName())
                                               : std::optional<compilation::TypeIdentity>{compilation::TypeIdentity(
                                                     group.identity.moduleName(), {}, {}, type->enumIdentity->name)};
            if (!identity)
            {
                continue;
            }
            const auto found = enumCandidateByProjectAndKey.find({group.projectOrdinal, identity->key()});
            if (found == enumCandidateByProjectAndKey.end())
            {
                continue;
            }
            const auto& candidate = enumCandidates[found->second];
            if (record.isCxx && (candidate.origin != frontend::CppImportedTypeOrigin::CppEnum ||
                                 !type->enumIdentity->clangUsr || type->enumIdentity->clangUsr != candidate.clangUsr))
            {
                continue;
            }
            if (type->enumIdentity->clangUsr && candidate.clangUsr &&
                type->enumIdentity->clangUsr != candidate.clangUsr)
            {
                error = "C enum field dependency has a different Clang USR: " + candidate.identity.name();
                return false;
            }
            if (!candidate.deferredImportError.empty())
            {
                error = candidate.deferredImportError;
                return false;
            }
            if (collidingEnumSet.contains(candidate.identity.key()))
            {
                error = "C enum field conflicts with another type: " + candidate.identity.name();
                return false;
            }
            if (selectedRecordIdentities.contains(candidate.identity.key()))
            {
                error = "C enum field conflicts with a selected record: " + candidate.identity.name();
                return false;
            }
            addEnum(candidate);
        }
    }
    for (auto& type : output)
    {
        if (const auto reconciled = reconciledByProjectAndLiveKey.find({type.projectOrdinal, type.identity.key()});
            reconciled != reconciledByProjectAndLiveKey.end())
        {
            type.reconciledIdentityKey = reconciled->second;
        }
    }
    error.clear();
    return true;
}
} // namespace nativesharp::interop
