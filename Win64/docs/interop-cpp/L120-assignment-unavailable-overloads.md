# Asignaciones C++ eliminadas e inaccesibles

Una asignación de movimiento eliminada o privada seguía participando en la selección de sobrecarga de C++, pero el importador la descartaba antes de resolver la llamada. Con ello una asignación por copia pública podía elegirse incorrectamente.

Se conserva la declaración seleccionada como candidata no invocable y se rechaza la operación si resulta elegida. La información de acceso se conserva en los índices y la caché de proyección; ambas versiones de caché cambian. Una asignación de copia válida se sigue utilizando cuando no hay una asignación de movimiento candidata.

Verificación dirigida: un movimiento eliminado y uno privado se rechazaron con mensajes distintos; un tipo sin asignación de movimiento compiló y ejecutó la asignación por copia, produciendo el valor esperado. La resolución de un genérico precompilado por referencia siguió aceptándose. Estos casos no prueban todos los conjuntos de sobrecargas ni resuelven el paso por valor de records C++ no triviales a funciones NativeSharp.
