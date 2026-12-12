# Captura general despues de una captura C++

El lowering de un bloque con una captura C++ tipada rechazaba tambien una
clausula `catch` general posterior. Esta clausula no tiene tipo ni variable y
se emite con el descriptor nulo y el indicador de captura general del ABI C++
de Microsoft. Las capturas C++ tipadas siguen usando sus descriptores y su
almacenamiento existentes. Los filtros, `finally`, las corrutinas y las capturas
tipadas NativeSharp mezcladas siguen sujetos a las restricciones anteriores.

Revision estatica solamente: el cambio no se ha compilado ni ejecutado. La
emision de `throw` de un valor C++ importado es una capacidad separada y no
queda implementada por este cambio.
