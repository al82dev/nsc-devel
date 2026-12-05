# Plan Operativo por Tandas: Aceleración de Compilación, Interoperabilidad C/C++ y Contención de Memoria en `nsc`

**Documento de diseño base:** [plan-aceleracion-interop.md](plan-aceleracion-interop.md) · [limitaciones-nativesharp.md](limitaciones-nativesharp.md)  
**Repositorio objetivo:** `A:\nsc-devel\Win64` (Tandas 01–17) · Instalador SDK externo (Tanda 18)  
**Compilador de línea base:** `nsc` build hash `0017db889ab10421`

---

## Metodología Obligatoria de Ejecución (NO NEGOCIABLE)

1. **Durante la implementación de los ítems de una tanda (`TK-01` .. `TK-N`):**
   - **ESTRICTAMENTE PROHIBIDO compilar** (ni targets parciales, ni archivos individuales, ni `nsc`).
   - **ESTRICTAMENTE PROHIBIDO ejecutar pruebas** (ni baterías completas, ni subconjuntos, ni `ctest`, ni benchmarks, ni baselines).
   - **Verificación exclusivamente estática:** validar manualmente en código fuente todos los headers, firmas, tipos, `const`/calificadores, `#include`, call-sites, overrides de interfaces/mocks, lifetime de memoria y determinismo.
   - Se implementan **TODOS** los ítems de la tanda actual de corrido hasta llegar a la compuerta `TK-GATE`.
2. **Al terminar el 100% de los ítems de la tanda (`TK-GATE`):**
   - **Solo en ese momento se compila**, y **únicamente en modo Release (`-O3`)** (una sola configuración; prohibido compilar Debug o múltiples configuraciones).
   - **No se corren pruebas ni baselines en `TK-GATE`** (las baterías de pruebas y baselines se ejecutarán después con la infraestructura del **NSC Builder**).
   - Si la compilación Release reporta errores:
     1. Revisar **todos** los errores reportados.
     2. Corregir **todos los errores de golpe** (sin compilar entre error y error).
     3. Volver a compilar en Release (`-O3`).
     4. Repetir el ciclo completo hasta obtener compilación limpia (`0 errores`).
3. **Regla estricta de avance entre tandas (*Strict Gate*):**
   - **No se puede iniciar ningún ítem de la Tanda $K+1$ mientras quede un solo ítem de la Tanda $K$ en `Pendiente`, `En progreso` o `Bloqueado`, o mientras `TK-GATE` no esté en `Implementado`.**
   - Si aparece un subproblema inesperado durante la implementación o al corregir errores en `TK-GATE`, se documenta como sub-ítem explícito (`TK-XXa`) dentro de la misma tanda y se cierra antes de avanzar.

### Estados permitidos por ítem
- `[ ]` **`Pendiente`** — aún no iniciado.
- `[~]` **`En progreso`** — implementación activa en curso.
- `[x]` **`Implementado`** — cambio aplicado y revisado estáticamente (y compilado limpio en Release cuando cierre `TK-GATE`).
- `[-]` **`Diferido`** — pospuesto por decisión explícita; no se aplica por ahora y no bloquea la compuerta de la tanda.
- `[!]` **`Bloqueado`** — detenido por causa documentada (`Bloqueo: <causa exacta>`).

---

## Tablero Maestro de Control de Tandas

| Tanda | Nombre | Depende de | Ítems | Estado de Tanda | Compuerta (`Release -O3`) |
|---|---|---|---:|---|---|
| **T01** | Telemetría fina (`--time`) en frontend, interop y codegen | — | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T02** | Deduplicación y compartición de `ScopedKnownTypeNames` (`syntax-parse`) | T01 | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T03** | Indexación $O(1)$ de `cppImportedTypeAliases_` y `cppImportedTypes_` (`names`) | T02 | 8 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T04** | Índices AST $O(1)$ y caché de snapshots por generación en `ClangSession` | T03 | 9 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T05** | `CppRecordInventoryCache` y fast-path de equivalencia estructural (8× → 1×) | T04 | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T06** | Cortocircuito en `deduceCppTemplateCalls` y batching de `expandCFunctionMacroCall` | T05 | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T07** | Eliminación de loops cuadráticos en `EscapeAnalyzer` y post-wave de `method-bodies` | T06 | 9 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T08** | Eliminación de scans cuadráticos en `members` (funciones, enums, globales, extensiones) | T07 | 8 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T09** | Optimización de `ClangSession::initialize()`, reemplazo de `setTokenWatcher` y sesiones paralelas | T08 | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T10** | Eliminación del shadow frontend en `observeCppRecords` y carga *lazy* de tipos/miembros C++ | T09 | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T11** | Poda de alcanzabilidad en ejecutables y liberación temprana de memoria en codegen | T10 | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T12** | Particionamiento, `GlobalDCE` pre-O3 y streaming de módulos LLVM C++ (`-O3` < 2 GB) | T11 | 9 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T13** | Reordenamiento de `compilation-bundle-cache` (0 ms de Clang en cache hit) | T12 | 4 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T14** | Formato binario `.nscppidx` (especificación, escritor atómico, lector `mmap`, frescura) | T13 | 7 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T15** | `IndexedCppSession`, `-include-pch`, caché incremental de templates y CLI `--cpp-header-cache` | T14 | 8 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T16** | Validación temprana de métodos genéricos en `interface` y `virtual`/`abstract`/`override` | T15 | 6 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T17** | Limpieza de diagnósticos públicos (`Stage 44`, `Macro A`) y actualización de textos en tests | T16 | 4 | `Implementado` | Cerrada (`Release -O3` OK) |
| **T18** | *(Externa — Instalador SDK / vcpkg / CMake)* Precompilación selectiva y precache `<sdk>/cache/` | T17 | 5 | `Pendiente` | Desbloqueada *(fuera de este alcance)* |

**Total:** 18 tandas · 126 ítems atómicos (incluyendo sus 18 compuertas `TK-GATE`).

---

## TANDA 01 — Telemetría Fina (`--time`) en Frontend, Interop y Codegen
**Objetivo:** Instrumentar todas las subfases hoy sin medición en `--time` para que la futura validación con NSC Builder reporte el desglose exacto.  
**Depende de:** Ninguna.

- [x] **`T01-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:2310-2399` (`ProjectCompilation::compileProjectMethodBodies`)
  - **Cambio:** Agregar `ProjectPhaseTimer` silenciosos (solo `phaseTimingSink_`, sin ruido en `progressSink_`) para `method-bodies.deduce-cpp-calls` (`:2383`), `method-bodies.incorporate-cpp-ctors` (`:2388`) y `method-bodies.rebuild-ns-functions` (`:2390`).
  - **Verificación estática:** Comprobar tipos de `phaseTimingSink_`, sobrecarga/constructor de `ProjectPhaseTimer` y alcance RAII exacto de cada bloque.

- [x] **`T01-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/MethodBodyBuildCoordinator.cpp:890-1021` (`ProjectMethodBodyModel::build`)
  - **Cambio:** Medir con `options.phaseTimingSink` los 7 bloques secuenciales: `method-bodies.setup`, `method-bodies.waves-total`, `method-bodies.field-initializers`, `method-bodies.post-checks`, `method-bodies.escape-summaries`, `method-bodies.class-receiver-effects`, `method-bodies.array-ref-replay`.
  - **Verificación estática:** Comprobar null-safety de `options.phaseTimingSink`, firma del sink y que todos los early-returns cierran correctamente los timers.

- [x] **`T01-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/EscapeAnalyzer.cpp:341-1675, 2930-2957` (`finalizeEscapeSummaries`, `validateEscapeCalls`)
  - **Cambio:** Propagar `phaseTimingSink` (si aplica) y emitir sub-timers `method-bodies.escape-fixpoint` y `method-bodies.escape-validate`.
  - **Verificación estática:** Comprobar firma en `ProjectMethodBodyModel.h` y todos los call-sites de `finalizeEscapeSummaries` / `validateEscapeCalls`.

- [x] **`T01-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp:5051-5843` (`observeCppRecords`, `selectExperimentalCppRecordTypesForCompilation`)
  - **Cambio:** Emitir sub-timers usando `compilation.phaseTimingSink()` (o callback equivalente): `names.cpp-records-collect`, `names.cpp-records-refine`, `names.cpp-observe-lookup1`, `names.cpp-observe-lookup2`, `names.cpp-observe-members-demands`, `names.cpp-value-ops`.
  - **Verificación estática:** Comprobar acceso a `phaseTimingSink` desde `ProjectCompilation` y ausencia de dependencias circulares de headers.

- [x] **`T01-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilationSnapshots.cpp:275-586` (`buildMemberModel`, `buildNamespaceFunctionModel`)
  - **Cambio:** Emitir sub-timers `members.cpp-providers`, `members.member-model-build`, `members.ns-observer`, `members.cpp-functions-provider`, `members.cpp-globals-provider`, `members.ns-model-build`.
  - **Verificación estática:** Comprobar que cada bloque RAII cubre exactamente la llamada esperada y no cambia valores de retorno.

- [x] **`T01-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/PrecompiledModuleConfiguration.cpp:478-688` (`configurePrecompiledModules`) y `src/Driver/DriverArtifactGeneration.cpp:674-728` (`generateProjectObjects`)
  - **Cambio:** Emitir sub-timers `precompiled-metadata.open-cpp-sessions`, `precompiled-metadata.bundle-lookup`, `codegen.cpp-inline-ir`, `codegen.cpp-thunk-ir`, `codegen.cpp-inline-opt`.
  - **Verificación estática:** Comprobar que `DriverExecutionScope` / `phaseTimingSink` está disponible en ambos puntos y maneja `nullptr`.

- [x] **`T01-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 01**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T02.**

---

## TANDA 02 — Deduplicación y Compartición de `ScopedKnownTypeNames` en `syntax-parse`
**Objetivo:** Eliminar la duplicación de `std::unordered_set<std::string>` por archivo y scope en `syntax-parse` (causa de los +5.78 GB de RAM y 136 s).  
**Depende de:** T01 cerrada.

- [x] **`T02-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Parser/ScopedKnownTypeNames.h:15-46` (`parser::ScopedKnownTypeNames`)
  - **Cambio:** Cambiar `Scope::names` a dos punteros compartidos inmutables: `std::shared_ptr<const KnownTypeNameSet> baseNames` y `std::shared_ptr<const KnownTypeNameSet> overlayNames`. Actualizar `contains(offset, name)` para consultar `baseNames` y luego `overlayNames`.
  - **Verificación estática:** Auditar todos los call-sites de `ScopedKnownTypeNames` en `Parser/` y `Frontend/` (incluyendo `Parser::isKnownTypeName` en `src/Parser/TypeParser.cpp:62-76`) para asegurar compatibilidad total.

- [x] **`T02-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/CppScopedTypeNames.h`
  - **Cambio:** Definir `struct CppScopedNameIndex` con `std::shared_ptr<const parser::KnownTypeNameSet> allQualifiedTypes`, `std::unordered_set<std::string> visibleNamespaces` y mapa invertido `std::unordered_map<std::string, std::vector<std::string>> suffixesByPrefix`, más `buildCppScopedNameIndex(visibleNamespaces, cppTypeNames)` (construido 1 sola vez por proyecto).
  - **Verificación estática:** Trazar manualmente casos `"A"`, `"A.B"`, `"A.B.C"` verificando que `allQualifiedTypes` y `suffixesByPrefix` cubren exactamente el mismo conjunto que `cppScopedTypeNames` original.

- [x] **`T02-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/CppScopedTypeNames.h:18-109`
  - **Cambio:** Implementar `cppScopedOverlayForEnvironment(const CppScopedNameIndex&, const LexicalNamespaceEnvironment&)` construyendo únicamente `overlayNames` a partir de `suffixesByPrefix` para los prefijos del namespace léxico, `using Ns;` y `using Alias = Ns;` (eliminando la iteración sobre todos los `spellings` y las llamadas a `qualifiedNameLadder` por tipo C++).
  - **Verificación estática:** Revisar paso a paso la equivalencia exacta frente a `qualifiedNameLadder` (`src/Frontend/QualifiedNameLadder.cpp:65-143`) en namespaces anidados, `using`, `using Alias = Ns` y errores de resolución L-009.

- [x] **`T02-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:1207-1256` (`prepareCppScopedParserNames`)
  - **Cambio:** Introducir `struct ScopeOverlayKey` (`projectOrdinal`, `enclosingNamespaces`, `usingNamespaces` ordenados, `usingAliases` ordenados) con hash/igualdad y `std::unordered_map<ScopeOverlayKey, std::shared_ptr<const parser::KnownTypeNameSet>>` para compartir `overlayNames` entre todos los archivos con idéntico contexto de `using`.
  - **Verificación estática:** Confirmar que `ScopeOverlayKey` incluye `projectOrdinal` (sin fuga de visibilidad entre proyectos) y preserva el formato exacto de error L-009.

- [x] **`T02-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/CppParserProjectInventory.h:32-146` (`cppParserProjectInventories`) y `src/Frontend/ProjectCompilation.cpp:1219-1228`
  - **Cambio:** Devolver `unitScopes` (`std::vector<std::vector<parser::LexicalNamespaceScope>>`) desde `cppParserProjectInventories` y reutilizarlo en `prepareCppScopedParserNames`, eliminando la segunda ejecución de `parser::lexicalNamespaceScopes(unit->tokens())`.
  - **Verificación estática:** Comprobar todos los llamadores de `cppParserProjectInventories` y verificar que el índice `i` de `unitScopes[i]` alinea 1:1 con `units[i]`.

- [x] **`T02-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:6099-6155` (`ProjectCompilation::parseSyntaxUnits`)
  - **Cambio:** Liberar explícitamente `scopedNames.clear(); scopedNames.shrink_to_fit();` inmediatamente al terminar el `parallelFor` de `units_[index]->parse(...)` (antes de las pasadas post-parse de líneas `6156-6219`).
  - **Verificación estática:** Verificar que ningún código entre `:6141` y `:6221` referencia `scopedNames`.

- [x] **`T02-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 02**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T03.**

---

## TANDA 03 — Indexación $O(1)$ de `cppImportedTypeAliases_` y `cppImportedTypes_` en `ProjectNameLookup`
**Objetivo:** Eliminar los scans lineales con copias de strings (`"::" -> "."`) sobre decenas de miles de aliases y tipos C++ en cada `TypeSyntax` y cada `MemberExpression`.  
**Depende de:** T02 cerrada.

- [x] **`T03-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/ProjectNameLookup.h:700-740` (`ProjectNameLookup`)
  - **Cambio:** Agregar miembros privados: `cppAliasesByDottedName_` (`unordered_map<string, vector<size_t>, TransparentStringHash, equal_to<>>`), `cppAliasFirstSegments_` (`unordered_set<string, TransparentStringHash, equal_to<>>`), `cppImportedTypesByIdentityKey_`, `cppImportedTypesByUsr_`, `reconciledCppTypeOrdinalSet_`, y matriz de visibilidad `visibleProjectsByOwner_` (`vector<vector<uint8_t>>`).
  - **Verificación estática:** Comprobar includes (`TransparentStringHash`, `<unordered_map>`, `<unordered_set>`) y visibilidad de miembros desde los `.cpp` de `Frontend/NameLookup/`.

- [x] **`T03-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectNameLookup.cpp` (`ProjectNameLookup::setCppImportedTypeAliases`)
  - **Cambio:** Al recibir `aliases`, normalizar `"::" -> "."` **una sola vez** por alias y poblar `cppAliasesByDottedName_` y `cppAliasFirstSegments_` (preservando el orden original de índices dentro de cada bucket para determinismo).
  - **Verificación estática:** Verificar limpieza de índices cuando se llama `setCppImportedTypeAliases` más de una vez o con vector vacío.

- [x] **`T03-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectNameLookup.cpp:63-132, 259, 319-329` (`setCppImportedTypes`, `isReconciledCppTypeVisibleToProject`)
  - **Cambio:** Reemplazar el `O(T^2)` de `std::count_if` + `std::find_if` en `setCppImportedTypes` (`:100-129`) por construcción lineal con `cppImportedTypesByIdentityKey_` y `cppImportedTypesByUsr_`. Poblar `reconciledCppTypeOrdinalSet_` y usarlo en `isReconciledCppTypeVisibleToProject` (`:319-329`).
  - **Verificación estática:** Revisar cada rama de reconciliación y comprobar que los diagnósticos/orden no cambian.

- [x] **`T03-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/NameLookup/ProjectSetup.cpp` (`ProjectNameLookup::build`)
  - **Cambio:** Construir `visibleProjectsByOwner_` (`owner × target -> uint8_t`) una sola vez al inicio de `build(...)` y exponer helper `isProjectVisible(size_t owner, size_t target) const noexcept` para sustituir `std::find` lineales.
  - **Verificación estática:** Comprobar chequeo de límites `owner < visibleProjectsByOwner_.size()` y comportamiento cuando `visibleProjectsByOwner_` está vacío.

- [x] **`T03-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/NameLookup/QualifiedTypeNames.cpp:233-538` (`ProjectNameLookup::expandCppTypeAlias`)
  - **Cambio:** Añadir salida temprana si `cppAliasesByDottedName_.empty()`. Reemplazar Loop 1 (`:275-281`) y Loop 2 (`:291-538`) por lookup $O(1)$ en `cppAliasesByDottedName_.find(spelling)` (cero copias de strings, cero reemplazos `"::" -> "."`).
  - **Verificación estática:** Verificar que la detección de ambigüedad entre aliases visibles, resolución de targets recursivos y prevención de ciclos se mantienen 100% idénticas.

- [x] **`T03-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/NameLookup/QualifiedTypeNames.cpp:314,547,598,622,647,661,672,682,695,724,775`
  - **Cambio:** Reemplazar los 11 scans lineales sobre `cppImportedTypes_` por consultas $O(1)$ en `cppImportedTypesByIdentityKey_` / `cppImportedTypesByUsr_`.
  - **Verificación estática:** Inspeccionar cada uno de los 11 sitios para confirmar que el predicado original coincide exactamente con la clave del mapa usado.

- [x] **`T03-07`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/NameLookup/SyntaxBinding.cpp:610-687` (`ProjectNameLookup::resolveExpressionTypeCandidates`)
  - **Cambio:** En líneas `663-686`, reemplazar el scan lineal sobre `cppImportedTypeAliases_` por `cppAliasesByDottedName_.find(spelling)` y usar salida temprana cuando `cppAliasesByDottedName_.empty()`.
  - **Verificación estática:** Verificar manejo de aliases en namespaces importados vía `using` y aliases globales sin prefijo.

- [x] **`T03-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 03**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T04.**

---

## TANDA 04 — Índices AST $O(1)$ y Caché de Snapshots por Generación en `ClangSession`
**Objetivo:** Eliminar los recorridos repetidos completos de `TranslationUnitDecl`, el re-hashing SHA-256 repetido de buffers fuente y la recreación innecesaria de `LLVMContext`/`CodeGenerator` dentro de `ClangSession`.  
**Depende de:** T03 cerrada.

- [x] **`T04-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppInteropSession.h` y `src/Interop/Cpp/ClangSession.cpp` (`ClangSession`)
  - **Cambio:** Agregar `virtual std::uint64_t astGeneration() const { return 0; }` en `CppInteropSession`, sobrescribirla en `ClangSession`, agregar `std::uint64_t astGeneration_ = 0;`, `CachedSnapshots cache_;` e `invalidateAstCachesLocked()` (incrementa `++astGeneration_` y limpia `cache_`).
  - **Verificación estática:** Verificar que dar implementación por defecto en `CppInteropSession` no rompe ninguna subclase/mock existente en `tests/`.

- [x] **`T04-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp` (todos los mutadores de `ast_` y `Sema`)
  - **Cambio:** Auditar cada punto donde `ast_` se reemplaza o `Sema` agrega/instancia declaraciones (`initialize`, `instantiateNamedSpecializations`, `instantiateClassTemplate`, `deduceFunctionTemplateCallWithExplicitLocked`, `adoptBuiltinWrappers`, `expandCFunctionMacroCall`, `declareVariableTemplateAccessor`, `declareCComplexOperators`, `declareCppVectorOperators`) y llamar `invalidateAstCachesLocked()` bajo `mutex_`.
  - **Verificación estática:** Buscar todas las ocurrencias de `ast_ =` y llamadas mutadoras de `Sema` en `ClangSession.cpp` para confirmar 100% de cobertura.

- [x] **`T04-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp` (`ClangSession::ensureAstIndexesLocked`)
  - **Cambio:** Implementar un único recorrido recursivo de `TranslationUnitDecl` que puebla simultáneamente `cache_.recordsByQualifiedName`, `cache_.tagsByUsr` y `cache_.templatesByQualifiedName` preservando el orden exacto de descubrimiento.
  - **Verificación estática:** Verificar manejo de `LinkageSpecDecl`, `NamespaceDecl`, `ClassTemplateDecl`, `ClassTemplateSpecializationDecl`, `TypeAliasTemplateDecl`, `FunctionTemplateDecl` y `CXXRecordDecl` anidados comparando línea por línea contra `findTagByUsr`, `findComparableRecords` y `visitNamespaceTemplates`.

- [x] **`T04-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:276-307, 4088-4126, 7010, 10457-10475` (`findTagByUsr`, `findComparableRecords`, `visitNamespaceTemplates`)
  - **Cambio:** Redirigir `findComparableRecords` (`structurallyEquivalentRecord`, `recordValueOperations`, `implicitLifetimeDeclarations`), `findTagByUsr` y `visitNamespaceTemplates` a los mapas $O(1)$ de `ensureAstIndexesLocked()`.
  - **Verificación estática:** Revisar todos los call-sites verificando que `mutex_` ya esté tomado antes de llamar `ensureAstIndexesLocked()`.

- [x] **`T04-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:1503-1508, 3401-3409, 8282-8303` (`collectEnums`, `collectRecords`, `sourceFileContentsSnapshot`)
  - **Cambio:** Centralizar el cálculo de SHA-256 de buffers fuente en `fileBufferHashLocked(clang::FileID)` respaldado por `cache_.fileBufferHashes`.
  - **Verificación estática:** Verificar manejo de `FileID::isInvalid()` y buffers vacíos/virtuales.

- [x] **`T04-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:4741-4793, 4193-4275` (`recordsSnapshot`, `freeFunctionsSnapshot`)
  - **Cambio:** Cachear resultados en `cache_.records` y `cache_.freeFunctions` bajo `mutex_`. En `freeFunctionsSnapshot`, evitar descartar y repetir el primer recorrido completo cuando existe `vectorcall`/SIMD construyendo el `CodeGenerator` de forma lazy al encontrar el primer candidato o resolviendo el flag ABI en una pasada ligera sobre los candidatos que lo necesitan.
  - **Verificación estática:** Revisar que `collectMemberOperators` se ejecuta exactamente una vez y se incluye en el resultado cacheado.

- [x] **`T04-07`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:4909-4957, 6322-6334, 8031-8095, 8254-8265` (`typeAliasesSnapshot`, `enumsSnapshot`, `templatesSnapshot`, `globalsSnapshot`, `namespacesSnapshot`)
  - **Cambio:** Cachear los 5 snapshots restantes en `cache_` por `astGeneration_`.
  - **Verificación estática:** Comprobar que todos limpian con `invalidateAstCachesLocked()` y respetan `mutex_`.

- [x] **`T04-08`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppInteropSession.h`, `src/Interop/Cpp/ClangSession.cpp` y consumidores (`CppSemanticRecord.cpp`, `CppSemanticFunction.cpp`, `CppSemanticInventory.cpp`, `ProjectCompilation.cpp:5840`)
  - **Cambio:** Agregar `recordsSnapshotShared()`, `freeFunctionsSnapshotShared()`, `typeAliasesSnapshotShared()`, `enumsSnapshotShared()` devolviendo `std::shared_ptr<const std::vector<T>>` (con implementación por defecto envolviendo `*Snapshot()` en `CppInteropSession`) y usarlos en los consumidores calientes para evitar copias de vectores completos.
  - **Verificación estática:** Verificar lifetimes de `shared_ptr` (seguros incluso si `cache_` se invalida después en otro paso).

- [x] **`T04-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 04**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T05.**

---

## TANDA 05 — `CppRecordInventoryCache` y Fast-Path de Equivalencia Estructural (8× → 1×)
**Objetivo:** Calcular `collectCppSemanticRecords` + `groupCppSemanticRecords` + `refineCppRecordGroupsForPointerTransport` **1 sola vez** por generación de sesiones en lugar de 8, eliminar syscalls `std::filesystem::equivalent` en loops y quitar scans $O(R^2)$ en `CppSemanticRecord.cpp`.  
**Depende de:** T04 cerrada.

- [x] **`T05-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp:1414,1530,4272,4313,4342,4385`
  - **Cambio:** Introducir `CanonicalPathCache` (`unordered_map<string, string>` normalizando con `weakly_canonical` una sola vez por path) y reemplazar todas las llamadas a `std::filesystem::equivalent(...)` dentro de loops por comparación de claves canónicas.
  - **Verificación estática:** Verificar normalización de separadores/case en Windows y fallback seguro con `std::error_code` cuando un path es virtual (`__nsc_header_group.h`).

- [x] **`T05-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp:1491-1554` (`compareCppRecordDefinitions`)
  - **Cambio:** Agregar fast-path $O(1)$ antes de invocar `structurallyEquivalentRecord`: si ambas definiciones tienen igual `clangUsr`, igual `odrHash` (no vacío), igual `sizeBits`, igual `alignmentBits`, igual `isCxx`/`complete` y mismo archivo fuente con igual `sourceFileHash`, considerar equivalentes sin construir `clang::StructuralEquivalenceContext`.
  - **Verificación estática:** Confirmar que los campos `odrHash`, `sourceFileHash`, `clangUsr`, `sizeBits`, `alignmentBits` existen en `CppRecordDeclaration` y que el caso de `odrHash` vacío cae al camino original.

- [x] **`T05-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppSemanticRecord.h` y `include/nativesharp/Frontend/ProjectCompilation.h`
  - **Cambio:** Definir `struct CppRecordInventoryCache` (`sessionGenerations`, `inventory`, `groups` ya refinados, índices `groupIndexByIdentityKey` y `groupIndexByQualifiedName`) almacenado en `ProjectCompilation` (mediante `std::shared_ptr<void>` o tipo forward-declared para no acoplar headers de `Frontend` con `Interop`) y helper `getOrBuildCppRecordInventoryCache(compilation)`.
  - **Verificación estática:** Comprobar que no se introduce ninguna dependencia circular de CMake entre `nsc_frontend` y `nsc_cpp_interop`.

- [x] **`T05-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp:5055-5061, 1115-1155` (`observeCppRecords`, `provideExperimentalCppStaticFields`, `provideExperimentalCppInstanceFields`)
  - **Cambio:** Migrar estos 3 consumidores a leer del `CppRecordInventoryCache` compartido.
  - **Verificación estática:** Comprobar que ninguno muta los vectores cacheados (`const` refs).

- [x] **`T05-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticFunction.cpp:1818-1822, 1966-1969, 2323-2327, 2800-2804` y `src/Interop/Cpp/CppSemanticFunctionGroups.cpp:724-733`
  - **Cambio:** Migrar los 5 consumidores restantes (`collectCppSemanticLifetimeFamilies`, `provideExperimentalCppLifetimeMethods`, `provideExperimentalCppStaticMethods`, `provideExperimentalCppInstanceMethods`, `provideCppSemanticFunctionsImpl`) al mismo `CppRecordInventoryCache`.
  - **Verificación estática:** Confirmar que el cálculo pesado `collectCppSemanticRecords` + `groupCppSemanticRecords` + `refineCppRecordGroupsForPointerTransport` queda centralizado en un único punto.

- [x] **`T05-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp:5170, 5289, 5372, 5440, 5476, 5483, 5591, 5606-5835`
  - **Cambio:** Reemplazar todos los `std::find_if` / `std::any_of` lineales sobre `filteredTypes`, `groups`, `reconciliations`, `unnamedEntries`, `signatureEnums`, `enumCandidates`, `output` y `candidates.types` por mapas hash construidos en $O(N)$.
  - **Verificación estática:** Comprobar que se preserva el orden de inserción en vectores de salida y la deduplicación exacta.

- [x] **`T05-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 05**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T06.**

---

## TANDA 06 — Cortocircuito en `deduceCppTemplateCalls` y Batching de `expandCFunctionMacroCall`
**Objetivo:** Eliminar el cuello de botella $O(S \cdot K^2 \cdot \text{FullClangReparse})$ dentro de `method-bodies` (`cppTemplateDeductionRound_`).  
**Depende de:** T05 cerrada.

- [x] **`T06-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:1981-2270` (`deduceCppTemplateCalls`)
  - **Cambio:** Construir al inicio de `deduceCppTemplateCalls` índices por proyecto `macroSessionsByName` y `templateSessionsByName` usando `session->macrosSnapshot()` y `session->templatesSnapshot()` (cacheados desde T04) para consultar solo las sesiones que realmente declaran el nombre pedido.
  - **Verificación estática:** Comprobar cómo se representan nombres calificados vs no calificados en `macrosSnapshot()` y `templatesSnapshot()`.

- [x] **`T06-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:2189-2250` (`deduceCppTemplateCalls`)
  - **Cambio:** Agregar cortocircuito (`break`) al resolver una solicitud cuando las sesiones restantes que declaran el símbolo comparten el mismo archivo fuente con igual `sourceFileHash` (verificando conflicto solo si alguna otra sesión tiene una definición distinta).
  - **Verificación estática:** Revisar que la lógica de ambigüedad entre dos headers realmente distintos se mantiene intacta.

- [x] **`T06-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:9709, 9781, 9836, 9844-9848` (`expandCFunctionMacroCall`)
  - **Cambio:** Restringir `callSpecific = true` únicamente cuando el cuerpo de la macro contenga `#`, `##`, `__FILE__`, `__LINE__`, `__FUNCTION__`, `sizeof(param)` o `typeof(param)`. Para macros con punteros que no usan esos tokens, construir la clave de `macroWrapperByCall_` por `(macroName, tipos de argumentos)` para reutilizar el mismo wrapper entre call-sites.
  - **Verificación estática:** Revisar que las expresiones de llamada con literales/punteros siguen generando argumentos C/C++ válidos al pasar por parámetros tipados del wrapper.

- [x] **`T06-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppInteropSession.h` y `src/Interop/Cpp/ClangSession.cpp:9608-10109`
  - **Cambio:** Implementar `deduceFunctionMacroCallsBatch(std::span<const CppMacroCallRequest>)` que empaqueta todas las solicitudes de macro pendientes de una misma sesión en una ronda dentro de **un único buffer sintético** (`__nsc_macro_batch_0`, ...) y ejecuta 1 sola `runClangSessionAction` con `-ferror-limit=0` (y máximo 1 segunda pasada `inline void` para las funciones que fallaron el retorno `auto`).
  - **Verificación estática:** Verificar aislamiento de errores entre funciones del batch (`-ferror-limit=0`) y correspondencia exacta entre índice de solicitud y declaración extraída.

- [x] **`T06-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:10074-10095` (`expandCFunctionMacroCall` / `deduceFunctionMacroCallsBatch`) y `emitCppInlineIR` (`:7346-7820`)
  - **Cambio:** Dejar de sobrescribir `ast_ = std::move(unit)` y re-reproducir `instantiateNamedSpecializations`, `recordAliasInstantiations_`, `templateUses_` y `templateDeductions_` por cada macro: extraer `CppFunctionDeclaration` del `ASTUnit` temporal del batch, guardar el snippet aceptado en `acceptedMacroWrappers_` e inyectar dichos snippets únicamente en `emitCppInlineIR`.
  - **Verificación estática:** Auditar si algún consumidor posterior busca el símbolo `__nsc_macro_*` en `ast_` (y asegurarse de que `freeFunctionsSnapshot()` fusiona `acceptedMacroWrappers_` sin mutar `ast_`).

- [x] **`T06-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:2180-2265` (`deduceCppTemplateCalls`)
  - **Cambio:** Agrupar las solicitudes `request.functionMacro` por sesión y despacharlas mediante `deduceFunctionMacroCallsBatch`.
  - **Verificación estática:** Verificar preservación del orden determinista de deducciones registradas en `ProjectCompilation`.

- [x] **`T06-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 06**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T07.**

---

## TANDA 07 — Eliminación de Loops Cuadráticos en `EscapeAnalyzer` y Post-Wave de `method-bodies`
**Objetivo:** Eliminar el scan completo de `memberModel_->members()` en `valueTypeCarriesNoAddress` y todos los bucles $O(N^2)$ / seriales dentro de `ProjectMethodBodyModel::build()`.  
**Depende de:** T06 cerrada.

- [x] **`T07-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/ProjectMethodBodyModel.h` y `src/Frontend/Bodies/EscapeAnalyzer.cpp:176-216` (`valueTypeCarriesNoAddress`)
  - **Cambio:** Reemplazar el bucle sobre `memberModel_->members()` (`:207-213`) por `memberModel_->membersOfType(*ordinal)` y agregar caché memoizada tri-valuada (`InProgress / False / True`) en `mutable std::unordered_map<std::string, uint8_t> valueTypeNoAddressCache_`.
  - **Verificación estática:** Revisar manejo de tipos recursivos/cíclicos y limpieza del caché si `ProjectMethodBodyModel` se reinicializa.

- [x] **`T07-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/EscapeAnalyzer.cpp:341-1675` (`finalizeEscapeSummaries`)
  - **Cambio:** Construir en 1 pase lineal al inicio de `finalizeEscapeSummaries` los índices locales: `callsByCallerCallable`, `nsCallsByCallerCallable`, `constructionSitesByCallable`, `nameBindingsByCallable`, `localsByCallable`, `interfacePlansByTypeOrdinal`.
  - **Verificación estática:** Confirmar que ninguno de los vectores base (`calls_`, `namespaceFunctionCalls_`, `locals_`, `constructionSites_`, `nameBindings_`) cambia de tamaño durante `finalizeEscapeSummaries`.

- [x] **`T07-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/EscapeAnalyzer.cpp:1023-1108, 1371-1615` (ref-pointer slot scan, `exactBinaryReceiverDoesNotEscape`, `singlePointerObjectHoldsStaticAddress`)
  - **Cambio:** Reemplazar todos los scans lineales globales por consultas a los índices creados en `T07-02`.
  - **Verificación estática:** Revisar cada filtro (por `methodMemberOrdinal`, `localOrdinal` y `typeOrdinal`) para garantizar equivalencia exacta con el bucle original.

- [x] **`T07-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/ProjectMemberModel.h`, `src/Frontend/ProjectMemberModel.cpp` y `src/Frontend/Bodies/CallAnalyzer.cpp:2816`
  - **Cambio:** Construir `cppFactoryConstructorsByKey_` en `ProjectMemberModel::build` y reemplazar el scan lineal de `memberModel_->members()` en `CallAnalyzer.cpp:2816` por lookup $O(1)$.
  - **Verificación estática:** Verificar que la clave del índice coincide 100% con el predicado original de `CallAnalyzer.cpp:2816`.

- [x] **`T07-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/AssignmentAnalyzer.cpp:1205,3054,3270,3391,3409`, `CallAnalyzer.cpp:1074,2483,6009,6412`, `OwnershipAnalyzer.cpp:1235,1436,1492`, `StatementAnalyzer.cpp:591`
  - **Cambio:** Cambiar los 13 bucles que recorren `locals_` desde `0` para empezar en `currentCallableLocalBase_` (evitando escanear todos los locales de callables anteriores durante `analyzeFieldInitializers`).
  - **Verificación estática:** Inspeccionar cada uno de los 13 bucles para confirmar que `locals_[i].methodMemberOrdinal` solo busca locales del callable actual (`>= currentCallableLocalBase_`).

- [x] **`T07-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/MethodBodyBuildCoordinator.cpp:412-441, 831-888` (`collectConstructorDemands`, `validateRequiredInliningCycles`)
  - **Cambio:** Mantener cursor `lastScannedConstructionSiteIndex_` para que `collectConstructorDemands` procese solo los `constructionSites_` nuevos por wave. En `validateRequiredInliningCycles`, reutilizar un único `std::vector<uint32_t> visitStamp(M, 0)` con contador `++stamp`.
  - **Verificación estática:** Confirmar que la llamada con `everySite = true` (`:969`) reinicia o escanea los sitios de inicializadores de campo correctamente.

- [x] **`T07-07`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/MethodBodyCallableLifecycle.cpp:778-806, 1085-1267` (`arrayReferenceTypeInitializationStops`, `replayArrayReferenceFlow`)
  - **Cambio:** Memoizar `arrayReferenceTypeInitializationStops` por `typeOrdinal`. Paralelizar los `shard->analyzeCallable(context, ignored)` en `replayArrayReferenceFlow` usando `options.workerPool` (cuando `workerCount > 1`), aplicando resultados en orden determinista por índice de callable.
  - **Verificación estática:** Revisar que `shard->analyzeCallable` no muta estado compartido de `*this` (igual que en `analyzeCallableIsolated`).

- [x] **`T07-08`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Bodies/ClassReceiverEffectAnalysis.cpp:532` (`classLocalUsesAreProvenSafe`)
  - **Cambio:** Construir índice `localsByCallable` una vez antes del bucle de `implicitClassLocals` (`MethodBodyBuildCoordinator.cpp:1000-1009`) en lugar de escanear todo `locals_` por callable.
  - **Verificación estática:** Comprobar firmas internas y que no se invalida el orden de diagnósticos.

- [x] **`T07-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 07**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T08.**

---

## TANDA 08 — Eliminación de Scans Cuadráticos en `members`
**Objetivo:** Eliminar los scans $O(N^2)$ en selección de funciones/operadores, constantes enum, globales/macros, referencias de extensión y vinculación de especializaciones.  
**Depende de:** T07 cerrada.

- [x] **`T08-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticFunctionGroups.cpp:353-385, 500-504` (`cppDemandNamespaces`, `selectCppSemanticDemands`)
  - **Cambio:** Precomputar una sola vez en `selectCppSemanticDemands` los mapas `operatorNamespacesByOpName` y `entriesByLookupName`, eliminando el scan completo de `entries` por cada demanda de operador.
  - **Verificación estática:** Confirmar que los namespaces devueltos preservan orden y deduplicación exactos.

- [x] **`T08-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticFunctionGroups.cpp:776-782` (`provideCppSemanticFunctionsImpl`)
  - **Cambio:** Filtrar por `demands` (sobre nombres/operadores de `CppFunctionDeclaration` crudos) **antes** de invocar `projectCppSemanticFunctionWithRecords`, proyectando únicamente las funciones candidatas.
  - **Verificación estática:** Verificar que ninguna función demandada por nombre calificado, no calificado u operador queda excluida antes de la proyección.

- [x] **`T08-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticInventory.cpp:1709-1815` (`provideCppSemanticEnumConstants`)
  - **Cambio:** Indexar en un solo pase `enumConstantsByLookupName` respetando el orden del inventario; reemplazar el bucle anidado de 5 niveles por lookup $O(1)$ por demanda + filtro de visibilidad/namespace.
  - **Verificación estática:** Verificar manejo de enums con y sin scope y visibilidad entre proyectos.

- [x] **`T08-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppInteropSession.h`, `src/Interop/Cpp/ClangSession.cpp:8096-8157` y `src/Interop/Cpp/CppSemanticInventory.cpp:724-790, 970-994` (`selectCppSemanticGlobal`, `provideGlobalsWithLookup`)
  - **Cambio:** Indexar `globalsByName` en `selectCppSemanticGlobal`. Agregar `evaluateObjectMacroConstantsBatch(std::span<const std::string>)` en `ClangSession` y agrupar en `provideGlobalsWithLookup` todos los `demand.lookupName` presentes en `session->macrosSnapshot()` en una sola llamada batch por sesión.
  - **Verificación estática:** Comprobar fallback por defecto en `CppInteropSession` y manejo de macros inválidas en batch con `-ferror-limit=0`.

- [x] **`T08-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/ProjectNamespaceFunctionModel.h` y `src/Frontend/ProjectNamespaceFunctionModel.cpp:1937-1939` (`bindExtensionReference`)
  - **Cambio:** Construir `cppExtensionFunctionsByName_` (`unordered_map<string, vector<size_t>, TransparentStringHash, equal_to<>>`) al registrar funciones importadas y reemplazar el scan lineal de `functions_` en `bindExtensionReference` por lookup $O(1)$ (con salida temprana si está vacío).
  - **Verificación estática:** Verificar actualización/limpieza de `cppExtensionFunctionsByName_` en cada `build(...)` y `setCppImportedFunctions(...)`.

- [x] **`T08-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/ProjectMemberModel.h` y `src/Frontend/MemberModel/OwnershipQueries.cpp:274-358` (`typeContainsThreadLocalSharedPointer`)
  - **Cambio:** Memoizar resultado por `typeOrdinal` en `ProjectMemberModel` (estado tri-valuado para ciclos), eliminando la asignación de `std::vector<unsigned char>(namedTypes().size())` por campo estático.
  - **Verificación estática:** Verificar invalidación del caché al iniciar `ProjectMemberModel::build`.

- [x] **`T08-07`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:1662-1722` (`compileProjectMembers`)
  - **Cambio:** Indexar `genericModel_->specializations()` en un `unordered_map` por clave de plantilla antes de los bucles de vinculación de nombres físicos precompilados (`:1662-1722`).
  - **Verificación estática:** Verificar que la comparación de argumentos genéricos sigue cubriendo todos los casos de `argumentMatches`.

- [x] **`T08-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 08**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T09.**

---

## TANDA 09 — Optimización de `ClangSession::initialize()`, Reemplazo de `setTokenWatcher` y Sesiones Paralelas
**Objetivo:** Reducir los 4–12+ reparses de Clang por sesión en `initialize()`, eliminar el hashing token-por-token en `ClangSessionAction.cpp`, y compartir/paralelizar la apertura de sesiones en `openCppGraphSessions`.  
**Depende de:** T08 cerrada.

- [x] **`T09-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:8662-8984` (`macroConstantsLocked`)
  - **Cambio:** Implementar evaluador directo sobre tokens de `clang::MacroInfo` para macros constantes triviales (literales enteros dec/hex/oct con sufijos `U`/`L`/`LL`, signo unario `+/-`, paréntesis simples, literales float/double, string literals y alias directos a otra constante ya evaluada), resolviéndolas en 0 ms sin reparse de Clang.
  - **Verificación estática:** Revisar manejo de overflow en enteros, sufijos `ULL`/`f`/`L`, y escape al camino Clang para expresiones compuestas (`A | B`, `sizeof(...)`, casts).

- [x] **`T09-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:8675-8720` (`macroConstantsLocked`)
  - **Cambio:** Omitir macros internos reservados (`__...` o `_` + mayúscula) definidos dentro de `SourceManager::isInSystemHeader`, manteniendo excepciones explícitas si alguna macro ABI de sistema es requerida por `nsc`.
  - **Verificación estática:** Revisar `docs/interop-cpp/system-header-macros.md` y el filtro actual (`:8684-8686`) para no romper ninguna macro pública de Win32/CRT (`NULL`, `MAX_PATH`, `STD_*`, `INVALID_HANDLE_VALUE`, etc.).

- [x] **`T09-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:8412-8419, 8871-9478` (`initialize`, `declareCMacroValuesAndTypes`, `declareCComplexOperators`, `declareCppVectorOperators`, `declareCBuiltinWrappers`)
  - **Cambio:** Consolidar las declaraciones sintéticas aceptadas de macros/operadores/wrappers en una sola adopción final de `ast_` en `initialize()` (y una única llamada a `instantiateNamedSpecializations` al final) en lugar de reemplazar `ast_` 4–12 veces secuencialmente.
  - **Verificación estática:** Comprobar dependencias de orden entre macros de tipo, operadores vector/complex y wrappers de builtins.

- [x] **`T09-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSessionAction.cpp:87-98` (`SessionFrontendAction::BeginSourceFileAction`)
  - **Cambio:** Eliminar `preprocessor.setTokenWatcher` (millones de `getSpelling()` + `SHA256::update`). Conservar `TraceCallbacks` (`clang::PPCallbacks`) para `#if`/`#elif`/`__has_include` y macros volátiles (`__DATE__`/`__TIME__`/`__TIMESTAMP__`), complementado con `sourceFileContentsSnapshot()` y `optionsSnapshot()`.
  - **Verificación estática:** Verificar que `preprocessingFingerprint()` sigue siendo no vacío, determinista y sensible a cambios de `#if`/`__has_include`/`__DATE__`.

- [x] **`T09-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppProjectSessions.h`, `src/Interop/Cpp/CppProjectSessions.cpp:102-196` y consumidores de `CppProjectSessions`
  - **Cambio:** Cambiar el almacenamiento de sesiones de `std::unique_ptr<CppInteropSession>` a `std::shared_ptr<CppInteropSession>` y deduplicar sesiones idénticas en todo el `ProjectGraph` por `cppSessionConfigurationIdentity(options)`.
  - **Verificación estática:** Auditar todos los usos de `group.sessions` (`ProjectCompilation.cpp`, `PrecompiledModuleConfiguration.cpp`, `DriverArtifactGeneration.cpp`, `CppSemantic*.cpp`) y validar thread-safety del `mutex_` interno de `ClangSession` al compartirse.

- [x] **`T09-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppProjectSessions.cpp:136-196` y `src/Driver/PrecompiledModuleConfiguration.cpp:495`
  - **Cambio:** Abrir las sesiones únicas deduplicadas en paralelo con `workerPool` (respetando `-j` y `cancellation`), reconstruyendo `result.projects` en el orden determinista original del `ProjectGraph`.
  - **Verificación estática:** Comprobar que `CppClangSessionFactory::open` no tiene estado mutable compartido no sincronizado entre hilos.

- [x] **`T09-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 09**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T10.**

---

## TANDA 10 — Eliminación del Shadow Frontend en `observeCppRecords` y Carga *Lazy* de Tipos/Miembros C++
**Objetivo:** Eliminar las 2 clonaciones de AST + los builds sombra de `ProjectNameLookup`/`ProjectMemberModel`/`ProjectNamespaceFunctionModel` en `names`, e importar únicamente los records, enums y miembros C++ realmente demandados por el código `.ns`.  
**Depende de:** T09 cerrada.

- [x] **`T10-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/CppReferenceDemandScanner.h`, `src/Frontend/CppReferenceDemandScanner.cpp` *(nuevos)* y `CMakeLists.txt`
  - **Cambio:** Implementar escáner paralelo y de solo lectura sobre los ASTs ya parseados de `units_` (sin clonar ASTs ni tokens) que recolecta por `projectOrdinal`: `demandedTypeNames` (`TypeSyntax`, bases, casts, `sizeof`, `new`, argumentos genéricos), `demandedMemberReceivers` (`Foo.Bar`) y `demandedUnqualifiedIds`, marcando además si la referencia aparece en superficie `public`/`protected` (para `.lib`/`.dll`).
  - **Verificación estática:** Revisar todos los `AstNodeKind` relevantes en `include/nativesharp/AST/` para asegurar cero omisiones (incluyendo `PointerType`, `ArrayType`, `GenericType`, `DelegateDeclaration`, `UsingDirective`, `ObjectCreationExpression`, `SizeOfExpression`, `CastExpression`).

- [x] **`T10-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp` (`selectDemandedCppRecordTypes`)
  - **Cambio:** Implementar selección *lazy* con clausura transitiva sobre `CppRecordInventoryCache`:
    1. Sembrar solo records/enums/aliases cuyos nombres/aliases aparezcan en `CppReferenceDemandScanner` (y toda referencia en superficie pública para `.lib`/`.dll`).
    2. Cerrar transitivamente por clases base, tipos de campos (de records usados por valor/accedidos), tipos de parámetros/retorno de funciones y métodos demandados, y enums referenciados por firmas/globales.
    3. Invocar `observeCppRecordValueForEntry` (`recordValueOperations`) únicamente sobre los records seleccionados.
  - **Verificación estática:** Trazar casos borde: punteros forward-declared (`btCollisionShape*`), herencia múltiple/profunda, typedefs a structs anónimos, enums anidados en clases.

- [x] **`T10-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp:5051-5843` (`observeCppRecords`, `selectExperimentalCppRecordTypesForCompilation`)
  - **Cambio:** Reemplazar las 2 llamadas a `cloneSyntaxForObservation`, los 2 `ProjectNameLookup::build` mono-hilo (`:5108, 5180`), el `ProjectMemberModel::build` sombra (`:5331`) y el `ProjectNamespaceFunctionModel::build` sombra (`:5351`) por `CppReferenceDemandScanner` + `selectDemandedCppRecordTypes`.
  - **Verificación estática:** Comprobar que todos los diagnósticos de colisiones/conflictos sobre records efectivamente demandados y las reconciliaciones de punteros se conservan.

- [x] **`T10-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticFunction.cpp:1813-2050, 2318-2475, 2795-2890` y `src/Interop/Cpp/CppSemanticRecord.cpp:1110-1207`
  - **Cambio:** Restringir los 5 providers de miembros C++ (`LifetimeMethods`, `InstanceMethods`, `InstanceFields`, `StaticMethods`, `StaticFields`) para proyectar únicamente los records presentes en `nameLookup_->cppImportedTypes()` (ya filtrados por demanda), evitando llamar `implicitLifetimeDeclarations` sobre records no usados.
  - **Verificación estática:** Verificar que las clases base de un record demandado siempre están en `nameLookup_->cppImportedTypes()` gracias a la clausura de `T10-02`.

- [x] **`T10-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectCompilation.cpp:1356-1358, 3466` y `src/Frontend/ProjectCompilationSnapshots.cpp:308-311`
  - **Cambio:** Rehabilitar el uso de snapshots precompilados `.nsmeta` (como `NativeSharp.Core`) cuando las librerías C++ no inyectan símbolos en los namespaces de esos módulos precompilados.
  - **Verificación estática:** Comprobar la condición exacta de seguridad para no ocultar un tipo C++ que sí viva en un namespace compartido con un módulo precompilado.

- [x] **`T10-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppSemanticRecord.cpp:4223-4407` (`refineCppRecordGroupsForPointerTransport`)
  - **Cambio:** Aceptar filtro opcional de grupos demandados para ejecutar `compareCppRecordDefinitions` / refinamiento únicamente sobre grupos efectivamente seleccionados por `T10-02`.
  - **Verificación estática:** Comprobar que `CppRecordInventoryCache` puede almacenar refinamiento incremental por grupo si un grupo nuevo se demanda en una ronda posterior.

- [x] **`T10-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 10**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T11.**

---

## TANDA 11 — Poda de Alcanzabilidad en Ejecutables y Liberación Temprana de Memoria en Codegen
**Objetivo:** Evitar compilar funciones muertas de `<ProjectReference>` en ejecutables (para que targets de consola no arrastren símbolos GUI a `-O3`) y liberar HIR y `ASTUnit`s en cuanto dejan de necesitarse.  
**Depende de:** T10 cerrada.

- [x] **`T11-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/LLVM/ProjectOopFunctionReachability.h` y `src/LLVM/ProjectOopFunctionReachability.cpp:57-117`
  - **Cambio:** Agregar parámetro `bool pruneFromEntryRoots` (`false` por defecto para compatibilidad; `true` para ejecutables). Cuando es `true`, sembrar la máscara únicamente desde: `Main`, inicializadores de módulo (`moduleInitializationPlan`), funciones `[Export]`, y callbacks/delegados alcanzados; propagar BFS por llamadas, construcciones, vtables/itables de tipos construidos y destructores de tipos alcanzados.
  - **Verificación estática:** Auditar todos los kinds de nodos MIR que referencian funciones (`Call`, `VirtualCall`, `InterfaceCall`, `DelegateCreate`, `FunctionPointer`, `Construct`, `Destruct`, `StaticInit`) para garantizar que el BFS no poda ninguna función viva.

- [x] **`T11-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/LLVM/ProjectOopObjectGenerator.cpp:1663-1769` y `src/Driver/DriverArtifactGeneration.cpp:1299, 1833, 2362`
  - **Cambio:** Pasar `pruneFromEntryRoots = true` en `runProjectOopExecutableGeneration` y `false` en generación de `.lib` y `.dll`.
  - **Verificación estática:** Confirmar que `ProjectOopMirCacheIdentity` incluye el modo de alcanzabilidad o solo hashea funciones vivas según corresponda.

- [x] **`T11-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/DriverArtifactGeneration.cpp:336-352` (`appendCppInlineObjects`)
  - **Cambio:** Reemplazar el fallback silencioso (`inspected = false` que emitía todos los símbolos de todos los headers) por un error explícito si `collectUndefinedSymbols(bundle.objectFiles())` falla sobre algún objeto.
  - **Verificación estática:** Comprobar manejo del `std::string& error` de retorno en `appendCppInlineObjects`.

- [x] **`T11-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/DriverArtifactGeneration.cpp:77-250` (`appendCImplementationObjects`, `appendCStaticInlineObjects`)
  - **Cambio:** Cuando `referencedCppInlineOnly == true` (ejecutables), filtrar `appendCStaticInlineObjects` contra `undefinedSymbols` de `bundle.objectFiles()`, y omitir unidades `appendCImplementationObjects` (`Implementation="MACRO"`) si ninguno de sus símbolos declarados aparece en `undefinedSymbols`.
  - **Verificación estática:** Comprobar coincidencia de mangling/decoración de símbolos C en x64 Windows MSVC (sin prefijo `_`).

- [x] **`T11-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Frontend/ProjectCompilation.h`, `src/Frontend/ProjectCompilation.cpp:6348` y `include/nativesharp/Interop/CppInteropSession.h` / `ClangSession.cpp`
  - **Cambio:** Agregar `ProjectCompilation::releaseHirAfterMir()` (libera `oopHirModel_` tras terminar `compileProjectOopMir`) y `virtual void releaseAst() {}` en `CppInteropSession` (implementado en `ClangSession` liberando `ast_` y `cache_` bajo `mutex_`).
  - **Verificación estática:** Buscar todos los usos de `oopHirModel()` en `src/Driver/` y `src/LLVM/` confirmando que nada lee HIR después de generar MIR.

- [x] **`T11-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/DriverArtifactGeneration.cpp:674-728` (`generateProjectObjects`)
  - **Cambio:** Llamar `compilation.releaseHirAfterMir()` antes de `objectGenerator.generate(...)` y llamar `session->releaseAst()` sobre cada sesión al concluir sus emisiones de objetos C++ (solo cuando `session.use_count() == 1` o al finalizar todas las emisiones de esa sesión en el grafo).
  - **Verificación estática:** Verificar que ninguna emisión posterior (`appendCppImplicitLifetimeObjects`, `appendCStaticInlineObjects`, `appendCImplementationObjects`, `appendCppInlineObjects`) vuelva a usar una sesión ya liberada.

- [x] **`T11-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 11**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T12.**

---

## TANDA 12 — Particionamiento, `GlobalDCE` Pre-O3 y Streaming de Módulos LLVM C++
**Objetivo:** Erradicar el pico de 67.7 GB RAM en `-O3` eliminando el almacenamiento simultáneo de IR textual, aplicando `GlobalDCE` antes de `default<O3>`, particionando módulos C++ grandes y evitando el colapso monolítico por `forceinline`.  
**Depende de:** T11 cerrada.

- [x] **`T12-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppInteropSession.h`, `src/Interop/Cpp/ClangSession.cpp:7346-7820, 5142-6013`, `src/LLVM/CppLifetimeObjectEmitter.cpp:18-79`
  - **Cambio:** Agregar callback de emisión directa en bitcode binario (`llvm::WriteBitcodeToFile` a `SmallVector<char>` + `llvm::parseBitcodeFile`) o transferencia directa de `llvm::Module` en lugar de imprimir IR textual completo a `std::string` y re-parsearlo con `LlvmModule::parseText`.
  - **Verificación estática:** Confirmar que `LLVMContext` de emisión y optimización coinciden correctamente cuando se pasa bitcode binario.

- [x] **`T12-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/DriverArtifactGeneration.cpp:258-518` (`appendCppInlineObjects`)
  - **Cambio:** Reemplazar la acumulación simultánea en `std::vector<std::string> modules` por un pipeline en **streaming**: recibir chunk vía callback → optimizar (`default<O3>`) → escribir `.obj` a disco → destruir `llvm::Module` y buffer antes del siguiente chunk.
  - **Verificación estática:** Confirmar numeración determinista de archivos `.obj` generados en `nativesharp-codegen-*`.

- [x] **`T12-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/ClangSession.cpp:7346-7820, 5142-6013` (`emitCppInlineIR`, `emitCppMemberThunkIR`)
  - **Cambio:** Particionar las listas de símbolos pedidos en chunks acotados (default 192 símbolos por módulo LLVM) para que nunca se envíe un módulo monolítico gigante a `default<O3>`.
  - **Verificación estática:** Confirmar que símbolos compartidos entre chunks mantienen linkage `linkonce_odr` / `weak_odr` / `internal` sin provocar duplicados en LLD.

- [x] **`T12-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/LLVM/CppLifetimeObjectEmitter.cpp:36-55` y `src/LLVM/LlvmOptimizer.cpp`
  - **Cambio:** Antes de correr `default<O3>` sobre cada chunk C++ inline/thunk, ejecutar un pase rápido de internalización de símbolos no contenidos en `requestedSymbols` + `GlobalDCEPass` + `StripDeadPrototypesPass` para eliminar cuerpos vague-linkage muertos antes del inliner/GVN/SLP de `-O3`.
  - **Verificación estática:** Asegurar que los símbolos en `requestedSymbols`, constructores globales (`llvm.global_ctors`) y símbolos con `used` linkage nunca se internalizan ni eliminan.

- [x] **`T12-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/LLVM/ProjectOopCodePartition.cpp:337-345` (`collectPartitionNodeDependencies`)
  - **Cambio:** Sustituir el bucle que añade **todos** los destructores `isCppExternal && destructor` de `mirModel.functions()` a cada partición con `automaticDestruction` por el conjunto exacto de destructores de los tipos efectivamente destruidos en esa partición.
  - **Verificación estática:** Revisar cómo se identifica el tipo destruido en los nodos MIR de destrucción automática (incluyendo campos miembro con destructor C++).

- [x] **`T12-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/LLVM/ProjectOopObjectGenerator.cpp:859-872, 1725-1739` (`requiresWholeModuleInlining`, `usePartitions`)
  - **Cambio:** Permitir `usePartitions = true` cuando haya funciones `InliningPolicy::Required` (`forceinline`), copiando sus cuerpos con linkage `available_externally` (o `internal`) en las particiones que las invocan (análogo a `isTransportedInlineBody`), en lugar de colapsar todo el ejecutable a 1 módulo monolítico.
  - **Verificación estática:** Comprobar que una función `forceinline` que llama a otra `forceinline` se cierra transitivamente dentro de la partición consumidora.

- [x] **`T12-07`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/LLVM/OopLlvmDeclarations.cpp:511-513, 826-834` y `src/LLVM/OopLlvmStaticState.cpp:35-42`
  - **Cambio:** En modo no-particionado (`usePartitions == false`), declarar únicamente funciones y campos estáticos referenciados por la máscara alcanzable en lugar de iterar todo `mirModel.functions()` y `mirModel.staticFields()`.
  - **Verificación estática:** Comprobar que vtables, itables e inicializadores estáticos siguen encontrando todas sus declaraciones requeridas.

- [x] **`T12-08`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/LLVM/ProjectOopObjectGenerator.cpp:479-496, 1012-1057, 1520-1522`
  - **Cambio:** Calcular `preOptimizationObjectKey` usando un `llvm::raw_ostream` que alimenta `llvm::SHA256` en streaming (sin materializar `std::string` con todo el IR textual en RAM), y limitar la concurrencia simultánea de unidades `-O3` (`min(workers, 6)`) para acotar el pico agregado de memoria.
  - **Verificación estática:** Verificar que la secuencia de bytes enviada al `SHA256` en streaming es byte-a-byte idéntica a `module->print(stringStream, nullptr)`.

- [x] **`T12-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 12**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T13.**

---

## TANDA 13 — Reordenamiento de `compilation-bundle-cache` (0 ms de Clang en Cache Hit)
**Objetivo:** Evitar abrir cualquier `ClangSession` cuando el build entero es un cache hit de `compilation-bundle-cache`.  
**Depende de:** T12 cerrada.

- [x] **`T13-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Compilation/CompilationBundleCache.h` y `src/Compilation/CompilationBundleCache.cpp`
  - **Cambio:** Persistir junto al bundle (`compilation-bundles/<optionsKey>.cppdeps`) la lista determinista de `CppSessionOptions` identities + `(path, fileSize, mtime, sha256)` de todos los headers transitivos capturados al generar ese bundle, con escritura atómica (`.tmp` + rename).
  - **Verificación estática:** Verificar serialización/deserialización segura ante rutas con espacios/Unicode y archivos `.cppdeps` inexistentes o corruptos.

- [x] **`T13-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/PrecompiledModuleConfiguration.cpp` (nuevo helper `tryResolveCachedCppInputs`)
  - **Cambio:** Implementar verificación rápida contra `input-digests/`: leer `.cppdeps`, validar coincidencia de `CppSessionOptions` y que ningún header transitivo cambió de `(size, mtime)` / `sha256` en disco, e inyectar esas identidades directamente en `manifest` sin abrir Clang.
  - **Verificación estática:** Confirmar que si falta cualquier header en disco o difiere el hash, devuelve `false` y cae limpiamente a apertura normal.

- [x] **`T13-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/PrecompiledModuleConfiguration.cpp:478-688` (`configurePrecompiledModules`)
  - **Cambio:** Reordenar el flujo: (1) intentar `tryResolveCachedCppInputs` + `lookupCompilationBundle`; (2) en `compilation-bundle-cache: hit`, retornar con 0 sesiones Clang abiertas; (3) solo en cache miss invocar `openCppGraphSessions` y publicar `.cppdeps` al guardar el nuevo bundle.
  - **Verificación estática:** Comprobar que en cache miss todos los providers C++ se registran exactamente igual que antes.

- [x] **`T13-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 13**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T14.**

---

## TANDA 14 — Formato Binario `.nscppidx` (Especificación, Escritor Atómico, Lector `mmap`, Frescura)
**Objetivo:** Implementar el formato binario indexado persistente para headers C/C++ (mappable en memoria, lectura *lazy* por sección, sin abrir Clang en lecturas frescas).  
**Depende de:** T13 cerrada.

- [x] **`T14-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppHeaderIndexFormat.h` *(nuevo)*
  - **Cambio:** Definir structs POD alineados a 8 bytes (little-endian): `CppHeaderIndexHeader` (`magic="NSCPPIDX"`, `version=1`, `compilerBuildHash`, `clangVersionHash`, `configHash[32]`, tabla de 11 secciones `(offset, size, count)`), `DependencyEntry`, `NameHashBucket`, `RecordSummaryEntry`, `FunctionHashBucket`, `EnumSummaryEntry`, `TypeAliasEntry`, `GlobalEntry`, `TemplateSummaryEntry`, con `static_assert` de tamaños y alineación.
  - **Verificación estática:** Revisar ausencia de padding implícito y que todos los offsets son `uint64_t`/`uint32_t` portables.

- [x] **`T14-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppHeaderCacheKey.h`, `src/Interop/Cpp/CppHeaderCacheKey.cpp` *(nuevos)* y `CMakeLists.txt`
  - **Cambio:** Implementar `computeCppHeaderCacheKey(const CppSessionOptions&, std::string_view nscBuildHash, std::string_view clangVersion)` combinando `cppSessionConfigurationIdentity(options)` + versiones + entrada normalizada.
  - **Verificación estática:** Verificar determinismo total ante diferencias de orden o separadores en paths.

- [x] **`T14-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppHeaderIndexWriter.h`, `src/Interop/Cpp/CppHeaderIndexWriter.cpp` *(nuevos)* y `CMakeLists.txt`
  - **Cambio:** Implementar serialización de secciones 1–6: `StringPool`, `DependencyTable` (desde `sourceFileContentsSnapshot()`), `NameHashIndex` (open-addressing FNV-1a/xxHash64), `NamespaceTable`, `TypeAliasTable` (normalizado con `.`) y `EnumTable` + `EnumeratorHashIndex`.
  - **Verificación estática:** Verificar alineación a 8 bytes entre secciones y manejo de `StringPool` sin strings duplicados.

- [x] **`T14-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppHeaderIndexWriter.cpp`
  - **Cambio:** Completar serialización de secciones 7–11: `RecordSummaryTable` + `RecordDetailBlob` (campos, bases, métodos, ctors, dtors, valueOps), `FunctionHashIndex` + `FunctionDetailBlob`, `GlobalAndMacroTable`, `TemplateSummaryTable`, con publicación atómica (`.tmp.<pid>` + `MoveFileExW` / `rename`).
  - **Verificación estática:** Auditar todos los campos de `CppRecordDeclaration`, `CppFunctionDeclaration`, `CppEnumDeclaration`, `CppTypeAliasDeclaration`, `CppGlobalDeclaration`, `CppType` para confirmar serialización sin pérdida.

- [x] **`T14-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppHeaderIndexReader.h`, `src/Interop/Cpp/CppHeaderIndexReader.cpp` *(nuevos)* y `CMakeLists.txt`
  - **Cambio:** Implementar lector sobre memoria mapeada (`CreateFileMappingW` / `MapViewOfFile` con RAII de handles y fallback seguro) validando `magic`, `version`, `compilerBuildHash`, `clangVersionHash`, `configHash` y límites de todas las secciones contra el tamaño físico del archivo.
  - **Verificación estática:** Verificar cierre determinista de `HANDLE` + `UnmapViewOfFile` en destructor y move-assignment/move-ctor.

- [x] **`T14-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/CppHeaderIndexReader.cpp`
  - **Cambio:** Implementar `verifyDependenciesFresh(...)` sobre `DependencyTable` (`stat` rápido por tamaño/mtime + SHA-256 solo si difiere mtime), `lookupName(string_view)`, `readRecordSummary(idx)`, `readRecordDetail(idx)` (*lazy*) y `lookupFunctionsByName(string_view)` (*lazy*).
  - **Verificación estática:** Verificar chequeo de límites en todos los accesos a offsets dentro de `StringPool` y blobs antes de leer.

- [x] **`T14-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 14**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T15.**

---

## TANDA 15 — `IndexedCppSession`, `-include-pch`, Caché Incremental de Templates y CLI `--cpp-header-cache`
**Objetivo:** Integrar `.nscppidx` + `.pch` en el driver real de `nsc` con caché de 2 niveles (SDK compartida + caché local incremental del proyecto) y apertura *lazy* de Clang.  
**Depende de:** T14 cerrada.

- [x] **`T15-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/IndexedCppSession.h`, `src/Interop/Cpp/IndexedCppSession.cpp` *(nuevos)* y `CMakeLists.txt`
  - **Cambio:** Implementar `IndexedCppSession : public CppInteropSession` respondiendo `optionsSnapshot`, `sourceFileContentsSnapshot`, `namespacesSnapshot`, `typeAliasesSnapshot`, `enumsSnapshot`, `recordsSnapshot`, `freeFunctionsSnapshot`, `globalsSnapshot`, `templatesSnapshot`, `macrosSnapshot`, `recordValueOperations` e `implicitLifetimeDeclarations` directo desde `CppHeaderIndexReader` con `clangSession_ == nullptr`.
  - **Verificación estática:** Revisar todos los métodos virtuales puros de `CppInteropSession.h` para confirmar 100% de overrides implementados.

- [x] **`T15-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppSessionOptions.h`, `src/Interop/Cpp/ClangInvocationBuilder.cpp:16-37`, `src/Interop/Cpp/ClangSessionAction.cpp`
  - **Cambio:** Agregar `std::optional<std::filesystem::path> precompiledHeaderPath` a `CppSessionOptions`; emitir `-include-pch <path>` en `buildClangInvocationArguments` cuando esté definido; agregar `emitClangPrecompiledHeader(options, pchOutPath)` usando `clang::GeneratePCHAction`.
  - **Verificación estática:** Comprobar que `precompiledHeaderPath` NO se incluye en `cppSessionConfigurationIdentity` (es un acelerador de carga, no parte de la identidad semántica).

- [x] **`T15-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Interop/Cpp/IndexedCppSession.cpp` (`ensureClangMaterializedLocked`)
  - **Cambio:** Implementar apertura *lazy* de `clangSession_` (reutilizando `<key>.pch` si existe y es fresco) únicamente cuando se invoque una operación que requiera Sema/CodeGen (`instantiateClassTemplate`, `deduceFunctionTemplateCallWithExplicit`, `deduceFunctionMacroCallsBatch`, `emitCppInlineIR`, `emitCppMemberThunkIR`, `emitCppInterfaceAdapterIR`, `structurallyEquivalentRecord` fuera de fast-path).
  - **Verificación estática:** Verificar thread-safety bajo `mutex_` y propagación correcta de `astGeneration()` tras materializar.

- [x] **`T15-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppIncrementalTemplateCache.h`, `src/Interop/Cpp/CppIncrementalTemplateCache.cpp` *(nuevos)* y `CMakeLists.txt`
  - **Cambio:** Implementar almacén incremental por proyecto `<project>/obj/nativesharp/cpp-cache/<key>.nscppinc` para persistir especializaciones de templates C++ y firmas de macros deducidas, recargándolas en `IndexedCppSession` al abrir.
  - **Verificación estática:** Verificar invalidación automática si cambia `configHash` del `.nscppidx` base.

- [x] **`T15-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `include/nativesharp/Interop/CppCachedSessionFactory.h`, `src/Interop/Cpp/CppCachedSessionFactory.cpp` *(nuevos)* y `CMakeLists.txt`
  - **Cambio:** Implementar `CppCachedSessionFactory : public CppInteropSessionFactory` con búsqueda de 2 niveles: Nivel 1 (`--cpp-header-cache` / `<sdk>/cache/`, solo lectura) → Nivel 2 (`<project>/obj/nativesharp/cpp-cache/`, lectura/escritura). En hit fresco devuelve `IndexedCppSession`; en miss delega a `CppClangSessionFactory` y publica `.nscppidx` (+ `.pch` si hay templates o inline C++) atómicamente en Nivel 2.
  - **Verificación estática:** Verificar seguridad ante múltiples procesos `nsc` paralelos escribiendo al mismo directorio (nombres temporales con PID + rename atómico).

- [x] **`T15-06`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/CompilerOptionParser.cpp`, `src/Driver/CompilerInvocation.cpp`, `src/Driver/CompilerSession.cpp:169-189`
  - **Cambio:** Agregar opciones CLI `--cpp-header-cache=<dir>` (repetible) y `--no-cpp-header-cache`, documentarlas en `--help` y cablear `CppCachedSessionFactory` en `executeCompilerSession`.
  - **Verificación estática:** Verificar propagación de `cppHeaderCacheDirs` en `DriverExecutionScope` y desactivación limpia con `--no-cpp-header-cache`.

- [x] **`T15-07`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Driver/CompilerOptionParser.cpp`, `src/Driver/CompilerSession.cpp`, `src/Driver/DriverArtifactGeneration.cpp`
  - **Cambio:** Agregar subcomando/flag CLI `--build-cpp-cache <file.nsproj|manifest> --out-cache=<dir>` que abre las referencias C/C++ en paralelo y publica `<dir>/<key>.nscppidx` + `<dir>/<key>.pch`.
  - **Verificación estática:** Verificar validación de argumentos CLI, códigos de salida y manejo de errores.

- [x] **`T15-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 15**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T16.**

---

## TANDA 16 — Validación Temprana de Métodos Genéricos en `interface` y `virtual`/`abstract`/`override`
**Objetivo:** Rechazar desde la declaración (antes de Stage 44) los métodos genéricos incompatibles con vtable fija sin GC, preservando `trait` estático e interfaces genéricas `IFoo<T>`.  
**Depende de:** T15 cerrada.

- [x] **`T16-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectVirtualDispatchModel.cpp:372-386` (`directGenericVirtualSpecializations_`) y auditoría estática en `tests/` / `nativesharp-interop/`
  - **Cambio:** Buscar estáticamente (sin ejecutar pruebas) todos los archivos fuente de tests que declaren métodos `virtual`/`abstract`/`override` genéricos o dependan de `directGenericVirtualSpecializations_` y anotar exactamente cuáles requieren ajuste o preservación acotada.
  - **Verificación estática:** Inventario completo de ocurrencias en `tests/` y `nativesharp-interop/`.

- [x] **`T16-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Generics/TemplateCollector.cpp:245-284` (`ProjectGenericModel::collectGenericMethodTemplate`)
  - **Cambio:** Activar el parámetro `diagnostics` (`:252`): si `parent != nullptr && parent->kind() == ast::AstNodeKind::InterfaceDeclaration` y `!isTraitDeclaration(parent)` (`auxiliaryText() != "nsc-trait" && != "nsc-meta:nsc-trait"`), emitir error claro en `node->range()` explicando incompatibilidad con vtable fija sin GC y retornar sin insertar en `templateStates_`.
  - **Verificación estática:** Verificar que `interface IStorage<T> { T Load(); }` (`parent->genericParameters()` no vacío, `node->genericParameters()` vacío) y `trait` (`nsc-trait`) no disparan este error.

- [x] **`T16-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Generics/TemplateCollector.cpp:245-284` (`ProjectGenericModel::collectGenericMethodTemplate`)
  - **Cambio:** Si `node->kind() == ast::AstNodeKind::MethodDeclaration` y posee `KwVirtual`, `KwAbstract` o `KwOverride`, emitir error claro en `node->range()` y retornar sin insertar en `templateStates_`.
  - **Verificación estática:** Comprobar los `lexer::TokenKind` exactos usados por `node->hasModifier(...)` en el AST.

- [x] **`T16-04`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/MemberModel/BuildAndDeclaration.cpp:843` (`collectExpandedPartMembers`) y `src/Frontend/MemberModel/MemberInitialization.cpp:43-58`
  - **Cambio:** Agregar validación de respaldo junto a `validateExportedGenericMember` solo para rutas AST que no hayan pasado por `TemplateCollector`, asegurando cero diagnósticos duplicados.
  - **Verificación estática:** Trazar el orden `generics` → `members` en `ProjectCompilation.cpp` para verificar que no se reporta dos veces el mismo nodo.

- [x] **`T16-05`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectVirtualDispatchModel.cpp:372-386, 408-446` (`processNewVirtualMethod`, `processClassMethod`)
  - **Cambio:** Retirar o acotar el workaround `directGenericVirtualSpecializations_` según el hallazgo de `T16-01`, dejando guardia defensiva ante especializaciones precompiladas inválidas.
  - **Verificación estática:** Comprobar todos los usos de `directGenericVirtualSpecializations_` en el proyecto antes de modificarlo/retirarlo.

- [x] **`T16-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 16**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T17.**

---

## TANDA 17 — Limpieza de Diagnósticos Públicos (`Stage 44`, `Macro A`) y Sincronización Estática de Tests
**Objetivo:** Eliminar jerga interna del compilador en diagnósticos de usuario y actualizar estáticamente las cadenas esperadas en el código de pruebas.  
**Depende de:** T16 cerrada.

- [x] **`T17-01`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/Generics/GenericCallInference.cpp:1626-1640` (`ProjectGenericModel::rewriteGenericCall`)
  - **Cambio:** Reemplazar `"has no visible Stage 44 generic method template"` y la variante de ambigüedad por diagnósticos claros orientados al usuario sin `"Stage 44"`, agregando nota explicativa cuando el receptor sea una `interface`.
  - **Verificación estática:** Revisar formato exacto de cadenas y `DiagnosticId`/`DiagnosticSeverity`.

- [x] **`T17-02`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `src/Frontend/ProjectVirtualDispatchModel.cpp:256-272, 360-371, 436-444` (`validateOverrideSignature`, `processNewVirtualMethod`, `processClassMethod`)
  - **Cambio:** Reemplazar las cadenas que exponen `"Macro A"` / `"Macro A language subset"` por explicaciones directas de la regla del lenguaje y la acción correctiva (`override`, marcar base `virtual` o renombrar).
  - **Verificación estática:** Buscar otras ocurrencias de `"Macro A"` en `src/Frontend/ProjectVirtualDispatchModel.cpp` para no dejar mensajes inconsistentes.

- [x] **`T17-03`** · Estado: `Implementado`
  - **Archivo / Símbolo:** `tests/` (edición estática de aserciones de texto de diagnóstico)
  - **Cambio:** Localizar mediante búsqueda estática todas las pruebas en `tests/` que comprueben literalmente `"Stage 44"` o `"Macro A"` y actualizar sus cadenas esperadas a los nuevos mensajes de `T17-01` / `T17-02`.
  - **Verificación estática:** Confirmar que no quedan referencias obsoletas a las cadenas reemplazadas en las pruebas afectadas.

- [x] **`T17-GATE`** · Estado: `Implementado` — **Compuerta de Cierre de Tanda 17 (Cierre de implementación en `nsc-devel`)**
  - **Criterio:** Compilación limpia de `nsc` en modo **Release (`-O3`)** con `0 errores` (sin correr pruebas ni baselines). **Solo al marcar `[x]` se abre T18 (o la fase posterior con NSC Builder).**

---

## TANDA 18 — *(Externa al compilador: Instalador del SDK / vcpkg / CMake)* Precompilación Selectiva y Pre-Caché del SDK
**Objetivo:** Complementar `nsc` desde el empaquetado del SDK (`X:\sdk`), evitando compilación repetida de librerías single-header y dejando `<sdk>/cache/` pre-indexado al instalar.  
**Depende de:** T17 cerrada.

- [ ] **`T18-01`** · Estado: `Pendiente`
  - **Archivo / Símbolo:** Inventario del instalador SDK (`X:\sdk` / scripts CMake/vcpkg)
  - **Cambio:** Clasificar librerías header-only / single-header del SDK en Grupo A (implementación concreta: `imgui`, `stb_*`, `tinyobjloader`, `miniaudio`) y Grupo B (matemáticas/templates: `glm`, `eigen`).
  - **Verificación estática:** Lista revisada y aprobada.

- [ ] **`T18-02`** · Estado: `Pendiente`
  - **Archivo / Símbolo:** Parches CMake del instalador del SDK (Grupo A)
  - **Cambio:** Compilar las librerías del Grupo A en `.lib`/`.dll` y exponer headers limpios solo con declaraciones.
  - **Verificación estática:** Verificar símbolos exportados/declaraciones en headers generados.

- [-] **`T18-03`** · Estado: `Diferido`
  - **Motivo de diferimiento:** Pospuesto intencionalmente hasta evaluar el rendimiento real de `nsc` con `.nscppidx` + `.pch` + carga *lazy*; no se invierte tiempo en precompilación parcial de librerías template/header-only si no cubre la librería completa.
  - **Archivo / Símbolo:** Parches CMake del instalador del SDK (Grupo B: `glm` / `eigen`)
  - **Cambio:** Agregar unidades de instanciación explícita para tipos/algoritmos pesados comunes (`glm::vec2/3/4`, `mat3/4`, `quat`, `inverse`, `perspective`, `lookAt`; `Eigen::Matrix4f`, `MatrixXf`, `LU`/`QR`/`SVD`/`LLT`) en `.lib`, manteniendo `inline` los operadores triviales de 1–5 instrucciones para conservar SIMD en `-O3`.
  - **Verificación estática:** Comprobar `extern template` en headers y símbolos en la unidad de instanciación.

- [ ] **`T18-04`** · Estado: `Pendiente`
  - **Archivo / Símbolo:** Script post-instalación del SDK
  - **Cambio:** Agregar paso automático que invoca `nsc --build-cpp-cache <sdk-manifest> --out-cache=<sdk>/cache` tras terminar vcpkg/CMake.
  - **Verificación estática:** Revisar flags, rutas y códigos de retorno en el script.

- [ ] **`T18-GATE`** · Estado: `Pendiente` — **Compuerta de Cierre de Tanda 18**
  - **Criterio:** Compilación limpia en modo **Release (`-O3`)** de las `.lib` del SDK y generación sin errores de `<sdk>/cache/`.

---

## Validación Posterior con NSC Builder *(Fuera del ciclo de tandas — solo cuando el usuario lo indique)*

Una vez cerradas las tandas de implementación en Release (`-O3`), la validación funcional, baterías de pruebas y medición de métricas se ejecutarán por separado con la infraestructura del **NSC Builder**:
1. Suite completa de pruebas de `nsc-devel` (unitarias, `interop_contract`, `conformance`, `integration`, `selfhost`).
2. Benchmarks `--time` y `peak_working_set_bytes` en `-O3` sobre `BasicExampleGui.nsproj`, `SharedMemoryTcpServer.nsproj` y `ExampleBrowser.nsproj` (frío, caché `.nscppidx` tibia y `compilation-bundle-cache` hit).
3. Verificación funcional de binarios resultantes y actualización final de [limitaciones-nativesharp.md](limitaciones-nativesharp.md).
