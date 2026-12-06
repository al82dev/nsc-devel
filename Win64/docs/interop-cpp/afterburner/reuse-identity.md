# AB0 — Identidad de reutilización de las cachés C/C++

Estado al cierre de T053 (2026-12-05). Rutas relativas a `A:\nsc-devel\Win64`. Este documento solo registra
**qué entra hoy** en la identidad de cada tipo de entrada y dónde se comprueba. Los huecos y su clasificación
son de T054 (D-IDENT); las operaciones que solo escriben son de T059/T060.

## Piezas comunes

### `cppSessionConfigurationIdentity(options)`

`src\Interop\Cpp\CppSessionConfigurationIdentity.cpp:10-65`. SHA-256 de, en este orden:

| Campo | Renglón | Nota |
|---|---|---|
| etiqueta `NativeSharp.CppSessionConfiguration.v2` | `:24` | |
| `language` (C / C++) | `:25` | |
| `volatileMode` | `:26` | |
| `rtti` | `:27` | solo si es `false` |
| `exceptions` | `:28` | solo si es `false` |
| runtime DLL de MSVC (`cppSessionUsesMsvcDllRuntime`) | `:30` | solo si se usa |
| `languageStandard` | `:31` | |
| `targetTriple` | `:32` | |
| `driverReferencePath` | `:33` | |
| `resourceDirectory` | `:34` | |
| `workingDirectory` | `:35` | |
| `includePaths` (tipo y ruta, en orden) | `:36-41` | |
| `macros` (acción y texto, en orden) | `:42-47` | |
| entrada: índice de la variante y ruta, o ruta virtual y contenido del búfer | `:48-54` | |
| `targetCpu` | `:58-62` | solo si no está vacío |

No entran: `capturePreprocessingFingerprint`, `macroExpansionOnly`, `precompiledHeaderPath`.

### Normalización para clave de caché

`normalizeCppSessionOptionsForCacheKey`, `src\Interop\Cpp\CppHeaderCacheKey.cpp:63-104`: normaliza rutas
(separadores, normalización léxica), quita includes duplicados conservando el orden de búsqueda y pone
`capturePreprocessingFingerprint = false` (`:103`).

## `.nscppidx` (índice de headers)

**Nombre del fichero** = `computeCppHeaderCacheKey` (`CppHeaderCacheKey.cpp:137-151`), SHA-256 de:
etiqueta `NativeSharp.CppHeaderCacheKey.v1` (`:145`), `kCppHeaderIndexVersion` (`:146`;
`include\nativesharp\Interop\CppHeaderIndexFormat.h:12`, hoy `1`), build id de nsc, versión de Clang y
`configHash`.

**`configHash`** = `computeCppHeaderConfigHash` (`CppHeaderCacheKey.cpp:113-135`), SHA-256 de: etiqueta
`NativeSharp.CppHeaderConfigHash.v1` (`:119`), `cppSessionConfigurationIdentity` de las opciones normalizadas,
`macroExpansionOnly` y otra vez la entrada (ruta, o ruta virtual y contenido).

**Comprobación al abrir** (`src\Interop\Cpp\CppCachedSessionFactory.cpp:112-145`):

1. cabecera: hash del build id de nsc, hash de la versión de Clang y `configHash` iguales a los esperados
   (`:115-118`; comparación en `CppHeaderIndexReader.cpp:803-820`);
2. **dependencias** (`verifyDependenciesFresh`, `CppHeaderIndexReader.cpp:994-1043`): por cada fichero no
   virtual, existe, mismo tamaño, y mismo mtime o, si el mtime cambió, mismo SHA-256. Las entradas de búfer
   virtual se saltan (`:1008-1009`): su contenido ya está en `configHash`;
3. con captura de huella pedida (T039, `:126-141`): metadatos legibles, con huella y con dependencias.

## `.nscppinc` — instanciaciones

- **Nombre del fichero**: la misma clave del `.nscppidx` (`CppCachedSessionFactory.cpp:152-154`), en el
  directorio local del proyecto. Por tanto hereda build id, versión de Clang, versión del índice y `configHash`.
- **Contenido**: magia `NSCPPINC`, `kIncVersion` (`CppIncrementalTemplateCache.cpp:25-26`, hoy `1`) y el
  `configHash` (comprobado en `load`, `:313-324`; pasado desde `IndexedCppSession.cpp:51-56`).
- **Clave de cada entrada**: `makeTemplateKey` (`CppIncrementalTemplateCache.cpp:212-240`): etiqueta de tipo
  (`inst`, `ctad`, `fn`, `fn-exp`, `macro`), nombre, `isFunction`, argumentos, argumentos explícitos y, para
  macros, fichero y renglón del sitio de la llamada.
- **Comprobación al servir** (`IndexedCppSession.cpp`): `instantiateTemplate` sirve la entrada solo sin Clang
  vivo y si es alias o su USR está en el índice (`:744-749`); `deduceClassTemplate`, solo si su USR está en el
  índice (`:787-790`). Las otras cuatro operaciones no leen (T047).
- **No entra**: el contenido de los headers. Las dependencias que comprueba el `.nscppidx` no se guardan en el
  `.nscppinc`, y al republicar un índice con la misma clave el `.nscppinc` viejo sigue en su sitio (ningún
  código lo borra ni lo reinicia: único uso de la ruta en `CppCachedSessionFactory.cpp:154`).

## `.nscppinc` — constantes enteras

- Mismo fichero y misma cabecera que las instanciaciones.
- **Clave de cada entrada**: el texto de la expresión, tal cual (`findIntegerConstExpr`,
  `IndexedCppSession.cpp:719`).
- **Comprobación al servir**: ninguna más allá de la cabecera; se sirve aunque Clang ya esté vivo.

## `.cppdeps` (sidecar de dependencias del bundle)

- **Nombre del fichero**: `computeCppDepsOptionsKey` (`src\Driver\PrecompiledModuleConfiguration.cpp:494-527`),
  SHA-256 de `nsc-cppdeps-v2` y, por cada referencia C/C++ de cada proyecto del grafo, dueño (ruta plegada del
  proyecto), índice y `cppDepsOptionsIdentity` (`:463-492`: la identidad de configuración sin
  `workingDirectory` cuando todas las rutas son absolutas, T042).
- **Raíz**: `<artifact cache>\compilation-bundles` (`PrecompiledModuleConfiguration.cpp:563`); la raíz por
  defecto depende solo del proyecto (`CompilerInvocation.cpp:266-267`).
- **Formato**: cabecera `nsc-cppdeps-v1` y `options-key=` (`src\Compilation\CompilationBundleCache.cpp:657-660`).
- **Registros** (`include\nativesharp\Compilation\CompilationBundleCache.h:58-78`): dueño, índice, identidad de
  opciones, huella de preprocesado, ruta del driver y, por fuente, ruta, tamaño, mtime, SHA-256 y, si difiere
  del búfer, tamaño y SHA-256 en disco (T041).
- **Comprobación** (`tryResolveCachedCppInputs`, `PrecompiledModuleConfiguration.cpp:552` y siguientes):
  número de registros, dueño/índice/identidad de cada uno, fuentes no vacías, y cada fuente existente con el
  mismo tamaño y digest (vía `FileDigestCache` de `input-digests`).
- **No entra**: build id de nsc ni versión de Clang.

## `.pch`

- **Nombre del fichero**: la misma clave del `.nscppidx` (`CppCachedSessionFactory.cpp:78`, `:148`).
- **Escritura**: solo si no existe ya (`:80-90`); un `.pch` presente no se regenera al republicar el índice.
- **Comprobación**: ninguna propia de nsc. Se carga con `-include-pch` (`ClangInvocationBuilder.cpp:36-40`) y
  queda la validación interna de Clang del PCH (opciones y ficheros de entrada); si la apertura con PCH falla,
  `IndexedCppSession.cpp:131-142` abre Clang sin PCH.

## D-IDENT (T054): contexto que cambia el resultado y no está en la identidad

Contextos revisados para cada tipo: destino, ABI, nivel de CPU, versión y configuración del toolset, runtime,
orden de inclusión, defines, estándar del lenguaje, opciones y, además, el **contenido de los headers**, que
es el que más cambia entre builds.

| Tipo | Hueco | ¿Bloqueante? | Razón |
|---|---|---|---|
| `.nscppidx` | Ninguno de los contextos de la lista: destino (`targetTriple`), ABI y runtime (triple + `ms-runtime-lib`), CPU (`targetCpu`), toolset (build id de nsc, versión de Clang, `resourceDirectory`, `driverReferencePath`), orden de includes y defines (en orden), estándar, RTTI, excepciones, volatile y entrada. El contenido de los headers leídos está en las dependencias. | — | — |
| `.nscppidx` | Un fichero **nuevo** que, en un directorio de include anterior, sombrearía a uno ya leído. | No | Las dependencias solo registran ficheros leídos. Es el límite de cualquier caché por dependencias (no está en la lista de D-IDENT); se deja escrito. |
| `.nscppinc` (instanciaciones) | **Contenido de los headers.** La clave del fichero y el `configHash` no cambian si un header cambia; el índice se republica con la misma clave y el `.nscppinc` viejo se carga contra él. | **Sí** | La comprobación del USR (`IndexedCppSession.cpp:744-749`, `:787-790`) solo prueba que existe un registro con ese USR, no que el nombre, el alias o `nativeLayouts` guardados sigan valiendo (gate 11). |
| `.nscppinc` (constantes enteras) | **Contenido de los headers**, igual que arriba. | **Sí** | No hay ninguna comprobación al servir: un `#define` o un `constexpr` cambiado devuelve el valor viejo. |
| `.cppdeps` | Build id de nsc y versión de Clang no están en la clave. | No | El sidecar solo dice qué fuentes leyó Clang y su contenido; lo que se reutiliza es el bundle, cuya identidad (`CompilationInputManifest.cpp:211-278`, `CompilationInputManifestFactory.cpp:8-34`) lleva `kCompilerVersion`, codegen, destino y ABI. El resto de contextos de la lista está en `cppDepsOptionsIdentity`. |
| `.pch` | **Contenido de los headers.** Se nombra con la clave del índice, no se regenera al republicar el índice (`CppCachedSessionFactory.cpp:80-90`) y nsc no comprueba nada al cargarlo. | **Sí** | La única barrera es la validación interna de Clang del PCH, no verificada (gate 11). Además, un `.pch` viejo dejaría la materialización en el camino lento para siempre. |

**Cierre (T055):** los tres huecos bloqueantes comparten causa: falta el contenido de los headers. Se cierran
con un digest de la tabla de dependencias del índice (ruta, tamaño, SHA-256 de cada dependencia, leídos de
`CppHeaderIndexReader::readDependencies`): entra en la identidad del `.nscppinc` (subiendo `kIncVersion` a 2) y
en el nombre del `.pch`.

**Hecho en T055:** `CppHeaderIndexReader::dependencyTableDigest` (`CppHeaderIndexReader.cpp:1074-1094`);
`.pch` = `<clave>-<16 hex del digest>.pch` en publicación y en acierto (`CppCachedSessionFactory.cpp:39-47`,
`:100-109`, `:179-182`); identidad del `.nscppinc` = SHA-256 de `NativeSharp.CppIncrementalIdentity.v2`,
`configHash` y digest (`:49-61`, `:183-184`), con `kIncVersion = 2` (`CppIncrementalTemplateCache.cpp:26-29`).
Un `.nscppinc` v1 falla por versión; uno v2 de headers viejos falla por hash; un `.pch` de headers viejos no
se encuentra (tiene otro nombre) y se emite el nuevo.

Observado fuera del alcance de D-IDENT: la identidad del bundle usa `kCompilerVersion` y no el build id de nsc,
así que dos builds de desarrollo con la misma versión comparten bundles. No lo pide ninguna tanda; se deja
escrito.

## Sitio de la llamada en la clave de macros (T056)

Comprobado leyendo: los dos caminos de macro pasan el sitio a `makeTemplateKey` con la etiqueta `macro`:

- `deduceFunctionMacroCall`: `&site` al grabar (`IndexedCppSession.cpp:883`) y en la traza (`:875`);
- `deduceFunctionMacroCallsBatch`: `&requests[i].site` al grabar (`:913`) y en la traza (`:901`).

`makeTemplateKey` añade fichero y renglón del sitio (`CppIncrementalTemplateCache.cpp:232-237`), que es todo lo
que lleva `CppMacroCallSite` (`include\nativesharp\Interop\CppInteropSession.h:372-376`; no hay columna). Dos
llamadas en el mismo renglón con argumentos de texto distinto no chocan: la clave de cada argumento lleva
`sourceSpelling` y el bit `token` (`CppIncrementalTemplateCache.cpp:180`, `:186`). Dos llamadas en el mismo
renglón con el mismo texto y los mismos tipos comparten clave, y su resultado es el mismo salvo por macros
sensibles a la ubicación (D-MACRO, T057).

## D-MACRO (T057): la exclusión de macros sensibles a la ubicación

`macroLocationSensitivity` (`src\Interop\Cpp\ClangSession.cpp:9184-9205`) recorre los tokens de la macro y,
recursivamente, de las macros no predefinidas que nombra (sin seguir parámetros). Marca:

- `site` con `__FILE__`, `__LINE__`, `__builtin_FILE`, `__builtin_LINE`;
- `function` con `__func__`, `__FUNCTION__`, `__builtin_FUNCTION`.

Llamadores:

| Renglón | Función | Camino | Qué hace con la marca |
|---|---|---|---|
| `:8473` | `evaluateObjectMacroConstant` | importación como valor | `site` o `function`: no se importa |
| `:8549` | `evaluateObjectMacroConstantsBatch` | importación como valor | ídem |
| `:9515` | `macroConstantsLocked` | importación como valor (inventario) | ídem (Item 16.8) |
| `:10642` | `expandCFunctionMacroCallsBatchLocked` | **deducción de llamadas** (`deduceFunctionMacroCall` `:6995` y `deduceFunctionMacroCallsBatch` `:7006`) | `function`: diagnóstico; `site` sin sitio: diagnóstico; `site` con sitio: envoltorio propio del sitio |

**Respuesta:** la exclusión **sí cubre** el camino de deducción de llamadas, además de la importación como
valor. **No cubre** `__COUNTER__`, `__DATE__`, `__TIME__` ni `__TIMESTAMP__`: ninguno marca nada, así que una
macro que los use se importa como valor y se deduce como una llamada cualquiera. Lo cubre T058.

Límite que queda después de T058: tratar esas macros como `__FILE__` las saca de la importación como valor y
les da un envoltorio por sitio, pero su valor depende del momento (`__DATE__`, `__TIME__`, `__TIMESTAMP__`) o
del orden de expansión (`__COUNTER__`), no del sitio. Por eso ningún acierto de caché de S10 puede servir el
resultado de una llamada a macro con la marca `site`: se registra para T059/T060.

## D-S10 (T059): consumidores de las cuatro operaciones que solo escriben

Búsqueda de llamadores en `src` e `include` fuera de las dos implementaciones de sesión: solo hay tres, todos en
`src\Frontend\ProjectCompilation.cpp`. `deduceFunctionTemplateCall` y `deduceFunctionMacroCall` no tienen
llamador directo: se alcanzan por los valores por defecto de `CppInteropSession`
(`include\nativesharp\Interop\CppInteropSession.h:628-655`: `...WithExplicit` sin explícitos llama a
`deduceFunctionTemplateCall`; el lote por defecto llama a `deduceFunctionMacroCall` uno a uno) y dentro de
`ClangSession`.

| Operación | Consumidor | Campos de `CppTemplateInstantiation` que usa | Lo que usa además de la sesión |
|---|---|---|---|
| `deduceFunctionMacroCallsBatch` (y `deduceFunctionMacroCall` a través de él) | `ProjectCompilation.cpp:2314-2317` → `applyInstantiationResult` (`:2231-2269`) | `instantiated`, `cMacroWrapper`, `diagnostics` | `session->nativeStructLayoutsSnapshot()` (`:2238`); el envoltorio C que nombra `cMacroWrapper` está declarado **dentro de la sesión Clang** y se compila al emitir |
| `deduceFunctionTemplateCallWithExplicit` (y `deduceFunctionTemplateCall` a través de él) | `ProjectCompilation.cpp:2347-2353` → `applyInstantiationResult` | `instantiated`, `name`, `clangUsr`, `memberNamespace`, `diagnostics` | `nativeStructLayoutsSnapshot()`; la sesión entra en `cppClassTemplateSessions_` (`:2244-2245`), que `CppSemanticRecord.cpp:3044-3070` recorre leyendo `templatesSnapshot()`; la especialización deducida aparece después en `freeFunctionsSnapshotShared()`, que con Clang vivo sale de Clang (`IndexedCppSession.cpp:233`) |
| `deduceFunctionTemplateCallWithExplicit` | `ProjectCompilation.cpp:6104-6110` (`preDeduce` del reescritor de alias) | solo `instantiated`, para cortar el bucle | El valor no se usa: la llamada existe por su **efecto** (que la especialización quede instanciada en la sesión) |

Campos que **ningún** consumidor lee del valor devuelto: `aliasTarget` y `nativeLayouts` (los layouts se leen
de la sesión, no del resultado).

## D-S10 (T060): ¿qué evita un acierto? (gate 12, H11)

La deducción no solo calcula el valor devuelto: **crea algo dentro de la sesión Clang** que los consumidores
leen después de la sesión, no del valor:

- deducción de plantilla: la especialización instanciada en el AST, que después aparece en
  `freeFunctionsSnapshotShared()`/`templatesSnapshot()` y que la emisión (`emitCppInlineIR`,
  `emitCppInlineBitcodeChunks`, `emitCppMemberThunkIR`) compila;
- llamada a macro: el envoltorio C nombrado por `cMacroWrapper`, declarado en la unidad sintética de la sesión
  y compilado al emitir.

Por eso, para un resultado **positivo** (`instantiated = true`) servir el valor guardado sin deducir deja la
sesión sin la especialización o sin el envoltorio. No basta "materializar sin volver a deducir": la deducción
es la que crea lo que la emisión necesita.

| Operación | Resultado positivo guardado | Resultado negativo (`instantiated = false`) | Marca que decide S10 |
|---|---|---|---|
| `deduceFunctionTemplateCall` (T069) | No evita materializar **ni** deducir | Bastaría: el consumidor solo lee `instantiated` y `diagnostics` y una deducción fallida no crea nada en la sesión. **Hoy no se guarda** (solo se graba si `instantiated`, `IndexedCppSession.cpp` en las cuatro operaciones) | Consultar y trazar; servir solo negativos (que habría que empezar a guardar); positivos siguen por Clang |
| `deduceFunctionTemplateCallWithExplicit` (T070) | Ídem | Ídem | Ídem |
| `deduceFunctionMacroCall` (T071) | No evita materializar ni deducir (falta el envoltorio) | Ídem, salvo macros con marca `site` (T058): nunca se sirven | Ídem, excluyendo `site` |
| `deduceFunctionMacroCallsBatch` (T072) | Ídem, por elemento | Ídem, por elemento | Ídem, por elemento; a Clang solo los que no se sirven |

Consecuencia escrita para S10: el texto de T069-T072 ("seguir materializando pero sin volver a deducir") **no
es seguro** para resultados positivos; esas tandas aplican la marca de esta tabla. Un acierto positivo solo
podría servirse si la sesión pudiera recrear la especialización o el envoltorio a partir de `clangUsr` sin
deducir, cosa que hoy no existe (H11).

## `.nscppinc` — constantes de macro objeto (T073)

- Mismo fichero y misma identidad que las instanciaciones (`kIncVersion = 3`, `configHash` + digest de
  dependencias del índice, T055).
- **Clave de cada entrada**: el nombre de la macro. El resultado de `evaluateObjectMacroConstant` depende de la
  definición de la macro y de lo que nombra, que salen de los headers (en la identidad del fichero); las macros
  sensibles a la ubicación o al momento devuelven "no es constante" (T058), que también se guarda.
- **Codec**: una imagen de índice (`CppHeaderIndexWriter::serialize` / `CppHeaderIndexReader::openFromBytes` +
  `readAllGlobals`), el mismo de los globales del `.nscppidx`; todos los campos de `CppGlobalDeclaration` hacen
  ida y vuelta. Si la sección no cuadra, queda vacía (nunca parcial).
- **Servir**: siempre, con o sin Clang vivo (`IndexedCppSession.cpp`, `evaluateObjectMacroConstant` y su lote).

## Rutas simbólicas (I3, T144)

Una ruta que entra en una clave o en una dependencia guardada se escribe relativa a un **prefijo con nombre**,
para que la misma caché valga en otra máquina con el SDK en otro sitio. La forma es
`<nombre>/resto/de/la/ruta`: el nombre entre ángulos, una barra, y el resto en barras normales, con la misma
normalización que `normalizePathForCppCacheKey` (en Windows, minúsculas).

| Prefijo | Ruta real en esta máquina | De dónde sale |
|---|---|---|
| `<vc>` | `a:/vc2026-runtime/toolsets/14.52.36815` | el padre del include de sistema que tiene `vcruntime.h` |
| `<winsdk>` | `a:/vc2026-runtime/windows-sdk/10.0.28000.0` | dos niveles arriba del include de sistema `ucrt` que tiene `corecrt.h` |
| `<clang>` | `c:/clang-llvm/lib/clang/23`, o `<prefijo de nsc>/lib/clang/23` (T138, T140) | `resourceDirectory` de la sesión |
| `<nsc>` | `a:/nsc-devel/win64/build-clang/afterburner-prefix` (instalación privada); `c:/native-sharp` (pública) | el padre de `bin` de `nsc.exe` |
| `<project>` | el directorio del `.nsproj` | el proyecto que abre la sesión |

Reglas:

- Gana el prefijo más largo que contiene la ruta: `<clang>` dentro de `<nsc>` se escribe `<clang>/...`.
- Una ruta que no está bajo ningún prefijo se queda absoluta y normalizada. Esa entrada sigue dependiendo de la
  máquina, y se ve.
- Al leer, `<nombre>` se reemplaza por la ruta real de la tabla **local**. Un nombre que la tabla local no
  tiene es un fallo de la entrada, nunca una coincidencia.
- La tabla se arma por sesión con lo que la sesión trae (`<vc>`, `<winsdk>`, `<clang>`). `<nsc>` y `<project>`
  los agrega quien los conoce. Cablearlos en cada llamador es un punto de la tanda 16.
- Implementación: `src\Interop\Cpp\CppPathTokens.h/.cpp` (T145, T146).

**Fase final (T184, vuelta 6):** el `configHash` agrega, después de las rutas simbólicas, el nombre y la ruta
real de cada prefijo de la sesión (`CppHeaderCacheKey.cpp`). Hecho (T181): con el sysroot copiado a otra ruta, la
entrada servía el índice (6 aciertos) y la compilación fallaba con `C/C++ record alias cannot yet be resolved
safely: 'FILE'`; la misma copia sin caché compila con salida 0. Inferencia: las dependencias son simbólicas
(T151), pero las ubicaciones de las declaraciones del índice y el `.pch` guardan las rutas absolutas del SDK con
que se hicieron, y la sesión mezcló las dos copias. Mientras no se cablee el sysroot canónico (T15x,
`CppCanonicalSysroot`), mover el SDK es otra clave (fallo limpio, reparseo). Mover el directorio de la caché sigue
siendo acierto: su ruta no entra en la clave.

## No verificado

- Que la validación interna de Clang rechace un `.pch` cuyos headers cambiaron y que entonces
  `fallbackFactory_->open` devuelva fallo (y no una sesión con diagnósticos de error): leído, no ejecutado.
- Que el bundle servido tras un acierto de `.cppdeps` lleve en su propia identidad el build id de nsc.
