# Rangos de referencias C++ tras conversión aritmética

Una expresión numérica que requiere conversión crea un temporal para enlazarse a una referencia C++. Al comparar `const T&` y `T&&`, el temporal debe dar preferencia a la referencia rvalue, aunque el argumento original sea un lugar. Las llamadas de función y método ahora aplican el mismo criterio existente para temporales a esa conversión.

El cambio solo afecta al rango de referencias C++ con una conversión numérica; no modifica las conversiones normales del lenguaje. Validación prevista: construir NSC y compilar el consumidor. No se han ejecutado pruebas ni programas.
