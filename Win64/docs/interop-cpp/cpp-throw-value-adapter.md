# Generacion del adaptador de lanzamiento C++ por valor

Clang puede generar bajo demanda un adaptador que recibe la direccion de un
objeto C++ y ejecuta `throw *value`. Se distinguen operandos mutables y const
para que la resolucion de copia conserve la cualificacion del origen. Si Clang
no puede generar el adaptador, se conserva su diagnostico.

Esta es una pieza preparatoria: el frontend, MIR y LLVM todavia no solicitan
ni llaman al adaptador. No habilita por si sola `throw` de tipos C++ y no cubre
operandos rvalue. No se ha compilado ni ejecutado.
