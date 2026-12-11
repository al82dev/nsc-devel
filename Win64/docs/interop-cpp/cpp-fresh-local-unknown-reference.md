# Separación de un local C++ recién construido

## Problema y causa

Una referencia mutable con procedencia desconocida se considera potencialmente solapada con cualquier lugar. Esto rechazaba sustituir un record C++ creado después, incluso cuando el primer uso del nuevo local era esa sustitución y la referencia anterior no se había tocado en el intervalo.

## Cambio y límites

En la comprobación de sustitución del dueño se permite descartar **una sola** referencia desconocida si ambas declaraciones están en el mismo ámbito, la referencia se declaró primero, el local C++ tiene una construcción directa sin argumentos y no aparecen usos de ambas variables entre la construcción y la asignación. La prueba se rechaza si la asignación está dentro de un bucle o la función contiene capturas lambda, ensamblador o bloques unsafe. Los demás préstamos y referencias se siguen comprobando normalmente. Si no se demuestra ese caso acotado, permanece la comprobación conservadora anterior.

## Validación

NSC se construyó en Release O3. El caso reducido con un record C++ independiente compiló y se ejecutó en O0, O1, O2 y O3. Se rechazaron casos de alias real, referencia reasignada, escape del dueño, bucle, goto con reasignación y dos referencias desconocidas. Un proyecto consumidor pasó el punto de asignación que antes fallaba, pero todavía presenta otros errores y no se ejecutó. Estas pruebas no certifican todos los flujos de control ni las APIs externas.
