# Movimiento de una excepcion C++ capturada

Una variable de captura de tipo C++ representa una referencia al objeto de
excepcion, cuya propiedad conserva el runtime C++. Aplicar `move` a esa
referencia permite seleccionar una sobrecarga de C++ que recibe un rvalue;
no transfiere la propiedad del objeto ni marca la variable como un propietario
movido. Las excepciones propias de NativeSharp conservan su regla anterior.

En una comprobacion de analisis, `inspect(move(e))` para una referencia de
captura C++ produce un valor de movimiento en MIR y permite volver a referirse
a `e`. Antes se rechazaba por una supuesta referencia prestada activa. En una
captura de NativeSharp se sigue rechazando un segundo movimiento de la misma
excepcion. NSC se reconstruyo en Release O3.

Esta comprobacion no ejecuta un manejador C++: su generacion aun se rechaza
expresamente hasta implementar su ABI y su vida util en el backend.
