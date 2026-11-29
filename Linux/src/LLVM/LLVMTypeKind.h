#pragma once

namespace nativesharp::llvm_api
{
// LLVMGetTypeKind returns this C enum; only the kinds below are used.
enum LLVMTypeKind : int
{
    // EN: Void, half, float and double kinds classify the System V C boundary (OopLlvmSysVAbi.cpp).
    // ES: Los tipos void, half, float y double clasifican el limite C de System V (OopLlvmSysVAbi.cpp).
    LLVMVoidTypeKind = 0,
    LLVMHalfTypeKind = 1,
    LLVMFloatTypeKind = 2,
    LLVMDoubleTypeKind = 3,
    // EN: The integer kind selects the -1 error signal of a blocking await (LKF-471).
    // ES: El tipo entero elige la señal de error -1 de un await bloqueante (LKF-471).
    LLVMIntegerTypeKind = 8,
    // EN: Struct and array kinds select memset zeroing of aggregate locals (LKF-293).
    // ES: Los tipos struct y arreglo eligen el memset que pone en cero agregados locales (LKF-293).
    LLVMStructTypeKind = 10,
    LLVMArrayTypeKind = 11,
    LLVMVectorTypeKind = 13
};
}
