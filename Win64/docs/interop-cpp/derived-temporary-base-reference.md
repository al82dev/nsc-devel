# Derived C++ temporaries passed to base references

Namespace functions accepting a C++ const base reference can now select a
public, non-virtual base conversion for a temporary derived record. Lowering
materializes the derived record before adjusting the pointer to the base
subobject. Existing full-expression cleanup remains responsible for the
temporary.

This change covers namespace functions; method and operator calls retain
their existing rules. NSC built in Release O3. Consumer compilation and
destructor lifetime behavior remain unverified.
