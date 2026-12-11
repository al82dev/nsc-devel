# Acceso mediante operator-> de C++

NSC reconoce una expresión de acceso mediante `operator->` de un objeto C++ importado. Solicita e importa el operador correspondiente y conserva la distinción con `operator*`; cuando devuelve un puntero, emplea el objeto apuntado para resolver el miembro. El acceso de solo lectura se conserva cuando el destino es `const`.

Los punteros ordinarios conservan su comportamiento. Esta implementación cubre operadores que devuelven directamente un puntero; la cadena recursiva de operadores que devuelven un objeto intermediario queda pendiente.

Validación: construcción Release O3 de NSC y programa reducido ejecutado en O0, O1, O2 y O3 con un operador que devuelve un puntero. También se comprobó un puntero ordinario y el rechazo de una escritura a un objeto `const`. No se afirma cobertura de todos los casos de sobrecarga ni de operadores recursivos.
