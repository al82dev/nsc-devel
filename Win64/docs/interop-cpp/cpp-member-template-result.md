# Resultado de plantilla miembro C++ en su destino

Una especialización de plantilla miembro C++ de instancia puede devolver un registro que requiere construcción en destino, incluidos registros trivialmente copiables cuya asignación no es trivial. NSC proyecta la especialización mediante un adaptador que construye el resultado en el almacenamiento del llamador, conserva el receptor y permite que el ciclo de vida normal destruya el objeto. Las cachés C++ cambian de identidad por la nueva proyección.

El cambio cubre plantillas miembro de instancia; las estáticas con resultados no triviales no se amplían aquí. No cambia las reglas de copia o asignación del lenguaje.

NSC se construyó en Release O3. Se compilaron y ejecutaron en O0–O3 casos de retorno compuesto, llamada heredada con base desplazada y resultado no copiable con destructor; el último verificó su valor y una destrucción exactamente al salir del ámbito. Un contenedor C++ comprobó que insertó el elemento. Las pruebas no sustituyen una batería completa.
