# Tandas para cerrar la paridad del compilador Linux

Fecha: 2026-12-07. Rama `linux-compiler`, en WSL.

Cada tarea es indivisible: una sola acción con un resultado comprobable. Se marca `[x]` al terminarla. Las tareas que cambian código terminan en un commit propio.

## Contexto

- Estado: 89,4 % de la suite de paridad sin self-hosting (1024 de 1146, medición 5 del 2 de diciembre).
- Meta: 95 %.
- Unas 50 fallas están en código idéntico en los dos árboles. Si también fallan en Windows, la distancia propia de Linux ronda el 93 %.
- Medición: `ctest -C Parity -L parity` y `tools/parity_report.py`. El resultado se guarda en `Linux/docs/PARITY.md`.

## Reglas para cada tarea

- Antes de cada commit:
  - `ctest` completo;
  - si el cambio toca enlace, ABI, excepciones o runtime, también en dinámico y estático, de O0 a O3.
- Al cerrar cada tanda:
  - `ctest -C Long`;
  - `g10` dinámico y estático;
  - `cc1lto O2`;
  - una medición nueva en `PARITY.md`.
- Árbol limpio:
  - `git status --short` vacío en los dos repos;
  - nada generado se commitea;
  - las sondas van en `/root/nsc-linux-work` o en `/tmp`.
- Solo se modifica `Linux/`. `Win64/` no se toca ni se usa como referencia.
- Una falla se corrige en el compilador, nunca en la prueba.
- Commits con identidad `al82dev`, sin push, reset, rebase ni amend.
- Todo arreglo de código que también existe en Windows se anota en PROGRESS como "replicar en Windows".
- Si una tarea se atora después de dos enfoques distintos, se anota como bloqueada y se sigue con la siguiente.

## Tanda 0: preparación

- [ ] T0.1 Correr la suite de paridad completa y guardar el JUnit como `parity6-base.xml` en `/root/nsc-linux-work`.
- [ ] T0.2 Confirmar que la lista de fallas coincide con la medición 5; anotar en PROGRESS cualquier diferencia.

## Tanda 1: arreglos con causa conocida

### 1.1 Metadato de bibliotecas en la compilación en proceso

- [ ] T1.1.1 Escribir una prueba mínima que compile en proceso un proyecto con una referencia de biblioteca y falle hoy con "unknown namespace".
- [ ] T1.1.2 Llamar a `configurePrecompiledModules` desde `ProjectCompilation::compileProjectMethodBodies`.
- [ ] T1.1.3 Confirmar que pasa la prueba de T1.1.1.
- [ ] T1.1.4 Correr las 13 pruebas de etapas afectadas (51, 52-1, 52-3, 53-1 a 53-6, 54-1, 55-1, 55-3) y anotar el resultado de cada una.
- [ ] T1.1.5 Correr `project-oop-lowering` y `stage54-2.atomics` y anotar su resultado.
- [ ] T1.1.6 Commit y nota "replicar en Windows" en PROGRESS.

### 1.2 Plantilla C++ alcanzada por dos referencias

- [ ] T1.2.1 Escribir una prueba mínima: una especialización de plantilla vista desde dos `CppLibraryReference`.
- [ ] T1.2.2 Identificar con USR de Clang los records de una especialización cuando no tengan hash ODR.
- [ ] T1.2.3 Aplicar la regla L-018 a esos records usando el USR.
- [ ] T1.2.4 Confirmar que pasan la prueba de T1.2.1, TF-INTEROP-406 y TF-INTEROP-425.
- [ ] T1.2.5 Commit y nota "replicar en Windows".

### 1.3 Thunk HVA de vectorcall

- [ ] T1.3.1 Reproducir `item345` en O1 y guardar el IR del thunk.
- [ ] T1.3.2 Cambiar la carga del thunk a la alineación real del slot.
- [ ] T1.3.3 Confirmar `item345` de O0 a O3.
- [ ] T1.3.4 Commit y nota "replicar en Windows".

### 1.4 Doble free de `TryGetValue` (decisión del dueño: opción 1)

- [ ] T1.4.1 Hacer que `Dictionary.TryGetValue` guarde un clon del valor.
- [ ] T1.4.2 Hacer lo mismo en `SortedDictionary.TryGetValue`.
- [ ] T1.4.3 Hacer lo mismo en `SortedList.TryGetValue`.
- [ ] T1.4.4 Hacer lo mismo en `HashSet.TryGetValue`.
- [ ] T1.4.5 Prueba de biblioteca: `TryGetValue` con string, después `delete[]` del arreglo de salida y después destruir el diccionario, sin doble free.
- [ ] T1.4.6 Prueba de biblioteca: lo mismo con int.
- [ ] T1.4.7 Prueba de biblioteca: lo mismo con un struct.
- [ ] T1.4.8 Commit en `nativesharp-libraries` y nota "replicar en Windows".
- [ ] T1.4.9 En el compilador, rechazar que se escriba un alias prestado en un arreglo propio, con un diagnóstico que sugiera clonar.
- [ ] T1.4.10 Prueba de diagnóstico para T1.4.9.
- [ ] T1.4.11 Confirmar que `project_stage52` corre sin abortar, y quitarlo de las fallas esperadas de la matriz de ejemplos.
- [ ] T1.4.12 Marcar el punto 4 de `LANGUAGE-CHANGES.md` como aprobado.
- [ ] T1.4.13 Commit en el compilador y nota "replicar en Windows".

### 1.5 AddressSanitizer

- [ ] T1.5.1 Localizar en `/opt/clang-llvm/lib/clang/23/lib/x86_64-unknown-linux-gnu` el runtime de ASan (`.so` y `.a`) y anotar las rutas en PROGRESS.
- [ ] T1.5.2 Agregar el pase de instrumentación de ASan de LLVM al pipeline cuando se use `--sanitize-address`.
- [ ] T1.5.3 Enlazar `libclang_rt.asan` en modo dinámico.
- [ ] T1.5.4 Hacer que `--sanitize-address` en modo estático dé un error claro.
- [ ] T1.5.5 Prueba: un desbordamiento de heap detectado por ASan en dinámico.
- [ ] T1.5.6 Prueba de diagnóstico para T1.5.4.
- [ ] T1.5.7 Confirmar `integration.asan-runtime-path-validation`.
- [ ] T1.5.8 Confirmar `integration.shared-public-constructor-asan`.
- [ ] T1.5.9 Commit.

### 1.6 Bit-fields con layout System V

- [ ] T1.6.1 Escribir una sonda contra clang 23 con 10 casos de bit-fields: tipos mezclados, ancho cero, `#pragma pack` y límites de alineación.
- [ ] T1.6.2 Implementar la regla de System V: un campo no cruza el límite de alineación de su tipo.
- [ ] T1.6.3 Implementar la otra regla de System V: campos de tipos distintos comparten unidad.
- [ ] T1.6.4 Confirmar la sonda de T1.6.1 de O0 a O3.
- [ ] T1.6.5 Confirmar `item328` e `item329`.
- [ ] T1.6.6 Commit.

### Cierre de la tanda 1

- [ ] T1.7 Validación de cierre y medición 6 en `PARITY.md`.

## Tanda 2: arreglos con hipótesis fuerte

### 2.1 `item375.work-stealing` se cuelga en O1

- [ ] T2.1.1 Reproducir el cuelgue en O1 con un timeout de 60 s.
- [ ] T2.1.2 Sacar un backtrace de todos los hilos colgados (gdb o lldb, si están instalados) y guardarlo en `/root/nsc-linux-work`.
- [ ] T2.1.3 Comparar el IR de O0 contra el de O1 en las operaciones atómicas de la cola, y anotar la diferencia.
- [ ] T2.1.4 Corregir el ordering de memoria en el lowering de la operación que identificó T2.1.3.
- [ ] T2.1.5 Confirmar `item375` de O0 a O3, diez corridas seguidas sin cuelgue.
- [ ] T2.1.6 Commit y nota "replicar en Windows" si aplica.

### 2.2 Depurador

- [ ] T2.2.1 Revisar si gdb o lldb están instalados, sin instalar nada, y anotar en PROGRESS cuál se usa.
- [ ] T2.2.2 Revisar si el emisor genera `DILexicalBlock` y `DILocalVariable` en la rama DWARF.
- [ ] T2.2.3 Emitir ámbitos (`DILexicalBlock`) en DWARF.
- [ ] T2.2.4 Emitir variables locales (`DILocalVariable`) en DWARF.
- [ ] T2.2.5 Confirmar `language.t36-debug-scopes`.
- [ ] T2.2.6 Confirmar `language.t37-debug-values`.
- [ ] T2.2.7 Adaptar `debug.codeview-pdb` a su equivalente DWARF y anotar la adaptación.
- [ ] T2.2.8 Confirmar `debug.extreme-o0`.
- [ ] T2.2.9 Confirmar `debug.inline-stepping-o0`.
- [ ] T2.2.10 Confirmar `debug.assembly-stepping-o0`.
- [ ] T2.2.11 Commit.

### 2.3 NS3020 falso

- [ ] T2.3.1 Reducir `sdk.shared-control-storage` a una prueba mínima: un puntero de heap con cast, guardado en almacenamiento estático.
- [ ] T2.3.2 Propagar la procedencia de heap a través del cast en el análisis de escape.
- [ ] T2.3.3 Confirmar la prueba mínima y `sdk.shared-control-storage`.
- [ ] T2.3.4 Commit y nota "replicar en Windows".

### 2.4 Destructores globales

- [ ] T2.4.1 Anotar qué orden de destrucción exige `Linux/spec` para `global_dtors` y `__nativesharp_at_exit`.
- [ ] T2.4.2 Registrar los destructores globales con `__cxa_atexit` o en `.fini_array`, en ese orden.
- [ ] T2.4.3 Confirmar `stage37.static-initialization`.
- [ ] T2.4.4 Commit.

### Cierre de la tanda 2

- [ ] T2.5 Validación de cierre y medición 7 en `PARITY.md`.

## Tanda 3: fallas por investigar

Primero se clasifica cada falla. Después se arregla cada causa en una tarea propia, que se agrega a esta lista.

- [ ] T3.1 Leer el log de `language-service.identity` y anotar su causa.
- [ ] T3.2 Leer el log de `stage56.c8-type-root` y anotar su causa.
- [ ] T3.3 Leer el log del fixture que falla en `cc1.correctness` y anotar su causa.
- [ ] T3.4 Leer el log de `stage55-2.hardware` y anotar su causa.
- [ ] T3.5 Leer el log de `prestage56.utilities` y anotar su causa.
- [ ] T3.6 Leer el log de `emit-exe` y anotar su causa.
- [ ] T3.7 Leer el log de `harness.cases-o0` y anotar su causa.
- [ ] T3.8 Leer el log de `integration.sort-with-binary-semantics` y anotar su causa.
- [ ] T3.9 Leer el log de `integration.operator-original-39-vistas` y anotar su causa.
- [ ] T3.10 Leer el log de `integration.operator-original-70-vistas` y anotar su causa.
- [ ] T3.11 Leer el log de `language.t40.flow` y anotar su causa.
- [ ] T3.12 Leer el log de `stage50_3.owned-parameters-returns` y anotar su causa.
- [ ] T3.13 Leer el log de `freeze30-contracts` y anotar su causa.
- [ ] T3.14 Revisar si `dump-llvm-phi` espera una salida que ya no aplica y anotar la conclusión.
- [ ] T3.15 Revisar si `stage35-recovery.mir-dump` espera una salida que ya no aplica y anotar la conclusión.
- [ ] T3.16 Clasificar `compiler-suite.host-target-arm64-assembly-register-controller`: si solo prueba ARM64, marcarla n/a con su motivo.
- [ ] T3.17 Agrupar en PROGRESS las causas de T3.1 a T3.15 y ordenarlas por cuántas pruebas tumba cada una.
- [ ] T3.18 Crear una tarea de arreglo por cada causa, en ese orden. Cada una con su prueba mínima, el arreglo, la confirmación y el commit.
- [ ] T3.19 Validación de cierre y medición 8 en `PARITY.md`.

## Tanda 4: decisiones del dueño

Solo se ejecuta lo ya decidido. Lo pendiente se registra sin tocar código.

- [ ] T4.1 Buscar en `Linux/spec` la cláusula sobre `borrowed return` de un campo propio. Si existe, crear una tarea de implementación; si no, registrarlo en `LANGUAGE-CHANGES.md` como pendiente.
- [ ] T4.2 Lo mismo para una vista viva mientras su campo se sobrescribe por un receptor calculado.
- [ ] T4.3 Lo mismo para una constante con nombre como valor por omisión de un parámetro.
- [ ] T4.4 Lo mismo para un condicional entre dos clases hermanas.
- [ ] T4.5 Escribir en DECISIONS un párrafo con qué pide `item341` y qué pide `stage56.c1`, sin elegir.
- [ ] T4.6 Registrar en `LANGUAGE-CHANGES.md` como pendientes: `Span` sobre `stackalloc`, los nombres de `extern C` y `win64`/`ms_abi`, con su recomendación.
- [ ] T4.7 Si el dueño autoriza el grupo C: corregir las filas 1417 a 1419 de `suite-case-allocation.csv`.
- [ ] T4.8 Si lo autoriza: agregar TF-FRONT-537..544 y TF-LLVM-169..176 al inventario.
- [ ] T4.9 Si lo autoriza: actualizar el manifiesto del runtime de 99 a 102 símbolos.
- [ ] T4.10 Si lo autoriza: actualizar el parser de `binary-shared-view-tuple` de 10 a 11 campos.
- [ ] T4.11 Cuando exista `/root/nsc-linux-work/win64-ctest.xml`, agregar a `PARITY.md` la columna "falla también en Windows".

## Tanda 5: self-hosting en Linux

- [ ] T5.1 Listar en PROGRESS cada uso de API de Windows en la capa de host de `Linux/selfhost`.
- [ ] T5.2 Asignar a cada uso de T5.1 su reemplazo POSIX o su paquete Linux.
- [ ] T5.3 Portar a POSIX la parte de archivos y rutas.
- [ ] T5.4 Portar a POSIX la parte de procesos.
- [ ] T5.5 Portar a POSIX la parte de memoria.
- [ ] T5.6 Portar a POSIX la parte de hilos y sincronización.
- [ ] T5.7 Portar a POSIX la parte de consola y entorno.
- [ ] T5.8 Compilar el compilador self-hosted con el `nsc` de Linux, sin errores.
- [ ] T5.9 Correr las pruebas `nsc.selfhost.*` y anotar cuántas pasan.
- [ ] T5.10 Crear una tarea por cada causa de falla que quede, ordenadas por cuántas pruebas tumba cada una.
- [ ] T5.11 Validación de cierre y medición con self-hosting.

## Tanda 6: empaquetado, SDK e instalación

- [ ] T6.1 Definir en `Linux/docs` el layout de instalación: `bin/`, `lib/` (con `libnativesharp.so`) y `share/` (con los paquetes).
- [ ] T6.2 Hacer que `cmake --install --prefix` produzca ese layout.
- [ ] T6.3 Confirmar que `VerifyInstalledNativeSharp.cmake` valida el layout.
- [ ] T6.4 Generar un `.tar.gz` del layout instalado.
- [ ] T6.5 Generar un `.deb`, solo si no requiere instalar herramientas.
- [ ] T6.6 Hacer que corran las 15 pruebas del SDK que hoy no corren, y anotar cuántas pasan.
- [ ] T6.7 Hacer que corran las 14 pruebas del compilador que hoy no corren, y anotar cuántas pasan.
- [ ] T6.8 Crear una tarea por cada causa de falla que quede.
- [ ] T6.9 Validación de cierre y medición final.

## Fuera de estas tandas

- NSLink y NSAsm para Linux: son proyectos aparte. Mientras tanto el enlazador es LLD dentro de nsc.
- AVX-512: solo se puede verificar en el ensamblador hasta tener una máquina con ese soporte.

## Pendientes del dueño

- [ ] D1 Correr la suite en Windows y dejar el resultado en `/root/nsc-linux-work/win64-ctest.xml`.
- [ ] D2 Decidir entre `item341` y `stage56.c1`, con el párrafo de T4.5.
- [ ] D3 Decidir sobre `Span` sobre `stackalloc`.
- [ ] D4 Decidir si los nombres de `extern C` distinguen mayúsculas.
- [ ] D5 Decidir sobre `win64`/`ms_abi` en Linux.
- [ ] D6 Decidir las reglas del lenguaje que la especificación no cubre (T4.1 a T4.4).
- [ ] D7 Autorizar, o no, la corrección de datos de la suite (T4.7 a T4.10).

## Cambios que hay que replicar en Windows

- [ ] W1 La conversión de un literal a `const void*` (aprobada).
- [ ] W2 El rechazo de `(byte*)"literal"` (aprobado).
- [ ] W3 El clon en `TryGetValue` y el diagnóstico del alias prestado (T1.4).
- [ ] W4 Cada arreglo marcado "replicar en Windows" en PROGRESS.
