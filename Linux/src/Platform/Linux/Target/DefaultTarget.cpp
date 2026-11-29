// EN: Linux box. The default target of the compiler is Linux x64.
// ES: Caja Linux. El destino por defecto del compilador es Linux x64.
#include "nativesharp/Target/TargetDataLayout.h"
#include "nativesharp/Target/TargetInfo.h"

namespace nativesharp::target
{
TargetInfo TargetInfo::DefaultX64()
{
    return LinuxX64();
}

TargetInfo TargetInfo::DefaultX64(CpuFeatureLevel preferred, CpuFeatureLevel available)
{
    return LinuxX64(preferred, available);
}

TargetDataLayout TargetDataLayout::DefaultX64()
{
    return LinuxX64();
}
}
