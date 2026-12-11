# Retorno de registros C++ con asignación no trivial

Las funciones libres C++ pueden devolver por valor un registro trivialmente copiable cuya asignación no es trivial o incluye una plantilla de asignación. Para esos retornos NSC usa la ruta existente de construcción en destino; no cambia las reglas de asignación ni presupone que una asignación C++ pueda sustituirse por copia de bytes. Se invalidan las cachés de índices y de especializaciones por el cambio de clasificación.

La clasificación es conservadora ante plantillas de asignación. Este cambio cubre funciones libres; no afirma soporte adicional para retornos de métodos ni para deducir operadores de asignación plantilla.

Se compiló NSC en Release O3. Los casos de retorno con dos cadenas literales, retorno con un objeto C++ no trivial y construcción con literal se compilaron y ejecutaron en O0, O1, O2 y O3. El caso de un operador de asignación plantilla todavía se rechaza por falta de candidato importado; no se sustituyó por una copia de bytes.
