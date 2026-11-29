# Macros de headers de sistema

Las referencias C y C++ pueden incluir headers clasificados por Clang como
headers de sistema. Sus macros activas deben poder utilizarse igual que las
procedentes de otros headers incluidos en la misma unidad.

La observacion de macros de objeto y de funcion ya no excluye una definicion
solo por estar en un header de sistema. La expansion de llamadas a macros
tambien acepta ese origen. Se conservan los filtros para ubicaciones invalidas,
archivos predefinidos, linea de comandos, archivos temporales de Clang y nombres
internos, asi como las comprobaciones existentes para formas no admitidas.

No se ha construido ni ejecutado el compilador con este cambio. Quedan pendientes
la verificacion de las constantes y macros con argumentos, las colisiones de
nombres entre referencias y el costo de procesar headers con muchas macros.
