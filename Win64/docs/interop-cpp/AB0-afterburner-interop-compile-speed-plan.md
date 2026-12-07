# AB0 — AFTERBURNER: plan final de desarrollo del interop C/C++ de nsc (velocidad y RAM) + I2 (NSLink)

Repositorio: `A:\nsc-devel\Win64`, rama `interop-sdk-tandas`. Revisión del 2026-12-05, hecha leyendo el código en
disco. Este documento reemplaza todas las versiones anteriores de AB0. Lo ejecuta el Claude CLI, tanda por tanda,
desde la T001 hasta la T232, sin saltarse ninguna.

**Protocolo, en una línea:** se implementa una tanda, se valida de forma estática, se compila nsc, y si hay
errores se regresa y se corrigen todos hasta que compile limpio; entonces y solo entonces sigue la siguiente.
**Durante las tandas no se mide ni se prueba nada.** La tanda 16 (T158 a T188) fue la unica fase de
medicion y ya se cerro; las tandas 17 a 24 son solo codigo.

Contenido:

1. Reglas de ejecución para el CLI.
2. Hechos comprobados en el código (H1 a H12).
3. Cotejo de lo que hizo Antigravity (T01-T17 y arreglos posteriores).
4. Diseño de cada corrección (S0 a S12, I2).
5. Las decisiones que quedan, que se resuelven leyendo código.
6. La fase final.
7. Lista plana de tandas indivisibles (T001 a T232).
8. Qué significa "terminado".

Tres investigaciones completas viven aparte y este plan recoge su resultado. No tienen listas de tandas propias:
las tandas están todas aquí.

- `docs\interop-cpp\I4-auditoria-de-consumo-de-la-cache.md` — por qué lo que ya se guarda no se reutiliza.
- `docs\interop-cpp\I2-nslink-en-lugar-de-lld.md` — qué le falta a NSLink para enlazar en lugar de lld-link.
- `docs\interop-cpp\I3-sdk-portable-cache-semantica.md` — SDK portable con caché semántica preparada, sin
  instalar Clang.

La lista de tandas también vive suelta, sin las secciones de análisis, en
`docs\interop-cpp\AB0-TANDAS-indivisibles.md`, para que el CLI la lea de corrido.
---

## 1. Reglas de ejecución para el CLI

### 1.1 El ciclo de una tanda

**Un ítem es una sola acción. Una tanda es un grupo de ítems, y nsc se compila al cerrar la tanda, no en cada
ítem.** Las 16 tandas y sus ítems están en la tabla de 1.2.

Por cada ítem de la tanda, en orden:

1. Leer el ítem y el diseño que lo respalda (secciones 2 y 4 de este documento).
2. Implementarlo completo.
3. Validarlo de forma estática: releer lo escrito, comprobar los renglones que el ítem nombra, revisar firmas,
   includes y CMake.
4. Registrarlo en `afterburner\AB0-results.md`: número, fecha y hora, acción, evidencia (archivo:renglón),
   resultado y qué quedó sin verificar.
5. Agregar su identificador, uno por renglón, a `afterburner\state\done.txt`.

Al terminar el último ítem de la tanda:

6. Compilar nsc en Release O3 con `afterburner\scripts\ab-build-nsc.ps1`, tomando el candado.
7. **Si hay errores: regresar a los ítems de esta tanda, corregirlos todos, y volver a compilar.** Se repite
   hasta que compile limpio. No se pasa a la tanda siguiente con errores, ni con advertencias nuevas que la
   tanda haya introducido.
8. Anotar en `AB0-results.md` el cierre de la tanda, con la ruta del log de compilación.
9. Commit con el número de tanda y el rango de ítems en el mensaje.

Una tanda sin los pasos 6 y 8 no está cerrada. Los ítems se registran uno por uno; la compilación es una sola
por tanda.

**Una decisión de diseño que el plan no da no es motivo para detenerse.** Se escriben las opciones en
`AB0-results.md`, se toma la que sea acotada y no cambie lo que el compilador produce, y si la única salida
cambiaría la salida observable, se implementa la parte de registro o instrumentación y la parte riesgosa queda
escrita como punto de la fase final, nombrando el archivo y la función. El CLI solo se detiene cuando falta un
dato real que nadie puede inventar.

### 1.2 Las 24 tandas


| Tanda | Ítems | Qué es |
|---|---|---|
| 1 | T001-T008 | Preparación |
| 2 | T009-T025 | Contadores de `--time` (S0) |
| 3 | T026-T034 | Trazas de `.cppdeps` |
| 4 | T035-T040 | S1, sesiones indexadas con captura |
| 5 | T041-T043 | S2, corrección de `.cppdeps` |
| 6 | T044-T052 | Auditoría instrumentada |
| 7 | T053-T068 | Gates de reutilización |
| 8 | T069-T073 | S10, consultar la caché incremental |
| 9 | T074-T079 | S5, ciclo de vida implícito |
| 10 | T080-T090 | S3, rondas de deducción |
| 11 | T091-T102 | S4, oferta de definiciones diferidas |
| 12 | T103-T112 | S6, snippets sobre el `.pch` |
| 13 | T113 | S7, `linkonce_odr` duplicados |
| 14 | T114-T136 | I2, NSLink como enlazador |
| 15 | T137-T157 | I3, SDK portable y caché preparada |
| 16 | T158-T188 | Fase final |
| 17 | T189-T196 | Comparar registros sin materializar Clang |
| 18 | T197-T203 | `cpp-inline-objects` |
| 19 | T204-T208 | Providers |
| 20 | T209-T214 | S8, PCH base compartido |
| 21 | T215-T219 | Lo profundo de S3 |
| 22 | T220-T224 | NSLink |
| 23 | T225-T229 | Portabilidad del sysroot |
| 24 | T230-T232 | Deudas y limpieza |

### 1.3 Durante las tandas no se mide ni se prueba

Esto es deliberado y no se negocia:

- **Nada de bancos, mediciones, líneas base ni corridas de proyectos.** Ni tiempos, ni RAM, ni copias de
  proyectos para medir.
- **Nada de baterías de pruebas, suites, `ctest` ni mini sets de validación.** Ni el chequeo semántico de
  Bullet, ni las sondas, ni comparaciones de diagnósticos tanda por tanda.
- **Nada de ejecutar demos** ni ningún `.exe` que no sea lo que la propia tanda construyó.
- Lo único que se ejecuta al cerrar una tanda es la compilación de nsc.

La instrumentación que varias tandas agregan (contadores de `--time`, trazas, `--dump-cpp-index`) es código: se
implementa durante las tandas y **se lee en la fase final**, no antes.

### 1.4 La fase final

Cuando **todas** las tandas estén cerradas, y solo entonces, se corre la fase final completa (sección 6). Si algo
falla ahí, se resuelve de a una causa por vuelta: se diagnostica, se corrige, se compila, y se vuelve a correr
**solo lo que falló**, no todo.

### 1.5 Reglas que valen siempre

1. Candado: antes de cada `cmake --build`, cada `cmake --install` y cada `nsc`, tomar `Z:\temp\nsc-lock` con
   `afterburner\scripts\ab-lock.ps1`; al terminar, soltarlo con `ab-unlock.ps1`. Un solo `nsc` a la vez.
2. TEMP y TMP de todos los procesos: `Z:\temp\afterburner`. Nunca `C:\WINDOWS\TEMP` ni `%TEMP%`.
3. Todo lo que produce el plan vive en `A:\nsc-devel\Win64\docs\interop-cpp\afterburner\`. El prefijo de
   instalación privado vive en `A:\nsc-devel\Win64\build-clang\afterburner-prefix`. Nada en `Z:\temp` salvo
   TEMP/TMP.
4. No tocar: los originales de los tutoriales, `X:\sdk`, `X:\NativeSharp-Games-DX`, `C:\native-sharp` (hasta la
   tanda final autorizada), `A:\nativesharp-exec-mcp`, ni ningún fichero que la tanda no nombre.
5. Borrar o mover algo en disco: prohibido. Decir exactamente qué y esperar confirmación de Alberto.
6. El disco es la única fuente de verdad: leer el fichero del disco justo antes de escribirlo y verificar contra
   lo que quedó escrito, nunca contra git, un commit o un diff.
7. Separar siempre hechos comprobados, inferencias y no verificado. No afirmar que algo compila, pasa o está
   completo si no ocurrió.
8. Si una tanda no se puede hacer por falta de información real: DETENERSE, registrar lo encontrado y reportar.
   No adivinar ni rellenar huecos.
9. Estilo del código nuevo: comentarios y código en inglés, líneas de máximo 120 columnas, una clase por
   archivo, Allman al abrir funciones, código legible sin lambdas encadenadas ni varios `if` en una línea. No
   quitar comentarios existentes. Los mensajes a Alberto, en español.
10. No cambiar variables, configuraciones ni opciones que la tanda no pida.

### 1.6 Los cuatro gates de reutilización

Valen para toda tanda que haga que una caché se lea o se escriba:

11. **Identidad antes de reutilizar.** Antes de reutilizar una entrada hay que dejar escrito, con el renglón del
    código, que su identidad incluye todo el contexto que puede cambiar su resultado. Para macros eso incluye el
    estado de preprocesado y el lugar de invocación, con `__FILE__` y `__LINE__`. Si no se puede demostrar, la
    entrada no se reutiliza.
12. **Un acierto tiene que servir para todo.** Una especialización recuperada debe permitir completar el análisis
    semántico **y** la emisión de las definiciones y símbolos que hagan falta. Si la entrada es incompatible,
    incompleta o no se puede reconstruir con seguridad, se usa el camino normal de Clang y se conservan sus
    diagnósticos. Recuperar un nombre o una clave no es un acierto.
13. **Nada de entradas a medias.** Ninguna caché publica una entrada parcial, y dos procesos no corrompen la
    misma entrada: temporal con PID y ordinal, y renombre. Una entrada con magia, versión, tamaño o hash que no
    cuadren se rechaza sin romper nada.
14. **Lo no verificado se escribe.** Cada tanda deja en su registro qué comportamiento quedó sin comprobar,
    porque durante las tandas no se prueba nada. Compilar no demuestra equivalencia semántica.

### 1.7 Autorizaciones que Alberto da al aprobar este plan (y solo estas)

- Crear y escribir dentro de `afterburner\` y de `build-clang\afterburner-prefix\`.
- Compilar nsc e instalarlo en ese prefijo privado.
- En la fase final (T158 a T188): compilar y enlazar los proyectos de referencia, el chequeo semántico, la
  suite, las siete sondas, y las sondas propias del plan (CrtInit, integridad de caché, invalidación y caché
  del SDK).
- No se autoriza borrar nada, ni instalar en `C:\native-sharp`, ni correr los demos de Bullet: eso lo pide la
  última tanda.
---

## 2. Hechos comprobados en el código

Todas las rutas son relativas a `A:\nsc-devel\Win64\src` salvo que digan otra cosa.

### H1. La caché de headers (`.nscppidx` + `.pch`) no se usa en un build normal

- `Interop\Cpp\CppCachedSessionFactory.cpp:94-101`, `CppCachedSessionFactory::open`:
  `if (options.macroExpansionOnly || options.capturePreprocessingFingerprint) return underlying_->open(...)`.
  Con captura activa no se busca ni se publica nada en la caché.
- `Driver\PrecompiledModuleConfiguration.cpp:650` (`captureCppInputs = artifactCache && enabled()`) y `:669`
  (`environment.capturePreprocessingFingerprint = captureCppInputs`). La caché de artefactos está activa por
  defecto (`--no-artifact-cache` la apaga, `Driver\CompilerOptionParser.cpp:413`).
- **Consecuencia:** en todo build normal cada sesión C/C++ parsea con Clang todos sus headers (STL, CRT, Windows,
  SDK), y lo que construyeron T14/T15 queda inerte.
- Lo que ya existe y sirve para arreglarlo:
  - camino de acierto (`CppCachedSessionFactory.cpp:115-150`): `reader.open`, `verifyDependenciesFresh`, uso del
    `.pch` si existe, creación de `IndexedCppSession`;
  - camino de fallo (`:155-170`): `underlying_->open` y `publishSessionCacheEntry` (`:48`);
  - `Interop\Cpp\IndexedCppSession.cpp:288` `sourceFileContentsSnapshot()` devuelve `reader_.readDependencies()`;
    `:296` `preprocessingFingerprint()` devuelve `metadata_.preprocessingFingerprint`;
  - `Interop\Cpp\CppHeaderIndexWriter.cpp:1330` y `:1426-1431` guardan huella y dependencias solo si la sesión
    que escribe las tiene;
  - `Interop\Cpp\CppHeaderCacheKey.cpp:101-103` normaliza `capture=false` en la clave: la entrada con y sin
    captura es la misma;
  - `Driver\CompilerSession.cpp:193-213`: `localCacheDir = <proyecto>\obj\nativesharp\cpp-cache` solo cuando
    `arguments[1]` es un `.nsproj`; la caché se apaga con `--no-cpp-header-cache` o `--build-cpp-cache`.
- **Riesgo del arreglo:** una entrada escrita sin captura no tiene huella ni dependencias. Si se sirve a un build
  con captura, `.cppdeps` queda incompleto (`depsComplete = false`, H2) y se pierde la caché de bundle.

### H2. La verificación de `.cppdeps` falla sin decir por qué

- `Driver\PrecompiledModuleConfiguration.cpp:489-600`, `tryResolveCachedCppInputs`: al menos 8 salidas
  `return false` sin motivo (clave vacía; `loadCppDeps` sin entrada; distinto número de registros; dueño, índice
  o identidad de opciones distintos; lista de fuentes vacía; tamaño o hash contradictorios para la misma ruta;
  archivo inexistente; digest distinto).
- `:707-787`: la captura no escribe el sidecar si una sola sesión no entrega huella o fuentes (`depsComplete`).
- `:903-920`: la verificación corre antes de abrir Clang (subfase `precompiled-metadata.cppdeps-verify`).
- `:1152-1185`: `publishCompilationBundle` y `storeCppDeps`.
- El commit `3aaa10b36` (10:42) agregó el manejo de búfer virtual (`CppBufferInput`) y de headers remapeados
  (`diskSize`/`diskSha256Hex`). **No verificado:** si eso ya arregla la falla en caliente.

### H3. Las rondas de deducción de plantillas lo rehacen todo

- `Frontend\ProjectCompilation.cpp:2466-2516`: hasta `kCppTemplateDeductionRounds = 8`
  (`Frontend\ProjectCompilation.h:451`) mientras queden llamadas por deducir:
  1. `deduceCppTemplateCalls` (`:2019`, subfase `method-bodies.deduce-cpp-calls`);
  2. `incorporateDeducedCppConstructors` (`:2386`);
  3. `buildNamespaceFunctions` (`:1780`), que llama `buildNamespaceFunctionModel`
     (`Frontend\ProjectCompilationSnapshots.cpp:376`): modelo nuevo en cada llamada, observador
     (`members.ns-observer`), `effectiveDemands`, providers de funciones (`:529`) y globales (`:615`) sobre
     **todas** las demandas;
  4. `analyzeBodies()` sobre **todos** los cuerpos.
- `deduceCppTemplateCalls` (`:2034-2058`, T06-01) reconstruye en cada ronda el índice de sesiones, macros y
  plantillas, con un `std::filesystem::equivalent` por cada par (grupo, proyecto).
- Medición previa (ExampleBrowser): 2 rondas = 3 ejecuciones de providers y 3 análisis completos de cuerpos.
- **Inferencia, no verificada:** el crecimiento de RAM (2.95 a 9.06 GB) viene de la Sema de cada sesión:
  instanciaciones que se quedan en el `ASTContext`, más los modelos reconstruidos.

### H4. Cada módulo emitido recorre el TU completo y ofrece todas las definiciones diferidas

- `Interop\Cpp\ClangSession.cpp:2050-2110`, `offerVagueLinkageDefinitions`: recorre recursivamente
  `getTranslationUnitDecl()` (namespaces, records, especializaciones de clases y de funciones, hasta profundidad
  64) y entrega al `CodeGenerator` cada definición inline, interna o instanciada (`HandleTopLevelDecl` una por
  una). No guarda nada entre llamadas.
- Llamadores: `:5118` (IR de ciclo de vida implícito), `:5962` (thunks), `:6264` (adaptadores), `:8096` (macros).
- Recorridos equivalentes del TU: `:4375, 4411, 5933, 6244, 7884-7911, 8082, 8149, 8181, 8233, 8253, 8275`.
- Medición previa: para 5 símbolos de `std::string`/`std::map` se ofrecieron 14,779 definiciones.
- **Por qué existe:** el `CodeGenerator` se conecta después del parseo; Clang solo emite una definición diferida
  si se la ofrecieron antes de `HandleTranslationUnit`. Ofrecer todo imita un parseo normal.

### H5. Un módulo y un objeto por cada constructor o destructor implícito

- `LLVM\CppLifetimeObjectEmitter.cpp:81-103`, `emitCppImplicitLifetimeObject`: por solicitud, llama
  `session.emitImplicitLifetimeIR`, parsea el IR como texto, crea un `TargetMachine` y emite un `.obj`.
- `:105-160`, `emitCppImplicitLifetimeObjects`: validación de destinos en O(n²), con `weakly_canonical`,
  `CompareStringOrdinal` y `std::filesystem::equivalent` por cada par.
- `ClangSession.cpp:5055-5125`, `emitImplicitLifetimeIR`: crea un `CodeGenerator` por solicitud y, desde el
  commit `10fb7e800` (16:57), llama `offerVagueLinkageDefinitions` (`:5118`). **Cada objeto de ciclo de vida
  paga ahora un recorrido completo del TU (H4).**
- Llamador único: `Driver\DriverArtifactGeneration.cpp:670-695`, `appendCppImplicitLifetimeObjects`, con
  `bundle.appendGeneratedObjects(plan.size(), ...)`: un archivo por solicitud.

### H6. Cada snippet reparsea el grupo de headers completo

- Unos 12 sitios arman `source_ + snippet` y llaman `runClangSessionAction` desde cero:
  `ClangSession.cpp:5923, 6227, 8061, 8218, 8480, 8565, 8618, 8652, 8875, 9649, 9783, 9868`.
- `Interop\Cpp\ClangInvocationBuilder.cpp:36-39` ya sabe agregar `-include-pch <ruta>` cuando
  `options.precompiledHeaderPath` está puesto.
- `Interop\Cpp\ClangSessionAction.cpp:330-372` ya sabe construir un `.pch` (copia de opciones sin PCH, `-x
  c-header`/`c++-header`, archivo temporal y renombre atómico).
- `ClangSession.cpp:5157` y `:7522`: trozos de 192 (lotes con bisección).

### H8. La caché incremental de deducciones existe, no se construye y en lo más caliente es de solo escritura

Investigación completa en `docs\interop-cpp\I4-auditoria-de-consumo-de-la-cache.md`. Resumen de los hechos:

- `CppIncrementalTemplateCache` (`include\nativesharp\Interop\CppIncrementalTemplateCache.h:18-20`) persiste en
  `<proyecto>\obj\nativesharp\cpp-cache\<clave>.nscppinc` las instanciaciones de plantilla deducidas, las firmas
  de llamadas a macros y las evaluaciones de constantes enteras.
- Se crea en un solo sitio, `CppCachedSessionFactory.cpp:133`, dentro del camino de acierto del índice, que H1
  no deja recorrer. **Hoy no se guarda ni se reutiliza ninguna deducción, en ninguna compilación.**
- `IndexedCppSession` la consulta antes de materializar Clang en `instantiateTemplate` (`:665`),
  `deduceClassTemplate` (`:695`) y `evaluateIntegerConstantExpression` (`:641`).
- **No la consulta, aunque escribe el resultado**, en `deduceFunctionTemplateCall` (`:725-726`),
  `deduceFunctionTemplateCallWithExplicit` (`:741-743`), `deduceFunctionMacroCall` (`:758-759`) y
  `deduceFunctionMacroCallsBatch` (`:776-778`). Esas cuatro son las que usa el bucle de rondas de H3.
- `evaluateObjectMacroConstant` y `evaluateObjectMacroConstantsBatch` (`:619-634`) no tocan la caché en ningún
  sentido.

### H9. Materializar Clang una vez apaga el índice para el resto de la compilación

- `ensureClangMaterializedLocked` (`IndexedCppSession.cpp:74-135`) invalida al final todas las cachés de
  instantáneas del índice: funciones libres, registros, alias, enums, globales, namespaces, macros y plantillas.
- Cada instantánea pregunta primero por la sesión viva: `if (clangSession_) return clangSession_->...`
  (`recordsSnapshotShared`, `:204-212`, y el mismo patrón en las demás).
- La razón está escrita en el código y es correcta (Clang puede crear instanciaciones nuevas y el índice se
  quedaría atrás), pero el efecto es de todo o nada: **la primera deducción de plantilla convierte la sesión en
  una sesión de Clang viva.** Es la razón estructural de que el frontend no siempre reutilice lo guardado.

### H10. La clave de una instanciación guardada sí incluye el sitio de la llamada

- `CppIncrementalTemplateCache::makeTemplateKey` (`Interop\Cpp\CppIncrementalTemplateCache.cpp:212-240`) mezcla
  la etiqueta de clase, el nombre, si es función, los argumentos deducidos, los explícitos y, cuando se le pasa
  un sitio, `site->file` y `site->line` (`:229-234`). `CppMacroCallSite` es exactamente fichero y renglón
  (`include\nativesharp\Interop\CppInteropSession.h:372-376`).
- Los dos caminos de macro pasan el sitio: `deduceFunctionMacroCall` (`IndexedCppSession.cpp:758`) y el lote
  (`:776-778`). Las plantillas de función no pasan sitio, y no lo necesitan si su resultado no depende del lugar.
- nsc ya se protege de las macros sensibles a la ubicación: `macroLocationSensitivity` descarta la importación
  como valor de una macro que nombre `__FILE__`, `__LINE__`, `__func__`, `__FUNCTION__`, `__builtin_FILE`,
  `__builtin_LINE` o `__builtin_FUNCTION` (`ClangSession.cpp:9502-9521`, Item 16.8), y el envoltorio de lotes de
  macros emite `#line 1 "__nsc_macro_batch"` (`:8553`), así que la expansión nunca ve el sitio real.
- **[NV]** Si esa exclusión cubre también el camino de deducción de llamadas (no solo la importación como valor)
  y si incluye `__COUNTER__`, `__DATE__` y `__TIME__`, que no aparecen en la lista. Se comprueba antes de
  consultar la caché.

### H11. Una instanciación guardada es metadato: alcanza para no volver a deducir, no para emitir

- `CppTemplateInstantiation` (`include\nativesharp\Interop\CppInteropSession.h:317-335`) lleva `instantiated`,
  `name`, `clangUsr`, `aliasTarget`, `diagnostics`, `nativeLayouts`, `cMacroWrapper` y `memberNamespace`. **No
  lleva la declaración, ni el tipo, ni ninguna definición ni IR.**
- La declaración vive en el AST de Clang, y todo lo que emite (`emitCppMemberThunkIR`, `emitCppInlineIR`,
  `emitCppInterfaceAdapterIR`, `describeRecordSpecialization`) materializa Clang sin excepción.
- **Consecuencia:** un acierto de `.nscppinc` ahorra **la deducción**, no la materialización. En frío eso sirve
  para las rondas 2 a 8, cuando el AST ya está vivo. En caliente el ahorro se acaba en cuanto algo necesite la
  declaración. Por la regla 14, cada una de las cuatro operaciones de S10 tiene que demostrar, listando sus
  consumidores, que lo que trae la estructura les basta; donde no baste, el acierto sigue materializando.

### H12. Las escrituras ya son atómicas; lo que falta es probarlo

- `.nscppinc`: temporal `*.tmp.<pid>.<ordinal>` y `MoveFileExW` con `MOVEFILE_REPLACE_EXISTING |
  MOVEFILE_WRITE_THROUGH` (`CppIncrementalTemplateCache.cpp:81-110`). La carga valida magia, versión y
  `configHash`.
- `.nscppidx`: temporal con PID y ordinal y `std::filesystem::rename`
  (`CppHeaderIndexWriter.cpp:491` y `:522`).
- `.cppdeps` y la caché de bundles: el mismo patrón (`Compilation\CompilationBundleCache.cpp:775`, `:796`,
  `:551`, `:629`).
- **[NV]** Tres casos que nadie ha probado: dos `nsc` escribiendo la misma entrada a la vez; un `nsc`
  interrumpido a media escritura; y un renombre sobre un índice que otro proceso tiene mapeado en memoria, que
  en Windows falla y hay que tratar sin corromper ni abortar.

### H7. `-g` no está activo por defecto

- `Driver\CompilerInvocation.h:38-39` y `Driver\CompilationProfileSettings.h:11`: `DebugInformationKind::None`.
- `Z:\nsc-tutorials\Bullet3-Samples\build_tutorials.py:122-123`:
  `nsc --emit-project-oop-exe <nsproj> -O3 -o <exe> --cpp-clang-root=C:\clang-llvm`, sin `-g`.
- `LLVM\ProjectOopObjectGenerator.cpp:1845-1857`: con `-g` completo y O>0 se apaga el particionado.
- **No verificado:** con qué argumentos se midieron los 763 s.

### H8. El error de NSLink con `stb_hello_imgui.lib` es una regla de nsc, no un fallo de NSLink

- `X:\NativeSharp-Games-DX\nativesharp_games_builder.pyw:70` (`DEFAULT_NSLINK = C:\native-sharp\bin\nslink.exe`)
  y `:1029-1030` (`environment["NSC_LINKER"] = self.settings.nslink_path`): el builder siempre pone
  `NSC_LINKER`.
- `Driver\ProjectCommands.cpp:1824-1835`: la selección automática de lld-link (cuando una entrada la exige) solo
  corre si **no** hay `--linker`, ni `NSC_LINKER`, ni `linker` en el sidecar.
- `Driver\DriverArtifactGeneration.cpp:46-56`, `selectDirectLinkedProductLinker`: con `NSC_LINKER` puesto devuelve
  la petición sin inspeccionar.
- `Driver\DriverArtifactGeneration.cpp:1088-1112`, `selectCrtStartup`: si el enlace toma inicializadores del CRT
  (`.CRT$XCU`/`.CRT$XIU`, vía `findLinkedCrtInitializers`) el ejecutable debe arrancar por el CRT; si el enlazador
  elegido no es lld-link, emite exactamente el error reportado y falla.
- `Driver\CompilerInvocation.cpp:456-472`: misma regla para `--crt-startup` explícito.
- Comentario T15 en `DriverArtifactGeneration.cpp:50-53`: "NSLink no enlaza el runtime de C de MSVC (sus reglas
  COMDAT rechazan libucrt)".
- `LLVM\Internal\ThinLtoBackend.cpp:326-380`, `requiresLldForStaticInput`: exige lld-link si una entrada es
  bitcode LLVM o usa TLS (`_tls_index`, `.tls`, `.tls$*`).
- NSLink (`A:\nslink-devel\src\driver\CompatibleDriver.h:1-23, 59`): acepta solo el subconjunto que nsc usaba con
  `/nodefaultlib /entry:__nativesharp_start`; un switch fuera de él es error (regla 48 de NSLink). Ya tiene orden
  de secciones con `$` (`src\link\SectionLayout.cpp:64-135`) y lectura de `DEFAULTLIB` en directivas
  (`src\link\DirectiveParser.cpp:137-150`).
- **Conclusión comprobada:** nsc rechaza antes de llamar a NSLink. **No verificado:** qué le falta a NSLink para
  enlazar un ejecutable con arranque por CRT. Eso es I2.

---
## 3. Cotejo de lo que hizo Antigravity

Fuente: `git log ca46804a6^..HEAD` y `docs\interop-cpp\tandas-aceleracion-interop.md`. T01-T17 entraron juntas a
las 09:30; los arreglos, entre 10:16 y 20:04. Estado según el código, no según el tablero.

Formato: tanda, commit; estado en el código; evidencia; qué queda.

- **T01** timers `--time` (3e769a6bd). Vivo. `ScopedSubPhaseTimer` en el bucle de rondas
  (`ProjectCompilation.cpp:2488`). Faltan contadores, no solo tiempos (S0).
- **T02** `ScopedKnownTypeNames` (20ef03a7b). Vivo; efecto no medido. Se mide en la línea base.
- **T03** índices de `ProjectNameLookup` (be7fb5904). Vivo; efecto no medido. Se mide en la línea base.
- **T04** índices AST y snapshots por generación (df6097c84). Vivo. S3a usa esa generación como clave.
- **T05** `CppRecordInventoryCache` (7f7007cb9). Vivo; efecto no medido. Se mide en la línea base.
- **T06** deducción por procedencia (3cdfcd3a7). A medias: el índice se rehace en cada ronda
  (`ProjectCompilation.cpp:2034-2058`). Lo completa S3d.
- **T07** `EscapeAnalyzer` (58f5f7b09). Vivo; efecto no medido.
- **T08** `members` cuadrático (5f3b4ff35). Vivo; efecto no medido.
- **T09** sesiones paralelas (09872fe1d). Vivo; alcance no verificado (`ProjectCompilation.cpp:760-775`).
  **Inferencia:** sin S1, abrir sesiones en paralelo multiplica la RAM (cada una con su AST completo).
- **T10** shadow frontend y carga lazy (b7229e20a, 692720f6d, d30c537f8). Vivo (prefiltro, dedupe, caché de
  lotes de macros).
- **T11** poda y liberación temprana (b6fabfe10). A medias para la RAM: `releaseHirAfterMir`
  (`ProjectCompilation.cpp:6733`) y `releaseAst` (`DriverArtifactGeneration.cpp:888`) liberan después del MIR;
  el pico ocurre antes, en las rondas de `method-bodies` (H3).
- **T12** particionado y GlobalDCE (2f3b74704, 801058696). Vivo sin `-g`; con `-g` completo y O>0 sigue
  monolítico (`ProjectOopObjectGenerator.cpp:1845-1857`).
- **T13** `.cppdeps` antes de Clang (c7069a2ff, 3aaa10b36). Vivo pero frágil: falla sin motivo (H2). Lo cierra S2.
- **T14** formato `.nscppidx` (9af515a38). Vivo: escritor atómico y lector.
- **T15** `IndexedCppSession` y `-include-pch` (cce45bd8b). **Inerte en todo build normal** por el bypass de
  `CppCachedSessionFactory.cpp:100` (H1). Lo activa S1.
- **T15** "caché incremental de templates" (cce45bd8b). No es del interop C++: es la caché de genéricos de
  NativeSharp (`Frontend\Generics\Cache\TemplateCacheBridge.cpp`). No aporta a este plan.
- **T16, T17** diagnósticos (c5920a2d9, 955adfb42, bcb910d29, bbcc3b2e5). Fuera de alcance (no son velocidad).
- **T18** precompilación del SDK. Pendiente y externa al compilador. Fuera de alcance.
- **Arreglo del IR de ciclo de vida** (10fb7e800, 16:57). Vivo, pero **encarece H5**: cada objeto de ciclo de
  vida recorre ahora el TU completo (`ClangSession.cpp:5118`). Lo corrigen S5 y S4.

---
## 4. Diseño de cada corrección

### S0. Contadores en `--time`

Los tiempos solos no dicen cuántas veces pasó algo. Se agregan contadores que `--time` imprime junto a las fases:

| Contador | Dónde se incrementa |
|---|---|
| `cpp.session.full-parse` | `CppCachedSessionFactory.cpp:101` y `:155` (cada `underlying_->open`) |
| `cpp.session.index-hit` | camino de acierto, al crear `IndexedCppSession` |
| `cpp.session.index-publish` | `CppCachedSessionFactory.cpp:167` cuando la publicación devuelve `true` |
| `cpp.session.pch-materialize` | `IndexedCppSession.cpp:74`, `ensureClangMaterializedLocked`, cuando materializa |
| `cpp.deduction.rounds` | bucle de `ProjectCompilation.cpp:2468` |
| `cpp.ns-model.function-provider` | `ProjectCompilationSnapshots.cpp:529`, una por demanda proyectada |
| `cpp.ns-model.global-provider` | `ProjectCompilationSnapshots.cpp:615`, una por demanda proyectada |
| `frontend.analyze-bodies` | cada llamada a `analyzeBodies()` |
| `cpp.offer.calls` y `cpp.offer.decls` | `offerVagueLinkageDefinitions`, llamadas y tamaño de `closure` |
| `cpp.tu-walk` | cada recorrido completo del TU listado en H4 |
| `cpp.lifetime.objects` | `emitCppImplicitLifetimeObjects`, objetos escritos |
| `cpp.snippet.actions` y `cpp.snippet.us` | `runClangSessionAction`, llamadas y microsegundos |

Implementación: si el sumidero de fases de `--time` ya admite contadores, se usan; si no, se crea la clase
`PhaseCounters` (archivos propios `src\Basic\PhaseCounters.h` y `.cpp`): contadores atómicos con nombre, registro
estático, volcado al final de la salida de `--time` con el formato `counter <nombre> <valor>`.

### S1. Sesiones indexadas con captura (resuelve H1; habilita S2 y S6; baja la RAM)

1. `CppCachedSessionFactory::open:100`: el bypass queda solo para `macroExpansionOnly`.
2. Camino de acierto con `options.capturePreprocessingFingerprint == true`: si `metadata.preprocessingFingerprint`
   está vacía o `reader.readDependencies()` está vacía, la entrada se trata como fallo: se abre la sesión con
   captura por el camino de fallo y se republica, reemplazando la entrada (escritor atómico de T14).
3. Camino de fallo con captura: la sesión abierta ya tiene huella y fuentes; `CppHeaderIndexWriter` las guarda
   (`:1330`, `:1426-1431`). Solo se verifica que así sea.
4. Compatibilidad de formatos: los registros que devuelve `IndexedCppSession::sourceFileContentsSnapshot()` deben
   tener los mismos campos que la captura de `PrecompiledModuleConfiguration.cpp:707-787` espera (ruta, tamaño,
   SHA-256, marca de búfer virtual y de remapeo de `3aaa10b36`). Si falta un campo, se agrega al formato
   `.nscppidx` subiendo su versión (una entrada vieja = fallo, se republica).
5. Invalidación: `verifyDependenciesFresh` ya compara contra disco; se prueba con un header modificado del mismo
   tamaño (sonda obligatoria).
6. RAM: `IndexedCppSession` solo materializa Clang cuando se pide algo que el índice no responde; las sesiones
   que no generan código no cargan su AST.

### S2. `.cppdeps` visible y corregido (H2)

1. Cada `return false` de `tryResolveCachedCppInputs` deja una línea de traza con `--time`:
   `trace cppdeps-miss <motivo> <detalle>` (motivos: `empty-key`, `no-entry`, `record-count`, `owner`,
   `options-identity`, `empty-sources`, `contradictory-digest`, `missing-file`, `digest-mismatch`).
2. Cada `depsComplete = false` deja `trace cppdeps-incomplete <sesión> <no-fingerprint|no-sources>`.
3. La corrección depende del motivo medido (decisión D2).

### S3. Rondas de deducción incrementales (H3)

- **S3a, memo de providers.** Un resultado de provider para una demanda igual es igual en cada ronda, mientras
  la sesión no cambie. Clave: (proyecto, sintaxis de la demanda, nombre calificado, namespaces visibles,
  argumentos deducidos, generación de la sesión de T04). La generación entra en la clave porque el envoltorio de
  una macro reemplaza la unidad de traducción (comentario T19-003, `ProjectCompilation.cpp:2027-2030`). El memo es
  un miembro de `ProjectCompilation` (clase propia `CppProviderMemo` en archivo propio) que sobrevive entre
  rondas; `buildNamespaceFunctionModel` consulta el memo antes de llamar a los providers de `:529` y `:615`.
- **S3d, índice de deducción una sola vez.** El índice de `deduceCppTemplateCalls:2034-2058` se guarda entre
  rondas con la misma clave de generación; el `std::filesystem::equivalent` por par se sustituye por una tabla
  de rutas canónicas calculada una vez.
- **S3b, sin la segunda construcción por ronda.** `buildNamespaceFunctionModel` arma hoy un modelo observador
  completo (`members.ns-observer`) solo para recoger las demandas, y después el modelo real. Las demandas
  observadas no pueden cambiar mientras no aparezcan sintaxis ni especializaciones nuevas, así que se guardan con
  una clave de generación y el observador se salta cuando la clave no cambió. **La API incremental del modelo no
  se hace aquí:** `namespaceFunctionModel_` se crea con `make_unique` en cada llamada, y cambiarlo altera lo que
  produce el frontend. Queda escrita como punto de la fase final.
- **S3c, solo el mapeo.** Se guarda qué callable contiene cada `CppTemplateDeductionRequest`, que es lo que haría
  falta para acotar el reanálisis. **El reanálisis acotado no se hace aquí:** `analyzeBodies` reconstruye
  `ProjectMethodBodyModel` completo en cada ronda y no acepta un subconjunto, y ese modelo lo consumen después la
  construcción y el MIR. Queda escrito como punto de la fase final.

### S4. Oferta de definiciones diferidas sin recorrer el TU cada vez (H4)

- **S4a, lista cacheada.** La lista `closure` de `offerVagueLinkageDefinitions` solo depende del `ASTContext` y de
  su generación. Se guarda por sesión (clase propia `CppVagueLinkageIndex`, archivo propio) y se reconstruye solo
  si la generación cambió; los 11 recorridos de H4 usan el mismo índice. Elimina el costo del recorrido; el
  costo de `HandleTopLevelDecl` por cada definición sigue.
- **S4b, punto fijo** (solo si D4 lo ordena): en vez de ofrecer todo, ofrecer las decls pedidas, emitir, buscar
  en el `llvm::Module` las funciones y globales declaradas sin definición, localizarlas por nombre mangled en el
  índice (`clang::ASTNameGenerator`), y repetir con un `CodeGenerator` nuevo hasta que no aparezca nada. El índice
  guarda nombre mangled -> `Decl*` para no mangle-ar en cada vuelta.

### S5. Un objeto de ciclo de vida por sesión (H5)

1. Nueva función `emitImplicitLifetimeIRBatch` en la interfaz de sesión (`CppInteropSession`) y su implementación
   en `ClangSession`: un solo `CodeGenerator`, todas las solicitudes de la sesión, una sola oferta (S4), un solo
   `HandleTranslationUnit`; conserva por cada símbolo el trato de `linkonce_odr` que hoy hace
   `ClangSession.cpp:5122-5125`.
2. `emitCppImplicitLifetimeObjects` agrupa las solicitudes por puntero de sesión y emite un objeto por grupo.
3. `appendCppImplicitLifetimeObjects` (`DriverArtifactGeneration.cpp:686`) pide `grupos` archivos en vez de
   `plan.size()`.
4. Validación de destinos: `std::set` de rutas canónicas en minúsculas; `equivalent` solo si dos rutas distintas
   existen ya en disco.

### S6. Snippets sobre el `.pch` de la sesión (H6, depende de S1)

- Si la sesión tiene `.pch` válido para su `source_` actual, cada sitio de H6 compila solo el snippet con
  `options.precompiledHeaderPath = <pch>` en vez de `source_ + snippet`.
- Si la sesión no tiene `.pch` (o su `source_` cambió por un envoltorio de macro), se genera con el constructor de
  `ClangSessionAction.cpp:330-372` y se guarda junto al índice; si no se puede, se usa el camino actual y se
  cuenta como `cpp.snippet.fallback`.
- Se aplica sitio por sitio, con prueba después de cada uno.

### S9. Auditoría de consumo (instrumentación; se lee en la fase final)

Los contadores de S0 cuentan eventos; no dicen qué operación forzó el camino lento ni qué clave faltó. Se
agregan tres registros, detrás de `--time`:

1. `trace cpp-materialize <sesión> <operación>` en cada materialización real de
   `ensureClangMaterializedLocked`, nombrando la operación que la provocó. Hace falta pasar ese nombre, porque
   hoy la función no sabe quién la llamó.
2. `trace cpp-index-miss <operación> <clave> <motivo>` con el motivo en tres valores: `no-consultada` (la
   operación nunca mira la caché, como las cuatro de H8), `ausente` (se consultó y no estaba) e `incompleta`
   (estaba pero sin lo que se pedía). La distinción es el objeto de la auditoría.
3. `nsc --dump-cpp-index <fichero>`: volcado legible de un `.nscppidx` y de un `.nscppinc` con sus claves, para
   poder contrastar cada fallo contra lo que el índice realmente tiene.

El contraste es mecánico: por cada `cpp-index-miss`, buscar la clave en el volcado. Si está, el defecto es de
consulta. Si no está, falta almacenarla y hay que extender el formato.

### S10. Consultar la caché incremental en las cuatro operaciones que solo escriben (H8)

Simétrico a lo que ya hacen `instantiateTemplate` y `deduceClassTemplate`: construir la clave canónica con
`makeTemplateKey`, consultar `findInstantiation` **antes** de materializar Clang, y devolver el resultado
guardado si está. Las claves ya se construyen hoy para escribir, así que el cambio es mover la construcción
antes de la llamada y agregar la consulta.

Obligación de prueba antes de cada una de las cuatro (reglas 13 y 14), porque H11 dice que la estructura
guardada es metadato: listar los consumidores del valor devuelto y los campos que usan, y demostrar que
`instantiated`, `name`, `clangUsr`, `aliasTarget`, `nativeLayouts`, `cMacroWrapper` y `memberNamespace` les
bastan. Donde a un consumidor le haga falta la declaración, el tipo o una definición, el acierto **no** evita
materializar: evita volver a deducir, y se escribe así en los resultados.

Riesgo a verificar en cada caso: que un resultado guardado siga siendo válido cuando la sesión ya materializó
Clang y creó instanciaciones nuevas. La clave incluye los argumentos deducidos y el `configHash` del índice, y
`.nscppinc` se invalida con él; lo que no cubre es una instanciación creada dentro de la misma corrida. Por eso
cada una de las cuatro se cambia y se mide por separado, con el chequeo semántico completo. Una entrada que no
se pueda reconstruir con seguridad cae al camino de Clang conservando sus diagnósticos.

### S11. Caché de constantes de macro objeto (H8)

Agregar a `CppIncrementalTemplateCache` un mapa de nombre de macro objeto a constante evaluada, y consultarlo en
`evaluateObjectMacroConstant` y en el lote, con la misma clave de configuración.

### S12. Índice y Clang conviviendo (H9, no entra en las tandas)

En vez de descartar todas las instantáneas del índice al materializar, servir desde el índice lo que Clang no ha
tocado y pedirle a Clang solo lo que cambió, usando el `odrHash` del índice y la generación que ya se lleva
(`astGeneration`, `baseGeneration_`). Es el cambio más profundo de esta lista y no entra en las tandas: la fase
final dice con números si vale la pena, y se decide entonces.

### S7. `linkonce_odr` duplicados entre bloques

Conservar `linkonce_odr` con COMDAT en `internalizeAndPruneBeforeOptimization` (`LLVM\LlvmOptimizer.cpp`) en vez
de internalizar, cuando el mismo símbolo aparece en varios bloques.

### S8. PCH base por proyecto (solo si D8 lo ordena)

Un `.pch` con STL, CRT y Windows por proyecto, sobre el que se apilan los grupos de headers.

### I2. NSLink en lugar de lld-link

La investigación ya está hecha y vive en `docs\interop-cpp\I2-nslink-en-lugar-de-lld.md`. Lo que sigue es su
resultado, no una suposición. **Ningún argumento de la línea de enlace es una brecha:** los nueve switches que
nsc pasa están aceptados en `CompatibleDriver.cpp:690-760` y `:697-699`, y `/entry:` admite `mainCRTStartup`.
NSLink ya tiene COMDAT completo, weak externals, `/ALTERNATENAME`, `/INCLUDE`, orden por `$`, archivos mixtos,
nombres de sección largos, `__ImageBase`, `.pdata` ordenado y el directorio de excepciones.

Lo que falta, medido:

1. **Cuatro directivas que el CRT usa y NSLink rechaza** (regla 48: una directiva desconocida es error duro).
   `DISALLOWLIB` (9 veces), `MERGE` (2: `/merge:.CRT=.rdata` y `/MERGE:.rtc=.rdata`), `THROWINGNEW` (1), y
   `FAILIFMISMATCH` en la propia `stb_hello_imgui.lib`. Las tres primeras son comprobaciones; `MERGE` redirige
   una sección de entrada a otra de salida.
2. **Directorio TLS (índice 9).** NSLink no tiene nada de `_tls_used`, `.tls` ni `_tls_index`. `tlssup.obj` de
   `msvcrt.lib` los define, `thread_safe_statics.obj` pide `_tls_index`, y `stb_impl_hello_imgui.cpp.obj` tiene
   `.tls$` y pide `_tls_index`. Sin el directorio el cargador no asigna el índice y el TLS lee basura: no falla
   el enlace, falla la ejecución.
3. **Directorio Load Config (índice 10) y los `__guard_*`.** `loadcfg.obj` define `_load_config_used` y pide 16
   símbolos que sintetiza el enlazador; dos ya los cubre `/alternatename` con `__AbsoluteZero`. Hay que
   sintetizar el resto con CFG apagado (tablas vacías, contadores en cero) y apuntar el directorio.
4. **No se implementa:** bitcode/ThinLTO (clase C, y ThinLTO no está activo por defecto) ni la fusión de tipos
   CodeView del CRT para el PDB (clase C, y `-g` no está activo por defecto).

En nsc hay que tocar tres lugares, con el criterio de dejar pasar a NSLink solo cuando NSLink declare el modo:
`selectCrtStartup` (`DriverArtifactGeneration.cpp:1088-1112`), la misma regla para `--crt-startup`
(`CompilerInvocation.cpp:456-472`) y `selectDirectLinkedProductLinker` (`DriverArtifactGeneration.cpp:46-56`).
Aparte, el mensaje de error miente en el caso CR4: dice "has initializers" para una biblioteca que solo usa el
cookie de `/GS`.

Tres cosas no se pueden contestar leyendo y se contestan enlazando: si las reglas COMDAT estrictas saltan con el
CRT real, si el arranque funciona con `.CRT` y `.rtc` como secciones propias (sin `/MERGE`), y si el `.exe`
arranca sin el directorio Load Config.
## 5. Las decisiones que quedan

Las tablas de decisión por medición desaparecieron: no se mide durante las tandas, así que una tanda no puede
depender de un número que nadie tomó. Lo que queda son decisiones que se resuelven **leyendo el código**, y la
regla de triaje de la fase final.

- **D-CNT.** ¿El sumidero de fases de `--time` ya admite contadores con nombre? Se resuelve leyendo
  `basic::ScopedSubPhaseTimer` y su sink. Si los admite, se usan; si no, se crea `PhaseCounters`.
- **D-S10.** Por cada una de las cuatro operaciones que hoy solo escriben, ¿el metadato guardado basta a sus
  consumidores? Se resuelve listando los consumidores del valor devuelto y los campos que usan (gate 12). Si a
  alguno le falta la declaración, el tipo o una definición, el acierto no evita materializar: solo evita volver
  a deducir, y se escribe así en el registro.
- **D-MACRO.** ¿La exclusión de macros sensibles a la ubicación cubre el camino de deducción de llamadas, y
  cubre `__COUNTER__`, `__DATE__` y `__TIME__`? Se resuelve leyendo `macroLocationSensitivity` y sus llamadores.
  Lo que no cubra se cubre antes de permitir cualquier acierto de macro.
- **D-IDENT.** Por cada tipo de entrada, ¿qué contexto puede cambiar su resultado y no está en su identidad? Se
  resuelve leyendo la clave y la identidad de configuración. Cada hueco se cierra metiéndolo en la identidad y
  subiendo la versión del formato.
- **D-FINAL.** En la fase final, si algo falla: una causa por vuelta. Diagnosticar, corregir, compilar, y volver
  a correr **solo lo que falló**.

Cuando una tanda se topa con algo que ninguna de esas cinco resuelve: DETENERSE, registrar y reportar.

## 6. Fase final (una sola vez, cuando todas las tandas estén cerradas)

Antes de empezar: instalar en el prefijo privado. Después, en este orden, registrando cada paso en
`AB0-results.md`:

1. **Compila y enlaza.** Los proyectos de referencia compilan y enlazan con código de salida 0:
   `002_SimpleOpenGL3\SimpleOpenGL3.nsproj` y `019_VoronoiFracture\VoronoiFractureDemo.nsproj`.
2. **Diagnósticos.** El chequeo semántico de los grupos A-J de Bullet, y `039_ExampleBrowser\ExampleBrowser.nsproj`.
3. **La suite del interop del repositorio.**
4. **Las siete sondas** `x3`, `x3a`, `x3c`, `dc1`, `tr1`, `si2`, `ba1`.
5. **Integridad de caché.** Las sondas que construyeron las tandas de gates: `configHash` distinto, magia o
   versión malas, fichero truncado, dos procesos escribiendo a la vez, escritura interrumpida, y renombre sobre
   un índice mapeado.
6. **Invalidación.** Cambiar el contenido de un header de una sonda manteniendo su tamaño debe invalidar
   `.nscppidx` y `.cppdeps`.
7. **Auditoría de consumo.** Con los contadores y las trazas que las tandas instrumentaron, y con
   `--dump-cpp-index`, contrastar cada `cpp-index-miss` contra lo que el índice tiene: si la clave está, el
   defecto es de consulta; si no está, falta guardarla.
8. **Números.** Frío y caliente por separado, con las mismas fuentes y la misma configuración: tiempo de pared,
   RAM pico, los contadores de `--time`, número de objetos y tamaño del `.exe`.
9. **NSLink.** Enlazar la sonda CrtInit con lld-link y con NSLink, ejecutar las dos, y comparar. Después,
   `SimpleOpenGL3` y `VoronoiFractureDemo` con `NSC_LINKER` apuntando al NSLink nuevo.
10. **S3b y S3c profundos.** Con los números de los puntos 1 a 8, decidir si vale la pena la API incremental
    de `ProjectNamespaceFunctionModel` y el `build` por subconjunto de `ProjectMethodBodyModel`, según el
    diseño que dejó la T090. Si se implementan, se comparan diagnósticos contra los de los puntos 2 y 3
    antes de darlos por buenos.
11. **SDK portable.** Preparar la caché del SDK, compilar con ella, y comprobar que sigue siendo acierto al
    moverla de ruta y al mover el sysroot.

Si algo de esto falla, se aplica D-FINAL: una causa por vuelta, y se vuelve a correr solo lo que falló. Una
mejora de velocidad no demuestra equivalencia semántica: lo que no se haya comprobado se escribe como tal.
---

## 7. Lista plana de tandas

Una acción por tanda, en orden. El ciclo de cada una es el de la sección 1.1: implementar, validar
estáticamente, compilar nsc, corregir hasta que compile limpio, registrar. Durante estas tandas no se mide ni se
prueba nada.

### Tanda 1 (001-008) — Preparación

- **T001.** Crear `A:\nsc-devel\Win64\docs\interop-cpp\afterburner\` con `logs\`, `scripts\` y `state\`.
- **T002.** Crear `afterburner\AB0-results.md` con la tabla de registro (Tanda | Fecha | Acción | Evidencia |
  Resultado | Sin verificar) y la sección "Hechos / Inferencias / No verificado".
- **T003.** Escribir `afterburner\scripts\ab-lock.ps1`: `mkdir Z:\temp\nsc-lock` atómico, escribe `owner.txt`
  con `afterburner`, PID y hora; si ya existe, sale con error y muestra el dueño.
- **T004.** Escribir `afterburner\scripts\ab-unlock.ps1`: quita `Z:\temp\nsc-lock` solo si `owner.txt` dice
  `afterburner`.
- **T005.** Escribir `afterburner\scripts\ab-build-nsc.ps1`: toma el candado, pone TEMP y TMP en
  `Z:\temp\afterburner`, corre `A:\apps\cmake\bin\cmake.exe --build build-clang` (Ninja, Release), deja el log
  en `logs\build-<fecha>.log`, suelta el candado y devuelve el código de salida del compilador.
- **T006.** Escribir `afterburner\scripts\ab-install-private.ps1`: `cmake --install build-clang --prefix
  A:/nsc-devel/Win64/build-clang/afterburner-prefix`, con candado y log, y al final imprime el id de build.
- **T007.** Registrar en `AB0-results.md` el commit actual de la rama y el id de build del `nsc.exe` instalado
  en `C:\native-sharp`, como punto de partida.
- **T008.** Crear `afterburner\final-checks.md` y anotar ahí, leyéndolos del disco, los comandos exactos que
  usará la fase final: el chequeo semántico de los grupos A-J (de
  `Z:\nsc-tutorials\Bullet3-Samples\HANDOVER-Bullet3-NativeSharp.md`), la suite del interop (de `tests\` y
  `CMakeLists.txt`), las siete sondas de `Z:\temp\b3port\probe` y los `.nsproj` de referencia.

### Tanda 2 (009-025) — Contadores de `--time` (S0)

- **T009.** DECISIÓN D-CNT: leer `basic::ScopedSubPhaseTimer` y su sumidero y registrar si admiten contadores
  con nombre. Si los admite, saltar a T013.
- **T010.** Crear `src\Basic\PhaseCounters.h`: clase `PhaseCounters`, contador atómico con nombre, con `add`,
  `get` y `snapshot`.
- **T011.** Crear `src\Basic\PhaseCounters.cpp` con su implementación.
- **T012.** Agregar `PhaseCounters.cpp` a las fuentes de CMake de `Basic`.
- **T013.** Imprimir los contadores al final de la salida de `--time`, con el formato `counter <nombre> <valor>`.
- **T014.** Contador `cpp.session.full-parse` en `CppCachedSessionFactory.cpp:101` y `:155`.
- **T015.** Contador `cpp.session.index-hit` en el camino de acierto de `CppCachedSessionFactory::open`.
- **T016.** Contador `cpp.session.index-publish` en `CppCachedSessionFactory.cpp:167`.
- **T017.** Contador `cpp.session.pch-materialize` en `IndexedCppSession::ensureClangMaterializedLocked`.
- **T018.** Contador `cpp.deduction.rounds` en el bucle de `ProjectCompilation.cpp:2468`.
- **T019.** Contador `cpp.ns-model.function-provider` en `ProjectCompilationSnapshots.cpp:529`.
- **T020.** Contador `cpp.ns-model.global-provider` en `ProjectCompilationSnapshots.cpp:615`.
- **T021.** Contador `frontend.analyze-bodies` en `ProjectCompilation::analyzeBodies`.
- **T022.** Contadores `cpp.offer.calls` y `cpp.offer.decls` en `offerVagueLinkageDefinitions`.
- **T023.** Contador `cpp.tu-walk` en los recorridos del TU de `ClangSession.cpp` listados en H4.
- **T024.** Contador `cpp.lifetime.objects` en `emitCppImplicitLifetimeObjects`.
- **T025.** Contadores `cpp.snippet.actions` y `cpp.snippet.us` en `runClangSessionAction`.

### Tanda 3 (026-034) — Trazas de `.cppdeps` (S2, instrumentación)

- **T026.** Traza `cppdeps-miss empty-key` en `tryResolveCachedCppInputs`.
- **T027.** Traza `cppdeps-miss no-entry`.
- **T028.** Traza `cppdeps-miss record-count`.
- **T029.** Traza `cppdeps-miss owner` y `options-identity`, con una traza por campo que difiera.
- **T030.** Traza `cppdeps-miss empty-sources`.
- **T031.** Traza `cppdeps-miss contradictory-digest`.
- **T032.** Traza `cppdeps-miss missing-file`.
- **T033.** Traza `cppdeps-miss digest-mismatch`.
- **T034.** Traza `cppdeps-incomplete <sesión> <no-fingerprint|no-sources>` en cada `depsComplete = false`
  (`PrecompiledModuleConfiguration.cpp:707-787`).

### Tanda 4 (035-040) — S1, sesiones indexadas con captura

- **T035.** Comparar campo por campo los registros que devuelve
  `IndexedCppSession::sourceFileContentsSnapshot()` con los que consume la captura de
  `PrecompiledModuleConfiguration.cpp:707-787`, incluidos el búfer virtual y el remapeo de `3aaa10b36`;
  registrar en `AB0-results.md` qué campos faltan.
- **T036.** Si T035 encontró faltantes: agregarlos al formato `.nscppidx` y subir `kCppHeaderIndexVersion`.
- **T037.** Si T036 se hizo: escribirlos en `CppHeaderIndexWriter` y leerlos en `CppHeaderIndexReader`.
- **T038.** En `CppCachedSessionFactory::open:100`, dejar el bypass solo para `macroExpansionOnly`.
- **T039.** En el camino de acierto con captura pedida, tratar como fallo la entrada que no traiga huella de
  preprocesado o que no traiga dependencias, y republicarla.
- **T040.** En el camino de fallo con captura, verificar que la entrada publicada lleva huella y dependencias;
  si no, corregir `CppHeaderIndexWriter` para que las tome de la sesión.

### Tanda 5 (041-043) — S2, corrección de `.cppdeps`

- **T041.** Completar el registro del contenido real de disco (`diskSize`, `diskSha256Hex`) para toda entrada
  virtual o remapeada, cerrando lo que `3aaa10b36` dejó a medias; registrar qué casos cubre ahora.
- **T042.** Sacar de la identidad de opciones de `.cppdeps` los campos que no cambian la semántica de los
  encabezados, y dejar escrito en `AB0-results.md` cuáles y por qué.
- **T043.** Hacer que `depsComplete` acepte las fuentes que entrega una sesión indexada, de modo que una sesión
  servida desde el índice no rompa el sidecar.

### Tanda 6 (044-052) — Auditoría instrumentada (S9, solo código)

- **T044.** Pasar a `ensureClangMaterializedLocked` el nombre de la operación que la llama, en las 30 llamadas
  de `IndexedCppSession.cpp`.
- **T045.** Emitir `trace cpp-materialize <sesión> <operación>` solo cuando la materialización ocurre de verdad.
- **T046.** Contador `cpp.materialize.by-operation`, por operación, impreso con los demás.
- **T047.** Emitir `trace cpp-index-miss <operación> <clave> no-consultada` en las cuatro operaciones de H8 que
  no consultan la caché.
- **T048.** Emitir `trace cpp-index-miss <operación> <clave> ausente` en las tres que sí consultan, cuando la
  búsqueda falla.
- **T049.** Emitir `trace cpp-index-miss <operación> <nombre> ausente|incompleta` en las consultas de
  instantáneas servidas desde el índice que no encuentran lo pedido.
- **T050.** Agregar la acción `nsc --dump-cpp-index <fichero>`, que vuelca un `.nscppidx`: registros con nombre,
  USR, `sizeBits`, `alignmentBits`, `odrHash`, número de campos y de métodos.
- **T051.** Extender el volcado a nombres de plantillas, macros, plantillas miembro y procedencias.
- **T052.** Extender el volcado a un `.nscppinc`: claves de instanciación y de constantes enteras guardadas.

### Tanda 7 (053-068) — Gates de reutilización

- **T053.** Crear `afterburner\reuse-identity.md` y anotar qué entra hoy en la identidad de cada tipo de
  entrada, con archivo y renglón: `.nscppidx` (clave y dependencias), `.nscppinc` (instanciaciones), `.nscppinc`
  (constantes enteras), `.cppdeps` y `.pch`.
- **T054.** DECISIÓN D-IDENT: por cada tipo, listar el contexto que puede cambiar el resultado y no está en la
  identidad (destino, ABI, nivel de CPU, versión y configuración del toolset, runtime, orden de inclusión,
  defines, estándar del lenguaje y opciones), y marcar cada hueco como bloqueante o no.
- **T055.** Cerrar cada hueco bloqueante de T054 metiéndolo en la identidad y subiendo la versión del formato
  que corresponda, de modo que una entrada vieja sea un fallo y no un acierto dudoso.
- **T056.** Comprobar, leyendo el código, que el sitio de la llamada entra en la clave en los dos caminos de
  macro (`IndexedCppSession.cpp:758` y `:776-778`) y registrarlo.
- **T057.** DECISIÓN D-MACRO: leer `macroLocationSensitivity` (`ClangSession.cpp:9502-9521`) y sus llamadores, y
  registrar si la exclusión cubre el camino de deducción de llamadas además de la importación como valor.
- **T058.** Tratar `__COUNTER__`, `__DATE__` y `__TIME__` como `__FILE__` y `__LINE__` en esa exclusión, si T057
  mostró que no lo están.
- **T059.** DECISIÓN D-S10: listar en `reuse-identity.md`, por cada una de las cuatro operaciones que hoy solo
  escriben, los consumidores del valor devuelto y los campos de `CppTemplateInstantiation` que usan.
- **T060.** Marcar en esa tabla, por operación, si el acierto puede evitar materializar Clang o solo evita
  volver a deducir (gate 12 y H11). Esa marca decide qué hace cada tanda de S10.
- **T061.** Escribir `afterburner\scripts\probe-cache-badhash.ps1`: copia una caché, le corrompe el
  `configHash`, compila y comprueba que se rechaza y que los diagnósticos de Clang quedan intactos. **No se
  ejecuta todavía.**
- **T062.** Escribir `afterburner\scripts\probe-cache-badmagic.ps1`, para magia o versión que no cuadran.
- **T063.** Escribir `afterburner\scripts\probe-cache-truncated.ps1`, para un `.nscppinc` truncado a la mitad.
- **T064.** Escribir `afterburner\scripts\probe-cache-concurrent.ps1`: dos `nsc` a la vez escribiendo la misma
  entrada; comprueba que la entrada final es válida y que no queda ningún `.tmp.` huérfano.
- **T065.** Escribir `afterburner\scripts\probe-cache-interrupted.ps1`: detiene un `nsc` a media escritura y
  comprueba que la entrada queda válida o ausente, nunca parcial.
- **T066.** Escribir `afterburner\scripts\probe-cache-mapped-rename.ps1`: provoca un renombre sobre un índice
  que otro proceso tiene mapeado y registra qué hace nsc.
- **T067.** Escribir `afterburner\scripts\probe-invalidation.ps1`: cambia el contenido de un header de una sonda
  manteniendo su tamaño y comprueba que `.nscppidx` y `.cppdeps` se invalidan.
- **T068.** Revisar, leyendo el código, el caso del renombre sobre un índice mapeado
  (`CppHeaderIndexWriter.cpp:522`) y, si hoy aborta o puede corromper, corregirlo para que trate el fallo y siga
  por el camino de Clang.

### Tanda 8 (069-073) — S10, consultar la caché incremental donde hoy solo se escribe

- **T069.** En `deduceFunctionTemplateCall`, construir la clave antes de materializar y consultar
  `findInstantiation`; devolver el resultado guardado solo si T060 lo marcó como suficiente, y en otro caso
  seguir materializando pero sin volver a deducir.
- **T070.** Lo mismo en `deduceFunctionTemplateCallWithExplicit`.
- **T071.** Lo mismo en `deduceFunctionMacroCall`.
- **T072.** Lo mismo en `deduceFunctionMacroCallsBatch`, consultando por elemento y pidiendo a Clang solo los
  que falten.
- **T073.** Agregar a `CppIncrementalTemplateCache` un mapa de constante de macro objeto y consultarlo en
  `evaluateObjectMacroConstant` y en su lote (S11), con la misma clave de configuración.

### Tanda 9 (074-079) — S5, ciclo de vida implícito por sesión

- **T074.** Declarar `emitImplicitLifetimeIRBatch` en la interfaz `CppInteropSession`.
- **T075.** Implementarla en `ClangSession`: un solo `CodeGenerator`, una sola oferta, un solo
  `HandleTranslationUnit`, conservando para cada símbolo pedido el trato de `linkonce_odr` de
  `ClangSession.cpp:5122-5125`.
- **T076.** Implementarla en `IndexedCppSession`, delegando en la sesión materializada.
- **T077.** En `emitCppImplicitLifetimeObjects`, agrupar las solicitudes por sesión y emitir un objeto por grupo.
- **T078.** Reemplazar la validación O(n²) de destinos por un conjunto de rutas canónicas.
- **T079.** En `appendCppImplicitLifetimeObjects` (`DriverArtifactGeneration.cpp:686`), pedir un archivo por
  grupo en vez de `plan.size()`.

### Tanda 10 (080-090) — S3, rondas de deducción

- **T080.** Crear `src\Frontend\CppProviderMemo.h` con la clase `CppProviderMemo` y su clave: proyecto,
  sintaxis de la demanda, nombre calificado, namespaces visibles, argumentos deducidos y generación de la sesión.
- **T081.** Crear `src\Frontend\CppProviderMemo.cpp`.
- **T082.** Agregarlo a CMake.
- **T083.** Agregar el miembro `CppProviderMemo` a `ProjectCompilation`, con vida entre rondas.
- **T084.** En `buildNamespaceFunctionModel`, consultar y llenar el memo antes del provider de funciones
  (`ProjectCompilationSnapshots.cpp:529`).
- **T085.** Lo mismo antes del provider de globales (`:615`).
- **T086.** Guardar entre rondas el índice de sesiones, macros y plantillas de `deduceCppTemplateCalls`
  (`ProjectCompilation.cpp:2034-2058`), con la generación en la clave.
- **T087.** Sustituir el `std::filesystem::equivalent` por par de ese índice por una tabla de rutas canónicas
  calculada una sola vez.
- **T088.** En `buildNamespaceFunctionModel` (`ProjectCompilationSnapshots.cpp:420-450`), evitar la segunda
  construcción de modelo por ronda: guardar el vector de demandas que devuelve el observador
  (`observer.cppFunctionDemands()`) con una clave formada por la generación de cada sesión C/C++, el número de
  `cppMemberTemplateDemands_` y el número de entradas de `cppDeducedTemplateCalls_`, y saltarse la construcción
  del observador (`members.ns-observer`) cuando la clave no cambió. No se toca la API del modelo.
- **T089.** Guardar, por cada `CppTemplateDeductionRequest`, el callable que la contiene. Es solo registro: no
  cambia ningún comportamiento, y es lo que necesitaría S3c.
- **T090.** Escribir en `AB0-results.md` el diseño de las dos partes profundas de S3b y S3c que **no** se
  implementan a ciegas, con el motivo: una API incremental en `ProjectNamespaceFunctionModel` (hoy
  `buildNamespaceFunctionModel` crea el modelo con `make_unique` en cada llamada) y un `build` por subconjunto
  en `ProjectMethodBodyModel` (hoy `analyzeBodies` lo reconstruye completo cada ronda). Las dos cambian lo que
  produce el frontend, y el gate 14 dice que compilar no demuestra equivalencia: quedan como punto de la fase
  final, que sí mide y sí compara diagnósticos, y se deciden con esos números.
### Tanda 11 (091-102) — S4, oferta de definiciones diferidas


- **T091.** Crear `src\Interop\Cpp\CppVagueLinkageIndex.h` con la clase `CppVagueLinkageIndex`: lista de
  definiciones ofrecibles y mapa de nombre mangled a `Decl*`, ligada a una generación.
- **T092.** Crear `src\Interop\Cpp\CppVagueLinkageIndex.cpp`, moviendo ahí el recorrido de
  `offerVagueLinkageDefinitions` sin cambiar sus reglas de selección.
- **T093.** Agregarlo a CMake.
- **T094.** Guardar una instancia por sesión en `ClangSession`, reconstruida solo si la generación cambió.
- **T095.** Hacer que `offerVagueLinkageDefinitions` use el índice.
- **T096.** Reemplazar por el índice el recorrido de `ClangSession.cpp:7884-7911`.
- **T097.** Reemplazar por el índice los recorridos de `:4375` y `:4411`.
- **T098.** Reemplazar por el índice los recorridos de `:5933` y `:6244`.
- **T099.** Reemplazar por el índice los recorridos de `:8082`, `:8149` y `:8181`.
- **T100.** Reemplazar por el índice los recorridos de `:8233`, `:8253` y `:8275`.
- **T101.** Implementar en `CppVagueLinkageIndex` la búsqueda por nombre mangled con `clang::ASTNameGenerator`.
- **T102.** Implementar el bucle de punto fijo de S4b: ofrecer lo pedido, emitir, buscar en el `llvm::Module` las
  funciones y globales declaradas sin definición, localizarlas en el índice, ofrecerlas, y repetir hasta que no
  aparezca nada nuevo.
### Tanda 12 (103-112) — S6, snippets sobre el `.pch`

- **T103.** Guardar en `ClangSession` la ruta del `.pch` válido para su `source_` actual y su generación.
- **T104.** Generar el `.pch` que falte con el constructor de `ClangSessionAction.cpp:330-372` y guardarlo junto
  al índice; contador `cpp.snippet.fallback` cuando no se pueda y haya que usar el camino actual.
- **T105.** Sitio de thunks (`ClangSession.cpp:5923`): compilar solo el snippet con `-include-pch`.
- **T106.** Sitio de adaptadores de interfaz (`:6227`).
- **T107.** Sitio de wrappers de macros (`:8061`).
- **T108.** Sitio de lotes de macros (`:8218`).
- **T109.** Sitios `:8480` y `:8565`.
- **T110.** Sitios de sondas de constantes (`:8618` y `:8652`).
- **T111.** Sitio `:8875`.
- **T112.** Sitios `:9649`, `:9783` y `:9868`.

### Tanda 13 (113) — S7, `linkonce_odr` duplicados entre bloques

- **T113.** En `internalizeAndPruneBeforeOptimization` (`LLVM\LlvmOptimizer.cpp`), conservar `linkonce_odr` con
  su COMDAT en vez de internalizar cuando el mismo símbolo aparece en más de un bloque, y dejar escrito el
  criterio exacto que se usó para decidirlo.

### Tanda 14 (114-136) — I2, NSLink como enlazador

- **T114.** Aceptar `/DISALLOWLIB` en `DirectiveParser` de `A:\nslink-devel`: se registra, y el enlace falla con
  nombre si alguna de esas bibliotecas está en la línea.
- **T115.** Aceptar `/THROWINGNEW`: se registra y no cambia el enlace.
- **T116.** Aceptar `/FAILIFMISMATCH`: se guarda `clave=valor` por objeto y el enlace falla nombrando los dos
  objetos que discrepan.
- **T117.** Aceptar `/MERGE:origen=destino` en `DirectiveParser` y en la línea de órdenes.
- **T118.** Aplicar `/MERGE` en `SectionLayout`, redirigiendo la sección de entrada a la de salida nombrada.
- **T119.** En `SectionLayout`, dar rango propio a `.tls` y dejar `.tls` y `.tls$*` contiguos y ordenados.
- **T120.** Escribir `IMAGE_TLS_DIRECTORY64` con RawDataStart, RawDataEnd, AddressOfIndex y SizeOfZeroFill
  tomados de `_tls_start`, `_tls_end` y `_tls_index`.
- **T121.** Poner en AddressOfCallBacks el arreglo `.CRT$XL*` que queda entre `__xl_a` y `__xl_z`.
- **T122.** Apuntar el directorio PE índice 9 a `_tls_used` en `PeImageWriter`.
- **T123.** Sintetizar en `GlobalSymbolTable` los `__guard_*` que pide `loadcfg.obj` y que no cubre
  `/alternatename`, con CFG apagado: tablas vacías, contadores en cero y `__guard_flags` sin el bit de CFG
  instrumentado.
- **T124.** Apuntar el directorio PE índice 10 a `_load_config_used` en `PeImageWriter`.
- **T125.** Escribir la nota numerada de estas tandas en `A:\nslink-devel\markdowns\NN_...`, como pide ese repo.
- **T126.** En NSLink, agregar `--nsc-capabilities`, que imprime una capacidad por renglón: `crt-startup`,
  `tls`, `load-config`.
- **T127.** En nsc, `selectCrtStartup` (`DriverArtifactGeneration.cpp:1088-1112`): consultar las capacidades del
  enlazador configurado y aceptarlo si declara `crt-startup`; si no las declara, mantener el error actual.
- **T128.** Lo mismo en `CompilerInvocation.cpp:456-472` para `--crt-startup` explícito.
- **T129.** En `selectDirectLinkedProductLinker` (`DriverArtifactGeneration.cpp:46-56`), dejar de forzar `LLD`
  cuando el enlazador configurado declara `crt-startup`.
- **T130.** Corregir el mensaje del caso CR4 para que diga la causa real (el cookie de `/GS` o los estáticos
  locales seguros, no "initializers") y nombre el símbolo que lo disparó.
- **T131.** Leer `src\Linker\LldLinker.cpp` y registrar si nsc conserva el archivo de respuesta de lld-link.
- **T132.** Si no lo conserva: agregar `NSC_KEEP_LINK_RESPONSE=<carpeta>`, que copia el archivo de respuesta ahí.
- **T133.** Crear `afterburner\bench\CrtInit\crtinit.cpp`: una clase con constructor que escribe un valor
  conocido en un global, y una función `extern "C"` que lo devuelve. **No se compila todavía.**
- **T134.** Crear `afterburner\bench\CrtInit\CrtInit.ns`: llama a esa función y sale con 0 si el valor es el
  esperado y con 1 si no.
- **T135.** Crear `afterburner\bench\CrtInit\CrtInit.nsproj`, que referencia `crtinit.lib` como biblioteca C/C++
  estática, con los cuatro include del sistema de `A:\vc2026-runtime`.
- **T136.** Escribir `afterburner\scripts\probe-crtinit.ps1`: compila `crtinit.cpp` con `clang-cl /c /MD /O2`,
  arma `crtinit.lib` con `llvm-lib`, compila CrtInit sin `NSC_LINKER` y con él, ejecuta los dos `.exe` y
  registra los códigos de salida y la línea de enlace. **No se ejecuta todavía.**

### Tanda 15 (137-157) — I3, SDK portable y caché preparada

- **T137.** Registrar el contenido de `C:\clang-llvm\lib\clang\23\include` (número de ficheros y tamaño) y la
  versión de Clang contra la que se enlaza nsc, leyendo `Win64\CMakeLists.txt`, y comprobar que coinciden.
- **T138.** En la instalación de CMake de nsc, copiar `lib\clang\<versión>\include` al prefijo, de modo que
  `cmake --install` lo deje en `<prefijo>\lib\clang\<versión>\include`.
- **T139.** Registrar de dónde sale ese directorio en la máquina de construcción, para que no dependa de
  `C:\clang-llvm`.
- **T140.** En `Driver\CompilerSession.cpp:184-190`, usar como raíz por defecto, cuando no se pasa
  `--cpp-clang-root`, el directorio de la propia instalación de nsc (el padre de `bin`).
- **T141.** Dejar en la validación solo el `include` del directorio de recursos
  (`ClangSession.cpp:8832-8841`), sin exigir `bin\clang.exe`.
- **T142.** Pasar un `argv[0]` fijo (`"nsc-cpp"`) al driver en proceso en los tres sitios
  (`ClangSessionAction.cpp:201`, `:243`, `:384`), para que `driverReferencePath` deje de ser una ruta de la
  máquina.
- **T143.** Quitar `driverReferencePath` de la normalización de la clave (`CppHeaderCacheKey.cpp:71`) y de la
  identidad de configuración (`CppSessionConfigurationIdentity.cpp:34`), porque no cambia la semántica.
- **T144.** Definir en `afterburner\reuse-identity.md` el formato de ruta simbólica: una tabla de prefijos con
  nombre (`<vc>`, `<winsdk>`, `<clang>`, `<nsc>`, `<project>`) y la ruta real de cada uno.
- **T145.** Crear `src\Interop\Cpp\CppPathTokens.h` con la clase que traduce ruta real a simbólica y al revés.
- **T146.** Crear `src\Interop\Cpp\CppPathTokens.cpp` y agregarlo a CMake.
- **T147.** Quitar `workingDirectory` de la clave, o sustituirlo por su forma simbólica, y registrar por qué.
- **T148.** Usar rutas simbólicas para `resourceDirectory`, `includePaths` y la ruta de entrada en la clave.
- **T149.** Subir la versión del formato de la clave (`NativeSharp.CppHeaderCacheKey.v1` a `v2`).
- **T150.** Guardar las dependencias del índice en forma simbólica en `CppHeaderIndexWriter`, subiendo
  `kCppHeaderIndexVersion`.
- **T151.** Resolver las rutas simbólicas contra la tabla local en
  `CppHeaderIndexReader::verifyDependenciesFresh`.
- **T152.** Hacer lo mismo en los registros de `.cppdeps`
  (`PrecompiledModuleConfiguration.cpp:707-787` al escribir, `:489-600` al verificar).
- **T153.** Montar el sysroot con una superposición VFS en rutas canónicas
  (`/nsc-sysroot/vc/<versión>`, `/nsc-sysroot/winsdk/<versión>`, `/nsc-sysroot/clang/<versión>`) en
  `ClangSessionAction`, sobre el sistema de ficheros físico que ya construye.
- **T154.** Pasarle a Clang las rutas canónicas en `-isystem` y en `-resource-dir`.
- **T155.** Traducir las rutas canónicas de vuelta a rutas reales al emitir diagnósticos, para que el usuario
  siga viendo las suyas.
- **T156.** Escribir `afterburner\sdk-cache-manifest.txt` con la lista de proyectos que representan el SDK, una
  ruta por renglón.
- **T157.** Escribir `afterburner\scripts\probe-sdk-cache.ps1`: prepara la caché con
  `nsc --build-cpp-cache <manifiesto> --out-cache=<dir>`, compila un proyecto con `--cpp-header-cache=<dir>`, y
  repite moviendo la caché de ruta y moviendo el sysroot. **No se ejecuta todavía.**
### Tanda 16 (158-188) — Fase final (nada de esto se toca hasta que la T157 esté cerrada)

- **T158.** Instalar en el prefijo privado con `ab-install-private.ps1` y registrar el id de build.
- **T159.** Compilar y enlazar `002_SimpleOpenGL3\SimpleOpenGL3.nsproj`; registrar código de salida.
- **T160.** Compilar y enlazar `019_VoronoiFracture\VoronoiFractureDemo.nsproj`; registrar código de salida.
- **T161.** Repetir T160 sin cambiar nada (caliente) y registrar `cpp.session.full-parse`,
  `cpp.session.index-hit` y las trazas `cppdeps-*`.
- **T162.** Compilar `039_ExampleBrowser\ExampleBrowser.nsproj` y guardar sus diagnósticos y sus contadores.
- **T163.** Correr el chequeo semántico de los grupos A-J de Bullet (comando de `final-checks.md`) y guardar los
  diagnósticos.
- **T164.** Correr la suite de pruebas del interop del repositorio y guardar el resultado.
- **T165.** Correr las siete sondas `x3`, `x3a`, `x3c`, `dc1`, `tr1`, `si2`, `ba1` y guardar el resultado.
- **T166.** Correr `probe-invalidation.ps1` y registrar el resultado.
- **T167.** Correr `probe-cache-badhash.ps1` y registrar el resultado.
- **T168.** Correr `probe-cache-badmagic.ps1` y registrar el resultado.
- **T169.** Correr `probe-cache-truncated.ps1` y registrar el resultado.
- **T170.** Correr `probe-cache-concurrent.ps1` y registrar el resultado.
- **T171.** Correr `probe-cache-interrupted.ps1` tres veces y registrar los tres resultados.
- **T172.** Correr `probe-cache-mapped-rename.ps1` y registrar el resultado.
- **T173.** Volcar con `--dump-cpp-index` los `.nscppidx` y `.nscppinc` que quedaron, y guardarlos.
- **T174.** Contrastar cada `trace cpp-index-miss` de T160 a T162 contra esos volcados y clasificarlo: la clave
  está (defecto de consulta) o no está (falta guardarla).
- **T175.** Escribir la tabla de operaciones que materializan Clang, ordenada por número de materializaciones,
  con el contador `cpp.materialize.by-operation`.
- **T176.** Correr `probe-crtinit.ps1` y registrar los códigos de salida y la línea de enlace de los dos
  enlazadores.
- **T177.** Comprobar la imagen que produjo NSLink: directorios TLS y Load Config presentes, `.CRT` contigua y
  `.pdata` ordenada (`llvm-readobj` de `C:\clang-llvm\bin`).
- **T178.** Compilar `SimpleOpenGL3` con `NSC_LINKER` apuntando al NSLink nuevo y registrar el resultado.
- **T179.** Compilar `VoronoiFractureDemo` con `NSC_LINKER` apuntando al NSLink nuevo y registrar si enlaza, el
  tamaño del `.exe` y el tiempo del enlace frente a lld-link.
- **T180.** Compilar un proyecto de referencia **sin** `--cpp-clang-root` y comprobar que funciona igual.
- **T181.** Correr `probe-sdk-cache.ps1` y registrar tiempo de preparación, tamaño de la caché, aciertos, y si
  siguen siendo aciertos al mover la caché y al mover el sysroot.
- **T182.** Escribir en `AB0-results.md` la tabla de números: frío y caliente por separado, tiempo de pared, RAM
  pico, todos los contadores, número de objetos y tamaño del `.exe`.
- **T183.** Comprobar cada punto de la sección 8 y registrar `cumple` o `no cumple` con su evidencia.
- **T184.** Por cada punto que no cumple: diagnosticar una sola causa, corregirla, compilar nsc, y volver a
  correr **solo** la comprobación que falló. Repetir esta tanda tantas veces como haga falta, registrando cada
  vuelta.
- **T185.** Si una causa no se puede resolver o no está en ninguna decisión de la sección 5: DETENERSE,
  registrarla y reportar.
- **T186.** Escribir el resumen final en `AB0-results.md`: qué se implementó, qué se midió, qué quedó sin
  verificar, y la lista de lo que no cumple con su motivo.
- **T187.** Si el pico de RAM sigue alto después de todo: reportar a Alberto el diseño de S8 (PCH base por
  proyecto) con los números. No se implementa sin su visto bueno.
- **T188.** Reportar a Alberto y pedir autorización para instalar en `C:\native-sharp` y correr los demos de
  Bullet. No hacer ninguna de las dos sin su respuesta.

---

### Tanda 17 (189-196) — Dejar de materializar Clang para comparar registros

- **T189.** En `structurallyEquivalentRecord` (`IndexedCppSession.cpp:784-828`), responder `false` desde el
  índice cuando los dos lados están completos, tienen `sourceProvenance` y su `odrHash` difiere, en vez de caer
  a materializar Clang. Hoy el camino rápido solo responde cuando son iguales.
- **T190.** Responder `false` desde el índice también cuando coinciden los `odrHash` pero difieren `sizeBits` o
  `alignmentBits`.
- **T191.** Cuando el otro lado no es un `IndexedCppSession`, comparar contra su `recordsSnapshot()` antes de
  materializar el propio.
- **T192.** Contadores `cpp.record-compare.index-hit` y `cpp.record-compare.materialize`, con el motivo de la
  materialización: incompleto, sin provenance, otro no indexado, o detalle ilegible.
- **T193.** En `CppSemanticRecord.cpp:1687`, pedir primero la comparación por índice y solo después la que
  materializa.
- **T194.** Lo mismo en `CppProjectSessions.cpp:454`.
- **T195.** Lo mismo en `CppProjectSessions.cpp:959`.
- **T196.** Lo mismo en `CppProjectSessions.cpp:2564`.

### Tanda 18 (197-203) — `cpp-inline-objects`, 14 s con 8,8 s sin explicar

De los 14,05 s de `appendCppInlineObjects` (`DriverArtifactGeneration.cpp:887`) solo 5,2 s están medidos:
`codegen.cpp-inline-ir` 2,13 s, `codegen.cpp-thunk-ir` 2,01 s, `codegen.cpp-inline-opt` 1,06 s.

- **T197.** Leer `appendCppInlineObjects` completo y registrar en `AB0-results.md` qué hace por módulo y qué
  partes no tienen subfase.
- **T198.** Agregar subfases con `measureDriverPhase` a cada bloque que hoy no la tiene, hasta que las subfases
  sumen el total de la fase.
- **T199.** Contadores de módulos y objetos emitidos en esa fase, y de símbolos ofrecidos por módulo.
- **T200.** Agrupar por sesión la emisión de IR inline, como hizo S5 con los objetos de ciclo de vida, si la
  lectura de T197 muestra que hoy va de uno en uno.
- **T201.** Reutilizar el `CppVagueLinkageIndex` en esa fase si todavía hace recorridos propios del TU.
- **T202.** Evitar reemitir un módulo cuyo conjunto de símbolos pedidos no cambió, con clave de generación.
- **T203.** Liberar el AST de cada sesión en cuanto su último módulo quedó emitido, no al final de la fase.

### Tanda 19 (204-208) — Providers: 116.464 llamadas en una sola ronda

El memo de S3a solo ayuda entre rondas, y estos proyectos hacen una (`cpp.deduction.rounds 1`).

- **T204.** Contador de demandas distintas contra demandas proyectadas, para ver cuántas de las 116.464 son
  repetidas dentro de la misma ronda.
- **T205.** Deduplicar `effectiveDemands` por clave canónica antes de proyectarlas
  (`ProjectCompilationSnapshots.cpp:450-470`).
- **T206.** Indexar las demandas por nombre calificado en vez de recorrer la lista completa por cada una.
- **T207.** Lo mismo en el provider de globales (`ProjectCompilationSnapshots.cpp:615`).
- **T208.** Cortar la proyección de una demanda cuyo nombre no existe en ninguna sesión, usando el índice de
  nombres del `.nscppidx`.

### Tanda 20 (209-214) — S8, PCH base compartido, para la RAM

La RAM subió: Voronoi 3819 MB contra 3715 MB del congelado, `ExampleBrowser` 5388 MB contra 4836 MB.

- **T209.** Registrar, leyendo el código, cuántos `.pch` se construyen por proyecto y qué comparten sus grupos
  de headers.
- **T210.** Definir el PCH base por proyecto (STL, CRT y Windows) y su clave de identidad, con las reglas de los
  cuatro gates.
- **T211.** Construir ese PCH base una vez por proyecto y publicarlo en la caché.
- **T212.** Apilar el `.pch` de cada grupo sobre el base con `-include-pch`.
- **T213.** Contadores de PCH base construidos, reutilizados y apilados.
- **T214.** Respaldo: si apilar falla, construir el `.pch` del grupo completo como hoy, y contarlo.

### Tanda 21 (215-219) — Lo profundo de S3

- **T215.** Diseñar la API incremental de `ProjectNamespaceFunctionModel`: qué método agrega una especialización
  deducida sin reconstruir el modelo, y qué invariantes debe mantener.
- **T216.** Implementarla, dejando el camino de reconstrucción completa intacto detrás de una bandera.
- **T217.** Usarla en el bucle de rondas de `ProjectCompilation.cpp:2466-2516` solo cuando la bandera está
  activa.
- **T218.** Guardar el grafo de llamadas que necesita el reanálisis acotado, a partir del `callableSyntax` que
  ya guarda cada petición de deducción.
- **T219.** Implementar el `build` por subconjunto de `ProjectMethodBodyModel`, detrás de la misma bandera.

### Tanda 22 (220-224) — NSLink

- **T220.** En `src\pdb\CodeViewDatabase.cpp` de `A:\nslink-devel`, separar los ids de una `.debug$T` mixta con
  el mismo índice de registro que usa la tabla de tipos, según el diseño escrito para `NSL1061`.
- **T221.** Procesar cada `.debug$S` asociativa por COMDAT contra la tabla de tipos de su propio objeto.
- **T222.** Escribir la sonda que reproduce el caso con `probe-work\nsl1061\utility.obj`. No se ejecuta.
- **T223.** Registrar de dónde salen los 29-38 % de más en el `.exe` de NSLink, comparando secciones y tamaños
  contra el de lld con los volcados ya guardados.
- **T224.** Aplicar la causa que salga de T223 si es acotada; si no, dejar su diseño escrito.

### Tanda 23 (225-229) — Portabilidad del sysroot

Mover la caché de ruta sigue siendo acierto; mover el sysroot es fallo limpio.

- **T225.** Registrar qué campo exacto de la identidad rompe el acierto al mover el sysroot.
- **T226.** Llevar ese campo a su forma simbólica con `CppPathTokens`.
- **T227.** Resolverlo contra la tabla local al verificar frescura.
- **T228.** Subir la versión del formato que cambie.
- **T229.** Extender `probe-sdk-cache.ps1` con el caso del sysroot movido. No se ejecuta.

### Tanda 24 (230-232) — Deudas y limpieza

- **T230.** Decirle a Alberto exactamente qué borrar y esperar su confirmación: el fichero vacío
  `A:\nsc-devel\Win64\CppCachedSessionFactory.cpp` y los `obj\` que las corridas T159-T161 escribieron en los
  originales de `Z:\nsc-tutorials`.
- **T231.** Hacer que los scripts de corrida copien el proyecto antes de compilar, para que ninguna corrida
  vuelva a escribir en los originales.
- **T232.** Quitar de los scripts cualquier uso de `C:\WINDOWS\TEMP`, como el de T176.


## 8. Qué significa "terminado"

Se comprueba en la fase final, punto por punto, con la evidencia anotada en `AB0-results.md`. Un punto que no
cumpla se trabaja con la tanda T184: una causa por vuelta.

1. Las 157 tandas de implementación están cerradas, cada una con su compilación limpia de nsc registrada.
2. Compilación en caliente sin cambios: `cpp.session.full-parse = 0` y ninguna traza `cppdeps-miss`.
3. Compilación en frío: cada sesión C/C++ parsea sus encabezados como máximo una vez
   (`full-parse` menor o igual al número de sesiones).
4. `cpp.ns-model.function-provider` y `cpp.ns-model.global-provider`: cada demanda pasa por los providers una
   sola vez entre todas las rondas.
5. `cpp.lifetime.objects` menor o igual al número de sesiones con solicitudes.
6. `cpp.tu-walk` menor o igual al número de sesiones por generación.
7. La sonda de invalidación detecta un cambio de contenido con el mismo tamaño.
8. Las seis sondas de integridad de caché pasan: `configHash` distinto, magia o versión malas, fichero
   truncado, dos procesos a la vez, escritura interrumpida, y renombre sobre un índice mapeado.
9. Mismos diagnósticos que antes del plan en el chequeo semántico de los grupos A-J de Bullet y en
   `ExampleBrowser`; `SimpleOpenGL3` y `VoronoiFractureDemo` compilan y enlazan con código de salida 0; la suite
   del interop y las siete sondas dan lo mismo.
10. La tabla de identidad de `reuse-identity.md` está completa para los cinco tipos de entrada, y cada operación
    de S10 tiene escrito si su acierto evita materializar o solo evita volver a deducir.
11. Un proyecto de referencia compila sin `--cpp-clang-root`.
12. La caché del SDK sigue siendo acierto al moverla de ruta y al mover el sysroot, o está escrito por qué no.
13. NSLink enlaza CrtInit con arranque por CRT y el `.exe` sale con 0, o está escrita la lista de brechas que
    faltan con su diseño.
14. Los números de frío y caliente están registrados por separado, con las mismas fuentes y configuración, y
    cada tanda que cambió código dejó escrito qué quedó sin verificar.

Compilar no demuestra equivalencia semántica. Lo que no se comprobó se dice, no se supone.