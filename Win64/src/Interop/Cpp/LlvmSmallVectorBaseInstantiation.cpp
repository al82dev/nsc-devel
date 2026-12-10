// The out-of-line members of llvm::SmallVectorBase, which the installed LLVM does not provide.
//
// llvm/ADT/SmallVector.h ends with `extern template class llvm::SmallVectorBase<uint32_t>` (and the 64-bit
// one where size_t is wider), an explicit instantiation DECLARATION: every translation unit that includes
// the header is told NOT to instantiate those members, because the program is supposed to get them from
// somewhere else. For LLVM itself that somewhere is its own SmallVector.cpp. The LLVMSupport.lib installed
// here carries the members that code cannot inline -- `grow_pod` and its company -- but not the constructor
// and not `set_size`, because the optimized build of LLVM inlined every call to them and left nothing to
// emit.
//
// A configuration of this compiler that does not inline keeps those calls as external references, from the
// constructors and the push_back of SmallVectorTemplateCommon and SmallVectorTemplateBase in any LLVM or
// Clang header that holds a SmallVector, and the link fails with "undefined symbol:
// SmallVectorBase<unsigned int>::set_size" and its relatives. An explicit instantiation DEFINITION here
// emits those members once for the whole program, with the definitions the header does carry, and is legal
// after the declaration above. It settles the references for every configuration instead of depending on
// the optimizer to remove them, and it does not touch what the library already defines: `grow_pod` has no
// definition in the header, so this does not instantiate it.
//
// It lives in this library because the objects of this library are the ones that reference those members:
// the headers of Clang are what put SmallVector in the compiler's translation units. Any link that needs
// the symbols pulls this object out of the archive while resolving them.
#include <cstdint>

#include <llvm/ADT/SmallVector.h>

template class llvm::SmallVectorBase<std::uint32_t>;
#if SIZE_MAX > UINT32_MAX
template class llvm::SmallVectorBase<std::uint64_t>;
#endif
