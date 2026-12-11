# Literal para referencia rvalue a puntero constante C++

Un literal de texto puede convertirse a `const char*` y materializarse para un parámetro C++ `const char*&&`, igual que para un parámetro por valor. La conversión exige que el dato apuntado sea de solo lectura; `char*&&` sigue rechazándose. Las reglas de parámetros NativeSharp no cambian.

Validación: NSC construido Release O3; un programa C++/NativeSharp reducido compiló y ejecutó la llamada de solo lectura con resultado correcto; la variante modificable fue rechazada. Una llamada plantilla con otro argumento avanzó hasta un diagnóstico distinto, por lo que no se considera resuelta la plantilla completa.
