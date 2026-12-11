# Inferencia de métodos genéricos en clases no genéricas

La búsqueda de candidatos solo consultaba el tipo de un receptor de valor cuando existía
algún candidato cuyo tipo contenedor era genérico. Un método genérico declarado en una clase
ordinaria quedaba sin candidatos cuando se omitían sus argumentos de tipo.

La búsqueda consulta el tipo del receptor siempre que existan candidatos con ese nombre y
conserva la comprobación de identidad y visibilidad existente. No cambia los argumentos de
tipo explícitos ni las reglas de selección de sobrecargas.

Validación dirigida: NSC construido Release O3; análisis MIR de llamadas con argumentos por
valor y `in`; ejecución de un método inferido en O0, O1, O2 y O3. La inferencia a través de
una clase derivada sigue pendiente y no se considera cubierta por este cambio.
