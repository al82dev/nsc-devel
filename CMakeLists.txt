cmake_minimum_required(VERSION 3.25)
# EN: Two independent compilers of the same language. Windows hosts build Win64/; other hosts build Linux/.
#     Neither tree reads the other. Each one can also be configured directly with -S Win64 or -S Linux.
# ES: Dos compiladores independientes del mismo lenguaje. En Windows se compila Win64/; en otros sistemas, Linux/.
#     Ningun arbol lee al otro. Cada uno tambien se puede configurar directamente con -S Win64 o -S Linux.
project(NativeSharpCompilers LANGUAGES NONE)
if(WIN32)
    add_subdirectory(Win64)
else()
    add_subdirectory(Linux)
endif()
