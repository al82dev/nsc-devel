# Cierre de plantillas C++ dentro de tipos genéricos

Una especialización C++ escrita como argumento de otro genérico podía terminar en `>>`.
El reescritor de usos C++ detectaba que el primer `>` cerraba la especialización interna,
pero descartaba ese uso cuando quedaba la segunda mitad del token. El análisis posterior
terminaba buscando la plantilla sin especializar como si fuera un tipo nominal.

`ProjectCompilation::applyCppTemplateUses` conserva ahora el `>` restante como token
separado y continúa después del token original. Esto se aplica tanto a especializaciones
de clases como a alias; las expresiones que no son usos reconocidos de plantillas C++
siguen su ruta anterior.

Validación dirigida: construcción de NSC Release O3; análisis MIR de una especialización
C++ anidada en una colección genérica, con `>>` y con `> >`: ambos terminaron con éxito.
Esta comprobación no demuestra generación de ejecutable ni comportamiento en ejecución.
