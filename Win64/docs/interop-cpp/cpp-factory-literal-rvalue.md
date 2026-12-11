# Literales en referencias rvalue de funciones C++ de fábrica

## Problema
La selección de una función C++ que construye el resultado en destino aceptaba un literal para un parámetro `const char*&&`, pero el segundo análisis, al evaluar el constructor de fábrica, lo rechazaba. La ruta de constructor permitía convertir el literal solo para parámetros por valor.

## Cambio
Se permite la misma conversión a puntero de solo lectura cuando el parámetro es una referencia rvalue C++ y el argumento se materializa para esa referencia. No cambia la regla para constructores NativeSharp ni se habilitan punteros mutables.

## Comprobación
Un caso reducido compiló y ejecutó correctamente en O0, O1, O2 y O3, con destrucción observable del resultado. Un parámetro `char*&&` rechazó el literal. Otra reproducción de función plantilla con resultado no trivial enlazó y ejecutó en O0, O1, O2 y O3; se comprobó el primer carácter almacenado en el resultado.
