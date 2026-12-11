# Enumeraciones importadas en estructuras NativeSharp

Una estructura NativeSharp utilizada como argumento de una plantilla C++ podía contener un campo de enum C++ importado, pero la búsqueda de tipos para su espejo solo resolvía records y alias escalares. Por eso se rechazaba el argumento aunque Clang conociera el enum.

La búsqueda ahora recupera el USR de un enum completo o de un alias de enum y lo entrega al mecanismo existente que resuelve el tipo de la declaración en Clang. Conserva el tipo enum, en vez de reemplazarlo por un entero. La búsqueda sigue dentro de las sesiones C/C++ del proyecto.

NSC se construyó en Release O3. Una reproducción con un campo enum C++ dentro de una estructura NativeSharp almacenada por puntero en un contenedor C++ compiló y se ejecutó en O0, O1, O2 y O3; los cuatro procesos terminaron con exit 0 y verificaron el campo. La prueba no cubre todas las configuraciones ni enum presentes exclusivamente en otra sesión.
