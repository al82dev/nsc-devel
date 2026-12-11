# Inferencia de métodos genéricos heredados

La inferencia buscaba métodos genéricos en receptores ordinarios expresados como variables, pero no recorría la jerarquía para llamadas con receptor implícito, `this` o `base`. La llamada podía resolverse al escribir explícitamente los argumentos genéricos, pero fallaba al deducirlos.

La búsqueda parte de la clase contenedora para esos tres receptores, recorre sus bases ordinarias y respeta el ocultamiento por una declaración intermedia. La comprobación posterior de acceso y de parámetros permanece vigente.

NSC se construyó en Release O3. Un programa que invoca un método genérico heredado de las tres maneras compiló y se ejecutó con el resultado esperado en O0, O1, O2 y O3. Las reproducciones de método privado y ocultamiento se rechazaron. Las bases genéricas y otras jerarquías no se validaron en esta prueba.
