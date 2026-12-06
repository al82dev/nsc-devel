# AFTERBURNER: plan de optimización de headers y compilación de interop C/C++ (nsc)

Repositorio: `A:\nsc-devel\Win64`, rama `interop-sdk-tandas`. Fecha: 2026-12-05.
Ejecutor: Claude (chat), único worker que modifica nsc mientras dure este plan.

## 0. Reglas del plan

- **Un cambio = un commit.** Cada paso cierra con sonda o medición antes/después, compilación e instalación de nsc y
  commit propio. Nunca dos pasos mezclados en un commit.
- **Sin cambios de comportamiento.** Mismos diagnósticos y mismos símbolos exportados. Si un paso cambia la salida,
  se documenta como cambio deliberado o se revierte.
- **Exclusividad.** Mientras dure el plan, ningún otro worker modifica `A:\nsc-devel`. Antes de cada `nsc` y de cada
  instalación: candado `Z:\temp\nsc-lock` y `Get-Process nsc` con ruta `C:\native-sharp`.
- **Temporales y logs** en `Z:\temp\nscperf\`, nunca en `%TEMP%`. TEMP y TMP apuntan a `Z:\temp` en cada script.
- **Medición con el mismo comando** antes y después de cada paso (sección 1). No se acepta un paso sin números.
- **Ejecutar binarios** de demos solo con autorización de Alberto. La verificación normal es compilar y enlazar.

## 1. Fase 0: línea base reproducible

Antes de tocar código, fijar los comandos y medir. Sin esto no se puede demostrar ninguna mejora.

| Banco | Comando (sin `-g`, salvo B2) | Qué mide |
|---|---|---|
| B1 | `ExampleBrowser.nsproj -O3 --time` (957 archivos) | Frontend completo, RAM pico, codegen |
| B2 | B1 con `-g` | Costo del modo monolítico con depuración completa |
| B3 | `VoronoiFractureDemo.nsproj -O3 --time`, en frío | Build completo de tamaño medio |
| B4 | B3 repetido sin cambios, en caliente | Caché de bundle y `.cppdeps` |
| B5 | Sonda mínima `ProbeEB` (`std::string`, `std::map`) | Closure de definiciones diferidas |

Datos de referencia que reportó el worker de nsc, a confirmar con los mismos comandos:
- ExampleBrowser: frontend 201 s, total unos 763 s, pico unos 5.4 GB.
- Los providers de funciones y globales C++ se ejecutan 3 veces: unos 100 s y más de 6 GB.
- VoronoiFractureDemo: en frío 75.9 s y 4.78 GB; en caliente 11.3 s.
- ProbeEB: 14,779 definiciones diferidas para 5 símbolos.

**Hecho comprobado en el código:** `-g` no es el valor por defecto de nsc. `CompilerInvocation.h` y
`CompilationProfileSettings.h` arrancan en `DebugInformationKind::None`, y `build_tutorials.py` no pasa `-g`.
`Full` solo se activa con `-g` o con el perfil `debug`. Por eso B2 se mide aparte, y en la Fase 0 hay que confirmar
con qué argumentos corrió la medición de 763 s.

Entregable de la Fase 0: `Z:\temp\nscperf\bench.cmd` y `baseline.md` con las cinco mediciones (tiempos por fase,
RAM pico, tamaño del `.exe` y número de objetos).

## 2. Fase 1: ganancias directas

### P1. Particionado con `-g` en O1-O3

- **Hecho:** `ProjectOopObjectGenerator.cpp:1845-1857` desactiva las particiones cuando `debugInformation == Full` y
  el nivel es mayor que O0 (`requiresWholeModuleDebugInlining`). El motivo documentado es no perder los ámbitos de
  inline en CodeView/PDB.
- **Acción:** nada en el compilador hasta ver B2. Si alguien compila O3 con `-g`, la recomendación operativa es
  `-gline-tables-only`, que sí particiona.
- **Decisión de Alberto, solo si B2 lo justifica:** particionar también con `-g` completo y aceptar ámbitos de inline
  incompletos entre unidades, o mantenerlo como está.

### P2. Validación de `.cppdeps` en corridas calientes

- **Dónde:** `Driver\PrecompiledModuleConfiguration.cpp` (material de la clave en la línea 460; verificación previa a
  Clang en las líneas 903-920, fase `precompiled-metadata.cppdeps-verify`).
- **Paso 1:** registrar en la traza la causa exacta del fallo de validación: qué entrada difiere (ruta, mtime, hash,
  orden, definiciones o identidad del compilador).
- **Paso 2:** corregir la clave o la comparación para que una entrada idéntica valide sin abrir sesiones Clang.
- **Aceptación:** B4 sin la fase `open-cpp-sessions`, de unos 11 s a menos de 2 s. Si cambia un header, la caché debe
  invalidarse (sonda: tocar el mtime y cambiar el contenido de un header del grupo).

### P3. Los providers de funciones y globales C++ se ejecutan 3 veces

- **Dónde:**
  - `Frontend\ProjectCompilationSnapshots.cpp:529` (`members.cpp-functions-provider`) y `:615` (globales);
  - `Frontend\ProjectCompilation.cpp:2511` (`method-bodies.rebuild-ns-functions` llama otra vez a
    `buildNamespaceFunctions` después de incorporar constructores y fábricas deducidas).
- **Paso 1:** confirmar con la traza qué dispara cada una de las 3 ejecuciones.
- **Paso 2:** memorizar el resultado del provider por sesión y conjunto demandado. En la reconstrucción, procesar
  solo el delta: las plantillas recién deducidas y lo que dependa de ellas. Es decir, una reconstrucción
  incremental en vez de volver a proyectar todo el inventario.
- **Aceptación:** en B1, el provider se ejecuta una vez con su delta, el frontend baja unos 60 s o más, y los
  diagnósticos son idénticos en ExampleBrowser y en los grupos A-J.

## 3. Fase 2: emisión C++ estructural

### P4. Índice de declaraciones por sesión (elimina las caminatas completas del TU)

- **Hecho:** `Interop\Cpp\ClangSession.cpp` recorre `getTranslationUnitDecl()->decls()` completo en al menos
  10 lugares (líneas 4375, 4411, 5933, 6244, 8082, 8149, 8181, 8233, 8253 y 8275). Además calcula la closure de
  definiciones diferidas en la línea 7911.
- **Acción:**
  - construir una sola vez por `ASTContext` un índice USR -> `Decl*`, nombre calificado -> decls y record ->
    métodos y miembros especiales;
  - reemplazar las caminatas por búsquedas;
  - calcular la closure con una lista de trabajo que parte de los símbolos pedidos y sigue solo las decls
    alcanzables (referencias en cuerpos, tipos de miembros, bases y vtables), no todo el TU.
- **Aceptación:** B5 baja de 14,779 definiciones diferidas a un número proporcional a lo usado. Los objetos
  enlazan sin símbolos faltantes en B3 y en las sondas `x3`, `x3c`, `dc1` y `tr1`.

### P5. Un objeto por sesión para el ciclo de vida implícito

- **Dónde:** `emitCppImplicitLifetimeObjects` (`Driver\DriverArtifactGeneration.cpp:689`). Hoy produce un módulo
  LLVM, un `.obj` y un `offerVagueLinkageDefinitions` por cada constructor o destructor implícito.
- **Acción:** agrupar por sesión en un módulo (como `emitCppInlineBitcodeChunks`), con una sola oferta de
  definiciones vague-linkage por módulo.
- **Aceptación:** en B3, menos objetos `cpp-implicit-lifetime` y menos tiempo; la tabla de símbolos del `.exe` es
  equivalente.

### P6. Thunks, adaptadores y wrappers de macros sobre el PCH

- **Dónde:** `emitCppMemberThunkImpl` (alrededor de las líneas 5212-5513), `emitCppInterfaceAdapterModuleLocked`
  (alrededor de la línea 6219) y los wrappers de macros (alrededor de la línea 8060). Hoy cada emisión concatena
  `source_` con los snippets y reparsea todo con `runClangSessionAction`.
- **Acción:** compilar los snippets con el PCH de la sesión (`IndexedCppSession` ya genera `.pch`), en un lote por
  sesión. La bisección queda como respaldo, contada en la telemetría.
- **Aceptación:** en B1 y B3, cero reparseos completos del grupo de headers por snippet, y el contador de
  bisecciones reportado.

### P7. Helpers `linkonce_odr` duplicados entre bloques

- **Dónde:** el corte cada 192 símbolos (`ClangSession.cpp:5157` y `:7522`) y `internalizeAndPruneBeforeOptimization`
  (`LLVM\LlvmOptimizer.cpp`, que ya preserva COMDAT en algunos casos de alias, líneas 423-456).
- **Paso 1:** medir la duplicación real en el `.exe` de B3 (símbolos repetidos y tamaño).
- **Paso 2:** si es significativa, mantener `linkonce_odr` con COMDAT en lugar de internalizar los helpers no
  preservados, para que el enlazador los deduplique.
- **Aceptación:** `.exe` más chico o igual, sin cambios de comportamiento, y el mismo tiempo de O3 o menos.

## 4. Fase 3: RAM entre sesiones (solo si la Fase 2 no basta)

### P8. PCH base compartido

- **Problema:** STL de MSVC, CRT y Windows se cargan y proyectan en cada sesión de un proyecto con varios grupos
  de headers (Bullet, SDL3, tinyxml2...).
- **Acción:** un PCH base por proyecto con los headers comunes, sobre el que se apilan los grupos, y reconciliación
  de identidades por USR.
- **Aceptación:** el pico de RAM de B1 baja de forma medible, con los mismos diagnósticos.
- Es el paso más grande y riesgoso; se decide con los números de la Fase 2.

## 5. Verificación en cada paso

1. Compilar nsc (`cmake --build build-clang --target nsc`) sin advertencias (`NSC_WARNINGS_AS_ERRORS=ON`).
2. Instalar en `C:\native-sharp` con el candado tomado, y copiar a `X:\native-sharp` si Alberto lo pide.
3. Correr el banco del paso y anotar antes y después en `Z:\temp\nscperf\resultados.md`.
4. Regresión mínima:
   - chequeo semántico de los grupos A-J de Bullet (mismo resultado que antes del paso);
   - build O3 de VoronoiFractureDemo y SimpleOpenGL3 con `EXIT_CODE=0`;
   - sondas de interop existentes en `Z:\temp\b3port\probe` que apliquen.
5. Commit con el formato del repositorio, el hash anotado y un resumen de números en el cuerpo del commit.

## 6. Orden

Fase 0 → P2 → P3 → P1 (según B2) → P4 → P5 → P6 → P7 → P8 (solo con datos).

P2 y P3 van primero porque son localizados y benefician cada build. P4 va antes que P5 y P6 porque el índice
abarata ambos.

## 7. Riesgos

- **P3 y P4 tocan el núcleo del interop.** Un error ahí puede ocultar símbolos o cambiar la resolución de
  sobrecargas. Mitigación: comparar diagnósticos y tablas de símbolos antes y después en todos los bancos.
- **P6 con PCH** puede fallar si el snippet necesita definiciones que el PCH no tiene. La bisección actual queda
  como respaldo.
- **Trabajo concurrente en nsc** produce conflictos y mediciones falsas. Por eso la regla de exclusividad.
