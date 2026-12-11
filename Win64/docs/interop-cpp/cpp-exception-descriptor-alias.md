# Alias de descriptor para excepciones C++

## Problema

El handler de C++ necesita la direccion del descriptor ABI del tipo. Un ancla que solo emite una funcion obliga a conservar una peticion adicional que no corresponde a un simbolo requerido por el objeto.

## Cambio

La peticion identificada por el USR genera un simbolo de datos debil que es alias del descriptor ABI emitido por Clang. Para obtener el descriptor, Clang genera una captura temporal en IR; despues se elimina esa funcion y se conserva el alias al descriptor. La declaracion temporal no deja una referencia indefinida en el objeto. El nombre de cache de adaptadores cambia para no reutilizar la representacion anterior.

Se retira la peticion especial del generador: el mecanismo habitual puede solicitar el alias cuando el MIR y el objeto lo referencien. No se agrega una llamada ni datos auxiliares al programa.

## Validacion

- La prueba dirigida comprobo la emision como alias de datos, con y sin RTTI, y el error al desactivar excepciones.
- El IR generado por NSC se compilo y enlazo en O0, O1, O2 y O3 con una funcion que lanza un objeto C++; una captura C++ real mediante el alias obtuvo el valor esperado en los cuatro casos.
- Una DLL lanzo el mismo tipo completo que declara el consumidor; la captura con el alias paso en O0, O1, O2 y O3.
- Los objetos del proveedor no contienen una referencia indefinida a la funcion temporal.

## Pendiente

El MIR conserva el nombre del alias para un catch C++ identificado, pero el frontend y el backend aun no admiten esa captura. El recorrido NativeSharp completo no se ha verificado. El resultado anterior verifica el ABI y el enlace, no demuestra que NSC pueda capturar excepciones C++. Faltan handlers, vida util, limpieza, retorno, filtros y relanzamiento. La emision tambien requiere que Clang pueda nombrar el tipo en la unidad de origen; tipos sin nombre expresable no estan verificados.
