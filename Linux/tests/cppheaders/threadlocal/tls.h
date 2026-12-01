// Thread-local variables of a C++ library. One that is not constant-initialized is initialized on its first use in
// each thread: a program reaches it through its TLS wrapper function, as the system C++ compiler does.
#ifndef TLS_H
#define TLS_H

int tls_seed(int base);
int tls_init_count();
int tls_read_dynamic();
int tls_holder_value();

extern thread_local int tls_dynamic;
extern thread_local int tls_constant;
namespace tlsns
{
extern thread_local long counter;
}
struct TlsPoint
{
    int x;
    int y;
};
extern thread_local TlsPoint tls_point;
struct TlsHolder
{
    static thread_local int value;
    static thread_local int fixed;
};

#endif
