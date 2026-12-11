# Calificadores al convertir punteros void

Al convertir explícitamente un `void*` calificado hacia una cadena de punteros, la comprobación compara el calificador del objeto apuntado inmediatamente: cuando el destino tiene varios niveles, corresponde al primer nivel intermedio y no necesariamente al tipo base. Se conserva el rechazo cuando se elimina `const` o `volatile`.

Validación: NSC construido en Release O3; casos reducidos compilan cuando conservan `const` o `volatile`, y rechazan la pérdida del calificador inmediato. Calificar solo el tipo base no cuenta como conservar el objeto apuntado inmediatamente. No se ha verificado el resto de conversiones anidadas.
