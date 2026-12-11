# Selección de constructor C++ desde un valor temporal

Clang determina la operación de construcción aplicable a un argumento C++ rvalue, incluida la copia cuando no hay constructor de movimiento. La observación conserva el resultado, el acceso y si la operación está eliminada.

La observación se transporta en el índice de encabezados y en la metadata de dependencias. El formato del índice cambia de versión; los catálogos anteriores que no contengan esta observación conservan su estado desconocido y no se consideran evidencia de que la construcción sea válida.

Verificación dirigida: movimiento público, copia cuando no hay movimiento, constructor eliminado y constructor privado. Se comprobaron encabezados vivos, índice de encabezados y un consumidor de biblioteca precompilada.
