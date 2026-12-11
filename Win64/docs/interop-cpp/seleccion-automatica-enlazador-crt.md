# Selección automática del enlazador para el runtime de C

El comando de proyecto transmitía el enlazador predeterminado como si fuera una elección explícita. Cuando los objetos generados requerían inicializadores del runtime de C, eso impedía seleccionar automáticamente un enlazador compatible.

Se conserva la selección explícita del usuario, del proyecto o del entorno. Cuando NSLink es únicamente el valor predeterminado, el backend puede seleccionar el enlazador adecuado al detectar la necesidad del runtime.

Se construyó NSC en Release O3 y se comprobó que enlaza un ejecutable con inicializadores C++. No se ejecutó el ejecutable ni una batería de pruebas.
