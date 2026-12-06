# I3 — SDK de C++ portable con caché semántica preparada, sin instalar Clang

Fecha: 2026-12-05. Investigación y diseño hechos leyendo el código en disco (`A:\nsc-devel\Win64`,
`A:\nslink-devel`) y la instalación real (`C:\native-sharp`, `A:\vc2026-runtime`). Nada se compiló ni se ejecutó
para escribirla.

Separación explícita: **[H]** hecho comprobado, **[I]** inferencia, **[NV]** no verificado.

Objetivo que fija Alberto: copiar el SDK más su caché a otra máquina, compilar sin instalar Clang, y que nsc
resuelva símbolos y genere llamadas desde la caché en vez de reprocesar encabezados. NSLink enlaza contra
bibliotecas C++ ya compiladas y se mantiene autónomo.

---

## 1. Lo primero: la mitad de esta arquitectura ya está construida

Esto cambia el tamaño del trabajo, así que va antes que nada.

### 1.1 Clang ya está dentro de nsc. No se instala, no se lanza

**[H]** `Win64\CMakeLists.txt:899` enlaza el interop contra `clangTooling`, `clangCodeGen` y
`clangUnifiedSymbolResolution`. Las bibliotecas internas de Clang **ya están integradas estáticamente** en
`nsc.exe`.

**[H]** nsc **no ejecuta** `clang.exe` para el interop. El único campo que guarda esa ruta es
`CppProjectSessionEnvironment::driverReferencePath`
(`include\nativesharp\Interop\CppProjectSessions.h:21`), y se usa exclusivamente como `argv[0]` del driver en
proceso: `std::vector<std::string> args{std::string(driverPath), "-E", "-dD"}`
(`src\Interop\Cpp\ClangSessionAction.cpp:201`, `:243`, `:384`). `clang.exe` ni se abre.
La única parte de nsc que sí necesita un `clang.exe` de verdad es `--sanitize-address`
(`Driver\CompilerInvocation.cpp:356`), que está fuera de este tema.

**[H]** Lo único que nsc necesita de `--cpp-clang-root` es el **directorio de recursos**:
`ClangInvocationBuilder.cpp:21-22` pasa `-resource-dir <root>/lib/clang/23` y
`-nostdinc -isystem <root>/lib/clang/23/include`, y `ClangSession.cpp:8832-8841` valida que ese `include`
exista. Son las cabeceras propias del compilador (`stddef.h`, `stdarg.h`, los intrínsecos).

**[H]** `C:\native-sharp` hoy tiene `bin`, `lib`, `packages`, `sdk`, `share`, `winsdk-symbols`, y **no** tiene
`lib\clang`. Por eso hoy es obligatorio `--cpp-clang-root=C:\clang-llvm`.

**Conclusión [H]: para dejar de depender de una instalación de Clang no hay que integrar nada. Hay que copiar
un directorio de cabeceras (`lib\clang\23\include`) dentro de `C:\native-sharp` y hacer que
`--cpp-clang-root` tenga ese valor por defecto.** Es un cambio chico con un efecto grande.

### 1.2 El modo de preparación ya existe

**[H]** `nsc --build-cpp-cache <fichero> --out-cache=<dir>`
(`Driver\CompilerActionDispatcher.cpp:433-441`, implementado en `Driver\DriverArtifactGeneration.cpp`
`Driver::runBuildCppCache`). Acepta un `.nsproj` o un **manifiesto de texto** con una lista de proyectos (una
ruta por renglón, `#` para comentarios), deriva las opciones de sesión de cada uno y construye las entradas de
caché en el directorio de salida.

**[H]** En compilación normal, `--cpp-header-cache=<dir>` alimenta
`cacheConfig.readOnlyCacheDirs` (`Driver\CompilerSession.cpp:196`), y `--no-cpp-header-cache` apaga todo. La
caché local por proyecto es `<proyecto>\obj\nativesharp\cpp-cache` (`:193-213`), y solo se fija cuando
`arguments[1]` es un `.nsproj`.

**Conclusión [H]: el modo de preparación y el consumo en solo lectura de una caché compartida ya están en el
CLI.** Lo que falta no es el modo, es que sirva de algo (§2.1) y que sea portable (§2.2).

### 1.3 La caché ya es una representación propia de NativeSharp, con Clang solo como respaldo

**[H]** `.nscppidx` no guarda un AST de Clang: guarda una representación propia. Según
`include\nativesharp\Interop\CppHeaderIndexReader.h:28-70`, por cada registro guarda nombre, nombre calificado,
USR, clase, acceso, si está completo, **`sizeBits` y `alignmentBits`** (o sea, el ABI ya resuelto),
**`odrHash`**, número de campos y de métodos; y por sesión guarda la huella de preprocesado, el número de
declaraciones de nivel superior, la semántica de `volatile` de Microsoft, los nombres de plantillas miembro, los
registros que las tienen, las expansiones de macros identificador, y la **procedencia de macros y de plantillas
de función**.

**[H]** Clang se materializa solo cuando el índice no puede responder:
`IndexedCppSession::ensureClangMaterializedLocked` (`Interop\Cpp\IndexedCppSession.cpp:74`) abre el `.pch` con
`-include-pch` y un búfer consumidor vacío (`__nsc_pch_consumer.cpp`), con apertura directa como respaldo.

**Conclusión [H]: "representación propia y apoyarse en Clang solo donde haga falta semántica C++ completa" es
exactamente el diseño que ya tiene T14/T15.** No hay que rediseñarlo. Hay que encenderlo y hacerlo portable.

---

## 2. Lo que falta de verdad

### 2.1 La caché está inerte (bloqueante absoluto)

**[H]** `CppCachedSessionFactory::open` (`Interop\Cpp\CppCachedSessionFactory.cpp:94-101`) sale directo al
parseo completo cuando `options.capturePreprocessingFingerprint` está activo, y
`Driver\PrecompiledModuleConfiguration.cpp:650` y `:669` activan esa captura siempre que la caché de artefactos
esté habilitada, que es el valor por defecto.

**Consecuencia [H]: hoy, en cualquier build normal, la caché de headers no se lee ni se escribe.** Preparar una
caché del SDK y copiarla a otra máquina no serviría de nada mientras esto no se arregle. Es la tanda S1 del plan
AB0 (T067-T081), y es requisito de todo lo de aquí.

### 2.2 La clave de la caché hashea rutas absolutas de la máquina (bloqueante para portabilidad)

**[H]** `computeCppHeaderCacheKey` (`Interop\Cpp\CppHeaderCacheKey.cpp:137-152`) combina la versión del formato,
el hash de build de nsc, la versión de Clang y el hash de configuración. Y el hash de configuración
(`normalizeCppSessionOptionsForCacheKey`, `:63-105`) **normaliza las rutas solo en mayúsculas y barras, y luego
las hashea tal cual**:

- `driverReferencePath`: la ruta de `clang.exe`, que solo se usa como `argv[0]`. No cambia la semántica, y aun
  así invalida la caché entera si cambia.
- `resourceDirectory`: cambia al mover la instalación.
- `workingDirectory`: es el `current_path()` del proceso (`CompilerSession.cpp:178`), así que compilar el mismo
  proyecto desde otro directorio ya es un fallo de caché.
- cada entrada de `includePaths`: cambia al mover el SDK.
- la ruta del fichero de entrada: cambia al mover el proyecto.

**Consecuencia [H]: copiar el SDK y su caché a otra máquina con el SDK en otra ruta da un fallo total; se
reparsea todo.** Y la verificación de frescura
(`CppHeaderIndexReader::verifyDependenciesFresh`, consumida en `CppCachedSessionFactory.cpp:115-150`) compara
rutas absolutas contra el disco, así que falla por el mismo motivo.

### 2.3 El `.pch` guarda rutas absolutas (lo más difícil)

**[I]** Un `.pch` de Clang registra las rutas de los ficheros de entrada y las valida al cargarlo. Un `.pch`
preparado en una máquina con el SDK en `A:\vc2026-runtime` no vale en otra donde el SDK esté en otro sitio.
**[NV]** El comportamiento exacto con este Clang y estas opciones; hay que probarlo.

**[H]** Lo que sí hay ya para resolverlo: nsc trabaja con el sistema de ficheros virtual de LLVM. Usa
`llvm::vfs::getRealFileSystem()` y `llvm::vfs::createPhysicalFileSystem()`
(`Interop\Cpp\ClangSessionAction.cpp:368-372`) y el commit `3aaa10b36` agregó el manejo de **cabeceras
remapeadas** con `diskSize` y `diskSha256Hex` en `.cppdeps`.

**Diseño propuesto [I]: una raíz virtual canónica.** Montar el sysroot real en una ruta virtual fija (por
ejemplo `/nsc-sysroot/vc/<versión>` y `/nsc-sysroot/clang/<versión>`) con una superposición VFS, y pasarle a
Clang siempre las rutas virtuales. Así todo lo que se graba — la clave, las dependencias del índice y las rutas
de dentro del `.pch` — queda idéntico en cualquier máquina, y lo único que cambia por máquina es el mapa de la
superposición, que se construye al arrancar. Es la misma idea que ya se usa para las cabeceras remapeadas, llevada
al sysroot completo.

### 2.4 Las plantillas son el límite honesto

**[H]** El índice guarda los nombres de las plantillas miembro, los registros que las tienen y la procedencia de
las plantillas de función, pero **no** instanciaciones: una instanciación concreta la tiene que producir Sema.
Por eso existe `deduceCppTemplateCalls` (`Frontend\ProjectCompilation.cpp:2019`) y el bucle de hasta 8 rondas
(`:2466-2516`).

**Consecuencia [I]: ninguna caché semántica, por rica que sea, evita materializar Clang en un proyecto que usa
plantillas de C++.** Lo que la caché evita es **reparsear los encabezados**, que es el costo grande; lo que
queda es la instanciación, y para eso el camino es el `.pch` (materialización barata, S6 del plan AB0) y bajar
las rondas (S3). Decir otra cosa sería prometer algo que el diseño no puede dar.

**[I]** Lo que sí puede guardar la caché, y hoy no guarda, son las instanciaciones **ya deducidas** de una
preparación anterior: la clave sería (plantilla, argumentos deducidos, configuración). Eso es una extensión
nueva del formato, no un arreglo, y solo vale la pena medir después de S3.

### 2.5 ABI, macros, opciones y versión: ya están en la clave, con un hueco

**[H]** La identidad de configuración (`CppSessionConfigurationIdentity.cpp`) y la clave incluyen el triple de
destino, el `targetCpu`, el estándar del lenguaje, las opciones, el orden de los include, `macroExpansionOnly`,
el hash de build de nsc y la versión de Clang. El ABI de cada registro va resuelto en el índice (`sizeBits`,
`alignmentBits`, `odrHash`).

**[H]** El hueco: `capturePreprocessingFingerprint` se normaliza a `false` en la clave
(`CppHeaderCacheKey.cpp:101-103`). Eso es correcto como decisión, pero hace que una entrada escrita **sin**
captura sea indistinguible de una escrita **con** captura, y la primera no lleva huella ni dependencias. Al
encender la caché (S1), una entrada vieja sin huella rompería `.cppdeps`. Por eso S1 trata como fallo la entrada
sin huella y la republica (tanda T071).

### 2.6 NSLink autónomo

**[H]** Ya investigado aparte, en `docs\interop-cpp\I2-nslink-en-lugar-de-lld.md`. Lo bloqueante es acotado:
directorio TLS, directorio Load Config con los `__guard_*` sintetizados, y cuatro directivas
(`DISALLOWLIB`, `MERGE`, `THROWINGNEW`, `FAILIFMISMATCH`). Nada de eso es un subsistema nuevo. Las bibliotecas
C++ ya compiladas contra las que enlazaría ya se empaquetan así: `C:\native-sharp\packages\SaruDX11\0.1.0\
windows-x64\O3\*.lib`.

### 2.7 El sysroot ya es portable

**[H]** `A:\vc2026-runtime` ya es un sysroot versionado y copiable: tiene `versioned-sysroot.json`, `SYSROOT.md`,
`manifest.sha256`, `toolsets\14.52.36815` y `windows-sdk\10.0.28000.0`. Esa mitad del objetivo ya está hecha.

---

## 3. Orden

Esto no se puede hacer antes que AB0, y no por gusto: **[H]** mientras la caché esté inerte (§2.1) no hay nada
que preparar ni que copiar, y mientras `.cppdeps` falle en silencio (S2 del plan) no hay forma de saber si una
caché copiada se está usando o se está ignorando.

| Paso | Depende de |
|---|---|
| Cabeceras de Clang dentro de `C:\native-sharp` y raíz por defecto | De nada. Se puede hacer ya |
| Clave y dependencias independientes de la máquina | S1 y S2 de AB0 |
| Raíz virtual canónica y `.pch` portable | Lo anterior |
| Preparación del SDK completo y verificación en otra máquina | Todo lo anterior |
| Caché de instanciaciones deducidas | S3 de AB0, y solo si la medición lo justifica |
| NSLink autónomo | I2, independiente |

---

## 4. Tandas

Este documento no lleva lista de tandas propia. Las tandas que implementan lo de arriba son las T137 a
T157 de `AB0-afterburner-interop-compile-speed-plan.md` (Clang dentro de la instalación, identidad sin rutas
de máquina, raíz virtual canónica y el manifiesto y la sonda de la caché del SDK), y las T180 y T181 de su
fase final, que son las que de verdad comprueban la portabilidad. No hay otra lista: si algo de aquí no está
en esas tandas, no está en el plan.

## 5. Resumen

**Lo que ya está:** Clang integrado estáticamente en nsc, el modo de preparación (`--build-cpp-cache`), el
consumo de caché compartida en solo lectura (`--cpp-header-cache`), la representación propia con ABI y hash ODR
(`.nscppidx`), el respaldo de Clang solo cuando hace falta (`.pch`), y el sysroot versionado y copiable.

**Lo que falta, en orden:** encender la caché (S1 de AB0), quitar las rutas de la máquina de la clave y de las
dependencias, hacer el `.pch` portable con una raíz virtual canónica, y copiar las cabeceras de recursos de Clang
dentro de `C:\native-sharp` para no depender de una instalación.

**Lo que no va a dar esta arquitectura, y conviene no prometerlo:** evitar materializar Clang en un proyecto con
plantillas. Una instanciación la produce Sema. Lo que se evita es reparsear los encabezados, que es el costo
grande; lo demás se ataca bajando las rondas de deducción y usando el `.pch`.

**[NV] Nada de esto se ha medido todavía.** Los números salen de los bancos del plan AB0.
