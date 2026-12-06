# I4 — Auditoría de consumo de la caché: la información está y no se consulta

Fecha: 2026-12-05. Método propuesto por Alberto: partir de lo que ya existe, auditar el consumo, contrastar los
eventos contra el contenido del `.nscppidx`, optimizar por fases empezando por lo que más tiempo consume, y medir
después de cada cambio con los mismos proyectos. Esta investigación es el paso previo: qué se encontró al aplicar
ese encuadre al código.

Separación explícita: **[H]** hecho comprobado, **[I]** inferencia, **[NV]** no verificado.

**Resultado corto: el encuadre era correcto y además corrige un documento mío.** En `I3` escribí que guardar las
instanciaciones ya deducidas "sería una extensión nueva del formato". Es falso: ya existe, se llama `.nscppinc`,
y en el camino más caliente **se escribe y nunca se lee**.

---

## 1. Lo que ya está almacenado (y que yo había dado por faltante)

**[H]** `include\nativesharp\Interop\CppIncrementalTemplateCache.h:18-20`, comentario T15-04 del propio código:

> Per-project incremental store (`<project>/obj/nativesharp/cpp-cache/<key>.nscppinc`) persisting deduced C++
> template instantiations, macro call signatures, and integer constant expression evaluations. Automatically
> invalidated when the base `.nscppidx` configHash changes.

**[H]** Guarda dos mapas: `instantiations_` (clave canónica construida por `makeTemplateKey` a partir de etiqueta
de clase, nombre, si es función, argumentos deducidos, argumentos explícitos y sitio de llamada de macro) y
`intConstExprs_` (expresión a valor con signo, donde un valor ausente significa que Clang la rechazó). Se carga
con `load` validando el `configHash`, y se escribe con `saveAtomic`.

**[H]** Y el `.nscppidx` guarda, como ya se documentó en `I3`: por registro, nombre, nombre calificado, USR,
clase, acceso, si está completo, `sizeBits`, `alignmentBits`, `odrHash`, número de campos y de métodos; y por
sesión, huella de preprocesado, semántica de `volatile` de Microsoft, nombres de plantillas miembro, registros
que las tienen, expansiones de macros identificador, y procedencia de macros y de plantillas de función.

**Conclusión [H]: no falta almacenamiento. Lo que falla es el consumo.** Exactamente la hipótesis.

---

## 2. Los tres defectos de consumo encontrados

### D-A. La caché incremental nunca llega a existir en un build normal

**[H]** El `.nscppinc` se crea en un solo sitio: `Interop\Cpp\CppCachedSessionFactory.cpp:133`,
`incrementalPath = *config_.localCacheDir / (key + ".nscppinc")`, dentro del **camino de acierto del índice**, y
se pasa al constructor de `IndexedCppSession` (`IndexedCppSession.cpp:12-29`, que lo carga validando el
`configHash`).

**[H]** Ese camino de acierto no se recorre nunca en un build normal, por el bypass de
`CppCachedSessionFactory.cpp:94-101` cuando `capturePreprocessingFingerprint` está activo, que es el valor por
defecto (H1 del plan AB0).

**Consecuencia [H]: hoy no se guarda ni se reutiliza ninguna deducción de plantilla ni ninguna evaluación de
constante, en ninguna compilación.** No es que la caché falle: no se construye. Y es el mismo bypass, no un
segundo problema.

### D-B. En el camino más caliente la caché es de solo escritura

**[H]** `IndexedCppSession` consulta la caché antes de materializar Clang en tres operaciones:

| Operación | Consulta | Renglón |
|---|---|---|
| `instantiateTemplate` (clave `inst`) | sí | `IndexedCppSession.cpp:665` |
| `deduceClassTemplate` (clave `ctad`) | sí | `:695` |
| `evaluateIntegerConstantExpression` | sí | `:641` |

**[H]** Y **no** la consulta, aunque sí escribe el resultado, en estas cuatro:

| Operación | Clave que escribe | Renglón donde escribe | Consulta |
|---|---|---|---|
| `deduceFunctionTemplateCall` | `fn` | `:725-726` | ninguna |
| `deduceFunctionTemplateCallWithExplicit` | `fn-exp` | `:741-743` | ninguna |
| `deduceFunctionMacroCall` | `macro` | `:758-759` | ninguna |
| `deduceFunctionMacroCallsBatch` | por elemento | `:776-778` | ninguna |

**[H]** El cuerpo de `deduceFunctionTemplateCall` (`:716-729`) llama `ensureClangMaterializedLocked()` en la
primera línea útil, pide la deducción a Clang y solo después graba el resultado. No hay `findInstantiation`
antes.

**[H]** Y esas cuatro son justamente las que usa el bucle caro: `deduceCppTemplateCalls`
(`Frontend\ProjectCompilation.cpp:2019`) es lo que se repite hasta 8 rondas
(`:2466-2516`, H3 del plan AB0).

**Consecuencia [H]: incluso con la caché encendida, la deducción de plantillas de función y de llamadas a macros
pagaría el precio completo, y además escribiría en disco un resultado que nadie va a leer.** Esto solo se podía
ver mirando el consumo, no el contenido.

### D-C. Materializar Clang una vez apaga el índice para todo lo demás

**[H]** `ensureClangMaterializedLocked` (`IndexedCppSession.cpp:74-135`), al final, invalida **todas** las
cachés de instantáneas del índice: `freeFunctionsCache_`, `recordsCache_`, `typeAliasesCache_`, `enumsCache_`,
`globalsCache_`, `namespacesCache_`, `macrosCache_` y `templatesCache_`.

**[H]** Y cada consulta de instantánea pregunta primero por la sesión viva. Por ejemplo
`recordsSnapshotShared` (`:204-212`):

```
if (clangSession_) return clangSession_->recordsSnapshotShared();
if (!recordsCache_) recordsCache_ = ... reader_.readAllRecords();
```

El mismo patrón está en las instantáneas de funciones libres, alias, enums, globales, namespaces, macros y
plantillas.

**[I]** La razón de que esté así es correcta y está escrita en el código: una vez que Clang vive, puede crear
instanciaciones nuevas, y el índice se quedaría atrás. Pero el efecto es de todo o nada: **la primera deducción
de plantilla convierte la sesión en una sesión de Clang viva, y el índice deja de usarse para el resto de la
compilación.** Esa es, con nombre y renglón, la razón estructural de que "el frontend no siempre los puede
reutilizar".

**[I]** Hay un camino intermedio que el diseño permite y no usa: el índice ya lleva `odrHash` y una generación
(`astGeneration`, `baseGeneration_`). Se podría servir desde el índice lo que Clang no haya tocado y pedir a
Clang solo lo que cambió, en lugar de descartarlo todo. Medir antes de decidir.

### D-D. Las constantes de macro no tienen caché, ni siquiera escritura

**[H]** `evaluateObjectMacroConstant` (`:619-624`) y `evaluateObjectMacroConstantsBatch` (`:626-634`)
materializan Clang y no tocan la caché incremental en ningún sentido. El único mapa de constantes que existe es
`intConstExprs_`, para `evaluateIntegerConstantExpression`, que es otra operación.

**[I]** Una constante de macro objeto es determinista para una configuración dada, así que es cacheable con la
misma clave de configuración. **[NV]** Cuánto pesa en los proyectos reales; sale de la auditoría.

---

## 3. Qué hay que instrumentar (el paso 2 del método)

Los contadores de la tanda S0 del plan AB0 cuentan **eventos** (`full-parse`, `index-hit`, rondas, objetos). No
contestan las tres preguntas de la auditoría. Hacen falta tres registros más, todos detrás de `--time`:

1. **Por qué cayó al camino lento.** En cada `ensureClangMaterializedLocked` que materialice de verdad, una
   línea con la operación que lo provocó: `trace cpp-materialize <sesión> <operación>`, donde la operación es el
   nombre del método que llamó (`deduceFunctionTemplateCall`, `emitCppInlineIR`, `cFunctionAbiPlan`...). Hoy no
   se sabe cuál de las 30 operaciones fuerza la materialización.
2. **Qué símbolo faltó y por qué ruta.** En cada consulta que no se pudo servir desde el índice, una línea con
   la clave pedida y el motivo: `trace cpp-index-miss <operación> <clave> <no-consultada|ausente|incompleta>`.
   La distinción entre *no consultada* y *ausente* es la que contesta la pregunta de Alberto, y hoy no existe:
   para los cuatro casos de D-B la respuesta es siempre *no consultada*, y el código no lo dice.
3. **Qué tiene el índice.** Un volcado legible del `.nscppidx` y del `.nscppinc`
   (`nsc --dump-cpp-index <fichero>`): registros, plantillas, macros, instanciaciones y constantes guardadas,
   con sus claves. Sin esto no se puede contrastar, que es el paso 3 del método.

**[I]** Con esas tres cosas, el contraste del paso 3 es mecánico: por cada `cpp-index-miss`, buscar la clave en
el volcado. Si está, el defecto es de consulta (como D-B). Si no está, falta almacenarla, y entonces sí hay que
extender el formato.

---

## 4. Cómo cambia el orden de las optimizaciones

El plan AB0 ordenaba S3 (memorizar los providers y el índice de deducción) antes que nada del lado de la caché
de plantillas. Con lo encontrado, el orden barato cambia:

1. **S1** (encender la caché) sigue primero: sin eso no existe ni el índice ni el `.nscppinc`. Sin cambio.
2. **Nuevo, antes de S3: consultar la caché en las cuatro operaciones de D-B.** Es simétrico a lo que ya hacen
   `inst` y `ctad`, la clave canónica ya está construida, y ataca directamente el bucle de rondas. **[I]** Es el
   cambio más barato con efecto en lo más caro.
3. **La auditoría** (paso 2 y 3 del método) entre medias, para que las fases siguientes se elijan por medición y
   no por sospecha.
4. **S3, S4, S5, S6** después, en el orden que diga la medición, no el que yo escribí.
5. **D-C y D-D** solo si la auditoría los pone arriba.

**[NV]** Nada de esto se ha medido. Los números salen de los bancos B1-B6 del plan AB0, que son los mismos
proyectos antes y después, como pide el paso 5.

---

## 5. Lo que no cambia

**[H]** Las plantillas siguen necesitando a Sema para una instanciación que no esté en la caché: la caché evita
**repetirla**, no producirla. Lo que `.nscppinc` da es que la segunda compilación, y las rondas 2 a 8 de la
primera, no vuelvan a deducir lo ya deducido. Eso es mucho, y no es lo mismo que prescindir de Clang.

**[H]** La corrección semántica se verifica igual que en todo el plan: mismos diagnósticos en el chequeo
semántico de los grupos A-J de Bullet y en B1, B3 y B6 enlazando, y las sondas `x3`, `x3a`, `x3c`, `dc1`, `tr1`,
`si2` y `ba1` dando lo mismo que en la línea base, después de **cada** tanda que cambie código.
