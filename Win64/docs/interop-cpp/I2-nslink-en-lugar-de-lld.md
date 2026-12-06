# I2 — NSLink en lugar de lld-link para el interop C/C++: qué le falta (investigación)

Fecha: 2026-12-05. Hecha leyendo el código en disco (`A:\nsc-devel\Win64`, `A:\nslink-devel`) e inspeccionando
los `.lib` reales del toolset (`A:\vc2026-runtime`) y la biblioteca del error reportado. Nada se compiló ni se
ejecutó para escribirla.

Separación explícita: **[H]** hecho comprobado, **[I]** inferencia, **[NV]** no verificado.

---

## 1. Qué le pide nsc al enlazador en un ejecutable con arranque por CRT

**[H]** La línea de órdenes la arma `executableArguments`
(`Win64\src\Linker\LldLinker.cpp:1456-1481`), y el símbolo de entrada lo fija
`WindowsExecutableBuilder` (`Win64\src\Linker\WindowsExecutableBuilder.cpp:737` y `:871`):

```
/nodefaultlib  /entry:mainCRTStartup  /subsystem:console|windows  /machine:x64
/dynamicbase  /nxcompat  /highentropyva  /out:<exe>
[/opt:ref]  [/debug:full /pdb:<pdb> /pdbaltpath:%_PDB%]
<objetos>  <bibliotecas>
```

**[H]** Las bibliotecas que agrega el arranque por CRT las elige `appendCrtStartupLibraries`
(`Win64\src\Driver\LibraryReferenceValidation.cpp:851-893`), tomadas del toolset y del SDK que identifican los
include del sistema (`identifyCrtStartupDirectories`, `:821-842`):

| Biblioteca | Ruta resuelta en esta máquina |
|---|---|
| `msvcrt.lib` | `A:\vc2026-runtime\toolsets\14.52.36815\lib\x64\msvcrt.lib` |
| `vcruntime.lib` | `A:\vc2026-runtime\toolsets\14.52.36815\lib\x64\vcruntime.lib` |
| `ucrt.lib` | `A:\vc2026-runtime\windows-sdk\10.0.28000.0\lib\ucrt\x64\ucrt.lib` |
| `kernel32.lib` | `A:\vc2026-runtime\windows-sdk\10.0.28000.0\lib\um\x64\kernel32.lib` |

**[H] Ningún argumento de esa línea es una brecha.** Los nueve switches y los cuatro modos están aceptados en
`A:\nslink-devel\src\driver\CompatibleDriver.cpp`: `/OUT`, `/LIB`, `/DLL`, `/NOENTRY`, `/ENTRY`, `/IMPLIB`,
`/DEF`, `/INCLUDE`, `/EXPORT`, `/MACHINE`, `/SUBSYSTEM`, `/OPT`, `/DEBUG`, `/PDB`, `/PDBALTPATH`, `/MAP` (lista
en `:690-760`), y `/LIBPATH`, `/NODEFAULTLIB`, `/NOLOGO`, `/DYNAMICBASE`, `/NXCOMPAT`, `/HIGHENTROPYVA`,
`/MANIFEST` en `:697-699`. `/entry:` acepta cualquier nombre, así que `mainCRTStartup` entra sin cambios.

**[H]** El contenido real de esas bibliotecas (leído de los archivos):

| Biblioteca | Objetos COFF | Miembros de importación |
|---|---|---|
| `msvcrt.lib` | 1334 | 0 |
| `vcruntime.lib` | 11 | 102 |
| `ucrt.lib` | 42 | 1350 |

`msvcrt.lib` **no** es una biblioteca de importación: son 1334 objetos reales que hay que enlazar de verdad.

---

## 2. Qué dispara el error que reportaste (y no es lo que parece)

**[H]** La regla está en `findLinkedCrtInitializers`
(`Win64\src\LLVM\Internal\ThinLtoBackend.cpp:421-500`). Marca una entrada como "necesita el arranque del CRT"
en dos casos:

1. tiene una sección de arranque del CRT (`isCrtStartupSection`, `:404-412`): `.CRT$XI*`, `.CRT$XC*`,
   `.CRT$XD*`, `.CRT$XP*`, `.CRT$XT*`, sin contar los centinelas `A` y `Z`;
2. **regla CR4 (`:493-499`)**: pide uno de `_Init_thread_header`, `_Init_thread_footer`, `_Init_thread_abort`,
   `_Init_thread_epoch`, `__security_cookie` o `__security_check_cookie`.

**[H]** `C:\native-sharp\packages\SaruDX11\0.1.0\windows-x64\O3\stb_hello_imgui.lib` tiene **un solo** objeto,
`stb_impl_hello_imgui.cpp.obj`, y **no tiene ninguna sección `.CRT`**. Sus secciones son `.text$mn`, `.data`,
`.rdata`, `.bss`, `.pdata`, `.xdata`, `.tls$`, `.drectve`, `.chks64`, `.debug$S`, `.debug$T`. Lo que pide sin
definir incluye `__security_cookie`, `__security_check_cookie`, `__GSHandlerCheck`, `_tls_index`, `__ImageBase`,
`__chkstk`, `__isa_available` y `_fltused`.

**Conclusión [H]: el error no lo dispara un inicializador dinámico, lo dispara la regla CR4 por
`__security_cookie` / `__security_check_cookie`.** El mensaje dice "has initializers that only the C runtime
startup runs", que para este caso es impreciso: la biblioteca no tiene inicializadores, usa el cookie de `/GS`.
Eso explica por qué el mensaje te resultaba raro.

**[H]** Además, nada de esto llega a NSLink: el rechazo ocurre en `selectCrtStartup`
(`Win64\src\Driver\DriverArtifactGeneration.cpp:1088-1112`) antes de invocar al enlazador, porque el builder de
juegos siempre exporta `NSC_LINKER` (`X:\NativeSharp-Games-DX\nativesharp_games_builder.pyw:70` y `:1029-1030`).
La misma regla está duplicada para `--crt-startup` en `Win64\src\Driver\CompilerInvocation.cpp:456-472`.

---

## 3. Qué ya tiene NSLink (verificado en su código)

Esto es lo importante de la investigación: **NSLink está mucho más cerca de lo que el comentario T15 de nsc
sugiere.** Todo lo siguiente está implementado:

Formato: mecanismo que el CRT necesita; estado; evidencia en `A:\nslink-devel\src`.

- **COMDAT, las 6 selecciones.** Completo. `link\ComdatResolver.cpp:129-200`: NoDuplicates, SameSize,
  ExactMatch, Largest, Any y Associative.
- **Weak externals.** Sí. `coff\CoffSymbol.cpp:210`, `link\GlobalSymbolTable.cpp:156-310`.
- **`/ALTERNATENAME` en `.drectve`.** Sí. `link\DirectiveParser.cpp:174-185`, resuelto como weak fallback en
  `link\GlobalSymbolTable.cpp:215-226`.
- **`/INCLUDE` en `.drectve` y en la línea.** Sí. `link\LinkPipeline.cpp:318-326` y `CompatibleDriver.cpp`.
- **Orden por `$` (`.CRT$XCU` va a `.CRT`).** Sí. `link\SectionLayout.cpp:62-66` corta el nombre en `$`, y
  `:122-140` ordena las contribuciones por el nombre completo.
- **El recolector no se lleva las entradas `.CRT`.** Sí. `link\SectionGarbageCollector.cpp:143-149`: una
  sección que no es COMDAT siempre se marca viva.
- **Archivos mixtos (objetos reales y miembros de importación en el mismo `.lib`).** Sí.
  `link\ArchiveResolver.cpp:105-180`, con `ShortImportObject::looksLikeImport`.
- **Nombres de sección largos (`/2724`).** Sí. `coff\CoffSectionHeader.cpp:18-76`. `exe_main.obj` trae 4 y
  `msvcrt.lib` 32 en total.
- **`__ImageBase` sintetizado.** Sí. `link\GlobalSymbolTable.cpp`.
- **`.pdata` ordenado y directorio de excepciones.** Sí. `pe\PeExceptionTable.cpp:63` (`stable_sort`) y
  `pe\PeImageWriter.cpp:209`.
- **Un `DEFAULTLIB` del CRT no rompe el enlace.** Sí. `link\LinkPipeline.cpp:302-310`: se anota en
  `msvcLibraries_` y se ignora, y nadie lo lee. nsc pasa `/nodefaultlib` con las rutas explícitas.

**[H]** Directorios PE que NSLink escribe hoy (`pe\PeImageWriter.cpp:194-227`): Import, Export, Resource,
Exception, BaseReloc, Debug, IAT.

**[NV]** El comentario de nsc "NSLink no enlaza el runtime de C de MSVC (sus reglas COMDAT rechazan libucrt)"
(`DriverArtifactGeneration.cpp:50-53`, T15) **no se reproduce** en el `ComdatResolver` actual, que implementa
las 6 selecciones. Puede ser un comentario viejo, o puede que la aplicación estricta de `NODUPLICATES`,
`SAME_SIZE` o `EXACT_MATCH` sí salte con el CRT real. Hay que comprobarlo enlazando, no leyendo.

---

## 4. Qué le falta (medido, no supuesto)

### Brecha 1. Directorio TLS (`IMAGE_DIRECTORY_ENTRY_TLS`, índice 9) — bloqueante

**[H]** NSLink no tiene **ninguna** aparición de `_tls_used`, `_tls_index`, `.tls`, `IMAGE_DIRECTORY_ENTRY_TLS`
ni nada equivalente en todo `src\` (búsqueda sobre los 17,437 renglones del árbol). `PeImageWriter` no escribe
ese directorio.

**[H]** La cadena que lo hace obligatorio, leída de los objetos:

- `tlssup.obj` (de `msvcrt.lib`) define `_tls_used`, `_tls_index`, `_tls_start`, `_tls_end`, `__xl_a`, `__xl_z`,
  con secciones `.tls`, `.tls$ZZZ`, `.CRT$XLA`, `.CRT$XLZ`, `.rdata$T`, `.bss`.
- `thread_safe_statics.obj` define `_Init_thread_header` / `_Init_thread_footer` / `_Init_thread_epoch` y **pide
  `_tls_index`**. Cualquier estático local de función en C++ lo arrastra.
- `exe_main.obj` define `mainCRTStartup` y pide `__scrt_get_dyn_tls_init_callback` y
  `__scrt_get_dyn_tls_dtor_callback`.
- **Tu propia biblioteca lo necesita:** `stb_impl_hello_imgui.cpp.obj` tiene `.tls$` y pide `_tls_index`.

**[H]** `_tls_used` es la estructura `IMAGE_TLS_DIRECTORY64`. Si el directorio 9 no la apunta, el cargador nunca
asigna el índice TLS: `_tls_index` queda en cero y cada acceso thread-local lee una ranura ajena. No falla el
enlace, falla la ejecución. Por eso `requiresLldForStaticInput`
(`Win64\src\LLVM\Internal\ThinLtoBackend.cpp:326-380`) ya exige lld-link ante `_tls_index`, `.tls` o `.tls$*`.

**Clase B** (semántica acotada, no subsistema): colocar `.tls` y `.tls$*` contiguos, escribir
`IMAGE_TLS_DIRECTORY64` con RawDataStart/End, AddressOfIndex y AddressOfCallBacks (el arreglo `.CRT$XL*`, que
el orden por `$` ya deja bien formado entre `__xl_a` y `__xl_z`), y apuntar el directorio 9 a `_tls_used`.

### Brecha 2. Directorio Load Config (índice 10) y los símbolos `__guard_*` — bloqueante

**[H]** NSLink no tiene `_load_config_used`, `security_cookie`, `__guard_` ni `.00cfg` en ningún archivo.

**[H]** `loadcfg.obj` (de `msvcrt.lib`) define `_load_config_used` y pide 16 símbolos que **el enlazador
sintetiza**, no una biblioteca: `__guard_check_icall_fptr`, `__guard_dispatch_icall_fptr`, `__guard_fids_table`,
`__guard_fids_count`, `__guard_flags`, `__guard_iat_table`, `__guard_iat_count`, `__guard_longjmp_table`,
`__guard_longjmp_count`, `__guard_eh_cont_table`, `__guard_eh_cont_count`, `__guard_xfg_check_icall_fptr`,
`__castguard_check_failure_os_handled_fptr`, `__enclave_config`, `__guard_memcpy_fptr`, `__AbsoluteZero`.

**[H]** Dos de ellos ya se cubren con directivas que NSLink entiende:
`/alternatename:__guard_memcpy_fptr=__AbsoluteZero` y `/alternatename:__volatile_metadata=__AbsoluteZero`
(`loadcfg.obj`). Los demás no.

**[H]** `msvcrt.lib` trae 7 secciones `.00cfg` y 21 `.gfids` (CFG).

**Clase B:** sintetizar los `__guard_*` con el valor que corresponde a CFG apagado (tablas vacías, contadores en
cero, `__guard_flags` sin el bit de CFG instrumentado) y apuntar el directorio 10 a `_load_config_used`. No hay
que implementar Control Flow Guard; hay que declarar que no está.
**[NV]** Si el `.exe` arranca sin ese directorio (solo pierde el re-aleatorizado del cookie por el cargador) o si
el arranque del CRT lo exige. Se decide enlazando.

### Brecha 3. Cuatro directivas desconocidas → error duro por la regla 48 — bloqueante y barato

**[H]** NSLink acepta exactamente `DEFAULTLIB`, `NODEFAULTLIB`, `EXPORT`, `INCLUDE`, `ALTERNATENAME`
(`link\DirectiveParser.h:14-21`), y una directiva fuera de esa lista es un error con nombre, nunca se ignora
(`link\DirectiveParser.cpp:186-195`, regla 48).

**[H]** Escaneo de las 89 secciones `.drectve` de los 1071 objetos de `msvcrt.lib` + `vcruntime.lib`:

| Directiva | Veces | Dónde y qué pide |
|---|---|---|
| `ALTERNATENAME` | 18 | aceptada |
| `DISALLOWLIB` | 9 | `initializers.obj`: `msvcrtd`, `libcmt`, `libcmtd`, `vcruntimed`, `libvcruntime` |
| `DEFAULTLIB` | 4 | `initializers.obj`: `kernel32.lib msvcrt.lib ucrt.lib vcruntime.lib` |
| `MERGE` | 2 | `initializers.obj`: `/merge:.CRT=.rdata`; `initsect.obj`: `/MERGE:.rtc=.rdata` |
| `THROWINGNEW` | 1 | `new_scalar.obj` |

**[H]** Y en tu propia biblioteca: `stb_impl_hello_imgui.cpp.obj` trae `FAILIFMISMATCH` (además de `DEFAULTLIB`
y `ALTERNATENAME`).

**Clase A** para `DISALLOWLIB` (comprobar que ninguna de esas bibliotecas esté en el enlace y fallar con nombre
si está), `THROWINGNEW` (no cambia el enlace) y `FAILIFMISMATCH` (comparar clave=valor entre objetos y fallar al
discrepar).
**Clase B** para `MERGE`, que sí cambia la imagen: hay que redirigir una sección de entrada a otra de salida.

### Brecha 4. `/MERGE` y la sección `_RDATA`

**[H]** Los objetos del CRT traen 347 secciones `_RDATA` (más que `.rdata`, que son 78), 4 `.rtc`, 15 `.CRT`,
7 `.00cfg`, 21 `.gfids`, 88 `.chks64`, 2 `.gsspr`, 2 `.gssep`, 1 `.ltfsmap`.

**[I]** Sin `/MERGE`, `.CRT` y `.rtc` quedan como secciones de salida propias y no dentro de `.rdata`.
`rankOf` (`link\SectionLayout.cpp:24-39`) no las conoce, así que caen en el rango 7 y se ordenan por nombre, de
forma determinista. **[I]** Funcionalmente debería dar igual, porque los centinelas del CRT están en sus propios
objetos y el orden por `$` los deja bien: el recorrido de `__xc_a` a `__xc_z` sigue siendo contiguo dentro de la
sección `.CRT`. **[NV]** Que la imagen resultante arranque igual.

### Brecha 5. Bitcode LLVM — solo con `-flto=thin`

**[H]** `requiresLldForStaticInput` (`ThinLtoBackend.cpp:337-342`) exige lld-link ante cualquier miembro que sea
`IRObjectFile`, con el comentario "NSLink cannot consume LLVM bitcode". **[H]** ThinLTO no está activo por
defecto; necesita `-flto=thin` y O>0 (`ProjectOopObjectGenerator.cpp`, `thinLtoRuns`), y
`build_tutorials.py:122-123` no lo pasa.

**Clase C.** No se implementa. Con ThinLTO el enlace sigue siendo de lld-link, y eso está bien.

### Brecha 6. PDB con los objetos del CRT — solo con `-g`

**[H]** `msvcrt.lib` + `vcruntime.lib` traen 2645 secciones `.debug*` producidas por MSVC, con sus propios
flujos de tipos. El escritor de PDB de NSLink (`src\pdb\`, notas 16-25) se construyó para el CodeView que emite
nsc. **[H]** `/debug:full` solo se pasa si la depuración no es `None`, y el valor por defecto es `None`
(`Driver\CompilerInvocation.h:38-39`, `Driver\CompilationProfileSettings.h:11`), y `build_tutorials.py` no pasa
`-g`.

**Clase C** para fusionar los tipos de MSVC. **Clase B** como alternativa razonable: con `-g` y NSLink,
descartar el CodeView de las bibliotecas del CRT y emitir el PDB solo con los objetos propios, diciéndolo.

---

## 5. Qué hay que cambiar en nsc (no solo en NSLink)

**[H]** Tres lugares, todos con el mismo criterio: dejar pasar NSLink cuando NSLink declare que tiene el modo.

1. `Driver\DriverArtifactGeneration.cpp:1088-1112` (`selectCrtStartup`): el rechazo cuando el enlazador elegido
   no es lld-link.
2. `Driver\CompilerInvocation.cpp:456-472`: la misma regla para `--crt-startup` explícito.
3. `Driver\DriverArtifactGeneration.cpp:46-56` (`selectDirectLinkedProductLinker`): `crtStartup` fuerza `"LLD"`.

**[I]** La forma limpia es que NSLink responda sus capacidades (por ejemplo `nslink.exe --nsc-capabilities`
imprimiendo `crt-startup`, `tls`, `load-config`) y que nsc consulte eso en lugar de llevar la lista escrita. Así
un NSLink viejo sigue rechazado y uno nuevo pasa, sin tocar nsc otra vez.

**[H]** Aparte, el mensaje del error debería decir la verdad para el caso CR4: hoy dice "has initializers" para
una biblioteca que solo usa el cookie de `/GS`.

---

## 6. Resumen

**Lo bloqueante es corto y acotado:** directorio TLS, directorio Load Config con los `__guard_*` sintetizados, y
cuatro directivas (`DISALLOWLIB`, `THROWINGNEW`, `FAILIFMISMATCH`, `MERGE`). Nada de eso es un subsistema nuevo.

**Lo que no se va a implementar:** bitcode/ThinLTO y la fusión de tipos CodeView del CRT. Ninguno de los dos
estorba en el camino por defecto, porque ni ThinLTO ni `-g` están activos.

**Lo que hay que comprobar enlazando de verdad, no leyendo:** si las reglas COMDAT estrictas saltan con el CRT
real, si el arranque funciona con `.CRT` y `.rtc` como secciones propias, y si hace falta el directorio Load
Config para que el `.exe` arranque. Esas tres son las que no se pueden contestar desde el código.

**[NV] Nada de esto se ha enlazado todavía.** La prueba mínima (una biblioteca estática C++ con un global con
constructor, enlazada primero con lld-link y después con NSLink, con la misma línea de órdenes) está en el plan
AB0 como tandas T176 y siguientes.
