# Tipos visibles en argumentos genéricos

La detección anticipada de una llamada genérica reconocía constantes
calificadas únicamente si el tipo figuraba en el conjunto local del parser.
Los tipos visibles procedentes del índice compartido o del ámbito importado
podían quedar fuera y la expresión se interpretaba como una comparación.

La detección usa ahora la búsqueda de tipos del parser, que considera los mismos
ámbitos que el reconocimiento de tipos. No cambia la resolución semántica de la
constante ni convierte tipos de forma implícita.

La modificación está pendiente de construcción y comprobación con consumidores.
