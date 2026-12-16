
# Análisis incremental de NativeSharp

## T14 · Contratos, representación y despacho

El punto de partida es 6764bcf2f. El cambio en `src/Frontend/Bodies/SemanticDependencies.h` entró en el commit concurrente 075088797 al archivar la documentación anterior. El historial de T13 y anteriores sigue disponible en Git. Este documento registra los resultados sin reconstruir archivos retirados.

La dependencia de un llamador sobre una firma se separa de la que tiene sobre un cuerpo inline solicitado. Se registran las propiedades de cada miembro y las dependencias de representación por valor, el orden de campos, el tipo base, las interfaces y sus implementaciones. Los nodos de disposición y despacho se conectan mediante las identidades del modelo actual. El cierre inverso visita cada cambio una vez, con el coste logarítmico de los índices ordenados. La agrupación por nombre es conservadora. Las tablas y disposiciones reales se siguen calculando íntegramente, lo que permite comprobar el grafo antes de confiar en una recuperación parcial.

En `A:\optimizacion-compilacion-20261216\T14\extra`, 23 estados de análisis comparados con el camino limpio dieron el mismo modelo y diagnósticos. Una edición de cuerpo noinline afectó a un nodo y una forceinline a dos. Se comprobó la ambigüedad de Match, la sustitución de parámetro y el acceso privado. En `int.dump` y `long.dump`, Outer pasó de 12 a 24 bytes, la alineación de 4 a 8, Nested de 4 a 8 y End de 8 a 16. Se invalidó Take y Other permaneció fuera. En `first.dump` y `second.dump`, Derived cambió el destino de Read del miembro 1 al 3. Los volcados coincidieron con uno y cuatro hilos. Las 60 comparaciones de EXE/PDB de O0 a O3 y clang-tidy del coordinador pasaron. El beneficio temporal de la reutilización se evalúa por separado.
