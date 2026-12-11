# Constructor base con interfaz C++

Cuando una clase NativeSharp declara una clase base NativeSharp y ademas
implementa una interfaz C++ importada, `base(...)` resuelve el constructor de
la clase base declarada. La interfaz C++ no sustituye ese destino. Si la clase
no declara una base NativeSharp, el destino sigue siendo la base C++ importada;
la raiz `NativeSharp.Core.Object` agregada implicitamente no cambia esa regla.
Si Object se declara explicitamente, se respeta como base declarada.

Se verifico en O0-O3 una clase derivada cuya base NativeSharp recibe un valor y
cuya interfaz C++ invoca un metodo virtual; el resultado fue 9. Tambien se
verifico en O0-O3 un constructor de base C++ directo con argumento; el resultado
fue 7. Una referencia explicita a Object con un argumento no admitido se
rechazo. NSC se construyo en Release O3.
