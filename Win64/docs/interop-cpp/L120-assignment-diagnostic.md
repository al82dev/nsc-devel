# Diagnóstico de asignación C++ sin adaptador disponible

La ausencia de un adaptador en el modelo semántico no demuestra que Clang haya seleccionado un operador eliminado o inaccesible. El diagnóstico principal comunica únicamente que no se encontró un candidato importado utilizable y conserva las notas de importación existentes.

Verificación dirigida: una asignación de movimiento sobre un record con ambos operadores eliminados se rechaza con el nuevo mensaje. La identificación precisa de operadores seleccionados eliminados o inaccesibles requiere transportar esa información desde la resolución C++ y queda pendiente.
