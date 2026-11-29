// EN: Windows box. The default target of the compiler is Windows x64.
// ES: Caja Windows. El destino por defecto del compilador es Windows x64.
#include "nativesharp/Target/TargetDataLayout.h"
#include "nativesharp/Target/TargetInfo.h"

namespace nativesharp::target
{
TargetInfo TargetInfo::DefaultX64()
{
    return WindowsX64();
}

TargetInfo TargetInfo::DefaultX64(CpuFeatureLevel preferred, CpuFeatureLevel available)
{
    return WindowsX64(preferred, available);
}

TargetDataLayout TargetDataLayout::DefaultX64()
{
    return WindowsX64();
}
}
