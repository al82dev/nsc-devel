# AB0 — Registro de resultados de las tandas

Plan: `docs\interop-cpp\AB0-afterburner-interop-compile-speed-plan.md`. Lista de tandas:
`docs\interop-cpp\AB0-TANDAS-indivisibles.md`. Rama `interop-sdk-tandas`.

Cada renglón de la tabla es una tanda cerrada: implementada, validada de forma estática, con nsc compilado limpio
(log en `afterburner\logs\`), registrada aquí y anotada en `afterburner\state\done.txt`. Durante T001-T157 no se
prueba ni se mide nada: la columna "Sin verificar" dice lo que queda para la fase final.

## Registro

| Tanda | Fecha | Acción | Evidencia | Resultado | Sin verificar |
|---|---|---|---|---|---|
| T001 | 2026-12-05 | Crear `afterburner\` con `logs\`, `scripts\` y `state\` (`state\` ya existía con `README.txt`; no se tocó). También se creó `Z:\temp\afterburner` para TEMP/TMP. | Carpetas en disco; build `logs\build-T001-manual.log` (rc=0). El script de compilación aún no existía (T005): se tomó el candado `Z:\temp\nsc-lock` a mano y se corrió `cmake --build build-clang` con TEMP/TMP en `Z:\temp\afterburner`. | Hecho; nsc compila (rc=0). | Nada que verificar: sin cambio de código. |
| T002 | 2026-12-05 | Crear este archivo con la tabla de registro y la sección Hechos / Inferencias / No verificado. | `afterburner\AB0-results.md`; build `logs\build-T002-manual.log` (rc=0, candado a mano). | Hecho; nsc compila. Commit `3d2ccba84`. | Nada: sin cambio de código. |
| T003 | 2026-12-05 22:31 | `scripts\ab-lock.ps1`: `New-Item -ItemType Directory Z:\temp\nsc-lock` sin `-Force` (falla si existe), escribe `owner.txt` = `afterburner pid=<PID> time=<hora>`; si existe, exit 1 mostrando el dueño. | `scripts\ab-lock.ps1`; build `logs\build-T003-manual.log` (rc=0). Comprobación puntual: primera toma exit 0, segunda toma con el candado puesto exit 1 y mostró el dueño. | Hecho. | El PID anotado es el del `powershell` hijo que corre el script (informativo). |
| T004 | 2026-12-05 22:32 | `scripts\ab-unlock.ps1`: quita `Z:\temp\nsc-lock` solo si `owner.txt` empieza por `afterburner`; si no, exit 1 y lo deja; sin candado, exit 0. | `scripts\ab-unlock.ps1`; build `logs\build-T004-manual.log` (rc=0) tomado con `ab-lock` y soltado con `ab-unlock` (soltó, `Test-Path` = False). | Hecho. | Rama "dueño ajeno" no ejercitada. |
| T005 | 2026-12-05 22:32 | `scripts\ab-build-nsc.ps1 [-Tag T0NN]`: candado, TEMP/TMP=`Z:\temp\afterburner`, `A:\apps\cmake\bin\cmake.exe --build A:\nsc-devel\Win64\build-clang` (Ninja Release ya configurado, no se toca), log `logs\build-<yyyyMMdd-HHmmss>[-tag].log`, suelta el candado en `finally`, sale con el código de cmake; imprime conteo de `warning:`/`error:` del log. | `logs\build-20261205-223221-T005.log` (exit=0, 0 warnings, 0 errors). | Hecho. Desde aquí toda compilación usa este script. | — |
| T006 | 2026-12-05 22:32 | `scripts\ab-install-private.ps1`: candado, TEMP/TMP, `cmake --install build-clang --prefix A:/nsc-devel/Win64/build-clang/afterburner-prefix`, log `logs\install-<fecha>.log`, y con el candado aún tomado imprime `nsc --version` (línea "Build hash", `src\Driver\CompilerConsole.cpp:196-208`) del nsc instalado. | `scripts\ab-install-private.ps1`; build `logs\build-20261205-223249-T006.log` (exit=0). | Hecho. **No se ejecutó** (se ejecuta en la T158). | Todo el script: no se corrió. |
| T007 | 2026-12-05 22:33 | Punto de partida. Commit de la rama al empezar: `bb4b935eb7505061cc2dbbaeb601cf31c75ded9e` ("Create AB0-afterburner-interop-compile-speed-plan.md"); tras T001-T002: `3d2ccba84`. `C:\native-sharp\bin\nsc.exe --version` (con candado): "NativeSharp Compiler 1.0.0 (nsc)", **Build hash `28ef75361bb3e92f`**, 113,070,080 bytes, 2026-12-05 19:50:28. | Salida de `nsc --version`; build `logs\build-20261205-223437-T007.log` (exit=0). | Hecho. | — |
| T008 | 2026-12-05 22:34 | `final-checks.md` con los comandos de la fase final leídos del disco: compilar/enlazar (`build_tutorials.py:122-123`), chequeo semántico (HANDOVER `:107-108`), grupos A,B,D-J con rutas comprobadas, suite `nsc.cpp-interop.*` (`CMakeLists.txt:916-1031`), las siete sondas y sus `.nsproj`. | `afterburner\final-checks.md`; build `logs\build-20261205-223445-T008.log` (exit=0). | Hecho. **Hallazgo:** la suite del interop solo existe con `NSC_CPP_INTEROP_SESSION_TESTS=ON`, y `build-clang` la tiene `OFF`: la T164 necesitará un build aparte o permiso (anotado, no resuelto). El HANDOVER no tiene grupo C. | Si `nsc build` de las sondas ejecuta el `.exe`. |

## Hechos / Inferencias / No verificado

### Hechos (comprobados en disco o en una ejecución registrada)

- Rama de trabajo `interop-sdk-tandas`; `build-clang` es Ninja, `CMAKE_BUILD_TYPE=Release`,
  `CMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG` con `clang-cl` (`build-clang\CMakeCache.txt`). No se cambió.

### Inferencias

- (ninguna todavía)

### No verificado

- (se llena tanda por tanda)
