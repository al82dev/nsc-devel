
# Análisis incremental de NativeSharp

## T14 · Contratos, representación y despacho

El punto de partida es 6764bcf2f. El cambio en `src/Frontend/Bodies/SemanticDependencies.h` entró en el commit concurrente 075088797 al archivar la documentación anterior. El historial de T13 y anteriores sigue disponible en Git. Este documento registra los resultados sin reconstruir archivos retirados.

La dependencia de un llamador sobre una firma se separa de la que tiene sobre un cuerpo inline solicitado. Se registran las propiedades de cada miembro y las dependencias de representación por valor, el orden de campos, el tipo base, las interfaces y sus implementaciones. Los nodos de disposición y despacho se conectan mediante las identidades del modelo actual. El cierre inverso visita cada cambio una vez, con el coste logarítmico de los índices ordenados. La agrupación por nombre es conservadora. Las tablas y disposiciones reales se siguen calculando íntegramente, lo que permite comprobar el grafo antes de confiar en una recuperación parcial.

En `A:\optimizacion-compilacion-20261216\T14\extra`, 23 estados de análisis comparados con el camino limpio dieron el mismo modelo y diagnósticos. Una edición de cuerpo noinline afectó a un nodo y una forceinline a dos. Se comprobó la ambigüedad de Match, la sustitución de parámetro y el acceso privado. En `int.dump` y `long.dump`, Outer pasó de 12 a 24 bytes, la alineación de 4 a 8, Nested de 4 a 8 y End de 8 a 16. Se invalidó Take y Other permaneció fuera. En `first.dump` y `second.dump`, Derived cambió el destino de Read del miembro 1 al 3. Los volcados coincidieron con uno y cuatro hilos. Las 60 comparaciones de EXE/PDB de O0 a O3 y clang-tidy del coordinador pasaron. El beneficio temporal de la reutilización se evalúa por separado.

## T15 · Destrucción y evaluación de constantes

Desde 10da88a74, en `Bodies/SemanticDependencies.h` se registra el consumo implícito de destrucción por parámetros y locales, composición, bases y contratos de limpieza. Una consulta de constante depende del inicializador, incluso a través de otro valor calculado. La propagación conserva la separación entre firma y cuerpo. Para estos casos complejos se mantiene el análisis global y el cálculo de las limpiezas. La invalidación puede abarcar tipos referenciados aunque una salida concreta no llegue a destruirlos.

En `A:\optimizacion-compilacion-20261216\T15a` pasaron 27 estados de modelo y diagnóstico en `sem/tests.log`, incluido el error 33 por mover dos veces la misma variable. Cambiar el destructor afectó a los métodos con retorno y excepción. Cambiar Seed afectó a Twice y Read sin modificar la firma de Twice. Apart permaneció independiente. En `life/pairs.log`, tres estados por nivel de O0 a O3 produjeron 12 pares EXE idénticos y 24 ejecuciones correctas, comprobando el orden de destrucción 2, 1, 4, 3 mediante acumuladores en bases 10 y 11 y el cambio derivado de 4 a 6. Pasaron también los 60 pares de referencia y el análisis estático. Queda validar de nuevo al habilitar la recuperación entre procesos.

## Preparación de T15g

El punto de entrada para pasar la caché de cuerpos es `ProjectCompilation::compileProjectMethodBodies`. La regla de formato agregada en 42a052fa0 exige formatear el archivo completo. Se separa el ajuste mecánico de `ProjectCompilation.cpp` del cambio de comportamiento interno. Se recompiló con las mismas opciones y cabeceras generadas de T15a. Los dos volcados de instrucciones con reubicaciones de `llvm-objdump`, quitada la cabecera de ruta, dieron el mismo SHA-256 `9FAE52268D2383498BF42079D2D145C166890556AEB1D01368FD9CBB20CF6234` en `A:\optimizacion-compilacion-20261216\T15a\obj` y `T15fmt\obj`. Clang-tidy sin hallazgos. Las comparaciones de proyectos se repiten al integrar T15g.

## T15g · Reutilización de cuerpos

Desde a078708d7, `ProjectCompilation.cpp` usa la ruta aislada de `Bodies/ProjectBodyReplay.h` también desde el compilador si hay raíz de caché. `Bodies/ProjectBodyStore.h` persiste una sola generación con el mecanismo privado verificado de plantillas. `Cache/DetachedArchive.h` recorre campos tipados y comprueba tamaños y lecturas completas. Ninguna dirección de sintaxis pasa al disco. La clave de generación incluye proyecto y compilador. Se comprueban las superficies por proyecto y sus referencias, la identidad del cuerpo y los límites de los índices antes de reasociar nodos actuales. Solo se capturan cálculos escalares sin diagnósticos, llamadas ni efectos de vida. La reducción, el escape y el análisis global siguen activos. Cambios de superficie, bibliotecas externas, C++, entradas incompletas o dependencias fuera del subconjunto obligan a reanalizar. El grafo detallado de T13 y T14 se calcula sobre el modelo obtenido. La decisión previa usa la superficie conservadora y la prueba de aislamiento del cuerpo.

En `A:\optimizacion-compilacion-20261216\T15b`, `disk/tests.log` compara nueve estados, incluidos fallo de tipo y dos errores ordenados. Repetición 3 de 3, edición local 2 de 3, truncamiento 0 de 3 y reparación 3 de 3. Pasaron 27 estados semánticos, 12 pares de ejecución de destrucción y constantes, los 60 pares EXE/PDB y el análisis estático. En M03 se analizaron 2 y recuperaron 48 en las 12 corridas. La mediana de method-bodies pasó de 1874,5 a 2498 µs frente a T14. La reducción de trabajo semántico no demuestra aceleración temporal. El coste del registro, de la escritura y de construir fragmentos de análisis para métodos diminutos se debe considerar al medir la ruta conjunta.

## Preparación de T16

Se separó el formato obligatorio del cambio en `HIR/HirBuildCoordinator.cpp`. Desde 016d887fb, `A:\optimizacion-compilacion-20261216\T16fmt\obj` contiene los argumentos, objetos y volcados de instrucciones con reubicaciones antes y después. Coinciden con SHA-256 `1EDD99C4971DF91793FC6AEDE4CF72C93DD7DB86F12E59DC276F8DDE6A332BD7` al excluir la cabecera de ruta. Clang-tidy limpio. No se tocaron otras unidades para dar formato.

## T16 · Reutilización de HIR por función

Desde cc9e281dc, `Cache/FunctionProducts.cpp` y su cabecera contienen la generación privada registrada en CMake. `ProjectCompilation.cpp` la posee durante la construcción. `HIR/HirBuildCoordinator.cpp` propaga la asociación a cada trabajador mediante un ámbito que restaura la asociación previa al salir. Se usa un único escritor por miembro. El producto almacena un bloque con referencias a posiciones locales de sintaxis, llamadas y ámbitos. La firma de la función se vuelve a construir. La clave local combina texto, árbol, tipos escalares, parámetros y destinos actuales. Los índices físicos de declaración quedan fuera. Un nodo o una referencia incompatibles vuelven al lowering completo sin instalar objetos a medias. Se excluyen llamadas virtuales, conversiones de usuario, limpieza, interop y especializaciones sin prueba de identidad.

Evidencia en `A:\optimizacion-compilacion-20261216\T16`. En `hir/tests.log` se compararon 12 estados de cuerpos, HIR, identidad serializada, rutas, rangos, MIR y errores con uno y cuatro trabajadores. Se recuperaron dos funciones tras insertar un archivo anterior y tres tras mover líneas. Una firma cambiada dejó una independiente. Ante referencias inválidas con checksum correcto se recuperaron cero y tres después de reparar. Pasaron 60 pares de EXE y PDB, 12 pares de ejecución, 36 casos de C++ y clang-tidy en las tres unidades. M03 recuperó 49 de 50 bloques en 12 corridas. La fase HIR pasó de 697 a 2361,5 µs frente al control reconstruido. Publicar y validar estos bloques pequeños supone un retroceso que requiere medir la política combinada con MIR.

Al desaparecer el directorio externo de bibliotecas de Builder, se reconstruyeron en `deps-016d887fb` diez bibliotecas con 625 fuentes del árbol activo, los argumentos de T15b y la definición CLANG_BUILD_STATIC del target importado. El hash del compilador de control difiere del de T15b. Se repitieron y pasaron los mismos 60 pares, 12 pares de ejecución y 36 comprobaciones C++ antes de comparar T16. Las bibliotecas y los tiempos del control se conservan aparte. El compilador instalado mantiene su hash de T00.

## Preparación de T17

Se separó el formato obligatorio de la conexión de `MIR/MirCache.cpp`. Desde e40d6a6a7, el desensamblado y las reubicaciones de ambos objetos sin cabecera de ruta coinciden con SHA-256 `4ED864EF1B1383CB41B01A481F2213BF26C65B782EBCBCDE32E806B5991252F3` en `A:\optimizacion-compilacion-20261216\T17fmt\obj`. Análisis estático limpio. No se activó la identidad global de MIR.

## T17 · Reutilización de MIR

Desde 8654328fc, `ProjectCompilation.cpp` extiende la propiedad de `Cache/FunctionProducts` hasta el final de MIR. `MIR/MirCache.cpp` confirma la firma y el destino, distingue perfiles y manejador de pánico y usa el producto local de HIR. Las referencias de sintaxis se enlazan a la tabla vigente. Las de método y ámbito se traducen mediante las listas locales anteriores y actuales. El verificador, la partición y la selección de funciones se conservan. Los cuerpos con regiones de limpieza o dependencias de destrucción fuera del subconjunto escalar se reconstruyen. La caché previa de identidad global sigue desconectada.

En `A:\optimizacion-compilacion-20261216\T17\mir\tests.log` pasaron 19 estados con cambios de posición, línea, contrato, perfil de pánico, control de flujo, corrupción y error de acceso. Se compararon cuerpo, HIR, ubicaciones y MIR con reconstrucción limpia. En M03 se recuperaron 49 de 50 HIR y MIR. Pasaron los 60 casos de `replay/parity.csv` con los objetos y productos de T00, 12 pares de ejecución con destructor y constante, 36 comprobaciones C++ y clang-tidy.

El experimento en `perf/tests.log` compara el recorrido hasta MIR en microsegundos con cuatro trabajadores y 16 archivos más la entrada editada. Para 513 funciones, las medianas de cinco pares calientes fueron 40 999 y 77 860 µs. Para 129 funciones de 64 términos fueron 151 978 y 404 786 µs. El producto conjunto HIR y MIR ocupó unos 17,7 MB en el último caso. El ahorro en cantidad de funciones no compensó el coste de serializar, comprobar y recuperar datos. Se requiere mantener el camino ordinario por defecto.

## T17 · Coste del frontend completo

La prueba con 16 archivos y 32 funciones por archivo más entrada alterna reconstrucción y caché en un proceso. Tras descartar la primera pareja, las cinco restantes de T17 dan medianas de 41,0 y 77,9 ms. Eliminar solo fallos de búsqueda dejaría el coste de escribir y leer las 512 funciones recuperadas. ProjectCompilation conserva el camino ordinario y requiere raíz y NSC_INCREMENTAL_FUNCTIONS=1 para el experimento de cuerpos, HIR y MIR. El editor mantiene su reutilización en memoria.

En T17b las mismas medianas son 41,1 y 40,2 ms, sin atribuir al pequeño delta una mejora. Los 60 pares EXE y PDB O0–O3 coinciden. Se repitieron los 19 casos dirigidos con persistencia activa y clang-tidy sobre ProjectCompilation. Quedan por medir los casos con genéricos e interop y el ciclo completo. Evidencia en A:\optimizacion-compilacion-20261216\T17 y T17b, subdirectorios perf y mir.

## T18 y T19 · Especialización consumida

SemanticDependencies registra la declaración fuente, cláusulas where, identidad de la especialización y sus argumentos en un hecho G. FunctionProducts lo incorpora al método y a la firma que observan las llamadas resueltas. Un índice de plantilla no distinguiría una edición en la declaración. La validación de restricciones y el análisis del cuerpo se siguen ejecutando. Los tipos contenedores especializados, familias controladas, dependencias genéricas sin cubrir y sobrecargas ambiguas quedan fuera del experimento.

Las nueve comparaciones en T18/generic verifican también HIR, MIR, ubicaciones y el error por exigir class a long. Cambiar cuerpo, restricción o argumento conserva una de tres funciones en ambos niveles. T18/genericbin contrasta veinte pares de EXE y PDB O0–O3 y ejecuta ambas salidas. La reversión de esa prueba alcanza el bundle. Los 19 casos MIR anteriores y 60 pares del proyecto de edición coinciden. clang-tidy terminó en ambas unidades afectadas. Sigue vigente la activación experimental y falta medir el ciclo integrado.

## T18 y T19 · Preparación de los cambios de interop

El formato obligatorio en CppCachedSessionFactory, IndexedCppSession y DriverArtifactGeneration se separa de los cambios de comportamiento para revisar la caché con un diff pequeño. Con las mismas opciones de clang-cl, las huellas del desensamblado con reubicaciones coinciden por unidad antes y después. Véanse T18fmt1, T18fmt2 y T19fmt. clang-tidy queda limpio en fábrica y driver. En IndexedCppSession reproduce dos lecturas de recordUsrs durante el traslado del mismo registro, también en el tag de inicio en las líneas 1888 y 1980. Se revisan al limitar la captura de dependencias.

## T18 · Sesiones e invalidación de C++

CppCachedSessionFactory identifica en --time el resultado de la consulta por biblioteca y la causa de leer cabeceras. Si se pide capturar el preprocesamiento y la sesión carece de huella, devuelve la sesión real sin publicar una identidad local. IndexedCppSession mide los intentos de PCH y distingue su uso efectivo de una lectura de cabeceras. Conserva el contador histórico de materialización. Las decisiones sobre recordUsrs preceden al traslado de la mutación. clang-tidy queda limpio en las dos unidades.

Se mantiene la comprobación de dependencias transitivas, opciones ordenadas y tipos importados de CppMemberProjectionCache. El caso de tres bibliotecas en T19/shared O0–O3 recupera tres proyecciones ante edición local, dos al cambiar la independiente y solo una cuando cambia el tamaño compartido por las otras dos. T18b/M05h-confirmed coincide con T00 en 36 resultados. En T19/cppAll se comprueban orden de cabeceras, macro contextual y __TIME__ sin huella. El índice puede tener PCH disponible sin abrirlo. T19/emitAll documenta aperturas reales y recuperaciones.

## T19 · Dependencias importadas por función

FunctionProducts identifica al proveedor de cada método estático escalar por símbolo ABI único. Los símbolos ambiguos, plantillas externas y contextos incompletos vuelven al análisis normal. Los objetos C++ siguen bajo el driver. Esta selección solo se activa con NSC_INCREMENTAL_FUNCTIONS=1.

En T19/cppAll se compararon 36 pares EXE/PDB con ejecución O0–O3. Al pasar de int a long long se conservaron tres de cuatro HIR y MIR. En T19/shared el cambio de layout compartido y la edición de la entrada dejan una función reutilizable de cuatro. Los 20 pares coinciden. Análisis de FunctionProducts limpio. Queda por medir el coste de indexar los métodos en sesiones grandes.

## T19 · Emisiones de C++

DriverArtifactGeneration mantiene el almacenamiento de objetos. La identidad incluye la lista de símbolos en el orden ofrecido a Clang, los símbolos ABI de lifetime, la huella de preprocesamiento y el conjunto de especializaciones activas. Una sesión sin identidad suficiente vuelve al generador. El cambio de clave provoca fallos iniciales seguros en solicitudes anteriores. Los contadores distinguen símbolos recuperados y emitidos.

En T19/emitAll se ejecutaron 16 pares limpios e incrementales O0–O3 con EXE y PDB iguales. La primera ejecución genera inline, thunk y lifetime. Pedir una función adicional abre la PCH y recupera thunk y lifetime. La siguiente edición recupera los tres sin materialización. T19/cppAll incluye la rama sin huella y T19/M05h-confirmed conserva 36 resultados de T00. clang-tidy del driver limpio. Pendiente la regresión global.

## T20 y T21 · Preparación de LLVM

El cambio de estilo obligatorio en LlvmModule y ProjectOopObjectGenerator queda aislado de las mediciones de identidad y particionado. Con las mismas opciones de clang-cl coinciden las huellas del desensamblado con reubicaciones antes y después en T20fmt y T21fmt. clang-tidy limpio en las dos unidades.

## T20 · SHA-256 del IR

LlvmModule registra con --time el tiempo conjunto de impresión y hash, el identificador del módulo y los bytes procesados. La generación del IR, la consulta y la optimización conservan sus tiempos. La alternativa elegida mantiene el texto canónico y cambia la implementación de SHA-256 a CNG del sistema Windows mediante bcrypt.lib. Evita tener que probar que un segundo formato binario representa exactamente los metadatos y el orden del primero. Se conserva el proveedor LLVM en los demás casos y ante fallo del proveedor del sistema.

Antes de consultar objetos con el candidato, T20fmt/ir comparó el proveedor original y CNG en 16 módulos y 4096 claves que varían CPU, características, triple, layout, política, optimización, depuración e inlining. Las claves coinciden, el digest del conjunto empieza en eb8a8d27. Medianas de 21 repeticiones tras dos de calentamiento. Para 2048 funciones, de 1,71–1,74 ms a 1,44–1,47 ms. Para una función el resultado es inconcluso. El coste aislado del hash no se deduce del total.

T20 registra 144 cálculos reales en 60 casos con EXE y PDB coincidentes. T20/split divide los objetos entre dos raíces nuevas y recupera por IR 9 unidades a O0 y una por nivel O1–O3. Los productos y ejecuciones coinciden. ThinLTO efectivo O1–O3 omite el cálculo. A O0 el driver avisa que usa particionado normal. clang-tidy limpio. No se extrapola el ahorro al ciclo de compilación.

## T21 · Particiones con depuración y distribución por coste

ProjectOopObjectGenerator usa el cierre transitivo de inlineHelperOrdinals y los checksums de fuentes que ya recibe el lowering. El modo experimental permite cruzar particiones a definiciones forceinline transportadas con cuerpo y a llamadas noinline. Requiere al menos una importación y rechaza, entre otros, inicializadores de campos, capturas, manejo de excepciones, dependencias automáticas entre unidades y estáticos no transportables. Full LTO conserva el módulo único.

Para reproducir, usar --no-artifact-cache y NSC_EXPERIMENTAL_PARTITIONS=debug o balanced. Queda fuera de cachés, sanitización y LTO. La política ordinaria sigue vigente por defecto. Los bytes de PE y PDB cambian al variar la partición física. Dentro de cada modo coinciden con uno y cuatro trabajadores. T21/debug registra 24 compilaciones y ejecuciones, cuatro unidades frente a una en O1–O3. Los informes scopes.log comparan Transform → Mix → Triple, archivos con SHA, líneas 7 y 3, desplazamientos, padres y cierres en CodeView y PDB, normalizando índices de tipos. O0 mantiene cuatro unidades. Los 54 controles ordinary, static y full mantienen una unidad. clang-tidy limpio.

T21/balance y T21/pub miden cuatro rondas alternadas sobre 193 funciones con cuatro trabajadores sin depuración. La tabla indica mediana original → reparto por complejidad. Con 8 unidades O0 y 16 optimizadas, el máximo suma fases locales por unidad y la publicación se repite aparte en serie sobre los objetos reales y raíces nuevas. No se agrega al total.

| Nivel | Total ms | Unidad más lenta ms | RAM pico MB decimales | Publicación ms |
|---|---:|---:|---:|---:|
| O0 | 112,5 → 113 | 10,8 → 9,3 | 53,4 → 52,4 | 19,7 → 19,6 |
| O1 | 206,5 → 200,5 | 56,0 → 30,1 | 61,8 → 60,3 | 36,1 → 35,4 |
| O2 | 293,5 → 253 | 124,5 → 39,8 | 61,2 → 61,1 | 35,8 → 36,6 |
| O3 | 292,5 → 263 | 118,3 → 45,0 | 61,4 → 61,1 | 33,1 → 34,3 |

La distribución por complejidad aprovecha el reparto determinista existente. No depende del historial ni de los trabajadores, pero editar un cuerpo puede cambiar más unidades. Se mantiene experimental.

## T26 y T27 · Validación integrada y medición del consumidor

En la rama improvements-gpt se comparó NSC 6e7a35a41 junto con NSLink f043de7 contra la referencia dirigida del tag local `inicio-optimizacion-compilacion-2026-12-16`. El informe con rangos, memoria y diferencias por nivel está en `A:\optimizacion-compilacion-20261216\resultado-final.md`. La primera parte de esta bitácora se conserva en `6764bcf2f:Win64/mkdown/Optimizacion-compilacion.md`, antes del archivo de documentación 075088797.

Los 60 casos de edición y 36 de cabecera se ejecutaron correctamente, 24 por nivel de O0 a O3. Las rutas del runtime de las dos instalaciones distinguen los PDB directos. Al reenlazar con los mismos objetos y las rutas de T00 coincidieron los 60 pares EXE y PDB. También coincidieron 20 estados con reversión, 20 de genéricos, 36 de interoperabilidad, 12 de destrucción y los pares de uno y cuatro trabajadores en 24 ejecuciones de depuración. El control y el candidato de NSLink pasan 29 de 30 suites, con la misma discrepancia en DriverSdkTests.cpp, línea 218.

Con tres repeticiones por nivel y CTest en ambos lados, las medianas de invocación tras una edición de cuerpo fueron 192,7 → 179,0 ms en O0, 192,4 → 185,6 en O1, 198,8 → 190,9 en O2 y 197,4 → 190,2 en O3. Las diferencias de firma en O0 y de cabecera modificada en O1 son inciertas. La caché por función, las particiones de depuración y el almacenamiento incremental del enlazador conservan selección explícita por sus costes o diferencias de producto. Se mantienen las rutas completas.
