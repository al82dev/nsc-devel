# Temporales C++ por valor en llamadas NativeSharp

Una construccion C++ no trivial pasada por valor a una funcion, metodo o
constructor NativeSharp se construye en almacenamiento del llamador. La
limpieza permanece activa mientras se evaluan los argumentos y se transfiere
al entrar en el receptor, que destruye el parametro. Esto cubre tambien la
delegacion a otro constructor y evita destruir el objeto dos veces. El cambio
no modifica las llamadas a funciones externas.

Se construyo NSC en Release O3. Cuatro casos independientes verificaron en
O0, O1, O2 y O3 llamadas estaticas, funciones de espacio de nombres,
constructores delegados y construcciones ordinarias: el valor llego intacto
y el destructor se ejecuto exactamente una vez. La semantica cuando otro
argumento lanza y las construcciones con asignador o placement no fueron
verificadas en esta tanda.
