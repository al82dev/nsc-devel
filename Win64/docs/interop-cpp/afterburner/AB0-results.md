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
| T002 | 2026-12-05 | Crear este archivo con la tabla de registro y la sección Hechos / Inferencias / No verificado. | `afterburner\AB0-results.md`; build `logs\build-T002-manual.log`. | Ver renglón; compilación registrada abajo. | Nada: sin cambio de código. |

## Hechos / Inferencias / No verificado

### Hechos (comprobados en disco o en una ejecución registrada)

- Rama de trabajo `interop-sdk-tandas`; `build-clang` es Ninja, `CMAKE_BUILD_TYPE=Release`,
  `CMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG` con `clang-cl` (`build-clang\CMakeCache.txt`). No se cambió.

### Inferencias

- (ninguna todavía)

### No verificado

- (se llena tanda por tanda)
