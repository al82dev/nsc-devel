# Plan de Ingeniería: Aceleración de Compilación, Interoperabilidad C/C++ y Contención de Memoria en `nsc`

**Base de código analizada (solo lectura):** `A:\nsc-devel\Win64`  
**Compilador medido:** `nsc` build hash `0017db889ab10421` (`--emit-project-oop-exe -O3 --progress --time`)  
**Alcance:** General para cualquier proyecto NativeSharp con interoperabilidad C/C++ (`<CppLibraryReference>`) y/o gran volumen de archivos `.ns`. Los números de referencia provienen de mediciones reales en proyectos con ~70 headers C/C++ + 957 `.ns` (`ExampleBrowser.nsproj`: **2,696.9 s / 44 min 57 s** solo en frontend, pico **8.25 GB RAM**) y un target de consola con headers C++ sobrantes (`SharedMemoryTcpServer.nsproj`: **~67.7 GB RAM** en `-O3`).

---

## 1. Diagnóstico Exacto del Problema (Evidencia en Código y Complejidad Real)

La lentitud y el consumo de memoria **no se deben a una sola causa**, sino a **7 cuellos de botella compuestos** distribuidos a lo largo del pipeline completo (`Driver` → `ClangSession` → `syntax-parse` → `names` → `members` → `method-bodies` → `HIR/MIR/LLVM -O3`).

### Resumen Cuantitativo Medido vs. Causa Raíz Exacta en Código

| Fase `--time` | Tiempo / RAM medidos | Causa raíz exacta (archivo y línea en `A:\nsc-devel\Win64`) | Complejidad actual |
|---|---:|---|---|
| `precompiled-metadata` | 30.3 s (incluso en cache hit) | `openCppGraphSessions` corre **antes** de `lookupCompilationBundle` (`PrecompiledModuleConfiguration.cpp:495` vs `:665`), secuencialmente (`CppProjectSessions.cpp:136,187`), sin compartir sesiones entre proyectos. Cada `ClangSession::initialize()` hace **4 a 12+ reparses completos de Clang desde disco** (`ClangSession.cpp:8381,8871,8934,9376,9427,9461,9060,9157,9306`) y `setTokenWatcher` hashea con SHA-256 + `getSpelling()` **cada token preprocesado** (`ClangSessionAction.cpp:93-97`). | $O(S \cdot (4\text{–}12) \cdot |\text{TU}| + |\text{Tokens}|)$ |
| `syntax-parse` | 136.3 s · **672 MB → 6.45 GB (+5.78 GB)** | `prepareCppScopedParserNames` (`ProjectCompilation.cpp:1207-1256`) + `cppScopedTypeNames` (`CppScopedTypeNames.h:18-109`) crea un `std::unordered_set<std::string>` independiente **por cada archivo × cada scope léxico** (~957 × 2.2 ≈ 2,100 sets × ~22k nombres × ~130 B ≈ **6.0 GB**), en un solo hilo, llamando `qualifiedNameLadder` ~73M veces y reteniendo `scopedNames` vivo hasta el final de `parseSyntaxUnits` (`ProjectCompilation.cpp:6099-6221`). | $O(U \cdot S_{\text{scope}} \cdot P \cdot (D+I))$ tiempo y RAM |
| `names` | **339.6 s** (5m 40s) | (1) `ProjectNameLookup::expandCppTypeAlias` (`QualifiedTypeNames.cpp:233-538`) y `resolveExpressionTypeCandidates` (`SyntaxBinding.cpp:610-687`) hacen búsqueda lineal sobre el `std::vector` plano `cppImportedTypeAliases_` copiando y reemplazando `"::" -> "."` en cada alias en **cada** `TypeSyntax` y **cada** `MemberExpression` (`a.b`).<br>(2) `observeCppRecords` (`CppSemanticRecord.cpp:5051-5454`) ejecuta un **frontend sombra completo** dentro de `names`: 2× deep-clone de AST+tokens de todos los `.ns`, 2× `ProjectNameLookup::build` mono-hilo (`workerCount=1`), 1× `ProjectMemberModel::build`, 1× `ProjectNamespaceFunctionModel::build`, 5× `enumsSnapshot()` sin caché, `compareCppRecordDefinitions` → `structurallyEquivalentRecord` → 2× recorrido completo de `TranslationUnitDecl` (`findComparableRecords`) por cada struct/clase compartida entre sesiones, y al final `selectExperimentalCppRecordTypes` (`:4881-4902`) **NO filtra por `demanded`** e importa todo de forma eager. | $O(N_{\text{expr}} \cdot L \cdot |A_{\text{cpp}}| + R_{\text{shared}} \cdot S_{\text{dup}} \cdot |\text{ClangTU}|)$ |
| `members` | **244.7 s** (4m 05s) | (1) **7× invocaciones redundantes sin caché** de `collectCppSemanticRecords` + `groupCppSemanticRecords` + `refineCppRecordGroupsForPointerTransport` (2× en `provideExperimentalCppLifetimeMethods`, 1× en `InstanceMethods`, `InstanceFields`, `StaticMethods`, `StaticFields`, `FunctionsWithRecords`), cada una disparando `recordsSnapshot()` en todas las sesiones + `LLVMContext`/`CodeGenerator` + `compareCppRecordDefinitions` (`findComparableRecords` + `std::filesystem::equivalent`).<br>(2) `collectCppSemanticLifetimeFamilies` llama `implicitLifetimeDeclarations` → `findComparableRecords` por cada record C++.<br>(3) Scans cuadráticos: `cppDemandNamespaces` (`O(OpDemands × |Funcs|)`), `provideCppSemanticEnumConstants` (`O(Demands × |Enums|)`), `bindExtensionReference` (`O(MemberExprs × |Funcs|)`), y `evaluateObjectMacroConstant` lanzando reparses de Clang. | $O(7 \cdot R_{\text{shared}} \cdot S_{\text{dup}} \cdot |\text{ClangTU}| + D_{\text{op}} \cdot |F_{\text{cpp}}|)$ |
| `method-bodies` | **1,878.8 s** (31m 19s; olas paralelas < 5 s) | (1) **Smoking Gun #1 (confirmado por `wave0_count=6`):** el bucle `cppTemplateDeductionRound_` (`ProjectCompilation.cpp:2357-2395`) llama `deduceCppTemplateCalls` (`:1981-2270`), que itera **todas las sesiones sin `break`** (`:2189-2250`). Cada llamada a `expandCFunctionMacroCall` (`ClangSession.cpp:9608-10109`) ejecuta **2 a 5 reparses completos de Clang** y al reemplazar `ast_ = std::move(unit)` (`:10074-10095`) descarta Sema y **re-reproduce todas las instanciaciones y deducciones previas** ($O(S \cdot K^2 \cdot \text{Reparse})$), más `findTagByUsr` recorriendo toda la TU sin índice.<br>(2) **Smoking Gun #2 (post-wave sin temporizador):** `EscapeAnalyzer::valueTypeCarriesNoAddress` (`EscapeAnalyzer.cpp:176-216`) barre linealmente **todo `memberModel_->members()`** en vez de usar `membersOfType(*ordinal)` y sin memoización; más loops cuadráticos en `exactBinaryReceiverDoesNotEscape`, `singlePointerObjectHoldsStaticAddress`, `CallAnalyzer.cpp:2816` y `replayArrayReferenceFlow` serial. | $O(S \cdot K^2 \cdot \text{Reparse} + |C_{\text{args}}| \cdot |M_{\text{all}}|)$ |
| Backend / `-O3` | **67.7 GB RAM** (`SharedMemoryTcpServer`) | (1) `projectOopReachableDefinitionMask` (`ProjectOopFunctionReachability.cpp:84-88`) marca **todas** las funciones de todo el `ProjectGraph` como alcanzables (no desde `Main()`), rompiendo el filtro `collectUndefinedSymbols` de `appendCppInlineObjects`.<br>(2) `emitCppInlineIR` (`ClangSession.cpp:7346-7820`) y `emitCppMemberThunkIR` (`:5142-6013`) emiten **un módulo LLVM monolítico `-O0`** con toda la clausura vague-linkage, guardan todos los IR en texto simultáneamente en `std::vector<std::string> modules`, nunca liberan `cppProjectSessions_` (`ProjectCompilation.cpp:6348`), y pasan el módulo monolítico a `LlvmOptimizer::optimize(..., default<O3>)`.<br>(3) `usePartitions` se desactiva con cualquier `forceinline` (`ProjectOopObjectGenerator.cpp:1728-1739`); `appendCStaticInlineObjects` y `appendCImplementationObjects` emiten todo sin filtrar; `.lib`/`.dll` fuerzan `referencedCppInlineOnly = false`. | Picos de decenas de GB por concurrencia + IR monolítico `-O3` |
| Diagnósticos | Confusión en reglas del lenguaje | `TemplateCollector.cpp:245-284` no valida métodos genéricos en `interface` ni `virtual`/`abstract`/`override`; `pushCollectTemplateChildren` (`:296-299`) omite `InterfaceDeclaration` y el error cae tarde en `GenericCallInference.cpp:1638` (`Stage 44`). `ProjectVirtualDispatchModel.cpp:360-371,436-444` expone `Macro A`. | Diagnóstico tardío con jerga interna |

---

## 2. Arquitectura Objetivo y Orden de Fases

El plan se divide en **5 fases ejecutables e independientes** (ordenadas por relación impacto/riesgo):

1. **Fase 0 — Telemetría Fina (`--time`)**: agregar sub-timers en las zonas hoy ciegas (`method-bodies`, `names`, `members`, `precompiled-metadata`, backend C++).
2. **Fase 1 — Eliminación de Cuellos de Botella $O(N^2)$, Cachés en Memoria y Deduplicación (sin cambiar el formato de disco ni el modelo semántico)**: ataca directamente >90% del tiempo actual (44 min → ~1–3 min) y ~5.8 GB de RAM en `syntax-parse`.
3. **Fase 2 — Rediseño del Flujo de Interop C/C++: Eliminación del Shadow Frontend, Carga *Lazy* (Bajo Demanda) y Poda del Backend `-O3`**: baja la RAM en `-O3` de 67.7 GB a <2–4 GB y elimina el costo de headers no referenciados.
4. **Fase 3 — Caché Persistente de Headers del SDK (`.nscppidx` + `.pch`) + Caché Incremental por Proyecto + Precompilación Selectiva en Instalador**: lleva las compilaciones subsecuentes de proyectos con SDKs enormes de minutos a segundos.
5. **Fase 4 — Reglas de Validación Temprana y Diagnósticos de Usuario (`interface`/genéricos/`Macro A`)**.

---

## 3. Especificación Detallada Fase por Fase (Clases, Archivos, Estructuras y Métodos)

---

### FASE 0: Instrumentación de Subfases para Validación Empírica

#### 0.1 Sub-timers en `ProjectCompilation::compileProjectMethodBodies`
- **Archivo:** `src/Frontend/ProjectCompilation.cpp:2310-2399`
- **Cambios exactos:**
  - Envolver con `ProjectPhaseTimer` (usando `phaseTimingSink_`, sin emitir líneas ruidosas en `progressSink_` salvo `--verbose`):
    - `method-bodies.deduce-cpp-calls` alrededor de `deduceCppTemplateCalls(requests)` (`:2383`).
    - `method-bodies.incorporate-cpp-ctors` alrededor de `incorporateDeducedCppConstructors(loadError)` (`:2388`).
    - `method-bodies.rebuild-ns-functions` alrededor de `buildNamespaceFunctions(loadError)` (`:2390`).

#### 0.2 Sub-timers en `ProjectMethodBodyModel::build`
- **Archivo:** `src/Frontend/Bodies/MethodBodyBuildCoordinator.cpp:890-1021`
- **Cambios exactos:**
  - Agregar `emitTiming(options.phaseTimingSink, name, start)` (usando el mismo `PhaseTimingSink` ya presente en `ProjectMethodBodyBuildOptions::phaseTimingSink`) alrededor de:
    - `method-bodies.setup` (`:925-951`: `initializeNamespaceCallableAdapters`, `validateDeclaredErrorTypes`, `initializeParameterEscapeSummaries`, `seedDemandedGenericMethods`, `createCallableWorklist`).
    - `method-bodies.waves-total` (`:954-960`).
    - `method-bodies.field-initializers` (`:963-978`).
    - `method-bodies.post-checks` (`:979-986`: `validateConstantFieldInitializers`, `verifyOutParameterAssignments`, `verifyIncompleteCValueSignatures`, `verifyRequiredFieldAssignments`, `verifySynchronousAwaits`, `validateRequiredInliningCycles`, `finalizeStorageViewCalls`).
    - `method-bodies.escape-summaries` (`:988` y sub-timer `method-bodies.escape-validate` dentro de `EscapeAnalyzer.cpp:2930`).
    - `method-bodies.class-receiver-effects` (`:989-1009`).
    - `method-bodies.array-ref-replay` (`:1010-1016`).

#### 0.3 Sub-timers en `names`, `members`, `precompiled-metadata` y objetos C++
- **Archivos:**
  - `src/Interop/Cpp/CppSemanticRecord.cpp:5051-5843`: sub-timers para `names.cpp-records-collect`, `names.cpp-records-refine`, `names.cpp-observe-lookup1`, `names.cpp-observe-lookup2`, `names.cpp-observe-members-demands`, `names.cpp-value-ops`.
  - `src/Frontend/ProjectCompilationSnapshots.cpp:275-586`: sub-timers para `members.cpp-providers`, `members.member-model-build`, `members.ns-observer`, `members.cpp-functions-provider`, `members.cpp-globals-provider`, `members.ns-model-build`.
  - `src/Driver/PrecompiledModuleConfiguration.cpp:495`: `precompiled-metadata.open-cpp-sessions`, `precompiled-metadata.bundle-lookup`.
  - `src/Driver/DriverArtifactGeneration.cpp:674-728`: `codegen.cpp-inline-ir`, `codegen.cpp-thunk-ir`, `codegen.cpp-inline-opt`.

---

### FASE 1: Correcciones Quirúrgicas de Complejidad, Cachés en Memoria y Deduplicación

Esta fase **no altera la semántica del lenguaje ni formatos de archivo**, y elimina el 90%+ del tiempo y ~5.8 GB de RAM.

---

#### 1.1 Deduplicar y Compartir `ScopedKnownTypeNames` en `syntax-parse` (6.45 GB → <800 MB, 136 s → ~3 s)

**Problema actual:** `ProjectCompilation.cpp:1207-1256` (`prepareCppScopedParserNames`) + `CppScopedTypeNames.h:18-109` + `ScopedKnownTypeNames.h:15-46` construye un `KnownTypeNameSet` (`std::unordered_set<std::string>`) completo por cada `(archivo, scope)` y nunca lo libera hasta el final de `parseSyntaxUnits`.

**Nuevas estructuras de datos:**
1. En `include/nativesharp/Parser/ScopedKnownTypeNames.h`:
   - Cambiar `Scope::names` de valor `KnownTypeNameSet` a **`std::shared_ptr<const KnownTypeNameSet> names`**.
   - Mantener exactamente la misma API de consulta (`contains(std::uint32_t offset, std::string_view name) const` checando `scope.names && scope.names->contains(name)`).
   - Opcionalmente, permitir una cadena de 2 capas en `Scope`: `std::shared_ptr<const KnownTypeNameSet> baseNames` (nombres globales/sin prefijo del proyecto, compartidos por **todos** los scopes del proyecto) + `std::shared_ptr<const KnownTypeNameSet> overlayNames` (solo los nombres adicionales expuestos por el `namespace` actual, `using Ns;` y `using Alias = Ns;`).

2. Nuevo tipo de índice compartido por proyecto en `include/nativesharp/Frontend/CppScopedTypeNames.h`:
   ```cpp
   struct CppScopedNameIndex final
   {
       std::shared_ptr<const parser::KnownTypeNameSet> allQualifiedTypes; // todas las entradas de cppTypes (compartido por todos los scopes)
       std::unordered_set<std::string> visibleNamespaces;                 // construido UNA vez por proyecto (no por scope)
       // Agrupado por namespace padre: "BulletSamples" -> {"Vec3", "Sub.Type", ...}
       // y por prefijo para resolución de sufijos en O(|tipos en el ns importado|) en vez de O(|todos los tipos C++|)!
       std::unordered_map<std::string, std::vector<std::string>> suffixesByPrefix;
   };
   ```
   - **Clave algorítmica:** Hoy `cppScopedTypeNames` itera TODOS los 35,000 `spellings` y para cada uno arma `qualifiedNameLadder` (73M llamadas). Al invertir el mapa (`suffixesByPrefix["ns"] = lista de sufijos bajo "ns."`), para un scope con namespace léxico `L` y directivas `using U1, U2` y alias `A = T`:
     - Los nombres completamente calificados ya están en `allQualifiedTypes` (compartido por puntero, 0 copias!).
     - El `overlayNames` solo agrega los elementos de `suffixesByPrefix[prefix]` para cada prefijo de `L` y cada `Ui`, y `A + "." + suf` para cada alias `A = T`.
     - **Costo por scope único:** $O(\sum_{p \in L \cup U} |\text{suffixesByPrefix}[p]|)$ en vez de $O(P \cdot (D+I))$ — típicamente 100×–1000× menos trabajo!

3. Deduplicación por firma de entorno léxico en `prepareCppScopedParserNames` (`src/Frontend/ProjectCompilation.cpp:1207-1256`):
   - Definir clave canónica de entorno de scope:
     ```cpp
     struct ScopeOverlayKey
     {
         std::size_t projectOrdinal;
         std::vector<std::string> enclosingNamespaces; // cadena de namespaces léxicos
         std::vector<std::string> usingNamespaces;     // ordenados/deduplicados
         std::vector<std::pair<std::string, std::string>> usingAliases; // ordenados
     };
     ```
   - Cachear `std::unordered_map<ScopeOverlayKey, std::shared_ptr<const parser::KnownTypeNameSet>> overlayCache` durante `prepareCppScopedParserNames`. En un proyecto de 957 archivos (donde casi todos tienen `namespace BulletSamples` + 0–3 `using`), se construyen **~5–15 overlays** en total en vez de 2,100 sets completos.
   - **Eliminar el doble escaneo de `lexicalNamespaceScopes`**: en `cppParserProjectInventories` (`include/nativesharp/Frontend/CppParserProjectInventory.h:74`), devolver/guardar `std::vector<std::vector<parser::LexicalNamespaceScope>> unitScopes` y pasarlo directamente a `prepareCppScopedParserNames` en lugar de recomputarlo en `ProjectCompilation.cpp:1227`.
   - **Liberación inmediata de `scopedNames`**: en `ProjectCompilation.cpp:6140` (justo al terminar `parallelFor` de `parse`, antes de las pasadas post-parse de líneas `6156-6219`), llamar `scopedNames.clear(); scopedNames.shrink_to_fit();`.

**Archivos y clases modificados:**
- `include/nativesharp/Parser/ScopedKnownTypeNames.h` (`ScopedKnownTypeNames::Scope`, `addScope`, `contains`).
- `include/nativesharp/Frontend/CppParserProjectInventory.h` (`cppParserProjectInventories` reutiliza `unitScopes`).
- `include/nativesharp/Frontend/CppScopedTypeNames.h` (`buildCppScopedNameIndex`, `cppScopedTypeNamesFromIndex`).
- `src/Frontend/ProjectCompilation.cpp` (`prepareCppScopedParserNames` `:1207-1256`, `parseSyntaxUnits` `:6099-6155`).

---

#### 1.2 Indexar `cppImportedTypeAliases_` y `cppImportedTypes_` en `ProjectNameLookup` (recorta gran parte de los 339.6 s de `names`)

**Problema actual:** `ProjectNameLookup::cppImportedTypeAliases_` (`ProjectNameLookup.h:720`) y `cppImportedTypes_` son `std::vector` planos escaneados linealmente en `QualifiedTypeNames.cpp:233-538` y `SyntaxBinding.cpp:610-687` con asignación y reemplazo de `"::" -> "."` en cada iteración.

**Estructuras de datos nuevas en `include/nativesharp/Frontend/ProjectNameLookup.h`:**
```cpp
struct IndexedCppTypeAliasEntry final
{
    std::size_t aliasOrdinal = 0;       // índice en cppImportedTypeAliases_
    std::string dottedQualifiedName;    // precalculado UNA vez ("ns.Type")
    std::string unqualifiedName;        // precalculado UNA vez ("Type")
};

// Mapas precalculados en ProjectNameLookup::setCppImportedTypeAliases(...) y rebuildCppTypeIndexes():
std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
    cppAliasesByDottedName_;            // "ns.Alias" o "Alias" -> ordinals en cppImportedTypeAliases_
std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
    cppImportedTypesByIdentityKey_;     // identity.key() -> ordinal en cppImportedTypes_
std::unordered_map<std::string, std::vector<std::size_t>, basic::TransparentStringHash, std::equal_to<>>
    cppImportedTypesByUsr_;             // clangUsr -> ordinals en cppImportedTypes_
std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>>
    cppAliasFirstSegments_;             // filtro rápido O(1) para descartar receptores de MemberExpression
std::unordered_set<std::size_t> reconciledCppTypeOrdinalSet_; // reemplaza scan lineal en ProjectNameLookup.cpp:319
```

**Cambios exactos por método:**
1. `ProjectNameLookup::setCppImportedTypeAliases` (`src/Frontend/ProjectNameLookup.cpp`):
   - Precomputar `dottedQualifiedName` (reemplazando `"::" -> "."` **una sola vez**) y poblar `cppAliasesByDottedName_[dotted]` y `cppAliasFirstSegments_`.
   - También indexar visibilidad por `projectOrdinal` en una matriz o bitset `visibleProjectsByOwner_` en `ProjectSetup.cpp` (evitar `std::find` repetido en `visible`).
2. `ProjectNameLookup::expandCppTypeAlias` (`src/Frontend/NameLookup/QualifiedTypeNames.cpp:233-538`):
   - **Fast-path de salida temprana:** antes de construir `qualifiedNameLadder`, si `cppAliasesByDottedName_.empty()` retornar `false` de inmediato.
   - Reemplazar Loop 1 (`:275-281`) y Loop 2 (`:291-538`) por lookup $O(1)$ en `cppAliasesByDottedName_.find(spelling)` (con `TransparentStringHash` y `std::string_view`, **cero copias de string**!).
   - Reemplazar todos los scans lineales sobre `cppImportedTypes_` (`:314,547,598,622,647,661,672,682,695,724,775`) por lookups $O(1)$ en `cppImportedTypesByIdentityKey_` / `cppImportedTypesByUsr_`.
3. `ProjectNameLookup::resolveExpressionTypeCandidates` (`src/Frontend/NameLookup/SyntaxBinding.cpp:610-687`):
   - En líneas `663-686`, reemplazar el scan lineal de `cppImportedTypeAliases_` por `cppAliasesByDottedName_.find(spelling)`. Además, si `!cppAliasFirstSegments_.contains(firstSegment)` y no hay `using` que exponga un alias con ese nombre, saltar el ladder completamente en $O(1)$.
4. `ProjectNameLookup::setCppImportedTypes` (`src/Frontend/ProjectNameLookup.cpp:100-129`) y `isReconciledCppTypeVisibleToProject` (`:319-329`):
   - Construir `unordered_map<std::string, std::size_t>` de `identity.key()` (eliminando el $O(T^2)$ de `std::count_if` + `std::find_if`), y usar `reconciledCppTypeOrdinalSet_` ($O(1)$).

---

#### 1.3 Cachear Snapshots y Construir Índices AST en `ClangSession` (recorta `members` y `names` masivamente)

**Problema actual:** Los 7 métodos `*Snapshot()` de `ClangSession` recorren toda la TU en cada llamada; `findComparableRecords` (`:4088-4126`), `findTagByUsr` (`:276-307`) y `visitNamespaceTemplates` (`:10457-10475`) hacen recorridos recursivos completos de toda la TU en cada consulta sin índice.

**Nuevos campos de caché en `ClangSession` (`src/Interop/Cpp/ClangSession.cpp`):**
```cpp
// Generación de AST: se incrementa solo cuando `ast_` cambia (p. ej. tras instanciar un template o adoptar wrapper)
std::uint64_t astGeneration_ = 0;

// Snapshots cacheados (invalidados únicamente si astGeneration_ cambia):
struct CachedSnapshots final
{
    std::uint64_t generation = 0;
    std::optional<std::vector<CppRecordDeclaration>> records;
    std::optional<std::vector<CppFunctionDeclaration>> freeFunctions;
    std::optional<std::vector<CppTypeAliasDeclaration>> typeAliases;
    std::optional<std::vector<CppEnumDeclaration>> enums;
    std::optional<std::vector<CppGlobalDeclaration>> globals;
    std::optional<std::vector<CppNamespaceDeclaration>> namespaces;
    std::optional<std::vector<CppTemplateDeclaration>> templates;
    // Índice de hashes SHA-256 de FileID -> hex digest (calculado UNA sola vez por generación)
    std::unordered_map<unsigned, std::string> fileBufferHashes;
    // Índices AST O(1) construidos con UN solo recorrido de TranslationUnitDecl:
    bool astIndexesBuilt = false;
    std::unordered_map<std::string, std::vector<const clang::RecordDecl*>> recordsByQualifiedName;
    std::unordered_map<std::string, const clang::TagDecl*> tagsByUsr;
    std::unordered_map<std::string, std::vector<const clang::NamedDecl*>> templatesByQualifiedName;
};
CachedSnapshots cache_;
```

**Cambios exactos por método en `ClangSession` (`src/Interop/Cpp/ClangSession.cpp`):**
1. **`invalidateAstCachesLocked()`**: llamado exclusivamente donde `ast_` se reemplaza o se muta con Sema (`initialize`, `instantiateClassTemplate`, `deduceFunctionTemplateCallWithExplicitLocked`, `adoptBuiltinWrappers`, `expandCFunctionMacroCall`, `declareVariableTemplateAccessor`). Incrementa `++astGeneration_` y limpia `cache_`.
2. **`ensureAstIndexesLocked()`**: un único recorrido recursivo del `TranslationUnitDecl` que llena simultáneamente `recordsByQualifiedName`, `tagsByUsr` y `templatesByQualifiedName`.
   - `findComparableRecords` (`:4088-4126`) → lookup $O(1)$ en `cache_.recordsByQualifiedName`.
   - `findTagByUsr` (`:276-307`) → lookup $O(1)$ en `cache_.tagsByUsr`.
   - `visitNamespaceTemplates` (`:7010,10457`) → lookup $O(1)$ en `cache_.templatesByQualifiedName`.
   - **Impacto directo:** `structurallyEquivalentRecord` (`:8001-8030`), `recordValueOperations` (`:5030-5065`), `implicitLifetimeDeclarations` (`:4958-5029`), y `describeCppRecordArguments` pasan de $O(|\text{ClangTU}|)$ por llamada a **$O(1)$**.
3. **Cachear los 7 `*Snapshot()`** (`recordsSnapshot`, `freeFunctionsSnapshot`, `typeAliasesSnapshot`, `enumsSnapshot`, `globalsSnapshot`, `namespacesSnapshot`, `templatesSnapshot`):
   - Cambiar firma interna/pública o retornar `const std::vector<T>&` (o copia rápida de `std::shared_ptr<const std::vector<T>>`) para evitar incluso copiar decenas de miles de structs en cada consumidor.
   - Reutilizar `cache_.fileBufferHashes` en `collectRecords` (`:3401-3409`), `collectEnums` (`:1503-1508`) y `sourceFileContentsSnapshot` (`:8282-8303`) para no re-hashear cada header con SHA-256 múltiples veces.
4. **Caché de equivalencia estructural y paths canónicos en `CppSemanticRecord.cpp`**:
   - Cachear `canonicalPathKey(const std::filesystem::path&)` en un `unordered_map` por compilación para **eliminar todas las llamadas `std::filesystem::equivalent` (syscalls Win32)** dentro de loops (`CppSemanticRecord.cpp:1414,1530,4272,4313,4342,4385`).
   - En `compareCppRecordDefinitions` (`:1491-1554`): antes de invocar `clang::StructuralEquivalenceContext`, **fast-path O(1)**: si ambos `CppRecordDeclaration` tienen el mismo `odrHash` (ya calculado en `collectRecords`!), mismo `sizeBits`/`alignmentBits`, mismo `clangUsr` y provienen del mismo `sourceFileHash` (mismo archivo físico con mismo contenido SHA-256), son **idénticos por definición** sin construir `StructuralEquivalenceContext`!
   - Cachear el resultado completo de `collectCppSemanticRecords` + `groupCppSemanticRecords` + `refineCppRecordGroupsForPointerTransport` en un objeto **`CppRecordInventoryCache`** colgado de `ProjectCompilation` (invalidado solo cuando cambia la generación de alguna sesión) para que los **8 consumidores** (`observeCppRecords`, `LifetimeMethods` ×2, `InstanceMethods`, `InstanceFields`, `StaticMethods`, `StaticFields`, `FunctionsWithRecords`) lo calculen **1 sola vez** en lugar de **8 veces**!

---

#### 1.4 Arreglar los 2 Smoking Guns de `method-bodies` (1,878.8 s → <15 s)

##### A. Smoking Gun #1 — `deduceCppTemplateCalls` y `expandCFunctionMacroCall` (`ProjectCompilation.cpp:1981-2270`, `ClangSession.cpp:9608-10109`)
1. **Cortocircuito (`break`) al resolver una solicitud (`ProjectCompilation.cpp:2189-2250`)**:
   - Pre-indexar por proyecto: `unordered_map<std::string, std::vector<CppInteropSession*>> macroSessionsByName` y `templateSessionsByName` usando `macrosSnapshot()` / `templatesSnapshot()` (cacheados).
   - Al resolver `request`: consultar **únicamente las sesiones que realmente declaran esa macro o template**, y hacer **`break` en cuanto la primera sesión resuelva satisfactoriamente la deducción** (guardando verificación de ambigüedad solo si hay más de una definición distinta del mismo nombre con distinto `sourceFileHash`!). Esto elimina el factor multiplicador $S$ (hasta 70× menos llamadas).
2. **Eliminar el reparsing $O(K^2)$ en `expandCFunctionMacroCall` (`ClangSession.cpp:9608-10109`)**:
   - **Batching por ronda de deducción (`deduceFunctionMacroCallsBatch`)**: en vez de ejecutar 2–5 `runClangSessionAction` + `ast_ = std::move(unit)` + re-reproducir todas las instanciaciones previas **por cada macro call individual**, recolectar **todas** las macros nuevas de una ronda (ej. 50 macros) por sesión:
     - Construir **UN solo buffer sintético** que incluya las 50 funciones wrapper (`__nsc_macro_call_0` .. `__nsc_macro_call_49`) con `-ferror-limit=0`.
     - Hacer **UN solo `runClangSessionAction` (o máximo 2: intento `auto` + fallback `void` para las que fallen)** para toda la ronda, adoptando `ast_` **una única vez por ronda** en lugar de $2K$–$5K$ veces!
   - **No descartar `ast_` para macros puramente evaluables o que no requieren mutar el AST principal**: si un wrapper de macro solo produce una firma `CppFunctionDeclaration` + un snippet C++ para `emitCppInlineIR` posterior, **no reemplazar `ast_` ni re-reproducir `instantiateNamedSpecializations` / `templateDeductions_`** durante `method-bodies`! Guardar el snippet aceptado en `acceptedMacroWrappers_` y parsearlo en un `ASTUnit` temporal ligero (o al final en un único batch).
   - **Normalizar claves de caché para macros con punteros**: no forzar `callSpecific = true` cuando el cuerpo de la macro no usa `#param`, `##`, `__FILE__`, `__LINE__`, `sizeof(param)` ni `typeof(param)`; cachear por `(macroName, tipos de argumentos)` en `macroWrapperByCall_` para compartir un único wrapper entre todos los call-sites con los mismos tipos.
   - **Preservar `findTagByUsr` / `visitNamespaceTemplates` en $O(1)$** usando `cache_.tagsByUsr` y `cache_.templatesByQualifiedName` (del paso 1.3).

##### B. Smoking Gun #2 — `EscapeAnalyzer::valueTypeCarriesNoAddress` y Scans Cuadráticos Post-Wave
1. **`EscapeAnalyzer.cpp:176-216` (`ProjectMethodBodyModel::valueTypeCarriesNoAddress`)**:
   - Reemplazar el bucle completo sobre `memberModel_->members()` (`:207-213`) por **`memberModel_->membersOfType(*ordinal)`** (índice ya existente en `ProjectMemberModel.cpp:987`!).
   - Agregar tabla de memoización en `ProjectMethodBodyModel`:
     `mutable std::unordered_map<std::string, bool> valueTypeNoAddressCache_;` (con manejo de ciclos mediante estado tri-valuado `InProgress / True / False`).
   - Complejidad baja de $O(|C_{\text{args}}| \cdot |F_{\text{trans}}| \cdot |M_{\text{all}}|)$ a **$O(|T_{\text{struct}}|)$ amortizado** (una vez por tipo struct en toda la compilación!).
2. **`EscapeAnalyzer.cpp:1023-1108` (ref-pointer slot scan) y `:1371-1615` (`exactBinaryReceiverDoesNotEscape`, `singlePointerObjectHoldsStaticAddress`)**:
   - Antes de los loops de `finalizeEscapeSummaries`, construir índices lineales de una sola pasada:
     - `callsByCallerCallable_` (`unordered_map<size_t, vector<size_t>>`) y `nsCallsByCallerCallable_`.
     - `constructionSitesByCallable_` y `nameBindingsByCallable_` (o por `localOrdinal`).
     - `interfacePlansByTypeOrdinal_` (evita escanear `interfaceModel_->tablePlans()` en `:1486`).
   - Reemplazar todos los scans completos sobre `calls_`, `namespaceFunctionCalls_`, `locals_`, `constructionSites_`, `nameBindings_` por consultas a los índices por callable.
3. **`CallAnalyzer.cpp:2816` (C++ factory call)**:
   - Pre-indexar en `ProjectMemberModel` un `unordered_map<std::string, std::size_t> cppFactoryConstructorsByKey_` (o por `(declaringTypeOrdinal, signatureKey)`) en vez de recorrer todo `memberModel_->members()` por cada llamada.
4. **Scans de `locals_` desde `0` durante `analyzeFieldInitializers`**:
   - En `AssignmentAnalyzer.cpp:1205,3054,3270,3391,3409`, `CallAnalyzer.cpp:1074,2483,6009,6412`, `OwnershipAnalyzer.cpp:1235,1436,1492` y `StatementAnalyzer.cpp:591`: cambiar `for (std::size_t i = 0; i < locals_.size(); ++i)` a **`for (std::size_t i = currentCallableLocalBase_; i < locals_.size(); ++i)`**.
5. **`MethodBodyCallableLifecycle.cpp:1085-1267` (`replayArrayReferenceFlow`)**:
   - Paralelizar el re-análisis de los callables candidatos usando el mismo `ProjectCallableWaveScheduler` / `workerPool` (cada shard ya es aislado: `shard->analyzeCallable(context, ignored)`!).
   - Memoizar `arrayReferenceTypeInitializationStops` por `typeOrdinal` (elimina el $O(\text{membersOfType}^2)$).
6. **`MethodBodyBuildCoordinator.cpp:412-441` (`collectConstructorDemands`) y `:831-888` (`validateRequiredInliningCycles`)**:
   - Guardar `lastScannedConstructionSiteIndex_` para escanear solo los `constructionSites_` nuevos de cada wave (en vez de re-escanear desde 0 en cada wave).
   - En `validateRequiredInliningCycles`: usar una sola `std::vector<std::uint32_t> visitStamp(M, 0)` con contador incremental `++stamp` en vez de re-asignar `std::vector<bool>(M)` por cada método `forceinline`.

---

#### 1.5 Eliminar los Scans Cuadráticos de `members` (`CppSemanticFunctionGroups`, `CppSemanticInventory`, `ProjectNamespaceFunctionModel`)

1. **`CppSemanticFunctionGroups.cpp:353-385, 500-504` (`cppDemandNamespaces` y `provideCppSemanticFunctionsImpl`)**:
   - Precomputar **una sola vez** al entrar a `selectCppSemanticDemands` un mapa `unordered_map<std::string, std::vector<std::string>> operatorNamespacesByOpName` (y `entriesByLookupName`), eliminando el scan completo de `entries` por cada demanda de operador (`O(OpDemands × |Entries|) -> O(|Entries| + OpDemands)`).
   - En `provideCppSemanticFunctionsImpl` (`:776-780`): **filtrar por `demands` ANTES** de invocar `projectCppSemanticFunctionWithRecords` (hoy proyecta TODAS las funciones de las 70 sesiones antes de filtrar!).
2. **`CppSemanticInventory.cpp:1709-1815` (`provideCppSemanticEnumConstants`) y `:724-790, 970-994` (`provideGlobalsWithLookup`)**:
   - Construir un índice `unordered_map<std::string, std::vector<EnumConstEntry>> enumConstantsByName` una sola vez sobre `entries`, convirtiendo el bucle de 5 niveles (`O(Demands × VisibleProjects × Namespaces × Enums × Enumerators)`) en lookup **$O(1)$ por demanda**.
   - Construir `unordered_map<std::string, std::vector<size_t>> globalsByName` para `selectCppSemanticGlobal` (`:724-790`).
   - En `provideGlobalsWithLookup` (`:970-994`): **batchear** los `evaluateObjectMacroConstant` en una sola invocación Clang por sesión (solo para nombres que realmente existan en el mapa de macros de esa sesión y no sean macros de sistema irrelevantes), en vez de abrir una invocación de Clang por cada `(sesión, nombre)`.
3. **`ProjectNamespaceFunctionModel.cpp:1937-1939` (`bindExtensionReference`)**:
   - Indexar `unordered_map<std::string, std::vector<std::size_t>, TransparentStringHash, std::equal_to<>> cppExtensionFunctionsByName_` al registrar funciones importadas. Reemplaza el scan lineal de toda `functions_` en cada `MemberExpression` (`a.b`) por un lookup $O(1)$ (y si el mapa está vacío, retorna de inmediato en 1 comparación).
4. **`MemberModel/OwnershipQueries.cpp:274-358` (`typeContainsThreadLocalSharedPointer`)**:
   - Memoizar resultado por `typeOrdinal` en `ProjectMemberModel` (en lugar de asignar `std::vector<unsigned char>(namedTypes().size())` por cada campo estático).
5. **`ProjectCompilation.cpp:1662-1722` (matching de especializaciones precompiladas)**:
   - Indexar `genericModel_->specializations()` por clave de especialización en un `unordered_map` en vez de bucles anidados sobre `namedTypes()`.

---

#### 1.6 Reducir Reparses en `ClangSession::initialize()` y Quitar el Token-Watcher SHA-256

1. **Filtrado de macros de sistema en `ClangSession::macroConstantsLocked()` (`ClangSession.cpp:8662-8984`)**:
   - Hoy solo se excluyen macros builtin/command-line/scratch (`:8684-8686`), incluyendo **miles de macros internos de `<windows.h>`, UCRT y MSVC STL** (`_CRT_*`, `__SAL_*`, `_In_`, etc.) que disparan los 4–6 reparses con `-ferror-limit=0`.
   - **Cambio:** omitir macros cuyo nombre empiece por `__` o `_` seguido de mayúscula (identificadores reservados de implementación C/C++), salvo lista blanca explícita de macros ABI/Win32 conocidas, **o** evaluar macros bajo demanda en `provideGlobalsWithLookup` (en lote) en lugar de probar las 20,000 macros del SDK en `initialize()`.
   - **Fusionar sondas de macros**: cuando sí se requiera probar constantes + tipos de macros en `initialize()`, enviar un único bloque combinado por fase (o aprovechar el AST ya cargado con `Sema::LookupName` / `EvaluateAsRValue` sin re-parsear el header desde disco para constantes numéricas simples como `#define FOO 123` / `0x1F` / `1.0f` / `"str"`, que representan >80% de las macros de SDKs C/C++ y pueden evaluarse directamente desde los tokens de `MacroInfo` en **0 ms y 0 reparses**!).
2. **Reemplazar `setTokenWatcher` token-por-token en `ClangSessionAction.cpp:87-98`**:
   - Hoy `capturePreprocessingFingerprint` hashea cada token con `getSpelling()` + `std::to_string` + 6× `SHA256::update`.
   - **Cambio:** como `PrecompiledModuleConfiguration.cpp:534` ya registra el **SHA-256 de cada archivo fuente incluido** (`sourceFileContentsSnapshot()`) + `optionsSnapshot()` (triple, flags, `-I`, `-isystem`, `-D`, `-U`) + `TraceCallbacks` (`__DATE__`/`__TIME__`/`__has_include`), esos datos **ya determinan de forma 100% biyectiva la secuencia de tokens preprocesados**! Eliminar `preprocessor.setTokenWatcher` (manteniendo `TraceCallbacks` solo para `#if`/`__has_include`/volátiles `__DATE__`/`__TIME__`), ahorrando millones de asignaciones de `std::string` y llamadas a SHA-256 por sesión.
3. **Compartir sesiones Clang entre proyectos y paralelizar `openCppGraphSessions` (`CppProjectSessions.cpp:102-196`)**:
   - Deduplicar sesiones por `cppSessionConfigurationIdentity(options)` (`CppSessionConfigurationIdentity.cpp:65`) usando `std::shared_ptr<CppInteropSession>` en vez de `std::unique_ptr`: si 2 proyectos referencian los mismos headers+opciones, comparten la misma sesión.
   - Abrir sesiones distintas en paralelo usando el `workerPool` del compilador (`-j`).

---

### FASE 2: Eliminación del Shadow Frontend, Carga *Lazy* de Declaraciones C++ y Contención de RAM en Backend `-O3`

#### 2.1 Eliminar el Shadow Frontend de `observeCppRecords` (`CppSemanticRecord.cpp:5051-5843`)

**Problema actual:** Dentro de `"names"`, `observeCppRecords` clona 2× el AST de todos los 957 `.ns` files y ejecuta 2× `ProjectNameLookup::build` (mono-hilo!), 1× `ProjectMemberModel::build` y 1× `ProjectNamespaceFunctionModel::build`, y al final igualmente **importa todos los records sin filtrar por demanda**.

**Rediseño exacto:**
1. **Un solo pase ligero de recolección de nombres referenciados (`CppReferenceDemandScanner`):**
   - Nuevo helper `collectCppTypeAndValueDemandsFromSyntax(units_, knownNativeTypes)` que recorre en paralelo (`syntaxWorkers`) los ASTs ya parseados de `units_` (sin clonar ningún AST ni token!) recolectando el conjunto de identificadores/nombres calificados que aparecen en:
     - `TypeSyntax` (tipos de campos, parámetros, retornos, bases, casts, `sizeof`, `new`, argumentos genéricos),
     - `MemberExpression` receptores (`Foo.Bar`),
     - `IdentifierExpression` / llamadas libres (para funciones/constantes/enums C++).
   - **Costo:** <20 ms en paralelo para 957 archivos, 0 clones de AST, 0 `ProjectNameLookup::build` sombra, 0 `ProjectMemberModel::build` sombra!
2. **Selección *lazy* con clausura transitiva de tipos (`selectDemandedCppRecordTypes`):**
   - A partir del inventario de records/enums/aliases del proyecto (indexado por nombre en $O(1)$):
     - Sembrar solo los records/enums/aliases cuyo nombre aparezca en `CppReferenceDemandScanner` (más tipos visibles en `public` si el target es `.lib`/`.dll`).
     - Cerrar transitivamente por **bases**, **tipos de campos** (solo cuando el record es usado por valor o se accede a un campo), **tipos de parámetros/retorno de funciones/métodos efectivamente demandados**, y **reconciliación entre proyectos** (`refineCppRecordGroupsForPointerTransport` solo sobre los grupos demandados!).
   - Resultado: en vez de importar 10,000–40,000 records C++ de `<windows.h>` + Bullet + SDL3 + ImGui + OpenCL, solo entran a `ProjectNameLookup` y `ProjectMemberModel` los ~200–800 records realmente usados por el código `.ns`.
3. **Proyección bajo demanda de miembros C++ en `ProjectMemberModel`:**
   - Los 5 providers (`LifetimeMethods`, `InstanceMethods`, `InstanceFields`, `StaticMethods`, `StaticFields`) solo proyectan miembros de los `selectedCppTypes` ya filtrados por demanda (y leen del `CppRecordInventoryCache` único, nunca vuelven a llamar `collectCppSemanticRecords`).
   - En `ProjectCompilation.cpp:1356,3466` y `ProjectCompilationSnapshots.cpp:308-311`: rehabilitar los snapshots precompilados de librerías `.nsmeta` (NativeSharp.Core, etc.) cuando los tipos C++ no alteran el espacio de nombres de esos módulos precompilados.

---

#### 2.2 Arreglar el Desbordamiento de 67.7 GB RAM en Backend `-O3`

**Cambios exactos por archivo y clase:**

1. **Podar funciones muertas antes de emisión de objetos en ejecutables (`src/LLVM/ProjectOopFunctionReachability.cpp:57-117`):**
   - Hoy `projectOopReachableDefinitionMask` marca **todas** las funciones no-transported de todo el `ProjectGraph` (`lines 84-88`).
   - **Cambio:** cuando el producto es un **ejecutable** (`!isLibraryProduct`), sembrar la máscara de alcanzabilidad únicamente desde:
     - `Main` (entry point),
     - constructores estáticos / inicializadores de módulo (`moduleInitializationPlan`),
     - funciones `[Export]` / callbacks pasados a C (`delegate` / puntero a función),
     - tablas virtuales (`vtable`) e `itable` únicamente de clases realmente construidas (o de forma conservadora, de clases alcanzables desde las raíces).
   - Propagar BFS por llamadas, delegados, construcciones y destructores.
   - **Impacto:** si un proyecto de consola (`SharedMemoryTcpServer`) referencia código compartido que incluye wrappers de GUI no invocados desde `Main()`, esos wrappers ya **no** se compilan a `program-*.obj`, ya **no** dejan símbolos COFF sin definir de SDL3/ImGui/GLEW, y `appendCppInlineObjects` los descarta limpiamente!

2. **Liberar `ClangSession` / HIR / MIR cuando ya no se necesitan (`DriverArtifactGeneration.cpp:674-728`, `ProjectCompilation.cpp:6348`):**
   - Ordenar la emisión en `generateProjectObjects`:
     1. Emitir `program-*.obj` (NativeSharp).
     2. Liberar HIR (`ProjectCompilation::releaseHirForCodegen()`) y estructuras temporales de frontend que ya no usa el generador de objetos C++.
     3. Extraer `undefinedSymbols` de `bundle.objectFiles()`.
     4. Emitir y optimizar objetos C++ **en streaming (uno por uno o en lotes pequeños, NUNCA reteniendo todos los IR textuales en `std::vector<std::string> modules`)**, liberando el `llvm::Module` y el string IR inmediatamente después de escribir cada `.obj` a disco.
     5. Al terminar con una `ClangSession`, destruir su `ASTUnit` (`session->releaseAst()`).

3. **Particionar `emitCppInlineIR` y `emitCppMemberThunkIR` (`ClangSession.cpp:7346-7820`, `5142-6013`) y eliminar la compilación monolítica `-O0 → default<O3>`:**
   - **Particionamiento por tamaño de módulo:** en `emitCppInlineIR` (`:7346-7820`) y `emitCppMemberThunkIR` (`:5142-6013`), particionar los símbolos demandados en chunks acotados (ej. máximo 128–256 funciones/thunks por módulo LLVM) en vez de meter todo el SDK en un único módulo `"nsc.cpp.inline"` / `"nsc.cpp.thunk"`.
   - **Evitar serializar y re-parsear IR textual (`LlvmModule::parseText`):** pasar directamente el `std::unique_ptr<llvm::Module>` generado por `clang::CreateLLVMCodeGen` al `LlvmOptimizer` (o usar bitcode binario en memoria), eliminando copias gigantes de strings IR en `DriverArtifactGeneration.cpp:353-513` y `CppLifetimeObjectEmitter.cpp:36-55`.
   - **No emitir toda la clausura vague-linkage sin filtro:** en `emitCppInlineIR` (`:7664-7693`) y `emitCppMemberThunkIR` (`:5937`), después de `clang::CreateLLVMCodeGen`, ejecutar un pase rápido de **internalización + `GlobalDCE`** sobre los símbolos que no estén en `requestedUndefinedSymbols` **ANTES** de correr `default<O3>`! Así `default<O3>` nunca optimiza miles de funciones inline/template no usadas del header.
   - **Configurar `CodeGenOpts.OptimizationLevel` en Clang** acorde al `-O` pedido (para que Clang genere atributos `optnone` ausentes y metadatos limpios desde el inicio) o aplicar `GlobalDCE` + `StripDeadPrototypes` antes de `default<O3>`.
   - **Filtrar `appendCStaticInlineObjects` (`DriverArtifactGeneration.cpp:117-250`) y `appendCImplementationObjects` (`:77-115`)** contra `undefinedSymbols` en ejecutables (hoy emiten todas las funciones C `static inline` y todas las unidades `Implementation="MACRO"` incondicionalmente).
   - **Error explícito si `collectUndefinedSymbols` falla (`DriverArtifactGeneration.cpp:341-346`)**: no hacer fallback silencioso a emitir *todos* los símbolos de todos los headers.

4. **Arreglar el colapso de particiones y la explosión de declaraciones en `ProjectOopObjectGenerator`:**
   - En `ProjectOopCodePartition.cpp:337-345` (`collectPartitionNodeDependencies`): agregar a `unit.declarationOrdinals` únicamente los destructores C++ (`isCppExternal && destructor`) de tipos realmente construidos/destruidos en esa unidad, en vez de **todos** los destructores C++ del `mirModel`.
   - En `ProjectOopObjectGenerator.cpp:1728-1739` (`requiresWholeModuleInlining`): no colapsar todo el programa a 1 módulo monolítico solo porque exista una función `forceinline`; en su lugar, incluir el cuerpo de las funciones `forceinline` (marcadas `available_externally` / `internal`) en las particiones que las invocan (igual que `isTransportedInlineBody`), manteniendo las particiones activas y limitando la concurrencia de unidades `-O3` según presupuesto de RAM (`--o3-max-parallel-units` o límite conservador de 4–6 unidades simultáneas en `-O3` en lugar de 17 simultáneas con IR textual en memoria).
   - En `OopLlvmDeclarations.cpp:511-513,826-834` y `OopLlvmStaticState.cpp:35-42`: incluso cuando `usePartitions == false`, emitir únicamente las declaraciones de `mirModel.functions()` y `mirModel.staticFields()` referenciadas por el conjunto alcanzable (no las decenas de miles de funciones/globales C++ no usadas).

---

### FASE 3: Caché Persistente de Headers del SDK (`.nscppidx` + `.pch`) + Caché Incremental por Proyecto + Precompilación Selectiva

Esta fase materializa el diseño de caché persistente de headers del SDK y corrige el orden del `compilation-bundle-cache`.

#### 3.1 Reordenar `compilation-bundle-cache` antes de abrir sesiones Clang (`PrecompiledModuleConfiguration.cpp:478-688`)
- **Problema actual:** `openCppGraphSessions` corre en línea `495` **antes** de `lookupCompilationBundle` (`:665`), haciendo que incluso un cache hit del bundle completo pague el parseo completo de Clang.
- **Cambio exacto:**
  1. Guardar junto al bundle (en `compilation-bundles/<key>.deps`) la lista de archivos C++ transitivos y sus hashes (`clang-session:*:source:<path>` + `options`).
  2. En `configurePrecompiledModules`: antes de llamar `openCppGraphSessions`, calcular el hash rápido de `CppSessionOptions` + verificar en disco `(mtime, size, SHA-256)` de los headers listados en el manifiesto cacheado del bundle (usando `input-digests/`).
  3. Si todos los inputs `.ns` + `.nsmeta` + headers C++ coinciden → **restaurar el bundle directamente sin abrir ninguna `ClangSession` (0 ms de Clang)**.

#### 3.2 Formato Binario de Caché de Headers del SDK: `.nscppidx` + `.pch`

**Ubicación de dos niveles:**
- **Nivel 1 — Caché compartida del SDK (solo lectura / pre-poblada por instalador o CLI `nsc index-cpp-sdk`):**
  `<sdk-root>/cache/<config-hash>/<lib-name>.nscppidx` (+ `<lib-name>.pch` opcional para templates C++).
  - Nueva opción CLI / variable: `--cpp-header-cache=<dir>` (por defecto busca `cache/` junto a los include roots del SDK, y escribe resultados nuevos en `<project>/obj/nativesharp/cpp-cache/`).
- **Nivel 2 — Caché local incremental del proyecto:**
  `<project>/obj/nativesharp/cpp-cache/<session-fingerprint>.nscppidx` + `template-instantiations.nscppinc`.
  - Cuando el usuario agrega una nueva `<CppLibraryReference>` al `.nsproj`, las librerías previas siguen siendo hits en caché y solo se indexa la librería nueva (o la nueva instanciación de template C++).

**Clave de identidad determinista (`CppHeaderCacheKey`):**
SHA-256 de:
1. Versión del formato `.nscppidx` + build hash de `nsc` + versión de Clang.
2. `cppSessionConfigurationIdentity(options)` (triple, CPU, lenguaje C/C++, estándar, `volatileMode`, `rtti`, `exceptions`, macros `-D`/`-U`, paths de include relativos/normalizados, contenido virtual de `__nsc_header_group.h`).
3. Fingerprint de archivos fuente transitivos (path normalizado + tamaño + mtime/SHA-256, reutilizando el `sourceFileContentsSnapshot` ya existente).

**Estructura binaria exacta de `.nscppidx` (diseñada para acceso `mmap` / lectura $O(1)$ sin deserializar todo):**
```
Header (64 bytes):
  magic = "NSCPPIDX", version, flags, configHash[32], sectionTableOffset

Secciones independientes (cargadas bajo demanda):
  1. DependencyTable: lista de (relativePath, fileSize, sha256) para validación rápida de frescura (<2 ms)
  2. StringPool: bloque contiguo UTF-8 (offsets uint32, cero std::string al mapear!)
  3. NameHashIndex: tabla hash open-addressing (FNV/xxHash64 -> {kind, sectionOrdinal})
     -> usada DIRECTAMENTE en `syntax-parse` para saber si un nombre es tipo C++ sin cargar records!
  4. NamespaceTable: namespaces C++ + USRs
  5. TypeAliasTable: (dottedName, unqualifiedName, targetTypeRef, clangUsr) — ya normalizado con '.'
  6. EnumTable + EnumeratorHashIndex: (enumName, underlyingType, enumerators[])
  7. RecordSummaryTable (ligero, 48 B/record): (qualifiedName, clangUsr, sizeBits, alignBits, odrHash, flags, detailOffset)
  8. RecordDetailBlob (leído SOLO para los records demandados!): campos, bases, métodos, ctors, dtors, valueOps
  9. FunctionHashIndex + FunctionDetailBlob: free functions y operadores indexados por nombre/operador
  10. GlobalAndMacroTable: globales extern + constantes de macros ya evaluadas
  11. TemplateSummaryTable: nombres de ClassTemplate / FunctionTemplate / AliasTemplate (para saber si requiere abrir `.pch`)
```

**Flujo de compilación con `IndexedCppSession` (nueva subclase de `CppInteropSession`):**
- Nueva clase `IndexedCppSession : public CppInteropSession` en `src/Interop/Cpp/IndexedCppSession.cpp` (y factory `CppCachedSessionFactory` que envuelve `CppClangSessionFactory`):
  1. Al abrir una sesión: calcula `CppHeaderCacheKey`, busca `.nscppidx` en Nivel 1 (`<sdk>/cache/`) y Nivel 2 (`obj/nativesharp/cpp-cache/`), valida `DependencyTable` con stat/hash.
  2. **En Cache Hit:** construye `IndexedCppSession` sobre el `.nscppidx` mapeado en memoria **sin instanciar `clang::ASTUnit` ni abrir Clang!**
     - `syntax-parse`, `names`, `members`, `method-bodies` (para todo código C y C++ no-template, que es >95% de Win32/DirectX/SDL3/ImGui/Bullet C-API y clases concretas) se resuelven **100% desde `.nscppidx` en milisegundos**.
     - **Apertura *lazy* de Clang + `.pch`:** únicamente si `applyCppTemplateUses`, `deduceCppTemplateCalls`, `emitCppInlineIR` o `emitCppMemberThunkIR` necesita una instanciación template nueva o emitir código inline C++ no presente en la caché de objetos, `IndexedCppSession::ensureClangMaterialized()` carga el `.pch` correspondiente (`-include-pch <lib>.pch` en `ClangInvocationBuilder.cpp`, evitando re-parsear los headers del SDK!) y persiste la nueva instanciación en `template-instantiations.nscppinc`.
  3. **En Cache Miss:** delega a `CppClangSessionFactory::open`, escribe atómicamente (`.tmp` + rename) `<key>.nscppidx` y (si la librería contiene templates o funciones `inline` C++) emite `<key>.pch` (`clang::GeneratePCHAction`) para compilaciones futuras.

#### 3.3 Precompilación Selectiva en el Instalador del SDK (vcpkg / CMake)
Complemento del lado del SDK (`X:\sdk` — fuera de `nsc`, en los scripts de instalación del SDK):
- **Compilar siempre a `.lib`/`.dll` + header solo de declaraciones:** Dear ImGui (`imgui.lib`), `stb_image`/`stb_truetype`/`stb_image_write` (`stb.lib`), `tinyobjloader`, `miniaudio`, parsers XML/JSON, etc. (nunca pasar `Implementation="MACRO"` con `-O3` en cada proyecto usuario).
- **Precompilar selectivamente en librerías matemáticas C++ (GLM / Eigen / Bullet):**
  - Compilar en `.lib` las **instanciaciones explícitas comunes** (`glm::vec2/3/4`, `mat3/4`, `quat`, `Eigen::Matrix4f`, `MatrixXf`, solvers `LU`/`QR`/`SVD`/`LLT`) y funciones grandes (`inverse`, `decompose`, etc.).
  - **Conservar `inline`** (o `.lib` con ThinLTO) en operadores aritméticos triviales de 1–5 instrucciones (`operator+`, `dot`, `operator[]`) para no perder inlining ni vectorización SIMD en `-O3`.
- Ejecutar `nsc --build-cpp-cache <sdk-manifest>` al final del instalador del SDK para dejar `<sdk>/cache/*.nscppidx` + `*.pch` listos antes de que el usuario compile su primer proyecto.

---

### FASE 4: Validación Temprana y Diagnósticos Limpios del Lenguaje

#### 4.1 Rechazar Métodos Genéricos en `interface` y `virtual`/`abstract`/`override` Desde la Declaración
- **`src/Frontend/Generics/TemplateCollector.cpp:245-284`** (`ProjectGenericModel::collectGenericMethodTemplate`):
  - Verificar si `parent != nullptr && parent->kind() == ast::AstNodeKind::InterfaceDeclaration`:
    - Distinguir `trait` (`auxiliaryText() == "nsc-trait" || auxiliaryText() == "nsc-meta:nsc-trait"`, reutilizando el helper de `ProjectInterfaceModel.cpp:46-55`) de `interface` normal.
    - Si es `interface` (no `trait`), reportar error claro en `node->range()` y retornar sin registrar el template:
      > *"Interface method '<name>' cannot declare generic type parameters because interface dispatch uses a fixed vtable without runtime generic instantiation. Use a generic interface (e.g. `IStorage<T>`) or a non-generic interface with a generic wrapper."*
  - Verificar `node->kind() == ast::AstNodeKind::MethodDeclaration` con `KwVirtual`, `KwAbstract` o `KwOverride`:
    - Reportar error claro en `node->range()` y retornar sin registrar el template:
      > *"Method '<name>' cannot be both generic and virtual/abstract/override because dynamic dispatch uses a fixed vtable."*
    - *(Antes de activar el rechazo de `virtual` genérico no-abstracto, auditar los tests existentes vinculados al workaround `directGenericVirtualSpecializations_` en `ProjectVirtualDispatchModel.cpp:372-386` para actualizar cualquier test legado que dependiera de ese workaround.)*
- **Defensa en profundidad en `src/Frontend/MemberModel/BuildAndDeclaration.cpp:843` + `MemberInitialization.cpp:43-58`:**
  - Junto a `validateExportedGenericMember`, validar los mismos predicados si algún camino AST no pasó por `TemplateCollector` (evitando duplicar el diagnóstico mediante flag o centralizando la emisión en `TemplateCollector`).

#### 4.2 Limpiar Terminología Interna en Diagnósticos Públicos
- **`src/Frontend/Generics/GenericCallInference.cpp:1626-1640`**:
  - Reemplazar `"has no visible Stage 44 generic method template"` / `"visible Stage 44 generic method templates"` por:
    - `"generic call '<name><...>' does not match any visible generic method declaration"` (y variante de ambigüedad sin `"Stage 44"`).
    - Si el receptor es una `interface` que declara un método con ese nombre, emitir nota explicativa específica.
- **`src/Frontend/ProjectVirtualDispatchModel.cpp:256-272, 360-371, 436-444`**:
  - Reemplazar `"use override in the Macro A language subset"` / `"explicit new-slot hiding is outside Macro A"` por mensajes claros de regla del lenguaje:
    - `"method '<name>' hides an inherited virtual method; declare it with 'override'"`
    - `"virtual method '<name>' cannot hide inherited non-virtual method '<base>.<name>'; mark the base method 'virtual' and use 'override', or rename the method"`

---

## 4. Invariantes y Riesgos a Preservar

1. **Determinismo de claves de caché (`artifact-cache` y `compilation-bundle-cache`):** el orden de `DependencyTable`, `NameHashIndex` y `cppSessionConfigurationIdentity` debe ser estrictamente determinista (ordenado por path normalizado / clave lexicográfica) para evitar falsos cache misses entre corridas.
2. **Semántica de `nsc-trait` vs `interface`:** ambos comparten `AstNodeKind::InterfaceDeclaration`; toda validación de métodos genéricos en interfaces debe preservar los traits estáticos (`nsc-trait`).
3. **Macros sensibles al sitio (`__FILE__`, `__LINE__`, `#x`, `##`):** en la normalización de `macroWrapperByCall_` (Fase 1.4), mantener `callSpecific = true` cuando el cuerpo de la macro contenga tokens `#`, `##`, `__FILE__`, `__LINE__` o `__FUNCTION__`.
4. **Visibilidad entre proyectos en `ProjectGraph`:** en la deduplicación de `ScopedKnownTypeNames` (Fase 1.1) y `CppRecordInventoryCache` (Fase 1.3), la clave siempre incluye `projectOrdinal` (o la clausura exacta de proyectos visibles) para que un proyecto nunca vea tipos C++ de un proyecto que no referencia.
5. **Librerías `.lib`/`.dll` con superficie pública:** la poda de reachability desde `Main()` (Fase 2.2) aplica únicamente a productos ejecutables (`!isLibraryProduct`); las librerías deben seguir sembrando su superficie `public`/`protected` igual que hoy (`NSC-LIMIT-018`).
6. **Pruebas existentes de `nsc`:** verificar `directGenericVirtualSpecializations_` (`ProjectVirtualDispatchModel.cpp:372-386`) y tests que validen texto exacto de diagnósticos antes de cambiar las cadenas de `Stage 44` / `Macro A`.

---

## 5. Plan de Verificación y Métricas Objetivo

| Benchmark / Prueba | Estado Actual (`0017db889ab10421`) | Objetivo tras Fase 1 | Objetivo tras Fase 2 + Fase 3 (caché tibia) |
|---|---:|---:|---:|
| `ExampleBrowser.nsproj` (`-O3`, 957 `.ns` + ~70 headers) — `syntax-parse` | 136.3 s · **6.45 GB RAM** | < 5 s · **< 1.0 GB RAM** | < 2 s · **< 600 MB RAM** |
| `ExampleBrowser.nsproj` — `names` | 339.6 s | < 15 s | < 3 s |
| `ExampleBrowser.nsproj` — `members` | 244.7 s | < 15 s | < 3 s |
| `ExampleBrowser.nsproj` — `method-bodies` | 1,878.8 s | < 30 s | < 10 s |
| `ExampleBrowser.nsproj` — Frontend total | **44 min 57 s (8.25 GB)** | **~1–1.5 min (< 2 GB)** | **< 20 s (< 1 GB)** |
| `SharedMemoryTcpServer.nsproj` (`-O3` con headers extra) — Pico RAM | **67.7 GB (abortado)** | < 12 GB | **< 2 GB** (y build exitoso) |
| Build incremental sin cambios (`compilation-bundle-cache` hit) | > 30 s (reparsea Clang) | > 30 s | **< 1 s** (0 Clang) |
| Test de método genérico en `interface` (`Platformer2D`) | Error tardío `Stage 44` en call-site | — | Error claro en declaración de `interface` (Fase 4) |

### Secuencia Recomendada de Validación al Implementar
1. Correr la suite completa de tests existentes de `A:\nsc-devel\Win64` después de **cada sub-paso** (1.1 → 1.2 → 1.3 → 1.4 → 1.5 → 1.6 → 2.1 → 2.2 → 3.x → 4.x).
2. Ejecutar `nsc --emit-project-oop-exe ... --progress --time` sobre:
   - Un proyecto pequeño sin C++ (verificar regresión 0).
   - `001_BasicDemo\BasicExampleGui.nsproj` (interop C++ mediana).
   - `037_SharedMemory\tcp\SharedMemoryTcpServer.nsproj` (validar desaparición del pico de 67.7 GB en `-O3`).
   - `039_ExampleBrowser\ExampleBrowser.nsproj` (validar reducción de 44 min → segundos y generación completa de `ExampleBrowser.exe` en `-O3`).
3. Verificar paridad binaria/funcional ejecutando los ejecutables compilados (`BasicExampleGui.exe`, `ExampleBrowser.exe`) y un proyecto consumidor de `ISettingsStorage` para validar los nuevos diagnósticos de Fase 4.
