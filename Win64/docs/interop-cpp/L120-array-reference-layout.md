# Layout de campos con referencias a arreglos

Un campo de arreglo dinamico o de rango almacena una referencia. El calculo del layout
del campo no debe exigir el layout por valor del tipo de sus elementos; esa exigencia
rechazaba anticipadamente un arreglo dinamico de records C++ no triviales.

`layoutTypeSyntax` trata ahora los modificadores de arreglo dinamico y de rango como
referencias, de la misma forma que un puntero. Los arreglos fijos por valor conservan
sus comprobaciones anteriores. La construccion y destruccion de los elementos siguen
las reglas propias de la asignacion dinamica de arreglos.

Validacion: compilador Release/O3 construido en una copia de trabajo aislada; una clase
con un campo de arreglo dinamico de un record C++ no trivial se compilo y ejecuto con
codigo de salida 0. Esta observacion no mide todavia el numero de constructores o
destructores ni valida todos los perfiles y modificadores anidados.
