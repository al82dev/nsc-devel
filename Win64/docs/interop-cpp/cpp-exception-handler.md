# Captura de excepciones C++ en Windows

Se genera un `catchpad` MSVC tipado usando el descriptor emitido por Clang. El
objeto permanece bajo el control del runtime de C++ durante el cuerpo del
manejador; `catchret` finaliza la captura tanto en una salida normal como en
una salida estructurada. La seleccion de personalidad se conserva por funcion
y no se limpia el estado de excepcion de NativeSharp al salir de una captura
C++.

Se admiten capturas C++ anidadas en regiones protegidas y dentro de un
manejador, incluida la propagacion a un manejador de la misma funcion. Se
admiten regiones de limpieza con destructores. Siguen rechazados los filtros,
`finally`, corutinas y la mezcla con capturas NativeSharp. La verificacion de instrucciones impide combinar el
despacho de C++ con filtros SEH de NativeSharp en la misma funcion.

Se verifico un tipo derivado con herencia multiple capturado por su clase base,
incluido el ajuste de direccion, la destruccion exactamente una vez y tanto la
salida normal como el retorno desde el manejador en O0, O1, O2 y O3. Tambien
se verifico una segunda excepcion lanzada durante el manejador y capturada por
una funcion llamadora; las dos excepciones se destruyeron una vez. Una captura
NativeSharp se ejecuto en los cuatro niveles y obtuvo su resultado esperado.
Los probes iniciales no
demuestran el comportamiento de todas las combinaciones aun pendientes.

Se comprobaron capturas C++ anidadas en O0-O3: tanto cuando el manejador
interior coincide como cuando la excepcion pasa al exterior, el valor es
correcto y el destructor corre una sola vez. Esa tanda aun rechazaba un `try` dentro de un manejador que debia propagar a
otro manejador de la misma funcion; ahora esta soportado. Una captura NativeSharp de referencia sigue
funcionando en O3.

Las capturas dentro de otro manejador se comprobaron en O0-O3 tanto con
coincidencia interior como con propagacion a la funcion llamadora: ambas
excepciones se destruyen una vez y se conserva el valor de la excepcion. La
combinacion que debia cruzar al manejador contenedor aun se rechazaba en esa
tanda; el caso NativeSharp de referencia paso O3.

## Limpiezas durante excepciones C++

Al propagar una excepcion que no coincide, el destino de desenrollado incluye
las limpiezas entre el try y el manejador contenedor. Antes podia omitir un
destructor intermedio. En O0-O3 se verificaron destructores C++ y NativeSharp
en ambitos internos y externos, coincidencia de captura interior, propagacion
a una captura exterior o al llamador, y limpieza dentro de un manejador. Los
contadores verificaron la destruccion antes o despues de la captura segun el
ambito y que cada objeto se destruyera una vez. Los `finally` y las otras
combinaciones rechazadas siguen pendientes.

## Propagacion entre capturas de una funcion

Cada captura C++ conserva el destino de desenrollado del manejador que la
contiene. Al lanzar otra excepcion, se limpian los objetos de la captura y se
reanuda en el destino exterior, sin perder las limpiezas previas. En O0-O3 se
comprobaron tanto la propagacion directa como la de una captura interior que
no coincide, con dos destructores cuyo orden esperado era 2 y despues 1. Se
comprobo tambien la propagacion al llamador y la destruccion de las dos
excepciones. Una captura NativeSharp de referencia paso O3.
