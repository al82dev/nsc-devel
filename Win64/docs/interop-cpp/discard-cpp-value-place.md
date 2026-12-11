# Descarte de un valor C++ identificado por nombre

En una especialización genérica, `delete value` sobre un parámetro de valor C++ no trivial
se analiza como descarte de valor. La bajada intentaba leer el objeto completo para evaluar
ese descarte y el verificador rechazaba la copia implícita.

Para un identificador de record C++ no trivial, ambas rutas de HIR evalúan la dirección del
lugar. El descarte no libera ni destruye ese lugar: la limpieza automática del parámetro sigue
responsable de su destructor. No se modifica `delete` sobre punteros, referencias ni elementos.

Validación dirigida: NSC Release O3; un valor C++ no copiable pasado a un parámetro genérico
owned se destruyó una sola vez en programas ejecutados en O0, O1, O2 y O3. El análisis MIR de
una especialización adicional con colección completó. No se ejecutó la batería completa.
