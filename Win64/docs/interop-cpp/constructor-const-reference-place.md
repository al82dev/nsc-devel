# Objetos C++ existentes por referencia constante en constructores

Un constructor C++ importado puede recibir por `const T&` un objeto C++
existente no trivial sin una copia. El analisis conserva el enlace por
direccion hasta HIR tanto en construcciones normales como en las que usan
asignador e inicializadores de constructor. El cambio no modifica la
conversion ni las reglas generales de NativeSharp. El almacenamiento volatil
o atomico no se trata como una referencia ordinaria.

Se construyo NSC en Release O3. Un caso que comprueba la identidad de la
direccion y otro que reenvia un parametro `in` devolvieron el resultado
esperado en O0 a O3. Tambien se comprobo una conversion desde otro tipo.
El tutorial que motivo el hallazgo sigue pendiente de recompilacion.
