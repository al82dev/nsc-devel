# Origen de tipos importados en genéricos

Una especialización de una biblioteca precompilada puede recibir un tipo C++
escrito mediante un namespace importado por el consumidor. La fase genérica
conservaba el proyecto y el namespace del sitio de uso, pero no registraba el
namespace real del tipo importado. Al clonar el argumento en otra unidad se podía
perder el `using` del consumidor y fallar la resolución del tipo.

La fase genérica consulta los tipos importados visibles con la misma escala de
nombres y conserva su identidad y namespace de declaración para la sustitución.
No se escoge un resultado cuando existen candidatos ambiguos. NSC se construyó
en Release O3; la comprobación con consumidores está pendiente.
