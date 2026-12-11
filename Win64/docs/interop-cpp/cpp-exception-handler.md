# Captura de excepciones C++ en Windows

Se genera un `catchpad` MSVC tipado usando el descriptor emitido por Clang. El
objeto permanece bajo el control del runtime de C++ durante el cuerpo del
manejador; `catchret` finaliza la captura tanto en una salida normal como en
una salida estructurada. La seleccion de personalidad se conserva por funcion
y no se limpia el estado de excepcion de NativeSharp al salir de una captura
C++.

Se admiten capturas C++ anidadas en regiones protegidas y dentro de un
manejador cuando la propagacion no tiene que cruzar a otro manejador de la
misma funcion. Siguen rechazados los saltos que cruzan esos manejadores, los
filtros, las regiones de limpieza y la mezcla con capturas NativeSharp. La verificacion de instrucciones impide combinar el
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
correcto y el destructor corre una sola vez. Un `try` dentro de un manejador que deba propagar a otro manejador de la misma
funcion todavia se rechaza explicitamente. Una captura NativeSharp de referencia sigue
funcionando en O3.

Las capturas dentro de otro manejador se comprobaron en O0-O3 tanto con
coincidencia interior como con propagacion a la funcion llamadora: ambas
excepciones se destruyen una vez y se conserva el valor de la excepcion. La
combinacion que tendria que cruzar al manejador contenedor de la misma funcion
se rechazo explicitamente; el caso NativeSharp de referencia paso O3.
