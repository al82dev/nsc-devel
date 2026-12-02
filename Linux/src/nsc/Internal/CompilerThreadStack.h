#pragma once

namespace nsc_internal
{
// EN: Runs entry(argc, argv) on a thread whose stack has the size the compiler reserves (128 MiB, the /STACK of the
//     Windows compiler), and makes that size the default stack of every thread the compiler creates afterwards (its
//     compilation workers). Deeply nested sources recurse in the frontend and the lowering; with the 8 MiB default
//     of Linux threads they ended the compiler with SIGSEGV. Runs entry directly when the thread cannot be created.
// ES: Ejecuta entry(argc, argv) en un hilo cuya pila tiene el tamano que reserva el compilador (128 MiB, el /STACK
//     del compilador de Windows), y hace de ese tamano la pila por defecto de todo hilo que el compilador cree
//     despues (sus trabajadores de compilacion). Las fuentes muy anidadas recursan en el frontend y en el lowering;
//     con los 8 MiB por defecto de los hilos de Linux terminaban el compilador con SIGSEGV. Ejecuta entry
//     directamente cuando no se puede crear el hilo.
int runOnCompilerStack(int (*entry)(int, char**), int argc, char** argv);
}
