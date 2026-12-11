# Emision de descriptores de excepciones C++

## Problema

Un manejador C++ tipado necesita el descriptor de tipo generado por Clang. Conocer el nombre del simbolo no lo define para el enlazador.

## Cambio

La sesion C++ reconoce una peticion explicita identificada por el USR del record y genera un ancla de emision que hace que Clang produzca el descriptor ABI del tipo. El ancla es exclusivamente para generar el descriptor: el programa nunca debe llamarla. No se generan anclas para records no solicitados.

Si Clang rechaza una operacion de tipo solicitada, la sesion conserva sus diagnosticos para reportarlos cuando ninguna sesion produce el simbolo.

## Validacion

La prueba dirigida comprobo el IR generado para una estructura, el mismo caso con RTTI desactivado y el rechazo con diagnostico cuando se desactivan las excepciones C++. En una prueba independiente Clang con O0, O1, O2 y O3 conservo el descriptor del mismo patron de captura.

## Pendiente

Esta pieza no habilita la captura C++ en NativeSharp. Aun debe conectarse la peticion al compilador y comprobarse la emision de objeto y enlace reales, ademas de implementar seleccion de handlers, vida util, limpieza, retornos y relanzamientos.
