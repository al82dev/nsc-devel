# Almacenamiento del adaptador de clase C++

El adaptador generado para una clase C++ contiene la base importada y dos punteros:
el receptor NativeSharp y el registro opcional de transferencia de propiedad.
El modelo de miembros solo reservaba espacio para la base y un puntero. El segundo
campo podia sobrepasar el almacenamiento reservado y afectar el siguiente campo.

La reserva incluye ambos punteros y conserva la alineacion requerida por la base.
El ajuste es general y no modifica los contratos de propiedad ni de conversion.

Validacion: inspeccion estatica del emisor y del modelo de miembros. Compilacion y
pruebas pendientes, conforme al orden de trabajo autorizado.
