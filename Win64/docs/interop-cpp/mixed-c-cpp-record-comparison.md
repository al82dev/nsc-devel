# Comparación de records compartidos entre C y C++

Las definiciones de un mismo record pueden aparecer en sesiones C y C++. Clang usa categorías de declaración y hashes ODR distintos según el lenguaje, por lo que el hash entre lenguajes no basta para verificar equivalencia. Una dependencia descubierta al recorrer campos también podía quedar sin refinar.

La comparación entre modos materializa los AST y revisa tamaños, alineación, desplazamientos, clase de record, campos, anchos de bits y tipos. El record C++ debe ser trivial y de layout estándar, sin bases. Si la comparación no puede demostrar equivalencia, se conserva el rechazo. Los hashes se comparan dentro del mismo lenguaje. Los grupos de dependencias de campos que se descubren después del cierre inicial se refinan antes de seleccionarse.

Validación: NSC se construyó en Release O3. Una reproducción con definiciones C y C++ equivalentes pasó el análisis MIR; al cambiar el tipo de un campo de entero a flotante manteniendo el tamaño, se rechazó. No se verificaron aún todas las formas posibles de campos, declaraciones anidadas o configuraciones de compilación.
