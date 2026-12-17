#pragma once

namespace nativesharp::language
{
enum class LanguageFeature
{
    RecordStructs,
    PrimaryConstructors,
    RawStringLiterals,
    AsyncAwait,
    AsyncStreams,
    YieldGenerators,
    DefaultInterfaceImplementations,
    ListPatterns,
    StaticConstructors,
    Decimal,
    ExtensionMethods,
    TraitOperators,
    MoveOnlyDefaults,
    LongDouble,
    ConditionDeclarations,
    StaticLocals
};
} // namespace nativesharp::language
