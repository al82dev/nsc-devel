# Deducción de plantilla miembro ante sobrecargas no viables

Cuando una llamada a un record C++ encuentra métodos ordinarios pero ninguno es viable, NSC pide a Clang deducir las plantillas miembro con ese nombre y vuelve a analizar la llamada. La especialización deducida utiliza el mecanismo ya existente para miembros plantilla. No cambia la resolución de métodos NativeSharp.

La búsqueda conserva de forma conservadora el control de acceso cuando existen métodos C++ inaccesibles. No pretende resolver todavía la competencia entre una sobrecarga ordinaria viable y una plantilla más adecuada; esa selección exige evaluar conjuntamente las reglas de C++.

Se construyó NSC en Release O3. Un caso de función miembro plantilla con otra sobrecarga no viable se compiló y ejecutó en O0, O1, O2 y O3; se verificó el valor escrito por la plantilla. Se rechazaron los casos con un método borrado o privado. Un caso anidado con plantillas de biblioteca estándar sigue pendiente.
