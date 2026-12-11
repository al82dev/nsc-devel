# Captura de excepciones C++ en Windows

Se genera un `catchpad` MSVC tipado usando el descriptor emitido por Clang. El
objeto permanece bajo el control del runtime de C++ durante el cuerpo del
manejador; `catchret` finaliza la captura tanto en una salida normal como en
una salida estructurada. La seleccion de personalidad se conserva por funcion
y no se limpia el estado de excepcion de NativeSharp al salir de una captura
C++.

Esta tanda admite un `try` con capturas C++ sin filtros ni regiones de limpieza ni
otros `try` en la misma funcion. Las combinaciones aun no implementadas se
rechazan expresamente. La verificacion de instrucciones impide combinar el
despacho de C++ con filtros SEH de NativeSharp en la misma funcion.

Se verifico un tipo derivado con herencia multiple capturado por su clase base,
incluido el ajuste de direccion, la destruccion exactamente una vez y tanto la
salida normal como el retorno desde el manejador en O0, O1, O2 y O3. Tambien
se verifico una segunda excepcion lanzada durante el manejador y capturada por
una funcion llamadora; las dos excepciones se destruyeron una vez. Una captura
NativeSharp se ejecuto en los cuatro niveles y obtuvo su resultado esperado.
Un `try` C++ anidado fue rechazado con un mensaje explicito. Los probes no
demuestran el comportamiento de todas las combinaciones aun pendientes.
