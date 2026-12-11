# Identidad de sobrecargas reflejadas en C++

Cada metodo reflejado conserva la ubicacion de su declaracion NativeSharp
para vincular el simbolo C++ con la sobrecarga exacta. Antes se vinculaban
todas las sobrecargas con igual nombre y aridad, lo que podia duplicar
simbolos o llamar un cuerpo equivocado. Si la identidad no permite seleccionar
un solo metodo, NSC diagnostica el problema. La caché incremental se actualizo
de version y conserva la misma identidad.

NSC se construyo en Release O3. Un caso con dos sobrecargas de igual aridad
y tipos diferentes enlazo en unidades paralelas y ejecuto ambos cuerpos
correctamente en O0-O3. Dos compilaciones consecutivas con caché habilitada
tambien dieron el resultado esperado.
