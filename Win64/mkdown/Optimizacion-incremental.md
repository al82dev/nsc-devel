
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
