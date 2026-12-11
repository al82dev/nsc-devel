# Miembros implicitos de ciclo de vida importados de DLL

El plan de emision ya no intenta generar en el cliente un constructor por
defecto ni un destructor C++ implicito declarado `dllimport`. El simbolo se
enlaza mediante la biblioteca de importacion de su proveedor. Los miembros
implicitos que no son importados conservan su emision anterior.

Se construyo NSC en Release O3 y se comprobo en O0-O3 una DLL minima con
constructor y destructor implicitos importados, junto con un tipo local. El
destructor observado se ejecuto una vez.
