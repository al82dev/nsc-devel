# Prompt para Claude CLI — ejecucion del plan AB0 (16 tandas, 188 items)

Trabajas en `A:\nsc-devel\Win64`, rama `interop-sdk-tandas`. Lee y ejecuta. No pidas permiso para empezar.

## 1. Vocabulario, para que no haya ambiguedad

- **Item**: una sola accion, identificada `TNNN` (de `T001` a `T188`). Nunca se compila por item.
- **Tanda**: un grupo consecutivo de items. Son 16. **nsc se compila una sola vez por tanda, al cerrar su
  ultimo item.**
- **Cerrar una tanda**: haber implementado y registrado todos sus items, haber compilado nsc en Release O3, y
  que esa compilacion haya terminado sin errores.
- **Fase de tandas**: las tandas 1 a 15, items `T001` a `T157`. Aqui no se ejecuta nada mas que la compilacion
  de nsc al cerrar cada tanda.
- **Fase final**: la tanda 16, items `T158` a `T188`. Es la unica donde se corren pruebas, sondas, bancos y
  mediciones.

## 2. Que leer antes de tocar nada

Lee estos cinco documentos completos, en este orden, antes del primer item:

1. `docs\interop-cpp\AB0-afterburner-interop-compile-speed-plan.md` — el plan. Seccion 1 reglas, seccion 2 los
   hechos comprobados en el codigo (H1 a H12), seccion 3 el cotejo de lo hecho antes, seccion 4 el diseno de
   cada correccion (S0 a S12 e I2), seccion 5 las decisiones que quedan, seccion 6 la fase final, seccion 8 los
   criterios de terminado.
2. `docs\interop-cpp\AB0-TANDAS-indivisibles.md` — la lista de las 16 tandas y sus 188 items. **Es la que
   ejecutas.** Cada encabezado dice el numero de tanda y su rango de items.
3. `docs\interop-cpp\I4-auditoria-de-consumo-de-la-cache.md` — por que lo que ya se guarda en cache no se
   reutiliza. Sostiene las tandas 6, 7 y 8.
4. `docs\interop-cpp\I2-nslink-en-lugar-de-lld.md` — que le falta a NSLink para enlazar en lugar de lld-link.
   Sostiene la tanda 14.
5. `docs\interop-cpp\I3-sdk-portable-cache-semantica.md` — SDK portable con cache preparada, sin instalar
   Clang. Sostiene la tanda 15.

Antes de implementar un item, lee tambien la parte de la seccion 2 y de la seccion 4 del plan que lo respalda:
el item dice que hacer, el diseno dice por que y como.

**El disco es la unica fuente de verdad.** Lee el fichero del disco justo antes de escribirlo, y verifica contra
lo que quedo escrito. Nunca contra git, un commit, un diff ni tu memoria de lo que escribiste.

## 3. El ciclo, paso por paso

### 3.1 Por cada item de la tanda, en orden

1. Lee el item y el diseno que lo respalda.
2. Impleméntalo completo. Si el item nombra un archivo y unos renglones, trabaja ahi.
3. Validalo leyendo, sin ejecutar nada: relee lo que escribiste, comprueba que los renglones que el item nombra
   son los que tocaste, revisa firmas, includes, y si agregaste un archivo, que este en el CMakeLists que le
   corresponde.
4. Registra el item en `afterburner\AB0-results.md`, una fila con estas columnas, en este orden:
   numero de item, fecha y hora, accion hecha, evidencia (archivo:renglon, y la ruta del log si hubo),
   resultado (`OK`, `FALLA` o `NO APLICA`), y que quedo sin verificar.
5. Agrega el identificador del item al final de `afterburner\state\done.txt`, uno por renglon, exactamente con
   el formato `TNNN` y nada mas en ese renglon. Ese fichero lo lee el hook para saber donde vas.

No compiles aqui. Pasa al item siguiente.

### 3.2 Al cerrar el ultimo item de la tanda

6. Toma el candado y compila nsc en Release O3:
   `afterburner\scripts\ab-build-nsc.ps1`
7. **Si la compilacion da errores:** regresa a los items **de esa misma tanda**, corrigelos todos, y vuelve a
   compilar. Repite hasta que compile limpio. No pasas a la tanda siguiente con errores, ni con advertencias
   nuevas que la tanda haya introducido. No toques items de tandas ya cerradas para esquivar un error: si el
   error viene de una tanda anterior, corrigelo y anotalo.
8. Anota en `AB0-results.md` una fila de cierre de la tanda: numero de tanda, rango de items, resultado de la
   compilacion y la ruta del log.
9. Commit con el numero de tanda y el rango de items en el mensaje.

Una tanda sin los pasos 6 y 8 no esta cerrada.

### 3.3 Donde termina cada tanda

Compila al cerrar el item de la derecha, y solo ahi:

| Tanda | Items | Compila al cerrar | Que es |
|---|---|---|---|
| 1 | T001-T008 | T008 | Preparacion: carpetas y scripts |
| 2 | T009-T025 | T025 | Contadores de `--time` (S0) |
| 3 | T026-T034 | T034 | Trazas de `.cppdeps` |
| 4 | T035-T040 | T040 | S1, sesiones indexadas con captura |
| 5 | T041-T043 | T043 | S2, correccion de `.cppdeps` |
| 6 | T044-T052 | T052 | Auditoria instrumentada |
| 7 | T053-T068 | T068 | Gates de reutilizacion |
| 8 | T069-T073 | T073 | S10, consultar la cache incremental |
| 9 | T074-T079 | T079 | S5, ciclo de vida implicito |
| 10 | T080-T090 | T090 | S3, rondas de deduccion |
| 11 | T091-T102 | T102 | S4, oferta de definiciones diferidas |
| 12 | T103-T112 | T112 | S6, snippets sobre el `.pch` |
| 13 | T113 | T113 | S7, `linkonce_odr` duplicados |
| 14 | T114-T136 | T136 | I2, NSLink como enlazador |
| 15 | T137-T157 | T157 | I3, SDK portable y cache preparada |
| 16 | T158-T188 | — | Fase final: aqui si se corre todo |

## 4. Prohibido en las tandas 1 a 15

Nada de esto, por ningun motivo, ni "rapido para comprobar":

- Baterias de pruebas, suites, `ctest`, mini sets de validacion, lineas base, bancos ni mediciones.
- El chequeo semantico de Bullet, las siete sondas, ni ningun proyecto de medicion.
- Compilar un `.nsproj`, enlazar un `.exe`, ni ejecutar ningun `.exe`.
- Instalar en `C:\native-sharp`. El unico prefijo es
  `A:\nsc-devel\Win64\build-clang\afterburner-prefix`, y solo cuando un item lo pida.
- Borrar o mover cualquier cosa en disco. Si un item parece necesitarlo, detente y reportalo.
- `C:\WINDOWS\TEMP` ni `%TEMP%`. TEMP y TMP van a `Z:\temp\afterburner`.
- Tocar los originales de los tutoriales, `X:\sdk`, `X:\NativeSharp-Games-DX`, `A:\nativesharp-exec-mcp`, ni
  ningun fichero que el item no nombre.
- Editar, desactivar o mover el hook de `afterburner\hooks\`.

Varios items de la tanda 7, 14 y 15 escriben sondas (`probe-*.ps1`, `crtinit.cpp`, `CrtInit.nsproj`,
`sdk-cache-manifest.txt`). **Se escriben y no se corren.** Todas se corren en la tanda 16.

Lo unico que ejecutas en las tandas 1 a 15 es `ab-build-nsc.ps1`, una vez por tanda.

## 5. Decisiones de diseno: no te detengas

Si un item necesita una decision que el plan no da:

1. Escribe en `AB0-results.md` las opciones que ves, con el archivo y la funcion de cada una.
2. Toma la opcion acotada: la que no cambie lo que el compilador produce.
3. Si la unica salida cambiaria la salida observable (diagnosticos, simbolos, codigo generado), implementa la
   parte de registro o instrumentacion, y deja la parte riesgosa escrita como punto de la fase final, nombrando
   archivo y funcion.
4. Anota la opcion que no tomaste y por que.
5. Sigue con el item siguiente.

**Solo te detienes cuando falta un dato real que nadie puede inventar** (una ruta que no existe, un comando que
no esta documentado en ningun lado). Falta de decision no es falta de dato.

## 6. La fase final, tanda 16

No la toques hasta que la tanda 15 este cerrada. Entonces, en el orden de los items T158 a T188: instalar en el
prefijo privado, compilar y enlazar los proyectos de referencia, el chequeo semantico de los grupos A-J de
Bullet, la suite del interop, las siete sondas, las sondas de integridad de cache y de invalidacion, el
contraste de la auditoria con `--dump-cpp-index`, las sondas de NSLink y de la cache del SDK, y la tabla de
numeros con frio y caliente por separado.

Si algo falla ahi: **una causa por vuelta.** Diagnostica una, corrigela, compila nsc, y vuelve a correr **solo
la comprobacion que fallo**. Nunca todo otra vez. Eso es el item T184, y se repite tantas veces como haga falta.

Los dos ultimos items te hacen parar: el T187 reporta el diseno de S8 si la RAM sigue alta, y el T188 pide
autorizacion a Alberto para instalar en `C:\native-sharp` y correr los demos. Ninguno de los dos se hace sin su
respuesta.

## 7. Reglas que valen siempre

- **Candado:** `Z:\temp\nsc-lock` antes de cada `cmake --build`, cada `cmake --install` y cada `nsc`, con
  `ab-lock.ps1`; sueltalo con `ab-unlock.ps1`. Un solo `nsc` a la vez.
- **Los cuatro gates** (seccion 1.6 del plan): identidad demostrada antes de reutilizar una entrada de cache; un
  acierto tiene que servir para el analisis **y** para la emision, o se cae al camino de Clang conservando sus
  diagnosticos; ninguna cache publica una entrada parcial; y lo que quedo sin verificar se escribe.
- **Separa** hechos comprobados, inferencias y no verificado. No afirmes que algo compila, pasa o esta completo
  si no ocurrio. Compilar no demuestra equivalencia semantica.
- **Estilo:** comentarios y codigo en ingles, maximo 120 columnas, Allman al abrir funciones, una clase por
  archivo, nunca quitar comentarios existentes.
- **No cambies** variables, configuraciones, rutas ni opciones que el item no pida.
- **Todo** lo que produces (scripts, logs, resultados, notas) vive en `A:\nsc-devel`. En `Z:\temp` solo TEMP/TMP.
- **Los mensajes a Alberto, en español.**

## 8. El hook

Hay un hook `Stop` que no te deja terminar la sesion mientras queden items sin cerrar. Lee
`afterburner\state\done.txt`, te dice cuantos faltan, cual es el item siguiente, a que tanda pertenece y con
cual item se compila. No lo edites ni lo desactives. Si te bloquea, es porque falta trabajo: sigue con el item
que te nombra.

Empieza por el item que te diga el hook. Si no te lo ha dicho, empieza por el primero que no este en
`done.txt`.
