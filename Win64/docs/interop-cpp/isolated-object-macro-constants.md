# Evaluacion aislada de constantes de macros

## Problema

El sondeo conjunto de macros puede incluir una expansion que no es una
expresion valida y altera la recuperacion sintactica de Clang. Como resultado,
una constante valida posterior puede no aparecer en el inventario.

## Cambio

Cuando se solicita un nombre global que no produjo una constante de macro en
una sesion, se consulta la definicion activa de esa sesion y se evalua la macro
de objeto de manera aislada sobre la unidad original. Si Clang produce una
constante escalar, se conserva su tipo y valor para la resolucion normal entre
referencias. Las macros de funcion, listas de argumentos, definiciones
predefinidas o de linea de comandos y formas dependientes del lugar no se
tratan como constantes escalares en esta ruta.

## Verificacion pendiente

El cambio no se ha construido ni probado. Deben comprobarse la recuperacion de
constantes tras expansiones invalidas, el signo y ancho de sus tipos, los
conflictos entre referencias y el costo de analizar las macros bajo demanda.
Esta ruta no resuelve por si sola todas las formas de macros, como valores
no escalares o propagacion de macros por metadata.
