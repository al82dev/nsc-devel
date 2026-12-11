# Tipos C++ descubiertos por deducción de llamadas

## Problema
Una especialización de función puede crear su tipo de retorno después de que se construyeron los modelos de nombres y miembros. Aunque Clang conoce el record, el análisis posterior no lo encuentra.

## Cambio
Después de la deducción se incorporan los tipos nuevos sin renumerar los anteriores. Cuando el conjunto cambia se reconstruyen los modelos de miembros, herencia, interfaces y restricciones antes de reanalizar los cuerpos. Las referencias precompiladas vuelven a enlazarse al modelo de miembros actualizado.

Las declaraciones nuevas con identidad C reconciliada se rechazan explícitamente: su incorporación incremental todavía no está implementada. Las construcciones de fábrica que requieran otras capacidades siguen sujetas a la selección de constructores existente.

## Comprobación
La devolución trivial se compiló y ejecutó en O0, O1, O2 y O3 con y sin caché. La devolución no trivial se compiló y ejecutó en los cuatro niveles con caché activa, comprobando una destrucción. Un alias real y una referencia reasignada continuaron rechazándose. No se ha verificado toda la superficie de interoperabilidad ni la selección de todos los constructores.
