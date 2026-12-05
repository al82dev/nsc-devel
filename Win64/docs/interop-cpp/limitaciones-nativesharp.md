# Limitaciones de NativeSharp encontradas en Platformer2D

## Métodos genéricos llamados mediante una interfaz

- **Producto afectado:** `X:\NativeSharp-Games-DX\Platformer2D`.
- **Compilador observado:** `nsc`, build hash `0017db889ab10421`, compilación O3.
- **Síntoma:** la compilación rechazó las llamadas `storage.SaveSettings(settings)` y
  `storage.LoadSettings<T>()` cuando `storage` tenía tipo `ISettingsStorage` y los métodos de la
  interfaz eran genéricos. El diagnóstico fue `has no visible Stage 44 generic method template`.
- **Efecto:** no pudo completarse la compilación del juego con esa representación de la interfaz.
- **Adaptación en el juego:** `ISettingsStorage` intercambia texto JSON mediante métodos no genéricos;
  `SettingsManager<T>` serializa y deserializa el tipo solicitado. La interfaz cambió; el código mantiene
  la intención de usar el mismo almacenamiento para configuración y puntuaciones. La equivalencia funcional
  todavía no está verificada.
- **Referencia consultada:** `A:\nsc-devel\Win64\src\Frontend\Generics\TemplateCollector.cpp:286`
  propaga el propietario a clases y estructuras, pero no a interfaces. Esa observación no demuestra la
  causa del diagnóstico ni que modificar el registro de plantillas bastaría para implementar esta capacidad.
- **Consideración de diseño indicada por el usuario:** NativeSharp no tiene GC ni un runtime tipo CLR;
  cada instanciación genérica tiene su propio layout, tamaño y destructores RAII. El despacho genérico
  dinámico sobre un valor de interfaz requeriría un modelo adicional que no se debe suponer existente ni
  introducir para este port. La alternativa de despacho estático sobre un parámetro restringido es una
  posible decisión de lenguaje, no una capacidad cuya disponibilidad se haya comprobado en este caso.
- **Diagnóstico por considerar:** rechazar explícitamente la declaración de métodos genéricos en
  interfaces y métodos virtuales o abstractos genéricos, o bien admitirlos solo para despacho estático y
  rechazar explícitamente la invocación polimórfica. El mensaje debe explicar la regla sin presentar
  `Stage 44` como única explicación. Son opciones propuestas, no modificaciones del compilador ni una
  afirmación de que una de ellas ya sea el contrato vigente.
- **Estado:** con la adaptación, la siguiente compilación ya no mostró el diagnóstico genérico y avanzó
  hasta la resolución de `ArgumentNullException` en `SettingsJson.ns`. Se corrigió el namespace de ese
  tipo y se inició otra compilación O3; el resultado final y el comportamiento siguen pendientes.
- **Restricción:** `A:\nsc-devel` se consultó exclusivamente como referencia y no se modificó.

## Declaraciones C repetidas al importar cabeceras en C y C++

- **Producto afectado:** `X:\NativeSharp-Games-DX\Platformer2D`, compilación O3 con `nsc` build
  `0017db889ab10421`.
- **Diagnóstico observado:** `conflicting C enum declarations: CWMO_FLAGS`.
- **Contexto:** el proyecto importaba `Windows.h` en una referencia C y nuevamente junto con `ShlObj.h`
  en una referencia C++. `CWMO_FLAGS` está declarado en `combaseapi.h`, incluido por esas cabeceras.
- **Referencia consultada:** `A:\nsc-devel\Win64\src\Interop\Cpp\CppSemanticInventory.cpp:1385`
  marca como conflicto declaraciones que comparten clave pero difieren en identidad o estructura. La
  duplicación entre ambas referencias es una hipótesis para este diagnóstico, no una causa confirmada.
- **Cambio en el juego:** se agruparon las cabeceras y las bibliotecas `shell32` y `kernel32` en la
  referencia C++ ya existente, utilizando el elemento `<Library Path="..." />` que admite el cargador
  de proyectos. No se modificaron cabeceras, SDK ni compilador.
- **Estado:** cambio escrito; compilación O3 pendiente de resultado.

## Escalabilidad del frontend con interoperabilidad C/C++ y headers extensos

- **Alcance:** general para cualquier proyecto NativeSharp que importe headers C/C++ extensos (`CppLibraryReference`) y/o tenga un número alto de archivos `.ns` en un mismo `.nsproj` (ej. motores gráficos, física, SDKs nativos como DirectX/Vulkan/OpenCV/Bullet3).
- **Compilador observado:** `nsc`, build hash `0017db889ab10421`, `--emit-project-oop-exe -O3 --progress --time`.
- **Caso medido:** `Z:\nsc-tutorials\Bullet3-Samples\039_ExampleBrowser\ExampleBrowser.nsproj` (957 `.ns` + headers C++ de Bullet3, SDL3, ImGui, GLEW y OpenCL).
- **Síntoma:** el frontend tardó **2,647.7 s (~44 min 08 s)** antes de llegar a HIR/MIR/LLVM/enlace:
  - `precompiled-metadata`: `30.32 s`
  - `syntax-parse`: `136.33 s` (`2 min 16 s`)
  - `names`: `339.56 s` (`5 min 40 s`)
  - `members`: `244.75 s` (`4 min 05 s`)
  - `method-bodies`: `1,878.84 s` (`31 min 19 s`)
  - `virtual-dispatch`: `0.012 s`
  - En el propio `--time`, las 6 oleadas paralelas reportadas (`method-bodies-wave-*-analysis` / `wait` / `merge`) sumaron apenas **~4 s**; más del **99.8%** de `method-bodies` (~1,875 s) corrió fuera de esas oleadas (trabajo secuencial en un solo hilo; además `--print-job-policy` reporta `scheduler: project-references`, por lo que un `.nsproj` grande no escala con el número de núcleos).
- **Efecto:** los tiempos de iteración en proyectos con interop C/C++ pesada se vuelven de decenas de minutos por compilación, independientemente de cuán pequeño sea el cambio o el error final.
- **Dirección de optimización general en `nsc`:**
  - Cachear/precompilar la importación de headers C/C++ (`__nsc_header_group.h` / AST de Clang / índice de símbolos importados) entre compilaciones cuando los headers no cambian.
  - Paralelizar `names`, `members` y el grueso de `method-bodies` dentro de un mismo `.nsproj` (no solo entre `ProjectReference`), y perfilar la parte secuencial que concentra el 99.8% de `method-bodies`.
  - Habilitar compilación incremental por archivo/símbolo para no reanalizar todo el proyecto tras editar pocos `.ns`.
- **Estado:** medido con `--time`; pendiente de perfilado interno en `nsc`.

## Consumo elevado de memoria al importar múltiples headers C/C++ y compilar con `-O3`

- **Alcance:** general para cualquier proyecto NativeSharp que declare múltiples `CppLibraryReference` / headers C/C++ grandes (especialmente cuando varios targets comparten una lista amplia de headers o se compila en `-O3`).
- **Compilador observado:** `nsc`, build hash `0017db889ab10421`, compilación `-O3`.
- **Casos medidos:**
  - `Z:\nsc-tutorials\Bullet3-Samples\037_SharedMemory\tcp\SharedMemoryTcpServer.nsproj` (target de consola que arrastraba headers C++ de Bullet + headers GUI no usados): escaló hasta **~67.7 GB de RAM** en `-O3` y tuvo que terminarse manualmente.
  - `Z:\nsc-tutorials\Bullet3-Samples\039_ExampleBrowser\ExampleBrowser.nsproj`: `peak_working_set_bytes` saltó de **672 MB** (`syntax-lex`) a **6.45 GB** durante `syntax-parse` y llegó a **8.25 GB** en `method-bodies` (aún antes de LLVM/codegen).
- **Efecto:** el consumo de RAM crece drásticamente con el tamaño agregado de los headers C/C++ importados, dificultando builds paralelos y pudiendo agotar memoria en `-O3` incluso en targets pequeños si incluyen headers sin usar.
- **Dirección de optimización general en `nsc`:**
  - Importar declaraciones C/C++ bajo demanda (lazy) o podar símbolos/inline C++ no referenciados antes de bajarlos a HIR/MIR/LLVM y optimizar en `-O3`.
  - Reducir la huella en memoria del AST / bridging de Clang durante `syntax-parse` y liberar estructuras temporales del puente C++ al terminar cada fase.
- **Adaptación temporal:** podar `CppLibraryReference` y headers C/C++ no utilizados por target y limitar concurrencia de builds paralelos.
- **Estado:** observado en corridas reales; pendiente de medición interna de asignaciones en `syntax-parse` y `-O3`.

## Diagnósticos con terminología interna del compilador en reglas del lenguaje

- **Alcance:** general para todo el frontend de `nsc` en restricciones intencionales del lenguaje (especialmente genéricos, herencia/despacho virtual y ownership sin GC).
- **Compilador observado:** `nsc`, build hash `0017db889ab10421`.
- **Casos observados:**
  - `has no visible Stage 44 generic method template` al invocar un método genérico en una interfaz (`Platformer2D`), en vez de rechazar métodos genéricos en `interface` / `virtual` desde la declaración por incompatibilidad con vtable fija sin GC.
  - `virtual method hides an inherited non-virtual signature; explicit new-slot hiding is outside Macro A` (`038_RobotSimulator\b3RobotSimulatorClientAPI.ns:107`), exponiendo `Macro A` en el mensaje.
- **Efecto:** dificulta distinguir entre un bug del compilador y una regla deliberada del lenguaje, y no guía directamente hacia la solución idiomática.
- **Dirección de mejora general en `nsc`:** validar reglas de diseño en la declaración y emitir diagnósticos orientados al usuario (sin exponer nombres de fases/macros internas como `Stage 44` o `Macro A`) indicando la restricción y la alternativa válida.
- **Estado:** documentado; mejora deseable en diagnósticos del frontend de `nsc`.

## Propuesta de arquitectura: caché de headers del SDK, carga *lazy* y precompilación selectiva

Esta propuesta resume una ruta de optimización general para interoperabilidad C/C++ en `nsc` (independiente de un SDK específico):

1. **Deduplicación de nombres C++ en `syntax-parse` (impacto inmediato en RAM y tiempo):**
   - En `A:\nsc-devel\Win64\src\Frontend\ProjectCompilation.cpp:1207-1256` (`prepareCppScopedParserNames`), evitar construir una copia completa de `parser::ScopedKnownTypeNames` por cada archivo `.ns`.
   - Compartir un `std::shared_ptr<const parser::ScopedKnownTypeNames>` por clave `(projectOrdinal, namespaces + directivas using canónicas)` —o separar un índice base inmutable por proyecto más un delta pequeño de aliases por archivo.
2. **Separación y perfilado de símbolos C++ importados en `method-bodies`:**
   - Instrumentar con `ProjectPhaseTimer` los bloques secuenciales de `A:\nsc-devel\Win64\src\Frontend\Bodies\MethodBodyBuildCoordinator.cpp:925-1019` (`initialize*`, `worklist`, `analyzeFieldInitializers`, `POST-ANALYSIS`, `finalizeEscapeSummaries`, `finalizeClassReceiverEffects`) para aislar el cuello de botella fuera de las oleadas paralelas.
   - Mantener listas densas de callables/campos con cuerpo NativeSharp para que los pases de punto fijo no barran decenas de miles de declaraciones C++ importadas sin cuerpo.
3. **Caché binaria de headers por librería en el SDK (`sdk/cache/`) + caché incremental por proyecto:**
   - Pre-parsear cada librería del SDK una sola vez y almacenar una tabla binaria indexada (formato hermano de `.nsmeta`, mapeable con `mmap`) con nombres de tipos/enums/typedefs/funciones/constantes, layouts (`size`, `align`, offsets), USRs de Clang y firmas ABI.
   - Indexar cada tabla por `(librería + triple + estándar C/C++ + hash de macros/flags)` para manejar variantes de preprocesador (`UNICODE`, `BT_USE_DOUBLE_PRECISION`, etc.).
   - Al compilar un `.nsproj`, abrir únicamente las tablas de las librerías referenciadas y actualizar incrementalmente la caché local del proyecto (`obj/nativesharp/cpp-cache/`) cuando se agreguen nuevas librerías o macros distintas.
   - **Carga *lazy* bajo demanda (clave para que la tabla reduzca tiempo y RAM):** exponer solo el índice ligero compartido de nombres en `syntax-parse`, y materializar en `names`, `members`, `method-bodies` y HIR/MIR/LLVM únicamente los símbolos C/C++ realmente referenciados desde `.ns` y su clausura de tipos (patrón análogo a `NSC-LIMIT-018`).
   - **Templates de C++:** resolver el caso no-template e instanciaciones conocidas directo desde la tabla sin abrir Clang; invocar Clang usando un PCH precompilado del SDK solo cuando un `.ns` demande una nueva instanciación template, guardando el resultado en la caché incremental del proyecto.
4. **Precompilación selectiva a `.lib`/`.dll` en el instalador del SDK (vcpkg/CMake):**
   - Compilar una sola vez a `.lib`/`.dll` las librerías con implementación real o single-header (ImGui, `stb_*`, loaders, utilidades y solvers pesados como descomposiciones de Eigen o funciones no triviales e instanciaciones explícitas comunes de GLM), dejando encabezados mínimos solo con declaraciones.
   - Conservar `inline` (o usar `.lib` estática con ThinLTO) en operadores matemáticos diminutos (`vec3`/`mat4`/`btVector3`, `dot`, aritmética básica) para no perder inlining ni vectorización SIMD en `-O3`.
