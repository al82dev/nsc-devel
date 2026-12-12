# Sufijos después de una construcción

El parser terminaba una expresión de construcción al cerrar sus argumentos y
dejaba el siguiente sufijo fuera de la expresión. Por eso rechazaba el acceso a
un miembro de un objeto recién construido.

La máquina de expresiones continúa ahora con el procesamiento habitual de
sufijos después de las construcciones con argumentos y de `new()` inferido. La
misma ruta maneja llamadas, acceso a miembros, índices y otros sufijos ya
admitidos, sin cambiar las reglas de resolución de tipos ni de propiedad.

La modificación está pendiente de compilar y verificar con consumidores.
