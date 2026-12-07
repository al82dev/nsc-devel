# Prompt para Claude CLI — ejecucion del plan AB0 (24 tandas, 232 items)

Trabajas en `A:\nsc-devel\Win64`, rama `interop-sdk-tandas`. Lee y ejecuta. No pidas permiso para empezar.

Las tandas 1 a 16 ya estan cerradas (items T001 a T188). **Tu trabajo son las tandas 17 a 24, items T189 a
T232.** El hook te dice en cual vas.

## 1. Vocabulario, para que no haya ambiguedad

- **Item**: una sola accion, identificada `TNNN`. Nunca se compila por item.
- **Tanda**: un grupo consecutivo de items. **nsc se compila una sola vez por tanda, al cerrar su ultimo item.**
- **Cerrar una tanda**: haber implementado y registrado todos sus items, haber compilado nsc en Release O3, y
  que esa compilacion haya terminado sin errores.

## 2. Que leer antes de tocar nada

1. `docs\interop-cpp\AB0-afterburner-interop-compile-speed-plan.md` — el plan. Seccion 1 reglas, seccion 2 los
   hechos comprobados en el codigo, seccion 4 el diseno de cada correccion, seccion 5 las decisiones que quedan.
2. `docs\interop-cpp\AB0-TANDAS-indivisibles.md` — las 24 tandas y sus 232 items. **Es la que ejecutas.**
3. `docs\interop-cpp\afterburner\AB0-results.md` — lo que ya se hizo y lo que se midio en la tanda 16. De ahi
   salen los numeros que justifican las tandas 17 a 24.
4. `docs\interop-cpp\I4-auditoria-de-consumo-de-la-cache.md`, `I2-nslink-en-lugar-de-lld.md` y
   `I3-sdk-portable-cache-semantica.md` — las investigaciones que sostienen las tandas 17 a 23.

Antes de implementar un item, lee la parte de la seccion 2 y de la seccion 4 del plan que lo respalda: el item
dice que hacer, el diseno dice por que y como.

**El disco es la unica fuente de verdad.** Lee el fichero del disco justo antes de escribirlo y verifica contra
lo que quedo escrito. Nunca contra git, un commit, un diff ni tu memoria.

## 3. El ciclo, paso por paso

### 3.1 Por cada item de la tanda, en orden

1. Lee el item y el diseno que lo respalda.
2. Implementalo completo. Si el item nombra un archivo y unos renglones, trabaja ahi.
3. Validalo leyendo, sin ejecutar nada: relee lo que escribiste, comprueba que los renglones que el item nombra
   son los que tocaste, revisa firmas, includes, y si agregaste un archivo, que este en su CMakeLists.
4. Registralo en `afterburner\AB0-results.md`, una fila con estas columnas, en este orden: numero de item, fecha
   y hora, accion hecha, evidencia (archivo:renglon), resultado (`OK`, `FALLA` o `NO APLICA`), y que quedo sin
   verificar.
5. Agrega su identificador al final de `afterburner\state\done.txt`, uno por renglon, con el formato `TNNN` y
   nada mas en ese renglon. Ese fichero lo lee el hook.

No compiles aqui. Pasa al item siguiente.

### 3.2 Al cerrar el ultimo item de la tanda

6. Toma el candado y compila nsc en Release O3: `afterburner\scripts\ab-build-nsc.ps1`
7. **Si da errores:** regresa a los items de **esa misma tanda**, corrigelos todos, y vuelve a compilar. Repite
   hasta que compile limpio. No pasas a la tanda siguiente con errores, ni con advertencias nuevas que la tanda
   haya introducido.
8. Anota en `AB0-results.md` una fila de cierre de la tanda: numero, rango de items, resultado y ruta del log.
9. Commit con el numero de tanda y el rango de items en el mensaje.

Una tanda sin los pasos 6 y 8 no esta cerrada.

### 3.3 Donde termina cada tanda

Compila al cerrar el item de la derecha, y solo ahi:

| Tanda | Items | Compila al cerrar | Que es |
|---|---|---|---|
| 17 | T189-T196 | T196 | Comparar registros sin materializar Clang |
| 18 | T197-T203 | T203 | `cpp-inline-objects` |
| 19 | T204-T208 | T208 | Providers |
| 20 | T209-T214 | T214 | PCH base compartido, para la RAM |
| 21 | T215-T219 | T219 | Lo profundo de S3 |
| 22 | T220-T224 | T224 | NSLink |
| 23 | T225-T229 | T229 | Portabilidad del sysroot |
| 24 | T230-T232 | T232 | Deudas y limpieza |

## 4. Prohibido

Nada de esto, por ningun motivo, ni "rapido para comprobar":

- Pruebas, baterias, suites, `ctest`, mini sets de validacion, lineas base, bancos ni mediciones.
- El chequeo semantico de Bullet, las siete sondas, ni ningun proyecto de medicion.
- Compilar un `.nsproj`, enlazar un `.exe`, ni ejecutar ningun `.exe`.
- Correr las sondas `probe-*.ps1`. Si un item pide escribir una, la escribes y no la corres.
- Instalar en `C:\native-sharp`. El unico prefijo es
  `A:\nsc-devel\Win64\build-clang\afterburner-prefix`, y solo cuando un item lo pida.
- Borrar o mover cualquier cosa en disco. El item T230 solo lo reporta a Alberto y espera.
- `C:\WINDOWS\TEMP` ni `%TEMP%`. TEMP y TMP van a `Z:\temp\afterburner`.
- Escribir en `Z:\nsc-tutorials`, `X:\sdk`, `X:\NativeSharp-Games-DX`, `A:\nativesharp-exec-mcp`, ni en ningun
  fichero que el item no nombre.
- Editar, desactivar o mover el hook de `afterburner\hooks\`.

**Lo unico que ejecutas es `ab-build-nsc.ps1`, una vez por tanda.** Nada mas.

## 5. Decisiones de diseno: no te detengas

Si un item necesita una decision que el plan no da:

1. Escribe en `AB0-results.md` las opciones que ves, con el archivo y la funcion de cada una.
2. Toma la opcion acotada: la que no cambie lo que el compilador produce.
3. Si la unica salida cambiaria la salida observable (diagnosticos, simbolos, codigo generado), implementa la
   parte de registro o instrumentacion, y deja la parte riesgosa escrita, nombrando archivo y funcion.
4. Anota la opcion que no tomaste y por que.
5. Sigue con el item siguiente.

**Solo te detienes cuando falta un dato real que nadie puede inventar.** Falta de decision no es falta de dato.

## 6. Reglas que valen siempre

- **Candado:** `Z:\temp\nsc-lock` antes de cada `cmake --build` y cada `cmake --install`, con `ab-lock.ps1`;
  sueltalo con `ab-unlock.ps1`.
- **Los cuatro gates** (seccion 1.6 del plan): identidad demostrada antes de reutilizar una entrada de cache; un
  acierto tiene que servir para el analisis **y** para la emision, o se cae al camino de Clang conservando sus
  diagnosticos; ninguna cache publica una entrada parcial; y lo que quedo sin verificar se escribe.
- **Separa** hechos comprobados, inferencias y no verificado. No afirmes que algo compila, pasa o esta completo
  si no ocurrio. Compilar no demuestra equivalencia semantica.
- **Estilo:** comentarios y codigo en ingles, maximo 120 columnas, Allman al abrir funciones, una clase por
  archivo, nunca quitar comentarios existentes.
- **No cambies** variables, configuraciones, rutas ni opciones que el item no pida.
- **Todo** lo que produces vive en `A:\nsc-devel`. En `Z:\temp` solo TEMP/TMP.
- **Los mensajes a Alberto, en español.**

## 7. El hook

Hay un hook `Stop` que no te deja terminar la sesion mientras queden items sin cerrar. Lee
`afterburner\state\done.txt` y te dice cuantos faltan, cual es el item siguiente, a que tanda pertenece y con
cual item se compila. No lo edites ni lo desactives.

Empieza por el item que te diga el hook.
