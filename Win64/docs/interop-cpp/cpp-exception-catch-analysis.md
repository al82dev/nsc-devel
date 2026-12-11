# Analisis de capturas de excepciones C++

El analizador reconoce un record C++ completo como tipo de captura y conserva
su identidad de Clang para solicitar el descriptor ABI. La variable capturada
se representa como una referencia mutable limitada al ambito del manejador;
no se crea una copia ni se atribuye al codigo NativeSharp la propiedad del
objeto de excepcion C++.

El backend rechaza expresamente estas capturas mientras no implemente el
tratamiento ABI de C++: el objeto debe permanecer vivo durante todo el cuerpo
del manejador. Esta tanda no habilita su ejecucion ni cambia el tratamiento de
excepciones de NativeSharp. Aun hay que resolver la seleccion de capturas por
herencia, los filtros, los escapes estructurados y el relanzamiento sin mezclar
la propiedad de excepciones de ambos runtimes.

Comprobacion puntual: el MIR conserva la referencia y el simbolo del descriptor;
el backend rechaza la captura C++ con el diagnostico explicito en O0, O1, O2 y
O3. Una captura NativeSharp con lanzamiento y retorno se compilo y ejecuto en
los cuatro niveles y devolvio el valor esperado (42). La construccion del
compilador fue Release O3. No se afirma compatibilidad de excepciones C++ de
extremo a extremo.
