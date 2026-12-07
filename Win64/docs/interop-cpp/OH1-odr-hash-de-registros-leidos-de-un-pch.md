# OH1 — El odrHash de un registro leído de un .pch no coincide con el del texto

Fecha: 2026-12-06. Binario de referencia: fcada0f0 (diez sitios de snippet sobre el .pch). La comprobación se
hizo con una traza temporal añadida a `collectRecords` y retirada después. El código quedó como en fcada0f0;
el binario instalado en el prefijo privado es d57702f3.

## Resultado

Para algunos registros, el odrHash depende de la procedencia. Un registro leído de un .pch puede dar un
hash distinto del mismo registro parseado desde el texto. Por eso **no se cablearon** `synthetic-declarations`
ni `variable-template-accessor`.

## Cómo se comprobó

- Proyecto propio `Z:\temp\afterburner\odrtest-r3`:
  - Header `inc/odr.h` con `<string>`, `<vector>`, `<memory>`, `<map>`, `<functional>` y registros propios
    con campos, inicializadores, miembros estáticos, métodos, bases virtuales, anidados y plantillas.
  - Corrida en frío: sesión de texto completo; publica el índice.
  - Corrida caliente: `Program.ns` instancia `OdrBox<double>`. Eso hace que `IndexedCppSession` materialice la
    sesión viva con `-include-pch`; la traza mostró `cpp.session.pch-materialize 1` y
    `cpp.materialize.by-operation.instantiateTemplate 1`. Esa sesión vuelve a proyectar los registros desde el
    .pch: en la traza aparecen con `isFromASTFile() == 1`.
- La traza escribía, por registro, la USR, el odrHash calculado en `ClangSession.cpp:3392` y si el registro
  venía del .pch. Para los registros que diferían escribía además el hash de cada subdeclaración por separado.

## Hechos medidos

- Registros completos con odrHash: 1833 en el texto y 1834 desde el .pch, con 1833 en común.
  **6 dan un hash distinto**:

  | Registro | Origen |
  |---|---|
  | `std::_Asan_aligned_pointers` | STL de MSVC |
  | `std::_Container_base12` | STL de MSVC |
  | `std::_Basic_container_proxy_ptr12` | STL de MSVC |
  | `__std_type_info_data` | STL de MSVC |
  | `OdrInit` | propio |
  | `OdrStl` | propio |

  La corrida anterior sobre `odrtest` con el binario de traza mostró los mismos 6.
- En los 6, **cada subdeclaración da el mismo hash** en las dos procedencias. Esto vale para campos (con su
  inicializador y su tipo), variables estáticas, métodos y accesos.
  - Para los métodos, el `getODRHash()` guardado en el .pch es igual al recalculado (`AddFunctionDecl`).
  - Ningún miembro falta ni sobra: el número de subdeclaraciones es el mismo.
- Lo único que cambia es el **orden** en que `record->decls()` devuelve los miembros. En el registro leído del
  .pch salen primero todos los que no son campos y después los campos. Ejemplos:
  - `OdrInit`: texto `a, s, k, counter`; .pch `k, counter, a, s`.
  - `OdrStl`: texto `values, table, owned, shared, callback, pair, size`; .pch `size, values, table, ...`.
  - `std::_Container_base12`: texto `_Myproxy, <access>, _Orphan_all_unlocked_v3, ...`; .pch
    `<access>, _Orphan_all_unlocked_v3, ..., _Myproxy`.
- `ODRHash::AddCXXRecordDecl` (`clang/lib/AST/ODRHash.cpp:578`) hashea las subdeclaraciones en el orden de
  `decls()`. Por eso el mismo contenido en otro orden da otro hash.

## Causa: carga perezosa de Clang, por el orden y no por falta de datos

En `clang/lib/AST`, según la copia de las fuentes de Clang en `A:\llvm-project-al82dev`. No verifiqué que sea
byte a byte la misma de `C:\clang-llvm`, que es la 23.1.0, aunque el comportamiento medido coincide:

- `RecordDecl::LoadFieldsFromExternalStorage` (`Decl.cpp:5329`):
  - Se ejecuta cuando algo pide `fields()` de un registro del .pch antes que `decls()`. Por ejemplo
    `getASTRecordLayout`, o el layout de otro registro que lo contiene o deriva de él.
  - Carga **solo los campos** y los pone al principio de la cadena de la `DeclContext`.
- `DeclContext::LoadLexicalDeclsFromExternalStorage` (`DeclBase.cpp:1618`):
  - Se ejecuta más tarde, al pedir `decls()`.
  - Ve `hasLoadedFieldsFromExternalStorage()`, se salta los campos y empalma el resto **delante** de ellos:
    "Splice the newly-read declarations into the beginning of the list of declarations".
- Resultado: si algo pidió el layout o los campos de un registro antes de que se recorriera `decls()`, el
  orden léxico queda "no-campos y luego campos". Si nadie los pidió antes, se conserva el orden del fuente.
  Por eso solo difieren algunos registros: los que algo tocó antes que `collectRecords`. Por ejemplo, la base
  `_Container_base12` de los contenedores, o `OdrInit`/`OdrStl`, cuyos campos y layout se piden antes.
- Por tanto no es una deserialización incompleta: todos los miembros están y cada uno hashea igual. Tampoco se
  le pasa a ODRHash nada dependiente del orden de otra cosa. El problema es que el orden de `decls()` de un
  registro externo depende del historial de accesos de la sesión.
- Clang no tropieza con esto porque no recalcula el hash de un registro deserializado: usa el que se guardó en
  la `DefinitionData` al parsear el texto. nsc sí lo recalcula en `ClangSession.cpp:3392` sobre el registro
  ya cargado.

## ¿El camino de materialización actual ya está afectado?

**Hecho:** sí produce hashes distintos.

- `IndexedCppSession::ensureClangMaterializedLocked` abre la sesión viva con `-include-pch`.
- Desde ese momento `recordsSnapshotShared()` responde desde la sesión viva (`IndexedCppSession.cpp:288`),
  no desde el índice.
- En `odrtest-r3`, la sesión materializada reportó otro odrHash que el índice publicado del mismo header para
  los 6 registros de arriba. Esto pasa en el binario actual, sin cablear nada.

**Hecho:** con dos bibliotecas C++ en el mismo proyecto (`odrtest-r4`, que comparten la STL), las dos sesiones
se materializaron desde su .pch y coincidieron entre sí.

- En la corrida caliente hubo 1262 USR vistas en las dos sesiones y 0 desacuerdos.
- El programa compiló y dio el valor esperado (13).
- No vi ningún conflicto ni diagnóstico.

**Inferencia (no reproducida de punta a punta):** la inconsistencia se nota cuando se comparan registros de
dos sesiones y una lo da desde el índice o el texto mientras la otra lo da desde la sesión viva. También
cuando dos sesiones vivas tocaron un registro en distinto orden. Los consumidores del odrHash reaccionan así:

- `groupCppSemanticRecords` (`CppSemanticRecord.cpp:1535`): un odrHash distinto marca el grupo como
  `Conflict`. Eso es un diagnóstico falso de "record definitions conflict" para un registro idéntico.
- `refineCppRecordGroupsForPointerTransport` (`CppSemanticRecord.cpp:4404`, `:4566`): el grupo deja de ser
  `MultipleDefinitionsPointerCompatible`.
- `prepareCppRecordObservation` (`CppSemanticRecord.cpp:4961`): la misma comparación.
- La unificación estructural (`CppSemanticRecord.cpp:1676`) y `compareIndexedRecords`
  (`IndexedCppSession.cpp:1052`):
  - En `:1676` no se toma el camino rápido y se cae a la comparación estructural de Clang. Es correcta pero
    más lenta.
  - En `:1052` se contesta "distinto" sin preguntar a Clang. Ese camino solo compara índice contra índice,
    así que hoy no lo afecta la materialización.

Para que el bug sea visible hace falta que el inventario de registros se arme después de materializar una
sesión y antes de materializar la otra, o con historiales distintos. En mis dos proyectos no se dio. No
afirmo que pase en Voronoi ni en SimpleOpenGL3: no lo comprobé ahí.

## Por qué no se cablearon los dos sitios

`adoptSyntheticDeclarations` y `declareVariableTemplateAccessor` sobre el .pch reemplazan el AST de la sesión
por uno cuyos registros vienen de un .pch. Por el mecanismo de arriba, sus odrHash cambian para los registros
que se tocaron antes de `collectRecords`. Eso es lo que se vio como diferencia en el índice publicado. Cablearlos
haría que el índice publicado dependa de la procedencia, así que se quedan sobre el texto completo.

## Dirección del arreglo (no implementado)

Hacer el hash independiente del orden de carga, para que la sesión de texto y la del .pch coincidan. Hay dos
opciones:

- Forzar la carga léxica completa del registro antes de cualquier acceso a sus campos.
- Calcular el hash de nsc sobre los miembros en orden de fuente: ordenar las subdeclaraciones por
  `getLocation()` antes de hashear, en lugar de usar `AddCXXRecordDecl` tal cual.

Cualquiera de las dos cambia el odrHash publicado de los registros afectados, y con eso los índices existentes.
Es una decisión de diseño pendiente.
