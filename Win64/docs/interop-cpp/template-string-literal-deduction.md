# Deducción de literales de texto en plantillas C++

El análisis anota la categoría de valor de los argumentos de plantilla. La deducción comprobaba el tipo especial del literal antes de retirar esa anotación, por lo que un literal con prefijo no se convertía al tipo C++ disponible para la frontera.

La comparación se hace después de reconocer la categoría, conservando la representación existente como puntero a `const char`. No cambia las conversiones entre valores NativeSharp.

NSC se construyó Release O3. Una plantilla C++ que recibe el literal y lee su primer carácter compiló y se ejecutó con resultado correcto en O0, O1, O2 y O3. La reproducción no verifica deducción que dependa de la longitud del arreglo literal ni todas las sobrecargas.
