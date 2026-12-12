# Acceso a miembros de una base C++ con base NativeSharp

Una clase NativeSharp puede tener una base NativeSharp y un adaptador de una
base C++ importada. Antes, `base.miembro` solo buscaba en la base NativeSharp
cuando esta existia, aunque el miembro perteneciera a la base C++.

La resolucion conserva la prioridad de la cadena de bases NativeSharp, incluidos
los accesores de propiedades que no aparecen con el nombre de origen. Si no
contiene el nombre, busca el miembro en las bases C++ del tipo actual. Si mas
de una base C++ declara ese nombre no elige una de manera arbitraria. La llamada
utiliza la ruta existente de despacho no virtual para miembros C++ de `base`.

La revision es estatica. No se han compilado ni ejecutado casos con este cambio.
