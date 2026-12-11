# Referencias constantes a records C++ con campos puntero

Un método C++ puede devolver un record por `const T&`; si el record contiene punteros, el análisis lo considera prestado. Antes NSC rechazaba ese argumento antes de resolver la llamada, incluso cuando la función receptora también aceptaba `const T&`.

La comprobación se difiere para records importados cuando hay una candidata C++ con referencia constante. Durante la selección, solo una candidata C++ cuyo parámetro correspondiente es `const T&` puede recibir ese préstamo. Los parámetros mutables y las llamadas NativeSharp siguen sujetos a sus restricciones anteriores. Esto no prueba que una biblioteca externa no retenga la referencia: la duración sigue determinada por el contrato de esa biblioteca.

Validación: NSC construido Release O3. Casos reducidos de método y función libre C++ con record que contiene puntero compilaron y se ejecutaron en O0, O1, O2 y O3. Los casos que exigen `T&` mutable se rechazaron. Una sobrecarga de método con `T&` y `const T&` no se importó en el compilador anterior ni en el nuevo; ese caso queda pendiente y no se atribuye a esta corrección. La compilación del consumidor real aún está pendiente.
