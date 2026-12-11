# Variables internas en adaptadores C++

Los adaptadores C++ podían referirse a variables de enlace interno declaradas en los headers sin emitir sus definiciones, lo que causaba símbolos sin resolver al enlazar.

La generación vuelve a emitir el módulo con las variables internas que realmente alcanza, en el orden de declaración, hasta que no aparecen más referencias pendientes. Cada módulo generado es una unidad C++ independiente; las variables no alcanzadas no provocan inicializadores adicionales. La clave de caché de adaptadores cambia para evitar reutilizar objetos anteriores.

Se construyó NSC en Release O3 y se comprobó el enlace de un consumidor de C++ con inicialización dinámica. No se ejecutaron pruebas de comportamiento de los inicializadores ni de sus destructores.
