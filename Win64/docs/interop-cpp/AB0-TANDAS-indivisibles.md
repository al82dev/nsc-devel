# AB0-TANDAS — Las 24 tandas y sus 232 ítems indivisibles (T001 a T232)

Esta es la lista completa y es la única que el CLI ejecuta. Los hechos que la sostienen (H1 a H12), el diseño de
cada corrección (S0 a S12, I2), las decisiones que quedan y la fase final están en
`docs\interop-cpp\AB0-afterburner-interop-compile-speed-plan.md`, secciones 1 a 6 y 8.

**Un ítem es una sola acción. Una tanda es un grupo de ítems, y nsc se compila al cerrar la tanda, no en
cada ítem.** Son 24 tandas, y cada encabezado de abajo dice su número y su rango de ítems.

Por cada ítem: implementarlo completo, validarlo leyendo el código que tocaste, registrarlo en
`afterburner\AB0-results.md` con su evidencia y lo que quedó sin verificar, y agregar su identificador a
`afterburner\state\done.txt`.

Al cerrar el último ítem de la tanda: compilar nsc en Release O3 con `afterburner\scripts\ab-build-nsc.ps1`.
Si hay errores, regresar a los ítems de **esa** tanda, corregirlos todos y volver a compilar, hasta que compile
limpio. No se pasa a la tanda siguiente con errores. Después, anotar el cierre de la tanda con la ruta del log
y hacer un commit con el número de tanda y el rango de ítems.

**Durante las tandas de implementación (1 a 15 y 17 a 24) no se mide ni se prueba nada:** ni bancos, ni líneas base, ni
suites, ni sondas, ni el chequeo semántico, ni demos. Lo único que se ejecuta es la compilación de nsc al cerrar
cada tanda.

**Si una tanda necesita una decisión de diseño que el plan no da:** no se detiene. Escribe las opciones en
`afterburner\AB0-results.md`, toma la que sea acotada y no cambie lo que el compilador produce, y si la única
salida cambiaría la salida observable, implementa la parte de registro o instrumentación y deja la parte
riesgosa escrita como punto de la fase final, nombrando el archivo y la función. Solo se detiene cuando falta
un dato real que nadie puede inventar, no cuando falta una decisión.

La tanda 16 (ítems T158 a T188) fue la única fase de medición, y ya se cerró. Las tandas 17 a 24 son solo
código: implementar y compilar.

Candado `Z:\temp\nsc-lock` antes de cada `cmake --build`, `cmake --install` y `nsc`. TEMP y TMP en
`Z:\temp\afterburner`, nunca `%TEMP%`. No se borra ni se mueve nada en disco.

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
