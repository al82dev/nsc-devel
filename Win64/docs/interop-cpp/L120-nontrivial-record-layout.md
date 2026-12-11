# Representación MIR de records C++ no triviales

Los records C++ completos con layout conocido conservan en MIR su tamaño y alineación, incluso cuando sus operaciones de valor no son triviales. Su transporte por valor se clasifica como indirecto para no tratarlos como enteros o bytes copiables por tamaño. Los campos y el estado de destrucción provienen del modelo ya importado.

Esta representación prepara el soporte de parámetros por valor; por sí sola no autoriza copiar ni mover estos objetos. Las protecciones existentes para esas operaciones permanecen activas.

Comprobación dirigida en Release O3: se compilaron y ejecutaron una asignación por copia, una asignación en un genérico precompilado por referencia y un objeto NativeSharp con un arreglo de records C++. El paso de un record no trivial por valor a una función NativeSharp todavía está pendiente.
