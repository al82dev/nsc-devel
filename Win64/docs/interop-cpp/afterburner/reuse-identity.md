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

## No verificado

- Que la validación interna de Clang rechace un `.pch` cuyos headers cambiaron y que entonces
  `fallbackFactory_->open` devuelva fallo (y no una sesión con diagnósticos de error): leído, no ejecutado.
- Que el bundle servido tras un acierto de `.cppdeps` lleve en su propia identidad el build id de nsc.
