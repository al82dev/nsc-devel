# Inferencia de métodos genéricos heredados

Una llamada con receptor derivado no encontraba el método genérico declarado en una clase
base ordinaria al inferir los argumentos de tipo. La búsqueda terminaba en el tipo exacto
del receptor, aunque la resolución posterior de miembros sí admite herencia.

Si el receptor no declara el nombre, la búsqueda recorre bases de clase ordinarias usando el
contexto de declaración de cada tipo, deteniéndose en el primer nivel con candidatos. La
selección inferida se conserva para la materialización; la verificación posterior de acceso
sigue aplicándose. No se amplió en esta tanda el recorrido a bases genéricas.

Validación dirigida: construcción de NSC Release O3; MIR de llamadas directas y heredadas,
con argumentos por valor e `in`; ejecución a través de dos bases en O0, O1, O2 y O3. Un miembro
privado y un receptor sin relación se rechazaron. No se ejecutó la batería completa.
