# Invalid RAII initializer diagnostics

An invalid initializer already has a diagnostic. The RAII ownership check must not report a second ownership error on an invalid expression, because no ownership result exists to classify.

The guard preserves ownership validation for valid initializers. Release O3 build succeeded; consumer compilation remains pending.
