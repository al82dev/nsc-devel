# AB0 — Comandos exactos de la fase final (T158 a T188)

Escrito en la T008 leyendo los ficheros del disco el 2026-12-05. Nada de esto se corre antes de la T158.
`<nsc>` es el nsc del prefijo privado: `A:\nsc-devel\Win64\build-clang\afterburner-prefix\bin\nsc.exe` (lo deja
ahí `scripts\ab-install-private.ps1`, T158). Cada corrida de `<nsc>` se hace con el candado
(`scripts\ab-lock.ps1` / `scripts\ab-unlock.ps1`) y con `TEMP=TMP=Z:\temp\afterburner`. Un nsc a la vez.

## 1. Proyectos de referencia (T159 a T162, T178 a T180)

Rutas comprobadas en disco:

| Proyecto | Ruta |
|---|---|
| 002 SimpleOpenGL3 | `Z:\nsc-tutorials\Bullet3-Samples\002_SimpleOpenGL3\SimpleOpenGL3.nsproj` |
| 019 VoronoiFractureDemo | `Z:\nsc-tutorials\Bullet3-Samples\019_VoronoiFracture\VoronoiFractureDemo.nsproj` |
| 039 ExampleBrowser | `Z:\nsc-tutorials\Bullet3-Samples\039_ExampleBrowser\ExampleBrowser.nsproj` |

Comando de compilar y enlazar, tal como lo arma `Z:\nsc-tutorials\Bullet3-Samples\build_tutorials.py:122-123`
(función `build`, con `cwd` = carpeta del proyecto, `CLANG = C:\clang-llvm`), cambiando solo el nsc y la salida:

```
cd <carpeta del proyecto>
<nsc> --emit-project-oop-exe <proyecto>.nsproj -O3 -o <salida>.exe --cpp-clang-root=C:\clang-llvm --time
```

- `<salida>`: `A:\nsc-devel\Win64\docs\interop-cpp\afterburner\out\<nombre>\<nombre>.exe` (no `bin-O3` del
  tutorial).
- `--time` se agrega para leer los contadores y trazas de S0, S2 y S9.
- **Hecho:** el nsc escribe la caché local en `<proyecto>\obj\nativesharp\cpp-cache`
  (`src\Driver\CompilerSession.cpp:193-213`), es decir, dentro de la carpeta del tutorial portado.
- T180 es el mismo comando **sin** `--cpp-clang-root`.
- T178 y T179: mismo comando con `NSC_LINKER` apuntando al `nslink.exe` nuevo de `A:\nslink-devel`.

## 2. Chequeo semántico de los grupos de Bullet (T162, T163)

Comando de `Z:\nsc-tutorials\Bullet3-Samples\HANDOVER-Bullet3-NativeSharp.md:107-108`:

```
<nsc> --error-limit=0 --check-project-method-bodies --progress <proyecto>.nsproj --cpp-clang-root=A:/al82dev-clang
```

El HANDOVER usa `TEMP=TMP=Z:\temp`; aquí se usa `Z:\temp\afterburner` (regla del plan). `A:\al82dev-clang\lib\clang`
existe (comprobado). Grupos (`HANDOVER...md:228-236`). **Hecho:** el HANDOVER nombra A, B, D, E, F, G, H, I y J;
no hay grupo C.

| Grupo | Proyecto (ruta comprobada) |
|---|---|
| A | `Z:\nsc-tutorials\Bullet3-Samples\001_BasicDemo\BasicExampleGui.nsproj` |
| B | `Z:\nsc-tutorials\Bullet3-Samples\037_SharedMemory\PhysicsServerExampleBullet2.nsproj` |
| D | `Z:\nsc-tutorials\Bullet3-Samples\005_Tutorial\TutorialConstantVelocity.nsproj` |
| E | `Z:\nsc-tutorials\Bullet3-Samples\021_DeformableDemo\DeformableSelfCollision.nsproj` |
| F | `Z:\nsc-tutorials\Bullet3-Samples\020_SoftDemo\SoftDemoCloth.nsproj` |
| G | `Z:\nsc-tutorials\Bullet3-Samples\033_Benchmarks\Benchmark3000Boxes.nsproj` |
| H | `Z:\nsc-tutorials\Bullet3-Samples\013_Heightfield\HeightfieldExample.nsproj` |
| I | `Z:\nsc-tutorials\Bullet3-Samples\015_Vehicles\Hinge2Vehicle.nsproj` |
| J | `Z:\nsc-tutorials\Bullet3-Samples\037_SharedMemory\PhysicsClientExampleRobotControl.nsproj` |

**Referencia "antes del plan" (inferencia):** el criterio 9 de la sección 8 pide "mismos diagnósticos que antes
del plan". Como durante las tandas no se toma línea base, la referencia disponible es el mismo comando con el nsc
congelado `C:\native-sharp\bin\nsc.exe` (build hash `28ef75361bb3e92f`, T007), corrido en la fase final.

## 3. Suite del interop del repositorio (T164)

Fuente: `A:\nsc-devel\Win64\CMakeLists.txt:916-1031`. Son las pruebas `ctest` con prefijo `nsc.cpp-interop.`:
`record-value-traits`, `record-value-operations`, `record-value-observation`, `regcall-record-plan`,
`clang-abi-probe`, `clang-variadic-pointer-probe`, `clang-variadic-pointer-reconcile`,
`clang-variadic-pointer-graph`, `session` e `incompatible-clang`.

```
ctest --test-dir <dir de build con las pruebas> -R "^nsc\.cpp-interop\." --output-on-failure
```

**Hecho, bloqueante para T164:** solo existen si `NSC_CPP_INTEROP_SESSION_TESTS=ON`, y en
`build-clang\CMakeCache.txt` está `OFF` (también `NSC_BUILD_TESTS=OFF`). Encenderlo es cambiar la configuración
de `build-clang`, que la regla 10 prohíbe si la tanda no lo pide. En la T164 hay que decidir entre configurar un
directorio de build aparte solo para las pruebas o pedir permiso a Alberto; se anota aquí para no improvisarlo.

Casos de proyecto de la matriz de interop (no Clang): `tests\interop_contract\` (README), ejercitados por
`tests\unit\Stage56C1InteropCompletionTests.cpp` y `Stage56C2C4LanguageCompletionTests.cpp` dentro de la suite
general (`NSC_BUILD_TESTS`), fuera del alcance del interop C/C++ de este plan.

## 4. Las siete sondas (T165)

Carpeta `Z:\temp\b3port\probe\`, comando del HANDOVER (`:109-110`, "solo para sondas"):

```
cd Z:\temp\b3port\probe\<sonda>
<nsc> build <proyecto>.nsproj --cpp-clang-root=A:/al82dev-clang
```

| Sonda | Proyecto |
|---|---|
| x3 | `Z:\temp\b3port\probe\x3\x3.nsproj` |
| x3a | `Z:\temp\b3port\probe\x3a\x3a.nsproj` |
| x3c | `Z:\temp\b3port\probe\x3c\ProbeX3c.nsproj` |
| dc1 | `Z:\temp\b3port\probe\dc1\ProbeDc1.nsproj` |
| tr1 | `Z:\temp\b3port\probe\tr1\tr1.nsproj` |
| si2 | `Z:\temp\b3port\probe\si2\si2.nsproj` |
| ba1 | `Z:\temp\b3port\probe\ba1\ba1.nsproj` |

**No verificado:** si `nsc build` de estas sondas ejecuta además el `.exe`; se lee en la fase final antes de
correrlas. Referencia "antes del plan": el mismo comando con `C:\native-sharp\bin\nsc.exe` (inferencia, como en §2).

## 5. Sondas propias del plan (T166 a T172, T176, T181)

`scripts\probe-invalidation.ps1`, `probe-cache-badhash.ps1`, `probe-cache-badmagic.ps1`,
`probe-cache-truncated.ps1`, `probe-cache-concurrent.ps1`, `probe-cache-interrupted.ps1` (tres veces),
`probe-cache-mapped-rename.ps1`, `probe-crtinit.ps1` y `probe-sdk-cache.ps1`. Las escriben las tandas T061-T067,
T136 y T157; el comando exacto de cada una se anota aquí cuando se escriben.
