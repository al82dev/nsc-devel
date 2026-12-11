# Asignación C++ en genéricos precompilados

Las demandas de operadores dentro de una especialización conservaban únicamente la visibilidad del proyecto que define el genérico. Cuando el tipo sustituido pertenece al consumidor, el inventario no contenía sus operadores de asignación.

Para asignaciones de un genérico cerrado se consultan adicionalmente los proyectos propietarios de los records C++ resueltos en esa especialización. La selección de `operator=` sigue exigiendo que el tipo del receptor coincida. La visibilidad usada por la búsqueda ordinaria no cambia. El inventario de operadores se solicita por proyecto; todavía no se limita su captura a una declaración individual.

Comprobación dirigida en Release O3: un genérico precompilado que asigna por referencia un record C++ del consumidor se rechazaba con el compilador anterior; con este cambio compiló y el ejecutable confirmó que se invocó el operador de copia. Un caso negativo que intenta llamar desde la plantilla a una función ordinaria presente solo en el consumidor sigue rechazándose.

Esto no cierra todas las formas de utilizar records C++ no triviales en genéricos: el paso por valor a funciones NativeSharp y la identificación de asignaciones eliminadas o inaccesibles requieren correcciones independientes.
