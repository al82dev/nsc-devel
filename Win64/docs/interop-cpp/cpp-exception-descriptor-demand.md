# Peticion de descriptores de excepciones C++

**Sustituido:** la peticion especial descrita aqui fue retirada. El nuevo descriptor es un alias de datos solicitado por el mecanismo ordinario de simbolos; ver cpp-exception-descriptor-alias.md.

## Cambio

El generador identifica los tipos C++ de regiones catch del MIR. Al construir un ejecutable, compara el nombre del descriptor ABI con los simbolos que sus objetos necesitan y solicita el ancla de emision solo para los descriptores requeridos. Al construir una biblioteca conserva las peticiones de sus regiones catch. La peticion es explicita y no inserta una llamada ni datos auxiliares en el programa.

Si una region C++ no tiene identidad Clang, no hay sesion de origen, no se encuentra el descriptor o ninguna sesion emite un ancla requerida, la generacion falla con diagnostico.

## Validacion

NSC se construyo en Release O3. Casos existentes de comprobacion de tipos C++ y NativeSharp y un programa sin C++ compilaron y ejecutaron en O0-O3. Una prueba aislada confirmo que un catch de Clang deja el nombre ABI exacto como simbolo indefinido COFF si el descriptor es externo.

## Pendiente

El frontend y el backend aun no admiten catch de records C++; por eso esta ruta nueva del generador no se ha ejercitado de extremo a extremo con un programa NativeSharp. Su comportamiento con bibliotecas precompiladas, sesiones indexadas y multiples sesiones debe verificarse al conectar los handlers. La captura, vida util, limpieza, retornos y relanzamientos siguen pendientes.
