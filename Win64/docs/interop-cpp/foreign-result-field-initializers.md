# Conversión de resultados C/C++ en inicializadores de campos

Los inicializadores de campo aplicaban únicamente las conversiones ordinarias de NativeSharp,
aunque una llamada C/C++ ya permitía conversiones numéricas al inicializar una variable local.
Por ello un resultado foráneo compatible podía rechazarse al inicializar un campo.

El análisis usa la clasificación existente para expresiones de origen C/C++; las tres rutas HIR
que producen inicializadores de campos usan la misma clasificación al emitir la conversión.
La ruta ordinaria de NativeSharp y las comprobaciones de contratos de punteros se conservan.

Validación dirigida: NSC construido Release O3. Un programa con inicializador estático y de
instancia desde una función C++ generó y ejecutó el valor esperado con O0, O1, O2 y O3. Un
inicializador equivalente desde una función NativeSharp siguió rechazándose durante el análisis.
No se ejecutó la batería completa.
