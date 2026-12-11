# Comprobación dinámica de punteros C++ importados

## Problema

La expresión `is` no admitía punteros a records C++ importados, por lo que no podía consultar su tipo dinámico.

## Cambio

Para dos punteros a records C++ importados, NSC solicita a Clang una comprobación `dynamic_cast` entre sus tipos. El resultado es verdadero cuando la conversión produce una dirección no nula. Clang conserva las reglas de RTTI, accesibilidad y ajuste de subobjetos del ABI C++; la ruta de `is` para tipos NativeSharp no cambia. La operación `as` no se amplía.

Cuando Clang rechaza una comprobación, NSC conserva sus diagnósticos y los informa si ninguna unidad genera la definición solicitada. La clave de caché de adaptadores se actualiza para no reutilizar emisiones anteriores.

## Validación

- Compilador construido en Release O3.
- O0–O3: objeto derivado con base desplazada por herencia múltiple, objeto de tipo base y puntero nulo; se ejecutaron los cuatro binarios correctamente.
- O0–O3: `is` entre clases NativeSharp conserva el resultado esperado.
- O0–O3: conversión hacia una base de un tipo no polimórfico con RTTI desactivado; compila y ejecuta.
- Se rechazaron con diagnóstico de Clang una conversión descendente con RTTI desactivado y otra con origen no polimórfico.

## Alcance pendiente

Ambos records deben ser visibles con definición en alguna unidad de traducción C++ que pueda generar el adaptador. No se ha validado la formación automática de una unidad combinada para tipos que nunca coinciden en una misma unidad.
