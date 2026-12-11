# Parámetros owned de records C++ no triviales

Los parámetros `owned` por valor de funciones y constructores NativeSharp reciben un objeto C++ construido en almacenamiento propio. El llamador construye ese objeto usando la operación seleccionada por Clang, o construye directamente el resultado temporal; el llamado lo destruye. El objeto movido de origen permanece vivo hasta su destrucción normal.

La limpieza del temporal permanece activa mientras se evalúan los demás argumentos y se transfiere al entrar en la llamada. La selección rechaza constructores eliminados o inaccesibles; si la metadata antigua no acredita la selección se conserva el rechazo. Las reglas de propiedad de valores NativeSharp no cambian.

Comprobación dirigida en Release O3: `List<T>` precompilada con crecimiento; copia cuando no existe movimiento; construcción directa incluso con constructores de copia y movimiento eliminados; retorno C++ y NativeSharp; paso encadenado, desde arreglo, y a constructor; despacho virtual y de interfaz; excepciones durante argumentos y dentro de la función; y rechazo de constructor eliminado, privado y parámetro sin propiedad. Los casos de vida útil usaron contadores compartidos para comprobar construcción y destrucción. Un consumidor de biblioteca precompilada y un índice C++ también se verificaron.

Estas pruebas no abarcan todas las combinaciones de llamadas y excepciones del lenguaje.
