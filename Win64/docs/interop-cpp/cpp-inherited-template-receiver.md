# Receptor de plantilla miembro C++ heredada

Una especialización de plantilla miembro C++ declarada en una base pública no virtual puede invocarse sobre un objeto derivado. NSC comprueba la conversión hacia la base y, al generar la llamada, ajusta la dirección del receptor al subobjeto de la base sin copiarlo. La ruta se limita a las especializaciones C++ importadas; no amplía las reglas de métodos de NativeSharp.

Se construyó NSC en Release O3. Se ejecutaron en O0, O1, O2 y O3 casos de método heredado y de clase con dos bases, comprobando desde C++ que el campo de la base recibe el valor esperado y que el campo de la otra base no se altera. Se rechazaron los casos de base privada y virtual. El caso anidado de contenedor que motivó la investigación necesita trabajo adicional y no se declara resuelto.
