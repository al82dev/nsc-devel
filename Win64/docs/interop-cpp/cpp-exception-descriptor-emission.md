# Emision de descriptores de excepciones C++

**Actualizacion:** la funcion de anclaje descrita en esta tanda fue sustituida por un alias de datos; ver cpp-exception-descriptor-alias.md.

## Problema

Un manejador C++ tipado necesita el descriptor de tipo generado por Clang. Conocer el nombre del simbolo no lo define para el enlazador.

## Cambio

La sesion C++ reconoce una peticion explicita identificada por el USR del record y genera un ancla de emision que hace que Clang produzca el descriptor ABI del tipo. El ancla es exclusivamente para generar el descriptor: el programa nunca debe llamarla. No se generan anclas para records no solicitados.

Si Clang rechaza una operacion de tipo solicitada, la sesion conserva sus diagnosticos para reportarlos cuando ninguna sesion produce el simbolo.

## Validacion

La prueba dirigida comprobo el IR generado para una estructura, el mismo caso con RTTI desactivado y el rechazo con diagnostico cuando se desactivan las excepciones C++. El IR generado por la sesion se compilo en O0, O1, O2 y O3; en cada nivel un ejecutable separado enlazo, tomo la direccion del descriptor y termino correctamente. Esto comprueba el simbolo y el enlace, no la captura de una excepcion.

## Pendiente

Esta pieza no habilita la captura C++ en NativeSharp. Aun debe conectarse la peticion al compilador e implementar seleccion de handlers, vida util, limpieza, retornos y relanzamientos.
