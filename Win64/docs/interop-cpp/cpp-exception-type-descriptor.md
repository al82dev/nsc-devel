# Identidad del tipo para excepciones C++

## Problema

La captura tipada de C++ necesita la identidad de tipo del ABI de excepciones, que no es el USR de Clang ni el nombre visible en NativeSharp.

## Cambio

Las sesiones C++ pueden consultar el nombre del descriptor de un record completo por su USR. Clang calcula el nombre mediante el mangler del ABI Microsoft. Las sesiones indexadas materializan la sesion Clang para responder. Para identidades ausentes, tipos incompletos, sesiones cerradas, fuentes C o ABI no Microsoft la consulta no produce un resultado.

La respuesta identifica un simbolo: no lo emite ni permite capturar una excepcion por si sola. El consumidor debe conservar la identidad y sesion correctas.

## Validacion

- NSC construido en Release con O3.
- Prueba dirigida: descriptores de estructura y clase comparados con nombres de Clang; un tipo incompleto, un USR inexistente y una sesion cerrada no producen resultado.
- El descriptor esperado de una estructura coincide con el IR de un catch C++ generado por Clang.

## Pendiente

La consulta aun no esta conectada al analisis ni a la generacion de catch C++. La emision del descriptor, seleccion de handlers, vida util del objeto, retornos, finally y relanzamientos siguen pendientes.
