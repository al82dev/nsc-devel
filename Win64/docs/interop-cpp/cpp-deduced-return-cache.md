# Caché de funciones C++ deducidas con retorno record

## Problema
Una deducción de plantilla puede introducir un record en su retorno. El registro incremental no incluía necesariamente el record y podía omitir la función deducida si ya había capturado otro miembro, como un operador de ese record. Una segunda compilación podía perder la función o su tipo.

## Cambio
La sesión de Clang registra el record de retorno como afectado. La captura incremental comprueba específicamente si ya está la función solicitada, en lugar de considerar suficiente cualquier función capturada. La identidad de la caché incremental cambia a v6 para no reutilizar entradas anteriores incompletas.

## Comprobación
Casos reducidos con retorno trivial y no trivial, este último con destructor observable: compilación y ejecución correctas en O0, O1, O2 y O3, con caché activa; las ejecuciones posteriores reutilizaron la caché. La integración con todos los tipos y bibliotecas C++ no queda demostrada por estos casos.
