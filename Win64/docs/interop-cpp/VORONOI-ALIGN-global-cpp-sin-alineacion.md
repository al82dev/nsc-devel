# VORONOI-ALIGN — Un campo estático de record C++ trivial salía sin la alineación del record

Carril aparte de AB0 (AB0 es velocidad y RAM; esto es corrección del código generado). Fecha: 2026-12-06.
Rama `interop-sdk-tandas`.

## Síntoma

`019_VoronoiFracture\VoronoiFractureDemo.exe` (`-O3`, sin `-g`) se cae al arrancar con `0xC0000005` en el
offset `0x516b3` del propio `.exe`. ExampleBrowser, mucho más grande, corre.

## Hechos

1. **Ya pasaba antes del plan.** El nsc congelado (`28ef75361bb3e92f`, respaldo en
   `Z:\temp\afterburner\native-sharp-backup-20261206`) produce un `.exe` que se cae con el mismo código y el
   mismo offset (`afterburner\out\T188-frozen-Voronoi`). Con NSLink el offset es `0x53753`: la falla viaja con
   el código, no con el enlazador.
2. **No cae antes de `main`.** Antes de caer imprime `Generated 100 voronoi btRigidBody shards`. La hipótesis
   de los inicializadores del CRT queda descartada.
3. **Con `-g` no cae.** El mismo nsc con `-O3 -g` produce un `.exe` que corre. Da lo mismo redirigir la
   consola o no.
4. **La instrucción que falla** (en `lldb`) es `movaps (%rdx), %xmm0`, en una función hoja que lee dos
   `btVector3`. `rdx = 0x7FF6D2092C79`, es decir la RVA `0x272C79`, dentro del `.bss` fusionado en `.data`.
   El llamador (RVA `0x34F4A`) la carga con `leaq 0x23dd3b(%rip), %rdx`.
5. **Ese global es `curVoronoiPoint`.**
   - En el port: `internal static btVector3 curVoronoiPoint;` (`VoronoiFractureDemo.ns:40`).
   - Con `-g`, el PDB lo ubica en `.data+0xB70B0`: alineado a 16 por casualidad.
   - Sin `-g` queda en `0x140272c79`: dirección impar.
6. **`btVector3` exige alineación de 16:** es `ATTRIBUTE_ALIGNED16(class)` (`btVector3.h:79`), que con MSVC
   es `__declspec(align(16))` (`btScalar.h:99`), y el SDK usa `BT_USE_SSE` (`btScalar.h:121`). `movaps` sobre
   una dirección no alineada a 16 da una falta de protección, que Windows informa como `0xC0000005`.

## Causa

`src\LLVM\Lowering\OopLlvmStaticState.cpp` (regla SF1, commit `cc297d09c`) solo aplica la alineación del
record al global cuando el record C++ **no** es trivialmente copiable: en ese caso lo guarda como
`[N x i8]` con `LLVMSetAlignment`. Un record trivial como `btVector3` toma su tipo de valor ordinario, que no
lleva alineación propia, así que el global queda con alineación de byte.

## Corrección

En el mismo sitio, un campo estático cuyo tipo es un record C++ importado (con cualquier copia) toma
`objectLayout->alignmentBytes` cuando es mayor que 1 (comentario `VORONOI-ALIGN`).

Comprobado:

- nsc compila limpio (`afterburner\logs\build-20261206-103307-lane-voronoi-align.log`, 0 warnings, hash
  `c4ef462cb844fde9`, instalado en el prefijo privado, **no** en `C:\native-sharp`).
- Voronoi `-O3` sin `-g`, compilado sobre una copia en `afterburner\probe-work\lane-019_VoronoiFracture`: el
  global queda en `0x140272c80`, alineado a 16. El `.exe` corre: a los 15 s tiene su ventana abierta y usa
  118,6 MB (`afterburner\out\lane-Voronoi-fix`).

## Sin verificar

- Otros sitios que guardan un record C++ alineado en memoria que nsc coloca: campos de instancia de clases
  NativeSharp, elementos de arreglos y listas, estáticos locales (SL2) con records triviales, y globales de
  bibliotecas (`.nsmeta`). No se revisaron.
- La suite del interop y el resto de los demos no se corrieron con esta corrección.

## Otros dos demos (no es esta causa)

`003_TinyRenderer\TinyRendererApp` sale con 133 (0x85) y `004_RenderingExamples\Raytracer` con 135 (0x87), a
los 0,5-0,6 s, después de iniciar OpenGL; los dos `Main` hacen `return 0`. Compilados con el nsc congelado
salen igual, así que también son anteriores al plan. No se investigó más. TinyRenderer además no encuentra
`./data/floor_spec.tga`.
