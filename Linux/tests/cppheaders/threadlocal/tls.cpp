#include "tls.h"

static int initCount = 0;
int tls_seed(int base)
{
    ++initCount;
    return base * 6;
}
thread_local int tls_dynamic = tls_seed(7);
thread_local int tls_constant = 5;
namespace tlsns
{
thread_local long counter = tls_seed(100);
}
thread_local TlsPoint tls_point = {tls_seed(1), 3};
thread_local int TlsHolder::value = tls_seed(11);
thread_local int TlsHolder::fixed = 3;
int tls_init_count() { return initCount; }
int tls_read_dynamic() { return tls_dynamic; }
int tls_holder_value() { return TlsHolder::value; }
