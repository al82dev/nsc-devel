# Expresiones flotantes en arreglos constantes

Los inicializadores constantes de arreglos fijos aceptaban literales flotantes, pero rechazaban expresiones aritméticas entre ellos. La evaluación del estado de namespace ahora utiliza la aritmética constante existente del compilador para dichas expresiones, conservando el tipo y el redondeo intermedio de sus operandos.

El cambio se limita a elementos flotantes de inicializadores de arreglos fijos. Las expresiones que no se pueden evaluar siguen rechazándose como constantes. La validación consiste en construir NSC y compilar el consumidor; no se ejecutan programas ni pruebas.
