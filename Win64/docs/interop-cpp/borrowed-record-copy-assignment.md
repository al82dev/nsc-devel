# Assignment from a borrowed C++ record

A C++ function can return a borrowed record reference that is copied into an
existing record value. The borrow escape check previously rejected the
assignment before C++ copy assignment resolution ran.

The check now leaves same-type imported C++ value assignments to the normal
C++ assignment path. Pointer assignments and NativeSharp reference ownership
checks are unchanged. Nontrivial records still require a usable imported
assignment operator.

NSC built in Release O3. A consumer compilation is pending; no runtime or
lifetime behavior has been verified.
