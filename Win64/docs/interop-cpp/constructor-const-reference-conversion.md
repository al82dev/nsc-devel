# Conversión a referencia constante C++ en constructores

Una construcción importada puede recibir un argumento de otro tipo para un
parámetro C++ `const T&` cuando existe un constructor de conversión implícito
de `T`. La evaluación considera el tipo referido y la bajada materializa el
valor convertido durante la expresión completa. Los argumentos del mismo tipo
conservan las reglas de préstamo que ya tenía NativeSharp.

Se comprobó con un record C++ no trivial construido desde `const char*`, también
con un argumento de constructor predeterminado: compila y devuelve el valor
esperado en O0, O1, O2 y O3. NSC se construyó en Release O3.
