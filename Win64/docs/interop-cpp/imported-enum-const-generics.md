# Enumeradores C++ en argumentos constantes genéricos

La materialización de genéricos ocurre antes de construir el modelo semántico
de nombres. Un enumerador C++ sin ámbito, aunque tenga valor integral conocido,
no se reconocía como argumento constante en esa etapa.

El modelo genérico recibe los miembros de enumeraciones C++ importadas con
representación válida. En parámetros constantes de genéricos NativeSharp ya
seleccionados consulta la escala de nombres
del sitio, comprueba la visibilidad entre proyectos y rechaza candidatos
conflictivos. Normaliza el valor con el tipo integral subyacente; las reglas de
comprobación del parámetro constante siguen determinando si el valor cabe. Los
enumeradores de `enum class` no adquieren una conversión implícita a entero.

La revisión después de la construcción restringió la conversión a plantillas
NativeSharp seleccionadas para preservar la identidad de argumentos en plantillas
C++. Se contempla la posición repetida de un paquete constante; en sobrecargas
compartidas se normaliza solo cuando todas las candidatas aplicables esperan un
argumento constante en esa posición. NSC se construyó en Release O3; faltan la
compilación de consumidores y la comprobación de alias y ocultamiento.
