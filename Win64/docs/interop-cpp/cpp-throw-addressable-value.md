# Lanzamiento de valores C++ direccionables

El analizador reconoce un `throw` cuyo operando es un record C++ completo y
direccionable. Conserva si el lugar es de solo lectura; HIR baja la direccion y
MIR solicita el adaptador C++ correspondiente a la identidad del tipo. LLVM lo
llama como operacion que puede lanzar, a traves de la ruta existente de limpieza
y propagacion. Las reglas y la propiedad de las excepciones NativeSharp no se
modifican.

En funciones con capturas C++ se permite esta forma de `throw` junto a capturas
tipadas y generales. Los temporales C++, `throw;`, `finally`, corrutinas y la
mezcla de capturas tipadas NativeSharp con capturas C++ siguen siendo casos
separados o rechazados por las restricciones existentes.

El cambio se reviso solamente de forma estatica. No se ha compilado ni probado
el ABI, la seleccion de copia, la vida util ni la limpieza durante el desenrollado.
